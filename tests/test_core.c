#include "polajuice.h"
#include "internal.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void fill_test_pattern(PjImage *image)
{
    float *pixels = pj_image_pixels(image);
    size_t w = pj_image_width(image), h = pj_image_height(image);
    for (size_t y = 0; y < h; ++y) {
        for (size_t x = 0; x < w; ++x) {
            size_t i = (y * w + x) * 3;
            pixels[i] = (float)x / (float)(w - 1);
            pixels[i + 1] = (float)y / (float)(h - 1);
            pixels[i + 2] = 0.25f;
        }
    }
}

static void fill_uniform(PjImage *image, float value)
{
    float *pixels = pj_image_pixels(image);
    size_t samples = pj_image_width(image) * pj_image_height(image) * 3;
    for (size_t i = 0; i < samples; ++i) pixels[i] = value;
}

static float luma_at(const PjImage *image, size_t x, size_t y)
{
    const float *pixels = pj_image_pixels_const(image);
    size_t i = (y * pj_image_width(image) + x) * 3;
    return 0.2126f * pixels[i] + 0.7152f * pixels[i + 1] +
           0.0722f * pixels[i + 2];
}

/* mean luminance of an n x n patch at (x, y) */
static float patch_luma(const PjImage *image, size_t x, size_t y, size_t n)
{
    float acc = 0.0f;
    for (size_t yy = y; yy < y + n; ++yy)
        for (size_t xx = x; xx < x + n; ++xx) acc += luma_at(image, xx, yy);
    return acc / (float)(n * n);
}

static PjLut3D *make_identity_lut(PjError *error)
{
    const char *path = "/tmp/polajuice-identity.cube";
    FILE *file = fopen(path, "w");
    assert(file);
    fputs("TITLE \"identity\"\n"
          "LUT_3D_SIZE 2\n"
          "DOMAIN_MIN 0 0 0\n"
          "DOMAIN_MAX 1 1 1\n"
          "0 0 0\n1 0 0\n0 1 0\n1 1 0\n"
          "0 0 1\n1 0 1\n0 1 1\n1 1 1\n", file);
    assert(fclose(file) == 0);
    PjLut3D *lut = pj_lut3d_load_cube(path, error);
    assert(remove(path) == 0);
    return lut;
}

int main(void)
{
    PjError error = {{0}};
    assert(pj_preset_count() >= 14);
    assert(pj_preset_description("35mm-negative") != NULL);
    assert(pj_preset_description("does-not-exist") == NULL);

    PjImage *input = pj_image_new(32, 24, &error);
    assert(input != NULL);
    fill_test_pattern(input);

    const char *roundtrip_path = "/tmp/polajuice-test-roundtrip.ppm";
    assert(pj_image_save_ppm(input, roundtrip_path, &error));
    PjImage *roundtrip = pj_image_load_ppm(roundtrip_path, &error);
    assert(roundtrip);
    assert(pj_image_width(roundtrip) == pj_image_width(input));
    assert(pj_image_height(roundtrip) == pj_image_height(input));
    pj_image_free(roundtrip);
    assert(remove(roundtrip_path) == 0);

    /* PNG must round-trip losslessly through the stb path; JPEG must come
     * back close (lossy) at the same dimensions.  Format is picked from the
     * extension by pj_image_save/pj_image_load. */
    const char *png_path = "/tmp/polajuice-test.png";
    assert(pj_image_save(input, png_path, &error));
    PjImage *png_back = pj_image_load(png_path, &error);
    assert(png_back);
    assert(pj_image_width(png_back) == pj_image_width(input));
    {
        size_t n = pj_image_width(input) * pj_image_height(input) * 3;
        const float *x = pj_image_pixels_const(input);
        const float *y = pj_image_pixels_const(png_back);
        for (size_t i = 0; i < n; ++i)
            assert(fabsf(x[i] - y[i]) < 0.004f);   /* 8-bit quantization only */
    }
    pj_image_free(png_back);
    assert(remove(png_path) == 0);

    const char *jpg_path = "/tmp/polajuice-test.jpg";
    assert(pj_image_save(input, jpg_path, &error));
    PjImage *jpg_back = pj_image_load(jpg_path, &error);
    assert(jpg_back);
    assert(pj_image_width(jpg_back) == pj_image_width(input));
    assert(pj_image_height(jpg_back) == pj_image_height(input));
    pj_image_free(jpg_back);
    assert(remove(jpg_path) == 0);

    /* Camera archetypes declare their canonical film. */
    assert(pj_preset_default_film("polaroid-600"));
    assert(!strcmp(pj_preset_default_film("polaroid-600"), "polaroid_px-680"));
    assert(pj_preset_default_film("no-such-camera") == NULL);

    /* Temporal axis: frames of a reel differ (weave + grain), the same
     * frame is deterministic, and stills (temporal=false) are unaffected
     * by the frame field. */
    PjImage *mcard = pj_image_new(65, 65, &error);
    assert(mcard);
    fill_uniform(mcard, 0.35f);
    PjRenderOptions m0 = {.seed = 5, .strength = 1.0f,
                          .temporal = true, .frame = 0};
    PjRenderOptions m7 = {.seed = 5, .strength = 1.0f,
                          .temporal = true, .frame = 7};
    PjImage *f0 = pj_render(mcard, "super8", &m0, &error);
    PjImage *f7 = pj_render(mcard, "super8", &m7, &error);
    PjImage *f0b = pj_render(mcard, "super8", &m0, &error);
    assert(f0 && f7 && f0b);
    {
        const float *a = pj_image_pixels_const(f0);
        const float *b = pj_image_pixels_const(f7);
        const float *c = pj_image_pixels_const(f0b);
        size_t n = pj_image_width(f0) * pj_image_height(f0) * 3;
        float diff = 0.0f;
        bool identical = true;
        for (size_t i = 0; i < n; ++i) {
            diff += fabsf(a[i] - b[i]);
            if (a[i] != c[i]) identical = false;
        }
        assert(diff / (float)n > 0.001f);   /* frames visibly differ */
        assert(identical);                  /* same frame is deterministic */
    }
    /* motion_scale must change the temporal render (weave amplitude) */
    PjRenderOptions m3 = m0;
    m3.motion_scale = 3.0f;
    PjImage *f0s = pj_render(mcard, "super8", &m3, &error);
    assert(f0s);
    {
        const float *a = pj_image_pixels_const(f0);
        const float *b = pj_image_pixels_const(f0s);
        size_t n = pj_image_width(f0) * pj_image_height(f0) * 3;
        bool differs = false;
        for (size_t i = 0; i < n; ++i)
            if (a[i] != b[i]) { differs = true; break; }
        assert(differs);
    }
    pj_image_free(f0s);
    pj_image_free(f0); pj_image_free(f7); pj_image_free(f0b);
    PjRenderOptions still_a = {.seed = 5, .strength = 1.0f, .frame = 0};
    PjRenderOptions still_b = {.seed = 5, .strength = 1.0f, .frame = 99};
    PjImage *sa = pj_render(mcard, "super8", &still_a, &error);
    PjImage *sb = pj_render(mcard, "super8", &still_b, &error);
    assert(sa && sb);
    {
        const float *a = pj_image_pixels_const(sa);
        const float *b = pj_image_pixels_const(sb);
        size_t n = pj_image_width(sa) * pj_image_height(sa) * 3;
        for (size_t i = 0; i < n; ++i) assert(a[i] == b[i]);
    }
    pj_image_free(sa); pj_image_free(sb);
    pj_image_free(mcard);

    PjLut3D *identity = make_identity_lut(&error);
    assert(identity);

    /* Tetrahedral interpolation: identity LUT must be exact at lattice
     * points and along the neutral axis (where tetrahedral shines). */
    {
        float probe[3] = {0.3f, 0.3f, 0.3f};
        pj_lut3d_apply(identity, probe);
        assert(fabsf(probe[0] - 0.3f) < 1e-5f);
        assert(fabsf(probe[1] - 0.3f) < 1e-5f);
        assert(fabsf(probe[2] - 0.3f) < 1e-5f);
        float asym[3] = {0.7f, 0.2f, 0.5f};
        pj_lut3d_apply(identity, asym);
        assert(fabsf(asym[0] - 0.7f) < 1e-5f &&
               fabsf(asym[1] - 0.2f) < 1e-5f &&
               fabsf(asym[2] - 0.5f) < 1e-5f);
    }

    /* Age v2: per-process dye fade. Aged slide drifts red-magenta (cyan
     * dye dies), aged B&W stays neutral (silver does not fade), and both
     * lift the base. */
    {
        PjImage *gray = pj_image_new(33, 33, &error);
        assert(gray);
        fill_uniform(gray, 0.4f);
        /* compare aged against fresh through the identical pipeline so
         * camera tints cannot confound the fade direction */
        PjRenderOptions fresh = {.seed = 3, .strength = 1.0f,
            .color_lut = identity, .film_process = "slide"};
        PjRenderOptions slide_aged = fresh;
        slide_aged.age = 0.8f;
        PjImage *f0 = pj_render(gray, "35mm-slide", &fresh, &error);
        PjImage *sl = pj_render(gray, "35mm-slide", &slide_aged, &error);
        assert(f0 && sl);
        float dmean[3] = {0, 0, 0};
        const float *pf = pj_image_pixels_const(f0);
        const float *px = pj_image_pixels_const(sl);
        size_t n = pj_image_width(sl) * pj_image_height(sl);
        for (size_t i = 0; i < n; ++i)
            for (size_t c = 0; c < 3; ++c)
                dmean[c] += px[i * 3 + c] - pf[i * 3 + c];
        for (size_t c = 0; c < 3; ++c) dmean[c] /= (float)n;
        /* cyan dye death: red must gain more than green and blue */
        assert(dmean[0] > dmean[1] + 0.005f);
        assert(dmean[0] > dmean[2] + 0.005f);
        pj_image_free(f0);
        pj_image_free(sl);

        PjRenderOptions bw_aged = {.seed = 3, .strength = 1.0f,
            .age = 0.8f, .film_process = "bw"};
        PjImage *bwout = pj_render(gray, "bw-35", &bw_aged, &error);
        assert(bwout);
        px = pj_image_pixels_const(bwout);
        float spread = 0.0f;
        for (size_t i = 0; i < n; ++i) {
            float hi = px[i*3], lo = px[i*3];
            for (size_t c = 1; c < 3; ++c) {
                if (px[i*3+c] > hi) hi = px[i*3+c];
                if (px[i*3+c] < lo) lo = px[i*3+c];
            }
            spread += hi - lo;
        }
        assert(spread / (float)n < 0.02f);   /* essentially neutral */
        pj_image_free(bwout);
        pj_image_free(gray);
    }

    /* Print LUT chains after the film LUT: a channel-swapping print cube
     * must change the result of an identity-film render. */
    {
        FILE *pf = fopen("/tmp/pj_test_print.cube", "w");
        assert(pf);
        /* swap red and green: lattice ordered r-fastest */
        fputs("LUT_3D_SIZE 2\n0 0 0\n0 1 0\n1 0 0\n1 1 0\n"
              "0 0 1\n0 1 1\n1 0 1\n1 1 1\n", pf);
        fclose(pf);
        PjLut3D *print = pj_lut3d_load_cube("/tmp/pj_test_print.cube", &error);
        assert(print);
        PjImage *card3 = pj_image_new(17, 17, &error);
        assert(card3);
        float *cpx = pj_image_pixels(card3);
        for (size_t i = 0; i < 17 * 17; ++i) {
            cpx[i * 3] = 0.6f; cpx[i * 3 + 1] = 0.2f; cpx[i * 3 + 2] = 0.2f;
        }
        PjRenderOptions plain = {.seed = 1, .strength = 1.0f,
                                 .color_lut = identity};
        PjRenderOptions printed = {.seed = 1, .strength = 1.0f,
                                   .color_lut = identity, .print_lut = print};
        PjImage *a2 = pj_render(card3, "35mm-negative", &plain, &error);
        PjImage *b2 = pj_render(card3, "35mm-negative", &printed, &error);
        assert(a2 && b2);
        const float *pa = pj_image_pixels_const(a2);
        const float *pb = pj_image_pixels_const(b2);
        /* the reddish card must come out green-dominant through the swap */
        assert(pa[3 * (8 * 17 + 8)] > pa[3 * (8 * 17 + 8) + 1]);
        assert(pb[3 * (8 * 17 + 8) + 1] > pb[3 * (8 * 17 + 8)]);
        pj_image_free(a2); pj_image_free(b2); pj_image_free(card3);
        pj_lut3d_free(print);
        remove("/tmp/pj_test_print.cube");
    }

    /* Grain character from the film stem: speed orders variance, tabular
     * runs finer than cubic at equal speed, no stem changes nothing. */
    {
        PjImage *flat = pj_image_new(97, 97, &error);
        assert(flat);
        fill_uniform(flat, 0.42f);
        float variance[4];
        const char *stems[4] = {NULL, "ilford_pan_f_plus_50",
                                "ilford_hp_5_plus_400", "ilford_delta_3200"};
        for (int k = 0; k < 4; ++k) {
            PjRenderOptions go = {.seed = 9, .strength = 1.0f,
                                  .color_lut = identity,
                                  .film_process = "bw",
                                  .film_stem = stems[k]};
            PjImage *out = pj_render(flat, "bw-35", &go, &error);
            assert(out);
            const float *px = pj_image_pixels_const(out);
            size_t n = pj_image_width(out) * pj_image_height(out);
            double mean = 0, var = 0;
            for (size_t i = 0; i < n; ++i) mean += px[i * 3];
            mean /= (double)n;
            for (size_t i = 0; i < n; ++i)
                var += (px[i * 3] - mean) * (px[i * 3] - mean);
            variance[k] = (float)(var / (double)n);
            pj_image_free(out);
        }
        assert(variance[1] < variance[2]);          /* Pan F < HP5 */
        assert(variance[2] < variance[3]);          /* HP5 < Delta 3200 */
        /* tabular vs cubic at 400: T-Max finer than Tri-X */
        float tv[2];
        const char *pair[2] = {"kodak_tri-x_400", "kodak_t-max_400"};
        for (int k = 0; k < 2; ++k) {
            PjRenderOptions go = {.seed = 9, .strength = 1.0f,
                                  .color_lut = identity,
                                  .film_process = "bw", .film_stem = pair[k]};
            PjImage *out = pj_render(flat, "bw-35", &go, &error);
            assert(out);
            const float *px = pj_image_pixels_const(out);
            size_t n = pj_image_width(out) * pj_image_height(out);
            double mean = 0, var = 0;
            for (size_t i = 0; i < n; ++i) mean += px[i * 3];
            mean /= (double)n;
            for (size_t i = 0; i < n; ++i)
                var += (px[i * 3] - mean) * (px[i * 3] - mean);
            tv[k] = (float)(var / (double)n);
            pj_image_free(out);
        }
        assert(tv[1] < tv[0]);
        pj_image_free(flat);
    }

    /* Contrast filters: red darkens a blue sky through bw far more than
     * yellow; "none" and NULL agree; unknown names are rejected by the
     * front-end helper. */
    {
        PjImage *sky = pj_image_new(48, 48, &error);
        assert(sky);
        float *px = pj_image_pixels(sky);
        for (size_t i = 0; i < 48 * 48; ++i) {
            px[i * 3 + 0] = 0.20f; px[i * 3 + 1] = 0.35f; px[i * 3 + 2] = 0.85f;
        }
        double mean[3];
        const char *racks[3] = {NULL, "yellow", "red"};
        for (int k = 0; k < 3; ++k) {
            PjRenderOptions fo = {.seed = 4, .strength = 1.0f,
                                  .color_lut = identity,
                                  .film_process = "bw",
                                  .contrast_filter = racks[k]};
            PjImage *out = pj_render(sky, "bw-35", &fo, &error);
            assert(out);
            const float *q = pj_image_pixels_const(out);
            size_t n = pj_image_width(out) * pj_image_height(out);
            double m = 0;
            for (size_t i = 0; i < n; ++i)
                m += 0.2126 * q[i * 3] + 0.7152 * q[i * 3 + 1]
                   + 0.0722 * q[i * 3 + 2];
            mean[k] = m / (double)n;
            pj_image_free(out);
        }
        assert(mean[1] < mean[0]);      /* yellow darkens blue sky */
        assert(mean[2] < mean[1]);      /* red darkens it far more */
        assert(pj_contrast_filter_known("orange"));
        assert(pj_contrast_filter_known(NULL));
        assert(pj_contrast_filter_known("none"));
        assert(!pj_contrast_filter_known("sepia"));
        pj_image_free(sky);
    }

    /* Silver grain: texture follows exposure. On the same stock a dark
     * field is carried by the coarse population and a bright one by the
     * fine, so the high-passed noise correlates more between neighbors in
     * the shadows than in the highlights. Classic grain has no such
     * dependence. Deterministic per seed, and a uniform field still
     * shows grain (the image is made of grains, not overlaid). */
    {
        const char *models[2] = {"classic", "silver"};
        float corr[2][2];   /* [model][dark, bright] */
        for (int m = 0; m < 2; ++m)
            for (int b = 0; b < 2; ++b) {
                PjImage *field = pj_image_new(96, 96, &error);
                assert(field);
                fill_uniform(field, b ? 0.75f : 0.06f);
                PjRenderOptions go = {.seed = 11, .strength = 1.0f,
                                      .color_lut = identity,
                                      .film_process = "bw",
                                      .grain_model = models[m]};
                PjImage *out = pj_render(field, "bw-35", &go, &error);
                assert(out);
                PjImage *again = pj_render(field, "bw-35", &go, &error);
                assert(again);
                assert(memcmp(pj_image_pixels_const(out),
                              pj_image_pixels_const(again),
                              96 * 96 * 3 * sizeof(float)) == 0);
                pj_image_free(again);
                /* high-pass with a 5x5 box removes the vignette; lag-1
                 * correlation of the residual measures grain size */
                const float *q = pj_image_pixels_const(out);
                static float hp[96 * 96];
                for (size_t y = 2; y < 94; ++y)
                    for (size_t x = 2; x < 94; ++x) {
                        float s = 0.0f;
                        for (int dy = -2; dy <= 2; ++dy)
                            for (int dx = -2; dx <= 2; ++dx)
                                s += q[((y + (size_t)dy) * 96 + x + (size_t)dx) * 3];
                        hp[y * 96 + x] = q[(y * 96 + x) * 3] - s / 25.0f;
                    }
                double v = 0, c = 0;
                for (size_t y = 24; y < 72; ++y)
                    for (size_t x = 24; x < 72; ++x) {
                        v += (double)hp[y * 96 + x] * hp[y * 96 + x];
                        c += (double)hp[y * 96 + x] * hp[y * 96 + x + 1];
                    }
                assert(v > 1e-9);               /* grain present */
                corr[m][b] = (float)(c / v);
                pj_image_free(out);
                pj_image_free(field);
            }
        assert(corr[1][0] > corr[1][1] + 0.05f);    /* silver: shadows coarser */
        assert(fabsf(corr[0][0] - corr[0][1]) < 0.05f); /* classic: no such trend */
        assert(pj_grain_model_known(NULL));
        assert(pj_grain_model_known("classic"));
        assert(pj_grain_model_known("silver"));
        assert(!pj_grain_model_known("bromide"));
    }

    /* Development edge effects: a uniform field maps to itself exactly;
     * a small dense detail on a thin field develops denser than without
     * (Eberhard), while the thin field far from it is untouched. */
    {
        PjImage *flat2 = pj_image_new(49, 49, &error);
        assert(flat2);
        fill_uniform(flat2, 0.30f);
        PjRenderOptions e0 = {.seed = 5, .strength = 1.0f,
                              .color_lut = identity, .film_process = "bw"};
        PjRenderOptions e2 = e0;
        e2.edge = 2.0f;
        PjImage *u0 = pj_render(flat2, "bw-35", &e0, &error);
        PjImage *u2 = pj_render(flat2, "bw-35", &e2, &error);
        assert(u0 && u2);
        {   /* the camera's vignette is the only gradient: negligible */
            const float *a0 = pj_image_pixels_const(u0);
            const float *a2 = pj_image_pixels_const(u2);
            float worst = 0.0f;
            for (size_t i = 0; i < 49 * 49 * 3; ++i)
                worst = fmaxf(worst, fabsf(a0[i] - a2[i]));
            assert(worst < 2e-3f);
        }
        pj_image_free(u0);
        pj_image_free(u2);

        fill_uniform(flat2, 0.03f);
        float *fp = pj_image_pixels(flat2);
        for (size_t y = 21; y < 28; ++y)
            for (size_t x = 21; x < 28; ++x)
                for (size_t c = 0; c < 3; ++c) fp[(y * 49 + x) * 3 + c] = 0.85f;
        PjImage *d0 = pj_render(flat2, "bw-35", &e0, &error);
        PjImage *d2 = pj_render(flat2, "bw-35", &e2, &error);
        assert(d0 && d2);
        double sq0 = 0, sq2 = 0, far0 = 0, far2 = 0;
        for (size_t y = 22; y < 27; ++y)
            for (size_t x = 22; x < 27; ++x) {
                sq0 += luma_at(d0, x, y);
                sq2 += luma_at(d2, x, y);
            }
        for (size_t y = 2; y < 6; ++y)
            for (size_t x = 2; x < 6; ++x) {
                far0 += luma_at(d0, x, y);
                far2 += luma_at(d2, x, y);
            }
        assert(sq2 > sq0 * 1.02);               /* dense detail gains */
        assert(fabs(far2 - far0) < 1e-4);        /* distant field unchanged */
        pj_image_free(d0);
        pj_image_free(d2);
        pj_image_free(flat2);
    }

    /* Film-process compatibility truth table. */
    assert(pj_preset_accepts_film("super8", "slide"));
    assert(!pj_preset_accepts_film("super8", "negative"));
    assert(pj_preset_accepts_film("35mm-negative", "negative"));
    assert(!pj_preset_accepts_film("35mm-negative", "slide"));
    assert(pj_preset_accepts_film("polaroid-600", "integral"));
    assert(!pj_preset_accepts_film("polaroid-600", "pack"));
    assert(pj_preset_accepts_film("polaroid-packfilm", "pack"));
    assert(!pj_preset_accepts_film("autochrome", "slide"));
    assert(!pj_preset_accepts_film("technicolor-3strip", "negative"));
    assert(pj_preset_accepts_film("midcentury-rangefinder", "bw"));
    assert(!strcmp(pj_preset_primary_process("35mm-slide"), "slide"));
    assert(!strcmp(pj_preset_primary_process("polaroid-600"), "integral"));
    assert(pj_preset_primary_process("midcentury-rangefinder") == NULL);
    assert(pj_preset_primary_process("autochrome") == NULL);
    char procs[256];
    assert(pj_preset_film_processes("autochrome", procs, sizeof procs));
    assert(procs[0] == '\0');   /* sealed */

    /* Traits are generated from the preset's own parameters. */
    char traits[512];
    assert(pj_preset_traits("polaroid-600", traits, sizeof traits));
    assert(strstr(traits, "instant-print"));
    assert(pj_preset_traits("disposable-flash", traits, sizeof traits));
    assert(strstr(traits, "flash"));
    assert(pj_preset_traits("nope", traits, sizeof traits) == NULL);

    /* Downscale: long edge bounded, aspect kept, small images untouched. */
    PjImage *big = pj_image_new(400, 300, &error);
    assert(big);
    fill_uniform(big, 0.4f);
    big = pj_image_downscale(big, 100, &error);
    assert(big && pj_image_width(big) == 100 && pj_image_height(big) == 75);
    PjImage *same = pj_image_downscale(big, 500, &error);
    assert(same == big);
    pj_image_free(big);

    /* Autochrome's colored grain: per-channel noise must decorrelate the
     * channels on a gray card, unlike luminance grain which keeps R==G==B. */
    PjImage *card2 = pj_image_new(65, 65, &error);
    assert(card2);
    fill_uniform(card2, 0.4f);
    PjRenderOptions g = {.seed = 9, .strength = 1.0f};
    PjImage *pointillist = pj_render(card2, "autochrome", &g, &error);
    assert(pointillist);
    {
        const float *px = pj_image_pixels_const(pointillist);
        size_t w = pj_image_width(pointillist);
        float maxdiff = 0.0f;
        for (size_t k = 0; k < 200; ++k) {
            size_t i = ((10 + k / 20) * w + 10 + k % 20) * 3;
            float d = fabsf(px[i] - px[i + 1]);
            if (d > maxdiff) maxdiff = d;
        }
        assert(maxdiff > 0.01f);   /* channels visibly decorrelated */
    }
    pj_image_free(pointillist);
    pj_image_free(card2);

    /* Pack film frames to its own peel-apart geometry, not the 600 chin. */
    PjImage *pack_in = pj_image_new(365, 476, &error);
    assert(pack_in);
    fill_uniform(pack_in, 0.3f);
    PjImage *pack = pj_render(pack_in, "polaroid-packfilm", &g, &error);
    assert(pack);
    {
        double ratio = (double)pj_image_width(pack) / pj_image_height(pack);
        assert(fabs(ratio - 83.0 / 108.0) < 0.03);
    }
    pj_image_free(pack);
    pj_image_free(pack_in);

    /* Technicolor renders through the Academy gate. */
    PjImage *acad_in = pj_image_new(200, 200, &error);
    assert(acad_in);
    fill_uniform(acad_in, 0.3f);
    PjImage *acad = pj_render(acad_in, "technicolor-3strip", &g, &error);
    assert(acad);
    assert(fabs((double)pj_image_width(acad) / pj_image_height(acad) - 1.375)
           < 0.05);
    pj_image_free(acad);
    pj_image_free(acad_in);

    PjRenderOptions a = {.seed = 42, .strength = 1.0f};
    PjImage *first = pj_render(input, "35mm-negative", &a, &error);
    PjImage *second = pj_render(input, "35mm-negative", &a, &error);
    assert(first && second);
    size_t bytes = pj_image_width(first) * pj_image_height(first) * 3 * sizeof(float);
    assert(memcmp(pj_image_pixels_const(first), pj_image_pixels_const(second), bytes) == 0);

    assert(identity && pj_lut3d_size(identity) == 2);
    float sample[3] = {0.20f, 0.40f, 0.80f};
    pj_lut3d_apply(identity, sample);
    assert(fabsf(sample[0] - 0.20f) < 0.00001f);
    assert(fabsf(sample[1] - 0.40f) < 0.00001f);
    assert(fabsf(sample[2] - 0.80f) < 0.00001f);

    /* A stock LUT must not bypass camera/lighting stages such as flash. */
    PjRenderOptions lut_options = {.seed = 42, .strength = 1.0f,
                                   .color_lut = identity};
    /* Direct flash must create an unmistakable near/center versus edge falloff. */
    PjImage *flat = pj_image_new(65, 65, &error);
    assert(flat);
    fill_uniform(flat, 0.18f);
    PjImage *flashed = pj_render(flat, "disposable-flash", &lut_options, &error);
    assert(flashed);
    float flash_center = luma_at(flashed, 32, 32);
    float flash_corner = luma_at(flashed, 0, 0);
    assert(flash_center > flash_corner * 1.35f);

    /* The tone stage must roughly preserve middle gray: a uniform 18% gray
     * card should stay within about a third of a stop at the image center.
     * This guards against unanchored highlight-rolloff regressions that
     * previously brightened every preset by more than a stop. */
    PjImage *card = pj_image_new(65, 65, &error);
    assert(card);
    fill_uniform(card, 0.18f);
    PjRenderOptions plain = {.seed = 42, .strength = 1.0f};
    PjImage *graded = pj_render(card, "35mm-slide", &plain, &error);
    assert(graded);
    float mid = luma_at(graded, 32, 32);
    assert(mid > 0.14f && mid < 0.24f);
    pj_image_free(graded);
    pj_image_free(card);

    a.seed = 43;
    PjImage *third = pj_render(input, "35mm-negative", &a, &error);
    assert(third);
    assert(memcmp(pj_image_pixels_const(first), pj_image_pixels_const(third), bytes) != 0);

    PjImage *instant = pj_render(input, "polaroid-600", &a, &error);
    assert(instant);
    assert(pj_image_width(instant) > pj_image_height(input));
    assert(pj_image_height(instant) > pj_image_width(instant));
    assert(fabs((double)pj_image_width(instant) / pj_image_height(instant) -
                88.47 / 107.52) < 0.03);

    /* Super 8 renders through its 1.36:1 projector-aperture gate. */
    PjImage *gate = pj_render(input, "super8", &a, &error);
    assert(gate);
    assert(fabs((double)pj_image_width(gate) / pj_image_height(gate) - 1.362) < 0.06);
    pj_image_free(gate);

    /* The age axis must show base fog on any camera: pure black comes out
     * lifted, and aging must survive a LUT since it is a process trait. */
    PjImage *black = pj_image_new(33, 33, &error);
    assert(black);
    fill_uniform(black, 0.0f);
    PjRenderOptions aged = {.seed = 42, .strength = 1.0f, .age = 0.65f,
                            .color_lut = identity};
    PjImage *fogged = pj_render(black, "35mm-negative", &aged, &error);
    assert(fogged);
    assert(luma_at(fogged, 16, 16) > 0.008f);
    pj_image_free(fogged);
    /* age 0 must leave black essentially black */
    PjRenderOptions fresh = {.seed = 42, .strength = 1.0f, .color_lut = identity};
    PjImage *unaged = pj_render(black, "35mm-negative", &fresh, &error);
    assert(unaged);
    assert(luma_at(unaged, 16, 16) < 0.004f);
    pj_image_free(unaged);
    pj_image_free(black);

    /* The scene-linear door. Five synthetic files of one scene (gray
     * card 0.18, red and blue patches, an exactly-white patch, a ramp
     * that clips) through every decoder: uncompressed and lossless-JPEG
     * Bayer DNG, LinearRaw DNG, Nikon-compressed NEF, and a 16-bit PNG
     * through --linear. The DNGs declare a color matrix whose composite
     * with the decoder's recipe is the identity, so decoded pixels must
     * equal the scene; the NEF goes through the D610 table, so only its
     * neutrals are checked. */
    {
        const char *files[4] = {"tests/raw/bayer_u16.dng", "tests/raw/bayer_lj92.dng",
                                "tests/raw/linear_lj92.dng", "tests/raw/lossless14.nef"};
        PjImage *decoded[5] = {0};
        for (int f = 0; f < 4; ++f) {
            decoded[f] = pj_image_load(files[f], &error);
            if (!decoded[f]) { fprintf(stderr, "%s: %s\n", files[f], error.message); }
            assert(decoded[f]);
            assert(pj_image_is_scene_linear(decoded[f]));
            assert(pj_image_width(decoded[f]) == 64 && pj_image_height(decoded[f]) == 48);
        }
        decoded[4] = pj_image_load_linear("tests/raw/linear16.png", &error);
        assert(decoded[4] && pj_image_is_scene_linear(decoded[4]));
        for (int f = 0; f < 5; ++f) {
            const float *px = pj_image_pixels_const(decoded[f]);
            size_t w = 64;
            const float *gray = px + (24 * w + 30) * 3;
            const float *white = px + (8 * w + 57) * 3;
            const float *red = px + (38 * w + 14) * 3;
            const float *ramp = px + (2 * w + 10) * 3;
            for (int c = 0; c < 3; ++c) {
                assert(fabsf(gray[c] - 0.18f) < 0.004f);
                assert(fabsf(white[c] - 1.0f) < 0.004f);
                assert(fabsf(ramp[c] - 0.476f) < 0.006f);
            }
            if (f != 3) {   /* not the NEF: full color round trip */
                assert(fabsf(red[0] - 0.60f) < 0.004f);
                assert(fabsf(red[1] - 0.05f) < 0.004f);
                assert(fabsf(red[2] - 0.05f) < 0.004f);
            } else {
                assert(red[0] > 0.5f && red[1] < 0.1f && red[2] < 0.1f);
            }
            /* nothing above sensor white comes out of the door (the NEF's
             * camera matrix can push a saturated color past 1.0, which is
             * gamut, not headroom; neutrals are checked above) */
            if (f != 3) {
                float peak = 0.0f;
                for (size_t i = 0; i < 64 * 48 * 3; ++i) peak = fmaxf(peak, px[i]);
                assert(peak <= 1.0001f);
            }
        }
        /* uncompressed and lossless-JPEG Bayer agree to the bit (same
         * samples, same demosaic); LinearRaw differs only at patch edges,
         * where there is no demosaic to blur them */
        assert(memcmp(pj_image_pixels_const(decoded[0]), pj_image_pixels_const(decoded[1]),
                      64 * 48 * 3 * sizeof(float)) == 0);
        /* the image area: the same pictures inside a larger sensor
         * readout with a black border - a DNG with ActiveArea at an odd
         * offset (the CFA phase shifts), a NEF with CropHiSpeed in the
         * MakerNote - decode to the bit as the plain files */
        {
            PjImage *bd = pj_image_load("tests/raw/bayer_u16_border.dng", &error);
            if (!bd) fprintf(stderr, "border dng: %s\n", error.message);
            assert(bd && pj_image_width(bd) == 64 && pj_image_height(bd) == 48);
            assert(memcmp(pj_image_pixels_const(bd), pj_image_pixels_const(decoded[0]),
                          64 * 48 * 3 * sizeof(float)) == 0);
            pj_image_free(bd);
            PjImage *bn = pj_image_load("tests/raw/lossless14_border.nef", &error);
            if (!bn) fprintf(stderr, "border nef: %s\n", error.message);
            assert(bn && pj_image_width(bn) == 64 && pj_image_height(bn) == 48);
            assert(memcmp(pj_image_pixels_const(bn), pj_image_pixels_const(decoded[3]),
                          64 * 48 * 3 * sizeof(float)) == 0);
            pj_image_free(bn);
            /* the D610 case: the tag declares no crop, so the image area
             * comes from the table and the side of the masked band from
             * the samples (the darker band is the mask) */
            {
                size_t iw = 0, ih = 0;
                assert(pj_raw_nikon_image_area("NIKON D610", 6080, 4028, &iw, &ih));
                assert(iw == 6034 && ih == 4028);
                assert(!pj_raw_nikon_image_area("NIKON D610", 6016, 4016, &iw, &ih));
                assert(!pj_raw_nikon_image_area("NIKON D5", 6080, 4028, &iw, &ih));
                /* a 40x30 readout, 32x24 picture: masked right and bottom */
                uint16_t buf[40 * 30];
                const double blk[4] = {100, 100, 100, 100};
                for (size_t y = 0; y < 30; ++y)
                    for (size_t x = 0; x < 40; ++x)
                        buf[y * 40 + x] = (uint16_t)((x < 32 && y < 24) ? 100 + 50 + (x * 7 + y * 3) % 40 : 100 + (x + y) % 3);
                size_t x0 = 9, y0 = 9;
                pj_raw_choose_sides(buf, 40, 30, blk, 32, 24, &x0, &y0);
                assert(x0 == 0 && y0 == 0);
                /* masked left and top instead */
                for (size_t y = 0; y < 30; ++y)
                    for (size_t x = 0; x < 40; ++x)
                        buf[y * 40 + x] = (uint16_t)((x >= 8 && y >= 6) ? 100 + 50 + (x * 7 + y * 3) % 40 : 100 + (x + y) % 3);
                pj_raw_choose_sides(buf, 40, 30, blk, 32, 24, &x0, &y0);
                assert(x0 == 8 && y0 == 6);
            }
        }

        /* Through the pipeline: raw opens a stop up, so at --ev -1 the
         * gray card renders as the same scene would from an 8-bit file;
         * the white patch is pulled under 1.0 by the scene shoulder; at
         * --ev 0 everything is brighter; and the headroom feeds halation:
         * the dark surround of the white patch glows more from raw than
         * from the display-referred copy. */
        PjImage *eight = pj_image_new(64, 48, &error);
        assert(eight);
        {
            float *q = pj_image_pixels(eight);
            memcpy(q, pj_image_pixels_const(decoded[4]), 64 * 48 * 3 * sizeof(float));
        }
        PjRenderOptions ro = {.seed = 3, .strength = 1.0f, .color_lut = identity,
                              .film_process = "negative"};
        PjRenderOptions rm1 = ro; rm1.ev = -1.0f;
        PjImage *from_raw_m1 = pj_render(decoded[0], "35mm-negative", &rm1, &error);
        PjImage *from_raw_0 = pj_render(decoded[0], "35mm-negative", &ro, &error);
        PjImage *from_8bit = pj_render(eight, "35mm-negative", &ro, &error);
        assert(from_raw_m1 && from_raw_0 && from_8bit);
        {
            float g_raw = luma_at(from_raw_m1, 30, 24), g_8 = luma_at(from_8bit, 30, 24);
            assert(fabs(g_raw - g_8) < 0.01);
            float w_raw = luma_at(from_raw_m1, 57, 8), w_8 = luma_at(from_8bit, 57, 8);
            assert(w_raw < w_8 - 0.02);
            assert(luma_at(from_raw_0, 30, 24) > g_raw * 1.5);
            /* halation: dark pixel two to the left of the white patch */
            float h_raw = luma_at(from_raw_0, 52, 8), h_8 = luma_at(from_8bit, 52, 8);
            assert(h_raw > h_8);
        }
        /* --halation: off removes the glow, 2 adds to it, 0 is the preset */
        PjRenderOptions hoff = ro; hoff.halation = PJ_HALATION_OFF;
        PjRenderOptions h2 = ro; h2.halation = 2.0f;
        PjRenderOptions h1 = ro; h1.halation = 1.0f;
        PjImage *r_off = pj_render(decoded[0], "35mm-negative", &hoff, &error);
        PjImage *r_2 = pj_render(decoded[0], "35mm-negative", &h2, &error);
        PjImage *r_1 = pj_render(decoded[0], "35mm-negative", &h1, &error);
        assert(r_off && r_2 && r_1);
        assert(luma_at(r_off, 52, 8) < luma_at(from_raw_0, 52, 8));
        assert(luma_at(r_2, 52, 8) > luma_at(from_raw_0, 52, 8));
        assert(memcmp(pj_image_pixels_const(r_1), pj_image_pixels_const(from_raw_0),
                      pj_image_width(r_1) * pj_image_height(r_1) * 3 * sizeof(float)) == 0);
        pj_image_free(r_off); pj_image_free(r_2); pj_image_free(r_1);
        pj_image_free(from_raw_m1); pj_image_free(from_raw_0); pj_image_free(from_8bit);
        pj_image_free(eight);
        for (int f = 0; f < 5; ++f) pj_image_free(decoded[f]);
        /* the door refuses what it does not understand */
        assert(!pj_image_load("tests/test_core.c", &error));
    }

    /* 1.18: the sRGB transfer runs through interpolated tables. They
     * must sit within 2e-5 of the exact curve everywhere, decode 8-bit
     * values exactly, and reproduce the 1.17.1 renders in tests/ref/
     * (made with powf) to within one 8-bit level on a sliver of
     * pixels: the references pin both the tables and the threaded
     * stages, which are required to be bit-identical to the serial
     * loops. */
    {
        float worst_e = 0.0f, worst_d = 0.0f;
        for (int i = 0; i <= 200000; ++i) {
            float x = (float)i / 200000.0f;
            float e_exact = x <= 0.0031308f ? 12.92f * x
                          : 1.055f * powf(x, 1.0f / 2.4f) - 0.055f;
            float d_exact = x <= 0.04045f ? x / 12.92f
                          : powf((x + 0.055f) / 1.055f, 2.4f);
            worst_e = fmaxf(worst_e, fabsf(pj_srgb_encode(x) - e_exact));
            worst_d = fmaxf(worst_d, fabsf(pj_srgb_decode(x) - d_exact));
        }
        assert(worst_e < 2e-5f);
        assert(worst_d < 2e-5f);
        for (int v = 0; v < 256; ++v) {
            float back = 255.0f * pj_srgb_encode(pj_srgb_decode8((unsigned char)v));
            assert((int)lrintf(back) == v);
        }
        const char *cams[5] = {"35mm-negative", "bw-35", "super8",
                               "polaroid-600", "disposable-flash"};
        PjImage *tiny = pj_image_load("tests/raw/linear16.png", &error);
        assert(tiny);
        for (int k = 0; k < 5; ++k) {
            char refpath[128];
            snprintf(refpath, sizeof refpath, "tests/ref/%s.png", cams[k]);
            PjImage *ref = pj_image_load(refpath, &error);
            assert(ref);
            PjRenderOptions ro = {.seed = 7, .strength = 1.0f,
                                  .grain_model = "silver", .edge = 1.0f};
            PjImage *out = pj_render(tiny, cams[k], &ro, &error);
            assert(out);
            assert(pj_image_width(out) == pj_image_width(ref));
            assert(pj_image_height(out) == pj_image_height(ref));
            const float *a = pj_image_pixels_const(ref), *b = pj_image_pixels_const(out);
            size_t n = pj_image_width(out) * pj_image_height(out) * 3, off = 0;
            int worst = 0;
            for (size_t i = 0; i < n; ++i) {
                int la = (int)lrintf(255.0f * pj_srgb_encode(a[i]));
                int lb = (int)lrintf(255.0f * pj_srgb_encode(b[i]));
                int d = abs(la - lb);
                if (d) ++off;
                if (d > worst) worst = d;
            }
            assert(worst <= 1);
            assert(off * 1000 <= n);            /* under 0.1% of samples */
            pj_image_free(out);
            pj_image_free(ref);
        }
        pj_image_free(tiny);
    }

    /* 1.21: development text round-trips, the extended push range, and
     * the format crop switch. */
    {
        struct { const char *text; float push; bool cross; bool ok; } cases[] = {
            {"normal", 0, false, true}, {"push+1", 1, false, true},
            {"push+2", 2, false, true}, {"pull-1", -1, false, true},
            {"cross", 0, true, true}, {"push+4", 4, false, true},
            {"pull-3", -3, false, true}, {"push+1.5", 1.5f, false, true},
            {"cross+2", 2, true, true}, {"cross-1", -1, true, true},
            {"pull1", -1, false, true}, {"push2", 2, false, true},
            {"push+5", 0, false, false}, {"pull-4", 0, false, false},
            {"push-1", 0, false, false}, {"push", 0, false, false},
            {"fast", 0, false, false}, {"", 0, false, false},
        };
        for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
            float push = 99.0f; bool cross = true;
            bool ok = pj_develop_parse(cases[i].text, &push, &cross);
            assert(ok == cases[i].ok);
            if (!ok) continue;
            assert(fabsf(push - cases[i].push) < 1e-6f && cross == cases[i].cross);
            char text[48];
            pj_develop_format(push, cross, text, sizeof text);
            float push2; bool cross2;
            assert(pj_develop_parse(text, &push2, &cross2));
            assert(push2 == push && cross2 == cross);
        }
        assert(pj_crop_parse("camera") == PJ_CROP_CAMERA);
        assert(pj_crop_parse("") == PJ_CROP_CAMERA);
        assert(pj_crop_parse("full") == PJ_CROP_FULL);
        assert(pj_crop_parse("square") < 0);
        assert(!strcmp(pj_crop_name(PJ_CROP_FULL), "full"));

        /* contrast keeps rising past +2 and keeps falling below -1, but
         * each further stop buys less than the one before */
        PjImage *card = pj_image_new(48, 48, &error);
        assert(card);
        fill_test_pattern(card);
        float spread[7];
        const float stops[7] = {-3, -2, -1, 0, 2, 3, 4};
        for (int i = 0; i < 7; ++i) {
            PjRenderOptions o = {.seed = 1, .strength = 1.0f, .push = stops[i]};
            PjImage *out = pj_render(card, "35mm-negative", &o, &error);
            assert(out);
            /* two midtones that stay in range at every stop */
            spread[i] = luma_at(out, 22, 22) - luma_at(out, 10, 10);
            pj_image_free(out);
        }
        for (int i = 1; i < 7; ++i) assert(spread[i] > spread[i - 1]);
        /* a stop beyond +2 buys less than a stop within 0..+2; a stop
         * below -1 takes less than the stop from 0 to -1 */
        assert(spread[5] - spread[4] < (spread[4] - spread[3]) / 2.0f);
        assert(spread[6] - spread[5] < (spread[4] - spread[3]) / 2.0f);
        assert(spread[2] - spread[1] < spread[3] - spread[2]);
        assert(spread[1] - spread[0] < spread[3] - spread[2]);
        /* within the old range nothing moved: +2 is +2 */
        {
            PjRenderOptions o = {.seed = 1, .strength = 1.0f, .push = 2.0f};
            PjRenderOptions q = {.seed = 1, .strength = 1.0f, .push = 2.0f, .crop = PJ_CROP_CAMERA};
            PjImage *a = pj_render(card, "35mm-negative", &o, &error);
            PjImage *b = pj_render(card, "35mm-negative", &q, &error);
            assert(a && b);
            assert(!memcmp(pj_image_pixels(a), pj_image_pixels(b), 48 * 48 * 3 * sizeof(float)));
            pj_image_free(a); pj_image_free(b);
        }

        /* crop: the camera's format cuts, full keeps the input's frame;
         * the instant border then wraps the whole frame */
        PjImage *wide = pj_image_new(64, 40, &error);
        assert(wide);
        fill_test_pattern(wide);
        assert(pj_preset_format("super8") != NULL);
        assert(pj_preset_format("35mm-negative") == NULL);
        assert(pj_preset_format("polaroid-600") != NULL);
        {
            PjRenderOptions cam = {.seed = 1, .strength = 1.0f};
            PjRenderOptions full = {.seed = 1, .strength = 1.0f, .crop = PJ_CROP_FULL};
            PjImage *a = pj_render(wide, "super8", &cam, &error);
            PjImage *b = pj_render(wide, "super8", &full, &error);
            assert(a && b);
            assert(pj_image_width(a) < 64 && pj_image_height(a) == 40);   /* 1.36:1 from 1.6:1 */
            assert(pj_image_width(b) == 64 && pj_image_height(b) == 40);
            pj_image_free(a); pj_image_free(b);
            a = pj_render(wide, "polaroid-600", &cam, &error);
            b = pj_render(wide, "polaroid-600", &full, &error);
            assert(a && b);
            /* the camera's print is near square plus its border; the full
             * frame keeps 64:40 inside the border, so it comes out wider */
            assert(pj_image_width(b) > pj_image_width(a));
            assert((double)pj_image_width(b) / pj_image_height(b) >
                   (double)pj_image_width(a) / pj_image_height(a));
            pj_image_free(a); pj_image_free(b);
            /* a camera without a format crop is the same either way */
            a = pj_render(wide, "35mm-negative", &cam, &error);
            b = pj_render(wide, "35mm-negative", &full, &error);
            assert(a && b);
            assert(!memcmp(pj_image_pixels(a), pj_image_pixels(b), 64 * 40 * 3 * sizeof(float)));
            pj_image_free(a); pj_image_free(b);
        }
        /* the geometry the engine reports is the one it renders */
        {
            const char *cams[] = {"polaroid-600", "super8", "toy-camera-120", "35mm-negative", "technicolor-3strip", "polaroid-packfilm"};
            for (size_t c = 0; c < sizeof cams / sizeof cams[0]; ++c)
                for (int crop = PJ_CROP_CAMERA; crop <= PJ_CROP_FULL; ++crop) {
                    PjGeometry g;
                    assert(pj_render_geometry(cams[c], 64, 40, crop, &g));
                    PjRenderOptions o = {.seed = 1, .strength = 1.0f, .crop = crop};
                    PjImage *out = pj_render(wide, cams[c], &o, &error);
                    assert(out);
                    assert(pj_image_width(out) == g.out_w && pj_image_height(out) == g.out_h);
                    assert(g.crop_x + g.crop_w <= 64 && g.crop_y + g.crop_h <= 40);
                    assert(g.place_x + g.crop_w <= g.out_w && g.place_y + g.crop_h <= g.out_h);
                    if (crop == PJ_CROP_FULL) assert(g.crop_w == 64 && g.crop_h == 40);
                    pj_image_free(out);
                }
            assert(!pj_render_geometry("no-such-camera", 64, 40, 0, &(PjGeometry){0}));
            char line[160];
            PjGeometry g;
            pj_render_geometry("polaroid-600", 64, 40, PJ_CROP_FULL, &g);
            pj_geometry_format(&g, line, sizeof line);
            assert(!strncmp(line, "# geometry in=64,40 crop=0,0,64,40 place=", 41));
        }
        /* 1.24: scene adjustments. Each is identity at 0 (the reference
         * images above already prove the defaults), moves the picture the
         * way its name says, and round-trips through the key table. */
        {
            PjImage *scene = pj_image_new(64, 48, &error);
            assert(scene);
            fill_test_pattern(scene);
            /* display-referred here (no extra stop, no shoulder), so the
             * pattern's dark corner (0,0) is dark and (40,30) a midtone */
            PjRenderOptions base = {.seed = 1, .strength = 1.0f, .color_lut = identity, .film_process = "negative"};
            PjImage *ref = pj_render(scene, "35mm-negative", &base, &error);
            assert(ref);
            const float *rp = pj_image_pixels_const(ref);
            size_t mid = (30 * 64 + 40) * 3;
            const size_t DX = 1, DY = 1, MX = 40, MY = 30;
            float gray_r = rp[mid], gray_b = rp[mid + 2];
            /* temp +1: red up, blue down, relative to green */
            PjRenderOptions o = base; o.temp = 1.0f;
            PjImage *out = pj_render(scene, "35mm-negative", &o, &error);
            assert(out);
            {
                const float *p = pj_image_pixels_const(out);
                assert(p[mid] / p[mid + 1] > gray_r / rp[mid + 1] * 1.2f);
                assert(p[mid + 2] / p[mid + 1] < gray_b / rp[mid + 1] * 0.85f);
            }
            pj_image_free(out);
            /* tint +1: green down against both */
            o = base; o.tint = 1.0f;
            out = pj_render(scene, "35mm-negative", &o, &error); assert(out);
            assert(pj_image_pixels_const(out)[mid + 1] / pj_image_pixels_const(out)[mid] < rp[mid + 1] / rp[mid] * 0.8f);
            pj_image_free(out);
            /* shadows +1 lifts the dark corner, leaves the midtone */
            o = base; o.shadows = 1.0f;
            out = pj_render(scene, "35mm-negative", &o, &error); assert(out);
            assert(luma_at(out, DX, DY) > luma_at(ref, DX, DY) * 1.15f);
            assert(fabsf(luma_at(out, MX, MY) - luma_at(ref, MX, MY)) < 0.03f);
            pj_image_free(out);
            /* black +0.05 sends the dark corner toward black, -0.05 fogs it */
            o = base; o.black = 0.05f;
            out = pj_render(scene, "35mm-negative", &o, &error); assert(out);
            float crushed = luma_at(out, DX, DY);
            pj_image_free(out);
            o = base; o.black = -0.05f;
            out = pj_render(scene, "35mm-negative", &o, &error); assert(out);
            float fogged = luma_at(out, DX, DY);
            pj_image_free(out);
            assert(crushed < luma_at(ref, DX, DY) && fogged > luma_at(ref, DX, DY));
            /* contrast +1 spreads dark and midtone apart, -1 pulls them in */
            float spread0 = luma_at(ref, MX, MY) - luma_at(ref, DX, DY);
            o = base; o.contrast = 1.0f;
            out = pj_render(scene, "35mm-negative", &o, &error); assert(out);
            float spread_plus = luma_at(out, MX, MY) - luma_at(out, DX, DY);
            pj_image_free(out);
            o = base; o.contrast = -1.0f;
            out = pj_render(scene, "35mm-negative", &o, &error); assert(out);
            float spread_minus = luma_at(out, MX, MY) - luma_at(out, DX, DY);
            pj_image_free(out);
            assert(spread_plus > spread0 && spread_minus < spread0);
            /* grad 2 stops from the top darkens the top row, leaves the bottom */
            o = base; o.grad = 2.0f; o.grad_angle = 0.0f;
            out = pj_render(scene, "35mm-negative", &o, &error); assert(out);
            assert(luma_at(out, 32, 2) < luma_at(ref, 32, 2) * 0.6f);
            assert(fabsf(luma_at(out, 32, 45) - luma_at(ref, 32, 45)) < 0.01f);
            pj_image_free(out);
            /* ... and from the right with angle 90 */
            o.grad_angle = 90.0f;
            out = pj_render(scene, "35mm-negative", &o, &error); assert(out);
            assert(luma_at(out, 62, 24) < luma_at(ref, 62, 24) * 0.6f);
            assert(fabsf(luma_at(out, 2, 24) - luma_at(ref, 2, 24)) < 0.01f);
            pj_image_free(out);
            /* highlights -1 rolls the bright patch lower than the default
             * knee - a raw's business, so through the scene-linear door */
            scene->scene_linear = true;
            PjImage *raw_ref = pj_render(scene, "35mm-negative", &base, &error); assert(raw_ref);
            /* a patch that lands just above the default knee after the
             * raw stop: ~0.81 of display white; averaged over 5x5 so the
             * grain cancels */
            float knee_ref = patch_luma(raw_ref, 25, 18, 5);
            o = base; o.highlights = -1.0f;
            out = pj_render(scene, "35mm-negative", &o, &error); assert(out);
            assert(patch_luma(out, 25, 18, 5) < knee_ref - 0.01f);
            pj_image_free(out);
            o = base; o.highlights = 1.0f;
            out = pj_render(scene, "35mm-negative", &o, &error); assert(out);
            assert(patch_luma(out, 25, 18, 5) > knee_ref + 0.002f);
            pj_image_free(out);
            pj_image_free(raw_ref);
            pj_image_free(ref);
            pj_image_free(scene);
            /* the key table */
            PjRenderOptions t = {0};
            assert(pj_scene_is_key("temp") && pj_scene_is_key("gradpos") && !pj_scene_is_key("ev"));
            assert(pj_scene_set(&t, "temp", "0.5") && t.temp == 0.5f);
            assert(pj_scene_set(&t, "gradangle", "270") && t.grad_angle == 270.0f);
            assert(!pj_scene_set(&t, "temp", "3") && !pj_scene_set(&t, "grad", "-1") && !pj_scene_set(&t, "black", "x"));
            assert(pj_scene_get(&t, "temp") == 0.5f);
            size_t nk = 0; assert(pj_scene_keys(&nk) && nk == 44);
            char text[2048];
            pj_recipe_format("35mm-negative", "none", NULL, &t, text, sizeof text);
            assert(strstr(text, "\ntemp=0.5\n") && strstr(text, "\ngradangle=270\n") && strstr(text, "\ngrad=0\n"));
        }
        /* 1.25: lens and framing. Trim changes the frame the camera sees
         * and the geometry says so; rotate turns the picture clockwise
         * and blackens the corners; distortion moves the corners; the
         * devignette lifts them; chroma denoise keeps luminance. */
        {
            PjImage *src = pj_image_new(64, 48, &error);
            assert(src);
            fill_test_pattern(src);
            PjRenderOptions base = {.seed = 1, .strength = 1.0f, .color_lut = identity, .film_process = "negative"};
            PjImage *ref = pj_render(src, "35mm-negative", &base, &error);
            assert(ref);
            /* trim: a 50% x 50% window from (25%, 25%) -> 32x24, geometry agrees */
            PjRenderOptions o = base; o.trim_x = 0.25f; o.trim_y = 0.25f; o.trim_w = 0.5f; o.trim_h = 0.5f;
            PjImage *out = pj_render(src, "35mm-negative", &o, &error); assert(out);
            assert(pj_image_width(out) == 32 && pj_image_height(out) == 24);
            PjGeometry g;
            assert(pj_render_geometry_opt("35mm-negative", 64, 48, &o, &g));
            assert(g.in_w == 32 && g.in_h == 24 && g.trim_x == 16 && g.trim_y == 12 && g.orig_w == 64 && g.out_w == 32);
            /* the trimmed render equals the middle of the full one, except
             * for the stages that look at the frame (vignette, grain seed
             * positions): compare the pattern-driven channel ratio instead */
            {
                const float *a = pj_image_pixels_const(out), *b = pj_image_pixels_const(ref);
                float ra = a[(12 * 32 + 16) * 3] / fmaxf(a[(12 * 32 + 16) * 3 + 1], 1e-4f);
                float rb = b[(24 * 64 + 32) * 3] / fmaxf(b[(24 * 64 + 32) * 3 + 1], 1e-4f);
                assert(fabsf(ra - rb) < 0.15f * fmaxf(ra, rb) + 0.02f);
            }
            pj_image_free(out);
            /* rotate 10 degrees: the corners are black, the center is not */
            o = base; o.rotate = 10.0f;
            out = pj_render(src, "35mm-negative", &o, &error); assert(out);
            assert(luma_at(out, 0, 0) < 0.02f && luma_at(out, 63, 47) < 0.02f);
            assert(luma_at(out, 32, 24) > 0.05f);
            assert(pj_render_geometry_opt("35mm-negative", 64, 48, &o, &g) && g.rotate == 10.0f);
            {
                char line[200];
                pj_geometry_format(&g, line, sizeof line);
                assert(strstr(line, " orig=64,48 trim=0,0 rot=10\n"));
            }
            pj_image_free(out);
            /* rotate +: clockwise, so the left edge moves up and what is
             * seen at the left-middle came from lower down; the pattern's
             * green rises with y, so the left-middle gets greener */
            {
                o = base; o.rotate = 8.0f;
                out = pj_render(src, "35mm-negative", &o, &error); assert(out);
                const float *a = pj_image_pixels_const(out), *b = pj_image_pixels_const(ref);
                float gA = a[(24 * 64 + 4) * 3 + 1], gB = b[(24 * 64 + 4) * 3 + 1];
                assert(gA > gB);
                pj_image_free(out);
            }
            /* distortion +: corners sampled inward, so the corner pixel takes
             * the value of a pixel nearer the center (less red at the
             * right edge, since red rises with x) */
            o = base; o.distortion = 0.2f;
            out = pj_render(src, "35mm-negative", &o, &error); assert(out);
            assert(pj_image_pixels_const(out)[(24 * 64 + 63) * 3] < pj_image_pixels_const(ref)[(24 * 64 + 63) * 3]);
            pj_image_free(out);
            /* devignette lifts the corner, leaves the center */
            o = base; o.devignette = 1.0f;
            out = pj_render(src, "35mm-negative", &o, &error); assert(out);
            {
                /* the pattern's corners are red or green to the point of
                 * clipping: judge by the blue plane, flat at 0.25 everywhere */
                const float *a = pj_image_pixels_const(out), *b = pj_image_pixels_const(ref);
                assert(a[(1 * 64 + 1) * 3 + 2] > b[(1 * 64 + 1) * 3 + 2] * 1.5f);
                assert(fabsf(a[(24 * 64 + 32) * 3 + 2] - b[(24 * 64 + 32) * 3 + 2]) < 0.01f);
            }
            pj_image_free(out);
            /* chroma denoise: luminance of a flat patch unchanged, a lone
             * colored pixel's chroma spread out */
            {
                PjImage *flat = pj_image_new(32, 32, &error); assert(flat);
                fill_uniform(flat, 0.3f);
                float *fp = pj_image_pixels(flat);
                fp[(16 * 32 + 16) * 3] = 0.9f;   /* a red speck */
                PjRenderOptions dn = {.seed = 1, .strength = 1.0f, .color_lut = identity, .film_process = "negative", .denoise = 2.0f};
                PjRenderOptions nn = dn; nn.denoise = 0.0f;
                PjImage *d = pj_render(flat, "35mm-negative", &dn, &error);
                PjImage *n = pj_render(flat, "35mm-negative", &nn, &error);
                assert(d && n);
                const float *dp = pj_image_pixels_const(d), *np = pj_image_pixels_const(n);
                size_t sp = (16 * 32 + 16) * 3, nb = (16 * 32 + 19) * 3;
                assert(dp[sp] < np[sp]);             /* the speck's red spread */
                assert(dp[nb] > np[nb] + 1e-4f);     /* into its neighbors */
                pj_image_free(d); pj_image_free(n); pj_image_free(flat);
            }
            /* Super 8 resolves about 145 cycles across the frame whatever
             * the pixel count: 60-cycle stripes survive, 400-cycle stripes
             * are gone, at 1200 px and at 600 px alike; and the projected
             * color is muted against the same frame at strength 0 */
            for (int size = 1200; size >= 600; size /= 2) {
                PjImage *st = pj_image_new((size_t)size, (size_t)(size * 3 / 4), &error); assert(st);
                float *sp = pj_image_pixels(st);
                size_t sw = (size_t)size, shh = (size_t)(size * 3 / 4);
                for (size_t y = 0; y < shh; ++y)
                    for (size_t x = 0; x < sw; ++x) {
                        double cyc = y < shh / 2 ? 60.0 : 300.0;
                        float v = 0.25f + 0.2f * (float)sin(6.283185307 * cyc * (double)x / (double)sw);
                        sp[(y * sw + x) * 3] = sp[(y * sw + x) * 3 + 1] = sp[(y * sw + x) * 3 + 2] = v;
                    }
                PjRenderOptions so = {.seed = 1, .strength = 1.0f, .crop = PJ_CROP_FULL};
                PjImage *o = pj_render(st, "super8", &so, &error); assert(o);
                float amp[2];
                for (int band = 0; band < 2; ++band) {
                    size_t y = band ? shh * 3 / 4 : shh / 4;
                    /* grain rides on top: average a few rows, then take the swing */
                    float lo = 1e9f, hi = -1e9f;
                    for (size_t x = sw / 4; x < sw * 3 / 4; ++x) {
                        float acc = 0;
                        for (size_t dy = 0; dy < 40; ++dy) acc += luma_at(o, x, y + dy - 20);
                        acc /= 40.0f;
                        if (acc < lo) lo = acc;
                        if (acc > hi) hi = acc;
                    }
                    amp[band] = hi - lo;
                }
                assert(amp[0] > 0.12f);              /* coarse detail kept */
                assert(amp[1] < amp[0] * 0.2f);      /* fine detail gone */
                pj_image_free(o); pj_image_free(st);
            }
            {
                PjImage *col = pj_image_new(64, 48, &error); assert(col);
                float *cp = pj_image_pixels(col);
                for (size_t i = 0; i < 64 * 48; ++i) { cp[i * 3] = 0.5f; cp[i * 3 + 1] = 0.1f; cp[i * 3 + 2] = 0.1f; }
                PjRenderOptions so = {.seed = 1, .strength = 1.0f, .crop = PJ_CROP_FULL};
                PjImage *o = pj_render(col, "super8", &so, &error); assert(o);
                const float *q = pj_image_pixels_const(o) + (24 * 64 + 32) * 3;
                /* a saturated red comes out no more saturated than it went
                 * in, and far less than off a 35mm slide */
                PjImage *sl = pj_render(col, "35mm-slide", &so, &error); assert(sl);
                const float *r = pj_image_pixels_const(sl) + (24 * 64 + 32) * 3;
                assert(q[1] / q[0] > 0.1f / 0.5f && q[1] / q[0] > 2.0f * r[1] / r[0]);
                pj_image_free(sl); pj_image_free(o); pj_image_free(col);
            }
            /* the look as a 3D LUT: lattice points are the color-only
             * render exactly; between them a 33-point cube interpolated
             * trilinearly stays within a level and a half of it; and
             * color-only leaves out grain, softness and the frame */
            {
                enum { N = 33 };
                float *cube = malloc((size_t)N * N * N * 3 * sizeof *cube); assert(cube);
                PjRenderOptions lo = {.seed = 5, .strength = 1.0f, .temp = 0.4f, .contrast = 0.2f};
                assert(pj_look_cube("super8", &lo, N, cube, &error));
                assert(!pj_look_cube("super8", &lo, 1, cube, &error) && !pj_look_cube("nope", &lo, N, cube, &error));
                PjImage *pat = pj_image_new(64, 48, &error); assert(pat);
                fill_test_pattern(pat);
                PjRenderOptions co = lo; co.color_only = true;
                PjImage *a = pj_render(pat, "super8", &co, &error), *b = pj_render(pat, "super8", &co, &error);
                assert(a && b && pj_image_width(a) == 64 && pj_image_height(a) == 48);   /* no gate crop */
                assert(memcmp(pj_image_pixels_const(a), pj_image_pixels_const(b), 64 * 48 * 3 * sizeof(float)) == 0);
                const float *src = pj_image_pixels_const(pat), *out = pj_image_pixels_const(a);
                double total = 0.0, worst = 0.0;
                for (size_t i = 0; i < 64 * 48; ++i) {
                    float v[3], f[3]; int k[3];
                    for (int c = 0; c < 3; ++c) {
                        float e = pj_srgb_encode(src[i * 3 + c] < 0 ? 0 : src[i * 3 + c] > 1 ? 1 : src[i * 3 + c]) * (N - 1);
                        k[c] = (int)e; if (k[c] > N - 2) k[c] = N - 2;
                        f[c] = e - (float)k[c];
                    }
                    for (int c = 0; c < 3; ++c) {
                        v[c] = 0.0f;
                        for (int corner = 0; corner < 8; ++corner) {
                            int dr = corner & 1, dg = (corner >> 1) & 1, db = corner >> 2;
                            float w = (dr ? f[0] : 1 - f[0]) * (dg ? f[1] : 1 - f[1]) * (db ? f[2] : 1 - f[2]);
                            v[c] += w * cube[(((size_t)(k[2] + db) * N + (size_t)(k[1] + dg)) * N + (size_t)(k[0] + dr)) * 3 + c];
                        }
                        double d = fabs((double)v[c] - (double)pj_srgb_encode(out[i * 3 + c])) * 255.0;
                        total += d; if (d > worst) worst = d;
                    }
                }
                assert(total / (64 * 48 * 3) < 0.5 && worst < 4.0);
                PjPresetCharacter ch;
                assert(pj_preset_character("super8", &ch) && ch.resolve == 145.0f && ch.grain > 0.0f && !ch.flash);
                assert(pj_preset_character("disposable-flash", &ch) && ch.flash && !pj_preset_character("nope", &ch));
                pj_image_free(a); pj_image_free(b); pj_image_free(pat); free(cube);
            }
            /* HEIC: told by its ftyp box whatever the name, refused with
             * the ways in; the extension alone is not enough */
            {
                FILE *f = fopen("tests/raw/_stub.heic", "wb"); assert(f);
                static const unsigned char ftyp[] = {0,0,0,24,'f','t','y','p','h','e','i','c',0,0,0,0,'m','i','f','1','h','e','i','c'};
                fwrite(ftyp, 1, sizeof ftyp, f); fclose(f);
                assert(pj_image_is_heif("tests/raw/_stub.heic"));
                assert(!pj_image_is_heif("tests/raw/bayer_u16.dng") && !pj_image_is_heif("tests/raw/none.heic"));
                PjError he = {{0}};
                assert(!pj_image_load("tests/raw/_stub.heic", &he) && strstr(he.message, "HEIC"));
                remove("tests/raw/_stub.heic");
                f = fopen("tests/raw/_stub.jpg", "wb"); assert(f);
                fwrite(ftyp, 1, sizeof ftyp, f); fclose(f);
                assert(!pj_image_load("tests/raw/_stub.jpg", &he) && strstr(he.message, "HEIC"));
                remove("tests/raw/_stub.jpg");
            }
            /* the key table knows them and the recipe writes them */
            PjRenderOptions t = {0};
            assert(pj_scene_set(&t, "rotate", "-3.5") && t.rotate == -3.5f);
            assert(pj_scene_set(&t, "trimw", "0.5") && t.trim_w == 0.5f);
            assert(!pj_scene_set(&t, "rotate", "20") && !pj_scene_set(&t, "distortion", "0.5"));
            size_t nk = 0; pj_scene_keys(&nk); assert(nk == 44);
            char text[2048];
            pj_recipe_format("35mm-negative", "none", NULL, &t, text, sizeof text);
            assert(strstr(text, "\nrotate=-3.5\n") && strstr(text, "\ntrimw=0.5\n") && strstr(text, "\ndenoise=0\n"));
            pj_image_free(ref);
            pj_image_free(src);
        }
        /* 1.27: keystone, sharpening, the radial filter, highlight
         * reconstruction, lens profiles, no cross on black and white */
        {
            PjImage *src = pj_image_new(64, 48, &error);
            assert(src);
            fill_test_pattern(src);
            PjRenderOptions base = {.seed = 1, .strength = 1.0f, .color_lut = identity, .film_process = "negative"};
            PjImage *ref = pj_render(src, "35mm-negative", &base, &error);
            assert(ref);
            const float *rp = pj_image_pixels_const(ref);
            /* keystone +: the top edge is widened, so a top-corner pixel
             * samples nearer the center (less red at the top right, red
             * rising with x); the bottom row and the center column stay */
            PjRenderOptions o = base; o.keystone_v = 1.0f;
            PjImage *out = pj_render(src, "35mm-negative", &o, &error); assert(out);
            {
                const float *a = pj_image_pixels_const(out);
                assert(a[(1 * 64 + 62) * 3] < rp[(1 * 64 + 62) * 3] - 0.1f);
                assert(fabsf(a[(46 * 64 + 62) * 3] - rp[(46 * 64 + 62) * 3]) < 0.02f);
                assert(fabsf(a[(1 * 64 + 32) * 3] - rp[(1 * 64 + 32) * 3]) < 0.02f);
                /* no empty corners: nothing black at the top edge */
                assert(a[(0 * 64 + 0) * 3 + 2] > 0.1f && a[(0 * 64 + 63) * 3 + 2] > 0.1f);
            }
            pj_image_free(out);
            /* keystone -: the bottom edge instead */
            o = base; o.keystone_v = -1.0f;
            out = pj_render(src, "35mm-negative", &o, &error); assert(out);
            assert(pj_image_pixels_const(out)[(46 * 64 + 62) * 3] < rp[(46 * 64 + 62) * 3] - 0.1f);
            assert(fabsf(pj_image_pixels_const(out)[(1 * 64 + 62) * 3] - rp[(1 * 64 + 62) * 3]) < 0.02f);
            pj_image_free(out);
            /* horizontal: the left edge; the green ramp runs down y */
            o = base; o.keystone_h = 1.0f;
            out = pj_render(src, "35mm-negative", &o, &error); assert(out);
            assert(pj_image_pixels_const(out)[(46 * 64 + 1) * 3 + 1] < rp[(46 * 64 + 1) * 3 + 1] - 0.1f);
            assert(fabsf(pj_image_pixels_const(out)[(46 * 64 + 62) * 3 + 1] - rp[(46 * 64 + 62) * 3 + 1]) < 0.02f);
            pj_image_free(out);
            /* sharpening: a flat field is untouched, a step gets steeper
             * (an overshoot either side), luminance only */
            {
                PjImage *step = pj_image_new(32, 32, &error); assert(step);
                float *sp = pj_image_pixels(step);
                for (size_t y = 0; y < 32; ++y)
                    for (size_t x = 0; x < 32; ++x) {
                        float v = x < 16 ? 0.2f : 0.6f;
                        sp[(y * 32 + x) * 3] = v; sp[(y * 32 + x) * 3 + 1] = v * 0.8f; sp[(y * 32 + x) * 3 + 2] = v * 0.5f;
                    }
                PjRenderOptions sh = {.seed = 1, .strength = 1.0f, .color_lut = identity, .film_process = "negative", .sharpen = 1.0f};
                PjRenderOptions no = sh; no.sharpen = 0.0f;
                PjImage *a = pj_render(step, "35mm-negative", &sh, &error), *b = pj_render(step, "35mm-negative", &no, &error);
                assert(a && b);
                const float *ap = pj_image_pixels_const(a), *bp = pj_image_pixels_const(b);
                assert(fabsf(ap[(16 * 32 + 4) * 3] - bp[(16 * 32 + 4) * 3]) < 0.003f);      /* flat: untouched */
                assert(ap[(16 * 32 + 15) * 3] < bp[(16 * 32 + 15) * 3] - 0.01f);             /* dark side dips */
                assert(ap[(16 * 32 + 16) * 3] > bp[(16 * 32 + 16) * 3] + 0.01f);             /* bright side rises */
                /* the color ratios at the step are kept */
                assert(fabsf(ap[(16 * 32 + 16) * 3 + 2] / ap[(16 * 32 + 16) * 3] - bp[(16 * 32 + 16) * 3 + 2] / bp[(16 * 32 + 16) * 3]) < 0.02f);
                pj_image_free(a); pj_image_free(b); pj_image_free(step);
            }
            /* radial +1: a stop at the center, nothing at the corners;
             * moved to the top left, it lights that corner instead */
            {
                PjImage *flat = pj_image_new(64, 48, &error); assert(flat);
                fill_uniform(flat, 0.25f);
                PjRenderOptions rd = {.seed = 1, .strength = 1.0f, .color_lut = identity, .film_process = "negative", .radial = 1.0f};
                PjRenderOptions rn = rd; rn.radial = 0.0f;
                PjImage *a = pj_render(flat, "35mm-negative", &rd, &error), *b = pj_render(flat, "35mm-negative", &rn, &error);
                assert(a && b);
                float center = luma_at(a, 32, 24), corner = luma_at(a, 1, 1), c0 = luma_at(b, 32, 24);
                assert(center > c0 * 1.5f && fabsf(corner - luma_at(b, 1, 1)) < 0.01f);
                pj_image_free(a);
                rd.radial_x = -0.4f; rd.radial_y = -0.4f; rd.radial_size = 0.3f;
                a = pj_render(flat, "35mm-negative", &rd, &error); assert(a);
                assert(luma_at(a, 6, 5) > c0 * 1.5f && fabsf(luma_at(a, 62, 46) - luma_at(b, 62, 46)) < 0.01f);
                pj_image_free(a); pj_image_free(b); pj_image_free(flat);
            }
            /* no cross-processing on a black-and-white camera: the render
             * with cross is the render without, to the bit */
            {
                PjRenderOptions c1 = {.seed = 2, .strength = 1.0f, .cross_process = true};
                PjRenderOptions c0 = c1; c0.cross_process = false;
                PjImage *a = pj_render(src, "bw-35", &c1, &error), *b = pj_render(src, "bw-35", &c0, &error);
                assert(a && b);
                assert(memcmp(pj_image_pixels_const(a), pj_image_pixels_const(b), 64 * 48 * 3 * sizeof(float)) == 0);
                assert(pj_preset_is_monochrome("bw-35") && !pj_preset_is_monochrome("35mm-negative"));
                pj_image_free(a); pj_image_free(b);
            }
            /* highlight reconstruction: the synthetic raw's ramp runs to
             * three times white, so from v = 1 green is clipped while red
             * (gain 2) and blue (gain 1.5) still carry the light. Clipped
             * at white (recover 0) the pixel stops at 1; rebuilt (recover
             * 1) it is neutral at the brightness the other channels say,
             * capped at 1.6 where all but one are gone. */
            {
                pj_raw_set_recover(1.0f);
                PjImage *rec = pj_image_load("tests/raw/bayer_u16.dng", &error);
                pj_raw_set_recover(0.0f);
                PjImage *clip = pj_image_load("tests/raw/bayer_u16.dng", &error);
                assert(rec && clip && pj_raw_recover() == 0.0f);
                const float *q = pj_image_pixels_const(rec), *k = pj_image_pixels_const(clip);
                size_t at = (2 * 64 + 27) * 3;     /* v = 3 * 27/63 = 1.286 */
                for (int c = 0; c < 3; ++c) {
                    assert(fabsf(k[at + c] - 1.0f) < 0.01f);
                    assert(fabsf(q[at + c] - 1.286f) < 0.04f);
                }
                at = (2 * 64 + 40) * 3;            /* v = 1.9: only red is left, capped */
                for (int c = 0; c < 3; ++c) assert(q[at + c] > 1.5f && q[at + c] <= 1.61f);
                at = (2 * 64 + 60) * 3;            /* v = 2.86: all gone, held at the cap */
                for (int c = 0; c < 3; ++c) assert(fabsf(q[at + c] - 1.6f) < 0.01f && fabsf(k[at + c] - 1.0f) < 0.01f);
                /* below white nothing changes */
                at = (24 * 64 + 30) * 3;
                for (int c = 0; c < 3; ++c) assert(q[at + c] == k[at + c]);
                pj_image_free(rec); pj_image_free(clip);
            }
            /* lens profiles: the 50/1.4 and the 24-120/4 at both ends;
             * falloff decays with the aperture; an unknown lens has none */
            {
                PjRawLens l = {.have = true, .min_focal = 50, .max_focal = 50, .max_ap_min = 1.4f, .max_ap_max = 1.4f, .focal = 50, .fnumber = 1.4f};
                float d = 0, v = 0;
                const char *name = pj_lens_profile(&l, &d, &v);
                assert(name && strstr(name, "50mm") && d > 0.0f && v > 2.0f);
                l.fnumber = 5.6f;
                assert(pj_lens_profile(&l, &d, &v) && v < 0.55f && v > 0.25f);
                assert(fabsf(d * 100.0f - roundf(d * 100.0f)) < 1e-4f && fabsf(v * 10.0f - roundf(v * 10.0f)) < 1e-4f);
                PjRawLens z = {.have = true, .min_focal = 24, .max_focal = 120, .max_ap_min = 4, .max_ap_max = 4, .focal = 24, .fnumber = 4};
                assert(pj_lens_profile(&z, &d, &v) && d > 0.02f);        /* barrel at the wide end */
                z.focal = 120;
                assert(pj_lens_profile(&z, &d, &v) && d < 0.0f);         /* pincushion at the long end */
                z.focal = 60;                                             /* between the table's points */
                assert(pj_lens_profile(&z, &d, &v) && d < 0.0f && d > -0.02f);
                PjRawLens u = {.have = true, .min_focal = 85, .max_focal = 85, .max_ap_min = 1.8f, .max_ap_max = 1.8f};
                assert(!pj_lens_profile(&u, &d, &v));
                PjRawLens none = {0};
                assert(!pj_lens_profile(&none, &d, &v));
                /* the D610 NEF in the suite is the synthetic one: no lens tag */
            }
            /* the keys exist and the recipe writes them */
            {
                PjRenderOptions t = {0};
                assert(pj_scene_set(&t, "keystonev", "0.5") && t.keystone_v == 0.5f);
                assert(pj_scene_set(&t, "radial", "-1") && t.radial == -1.0f);
                assert(pj_scene_set(&t, "recover", "1") && t.recover == 1.0f);
                assert(!pj_scene_set(&t, "keystonev", "2") && !pj_scene_set(&t, "recover", "1.5") && !pj_scene_set(&t, "sharpen", "-1"));
                char text[2048];
                pj_recipe_format("35mm-negative", "none", NULL, &t, text, sizeof text);
                assert(strstr(text, "\nkeystonev=0.5\n") && strstr(text, "\nradial=-1\n") && strstr(text, "\nrecover=1\n") && strstr(text, "\nsharpen=0\n"));
            }
            /* 1.35: red, green and blue: the color of the light named by
             * channel, a stop each. The same three numbers as ev, temp and
             * tint - ev their mean, temp red less blue, tint two thirds of
             * red plus blue less twice green */
            {
                PjRenderOptions t = {0};
                char text[2048];
                pj_recipe_format("35mm-negative", "none", NULL, &t, text, sizeof text);
                assert(strstr(text, "\ntint=0\nred=0\ngreen=0\nblue=0\nblack=0\n"));
                assert(pj_scene_set(&t, "red", "0.5") && t.red == 0.5f && pj_scene_set(&t, "green", "-2") && pj_scene_set(&t, "blue", "2"));
                assert(!pj_scene_set(&t, "red", "2.5") && !pj_scene_set(&t, "blue", "-3"));
                PjImage *px = pj_image_new(8, 8, &error);
                assert(px);
                float *q = pj_image_pixels(px);
                for (int i = 0; i < 64; ++i) { q[i * 3] = 0.2f; q[i * 3 + 1] = 0.1f; q[i * 3 + 2] = 0.05f; }
                PjRenderOptions base = {.seed = 3, .strength = 0.0f, .crop = PJ_CROP_FULL};
                PjImage *a0 = pj_render(px, "35mm-negative", &base, &error);
                const float *p0 = pj_image_pixels(a0);
                const char *key[3] = {"red", "green", "blue"};
                for (int ch = 0; ch < 3; ++ch) {            /* one channel up a stop: that one doubles, the others stay */
                    PjRenderOptions o = base;
                    assert(pj_scene_set(&o, key[ch], "1"));
                    PjImage *a = pj_render(px, "35mm-negative", &o, &error);
                    const float *p = pj_image_pixels(a);
                    for (int c2 = 0; c2 < 3; ++c2)
                        assert(fabsf(p[c2] / p0[c2] - (c2 == ch ? 2.0f : 1.0f)) < 1e-5f);
                    pj_image_free(a);
                }
                /* the identity, on the picture: (red, green, blue) = (0.5, -0.25, 0.25) */
                PjRenderOptions byc = base, bywb = base;
                byc.red = 0.5f; byc.green = -0.25f; byc.blue = 0.25f;
                bywb.ev = (0.5f - 0.25f + 0.25f) / 3.0f;
                bywb.temp = 0.5f - 0.25f;
                bywb.tint = (0.5f + 0.25f + 2.0f * 0.25f) * 2.0f / 3.0f;
                PjImage *a1 = pj_render(px, "35mm-negative", &byc, &error);
                PjImage *a2 = pj_render(px, "35mm-negative", &bywb, &error);
                const float *p1 = pj_image_pixels(a1), *p2 = pj_image_pixels(a2);
                for (int c2 = 0; c2 < 3; ++c2) assert(fabsf(p1[c2] / p2[c2] - 1.0f) < 1e-5f);
                pj_image_free(a0); pj_image_free(a1); pj_image_free(a2); pj_image_free(px);
                /* the tone equalizer's bands are placed after the light: a
                 * stop more green moves a gray's luminance, and the handles
                 * with it, by log2(0.2126 + 2 x 0.7152 + 0.0722) */
                enum { N = 24 };
                float rest[N], live[N], handles[PJ_TONE_BANDS][2], limit;
                PjRenderOptions g = {.seed = 1, .strength = 1.0f, .green = 1.0f};
                assert(pj_tone_curve("35mm-slide", &g, false, N, -9.0f, 2.5f, rest, live, handles, &limit, &error));
                assert(fabsf(handles[2][0] + log2f(0.2126f + 2.0f * 0.7152f + 0.0722f)) < 1e-4f);
            }
            /* 1.34: the tone equalizer. Four bells on the scale of scene
             * brightness in stops; a gain from luminance on all three
             * channels. Flat bands change nothing wherever they sit */
            {
                PjRenderOptions t = {0};
                char text[2048];
                pj_recipe_format("35mm-negative", "none", NULL, &t, text, sizeof text);
                assert(strstr(text, "\ntone1=0\ntone1at=-4\ntone1width=1\n") && strstr(text, "\ntone4=0\ntone4at=2\ntone4width=1\n"));
                assert(pj_scene_get(&t, "tone2at") == -2.0f && pj_scene_get(&t, "tone3at") == 0.0f && pj_scene_get(&t, "tone3width") == 1.0f);
                assert(pj_scene_set(&t, "tone3", "0.75") && t.tone_gain[2] == 0.75f);
                assert(pj_scene_set(&t, "tone3at", "1.5") && t.tone_at[2] == 1.5f);          /* 1.5 less its rest at 0 */
                assert(pj_scene_set(&t, "tone1at", "-5") && t.tone_at[0] == -1.0f);         /* -5 less its rest at -4 */
                assert(pj_scene_set(&t, "tone3width", "2") && t.tone_width[2] == 1.0f);
                assert(pj_scene_get(&t, "tone1at") == -5.0f && pj_scene_get(&t, "tone3width") == 2.0f);
                assert(!pj_scene_set(&t, "tone1", "2.5") && !pj_scene_set(&t, "tone1at", "5") && !pj_scene_set(&t, "tone1width", "0.2"));
                assert(!pj_scene_set(&t, "tone5", "1") && !pj_scene_set(&t, "tone0", "1") && !pj_scene_set(&t, "tone1x", "1"));

                /* on its own (strength 0: the look out of the way), one band:
                 * a color keeps its ratios and gains what the bell says */
                PjImage *px = pj_image_new(8, 8, &error);
                assert(px);
                float *q = pj_image_pixels(px);
                for (int i = 0; i < 64; ++i) { q[i * 3] = 0.2f; q[i * 3 + 1] = 0.1f; q[i * 3 + 2] = 0.05f; }
                PjRenderOptions flat = {.seed = 3, .strength = 0.0f, .crop = PJ_CROP_FULL};
                PjRenderOptions one = flat;
                assert(pj_scene_set(&one, "tone3", "1"));                 /* +1 stop, centered on middle gray, 1 wide */
                PjImage *a0 = pj_render(px, "35mm-negative", &flat, &error);
                PjImage *a1 = pj_render(px, "35mm-negative", &one, &error);
                assert(a0 && a1);
                const float *p0 = pj_image_pixels(a0), *p1 = pj_image_pixels(a1);
                double lum = 0.2126 * 0.2 + 0.7152 * 0.1 + 0.0722 * 0.05, xs = log2(lum / 0.18);
                double want = pow(2.0, exp(-0.5 * xs * xs));
                assert(fabs(p1[0] / p0[0] - want) < 0.01 * want);
                assert(fabs(p1[0] / p0[0] - p1[1] / p0[1]) < 1e-4 && fabs(p1[1] / p0[1] - p1[2] / p0[2]) < 1e-4);
                /* a flat band moved and widened is still no change, to the bit */
                PjRenderOptions moved = flat;
                assert(pj_scene_set(&moved, "tone2at", "1") && pj_scene_set(&moved, "tone2width", "2.5"));
                PjImage *a2 = pj_render(px, "35mm-negative", &moved, &error);
                assert(a2 && !memcmp(pj_image_pixels(a2), p0, 64 * 3 * sizeof(float)));
                pj_image_free(a0); pj_image_free(a1); pj_image_free(a2); pj_image_free(px);

                /* the curve: at rest the two lines are one; a lift raises the
                 * line near its band and nowhere far from it; and whatever is
                 * asked for, brighter in never comes out darker */
                enum { N = 93 };          /* -9 .. 2.5 in eighths of a stop */
                float rest[N], live[N], handles[PJ_TONE_BANDS][2], limit = 0.0f;
                PjRenderOptions c = {.seed = 1, .strength = 1.0f};
                assert(pj_tone_curve("35mm-slide", &c, false, N, -9.0f, 2.5f, rest, live, handles, &limit, &error));
                assert(limit == 1.0f && !memcmp(rest, live, sizeof rest));
                assert(handles[0][0] == -4.0f && handles[1][0] == -2.0f && handles[2][0] == 0.0f && handles[3][0] == 2.0f);
                for (int i = 1; i < N; ++i) assert(rest[i] >= rest[i - 1] - 1e-4f);
                assert(pj_scene_set(&c, "tone2", "1"));                   /* +1 stop at -2 */
                assert(pj_tone_curve("35mm-slide", &c, false, N, -9.0f, 2.5f, rest, live, handles, &limit, &error));
                int at_band = (int)lrintf((-2.0f + 9.0f) * 8.0f), far = (int)lrintf((2.0f + 9.0f) * 8.0f);
                assert(live[at_band] > rest[at_band] + 0.05f && fabsf(live[far] - rest[far]) < 0.002f && limit == 1.0f);
                assert(fabsf(handles[1][1] - live[at_band]) < 0.002f);
                /* exposure slides the picture under the bands: the handle sits
                 * a stop lower on the file's scale, and a raw file one more */
                c.ev = 1.0f;
                assert(pj_tone_curve("35mm-slide", &c, false, N, -9.0f, 2.5f, rest, live, handles, &limit, &error));
                assert(handles[1][0] == -3.0f);
                assert(pj_tone_curve("35mm-slide", &c, true, N, -9.0f, 2.5f, rest, live, handles, &limit, &error));
                assert(handles[1][0] == -4.0f);
                c.ev = 0.0f;
                /* too much for its width: held, reported, still rising */
                assert(pj_scene_set(&c, "tone2", "2") && pj_scene_set(&c, "tone2width", "0.3"));
                assert(pj_scene_set(&c, "tone3", "-2") && pj_scene_set(&c, "tone3at", "-1.4") && pj_scene_set(&c, "tone3width", "0.3"));
                assert(pj_tone_curve("35mm-slide", &c, false, N, -9.0f, 2.5f, rest, live, handles, &limit, &error));
                assert(limit < 0.5f && limit > 0.05f);
                for (int i = 1; i < N; ++i) assert(live[i] >= live[i - 1] - 1e-4f);
                /* ... and with room, exactly what was asked */
                PjRenderOptions w = {.seed = 1, .strength = 1.0f};
                assert(pj_scene_set(&w, "tone2", "2") && pj_scene_set(&w, "tone2width", "1.5"));
                assert(pj_tone_curve("35mm-slide", &w, false, N, -9.0f, 2.5f, rest, live, handles, &limit, &error) && limit == 1.0f);
                char json[4096];
                size_t jn = pj_tone_curve_json("35mm-slide", &w, false, json, sizeof json, &error);
                assert(jn > 500 && jn < sizeof json && json[0] == '{' && json[jn - 1] == '}');
                assert(strstr(json, "\"n\":97") && strstr(json, "\"handles\":[[-4.0000,") && strstr(json, "\"limit\":1.0000") && strstr(json, "\"shift\":0.0000"));
                assert(!pj_tone_curve_json("35mm-slide", &w, false, json, 200, &error));
            }
            /* 1.32: grain amount and size. Multipliers that rest at 1, held
             * in the options less one so a zeroed struct is the camera's
             * grain; measured on a flat field against the grainless render */
            {
                PjRenderOptions t = {0};
                char text[2048];
                pj_recipe_format("35mm-negative", "none", NULL, &t, text, sizeof text);
                assert(strstr(text, "\ngrainamount=1\n") && strstr(text, "\ngrainsize=1\n"));
                assert(pj_scene_get(&t, "grainamount") == 1.0f && pj_scene_get(&t, "grainsize") == 1.0f);
                assert(pj_scene_set(&t, "grainamount", "0") && t.grain_amount == -1.0f);
                assert(pj_scene_get(&t, "grainamount") == 0.0f);
                assert(pj_scene_set(&t, "grainamount", "1") && t.grain_amount == 0.0f);
                assert(pj_scene_set(&t, "grainsize", "2") && t.grain_size == 1.0f);
                assert(pj_scene_set(&t, "grainamount", "2.5") && pj_scene_get(&t, "grainamount") == 2.5f);
                pj_recipe_format("35mm-negative", "none", NULL, &t, text, sizeof text);
                assert(strstr(text, "\ngrainamount=2.5\n") && strstr(text, "\ngrainsize=2\n"));
                assert(!pj_scene_set(&t, "grainamount", "-0.5") && !pj_scene_set(&t, "grainamount", "4.5"));
                assert(!pj_scene_set(&t, "grainsize", "0") && !pj_scene_set(&t, "grainsize", "5"));
                size_t nk = 0;
                const PjSceneKey *keys = pj_scene_keys(&nk);
                for (size_t i = 0; i < nk; ++i) {
                    bool mult = !strcmp(keys[i].key, "grainamount") || !strcmp(keys[i].key, "grainsize");
                    if (!strncmp(keys[i].key, "tone", 4)) continue;      /* the equalizer's own resting places: below */
                    assert(keys[i].neutral == (mult ? 1.0f : 0.0f));
                }

                PjImage *flat = pj_image_new(192, 192, &error);
                assert(flat);
                fill_uniform(flat, 0.2f);
                const char *models[] = {"classic", "silver"};
                for (int m = 0; m < 2; ++m) {
                    /* [0] none, [1] the camera's, [2] double, [3] twice the size,
                     * [4] the keys at rest spelled out */
                    PjImage *g[5];
                    float amount[5] = {-1.0f, 0.0f, 1.0f, 0.0f, 0.0f};
                    float size[5] = {0.0f, 0.0f, 0.0f, 1.0f, 0.0f};
                    for (int i = 0; i < 5; ++i) {
                        PjRenderOptions o = {.seed = 11, .strength = 1.0f, .crop = PJ_CROP_FULL,
                                             .grain_model = models[m],
                                             .grain_amount = amount[i], .grain_size = size[i]};
                        if (i == 4) assert(pj_scene_set(&o, "grainamount", "1") && pj_scene_set(&o, "grainsize", "1"));
                        g[i] = pj_render(flat, "35mm-negative", &o, &error);
                        assert(g[i]);
                    }
                    size_t w = pj_image_width(g[0]), h = pj_image_height(g[0]), n = w * h;
                    const float *px[5];
                    for (int i = 0; i < 5; ++i) px[i] = pj_image_pixels(g[i]);
                    assert(!memcmp(px[1], px[4], n * 3 * sizeof(float)));
                    double sd[4] = {0}, r1[4] = {0};
                    for (int i = 1; i < 4; ++i) {
                        double sum = 0, sum2 = 0, cov = 0;
                        for (size_t k = 0; k < n; ++k) {
                            double d = (double)px[i][k * 3 + 1] - px[0][k * 3 + 1];
                            sum += d; sum2 += d * d;
                        }
                        double mean = sum / (double)n, var = sum2 / (double)n - mean * mean;
                        for (size_t y = 0; y < h; ++y)
                            for (size_t x = 0; x + 1 < w; ++x) {
                                size_t k = y * w + x;
                                cov += ((double)px[i][k * 3 + 1] - px[0][k * 3 + 1] - mean) *
                                       ((double)px[i][(k + 1) * 3 + 1] - px[0][(k + 1) * 3 + 1] - mean);
                            }
                        sd[i] = sqrt(var);
                        r1[i] = cov / (double)(h * (w - 1)) / var;
                    }
                    assert(sd[1] > 0.001);                              /* there is grain to scale */
                    assert(sd[2] / sd[1] > 1.85 && sd[2] / sd[1] < 2.15);  /* 2 doubles it */
                    assert(sd[3] / sd[1] > 0.88 && sd[3] / sd[1] < 1.12);  /* size holds the strength */
                    assert(r1[3] > 0.5 && r1[3] > r1[1] + 0.3);          /* and coarsens it */
                    assert(fabs(r1[2] - r1[1]) < 0.08);                 /* amount leaves the size alone */
                    for (int i = 0; i < 5; ++i) pj_image_free(g[i]);
                }
                pj_image_free(flat);
            }
            pj_image_free(ref);
            pj_image_free(src);
        }
        /* the recipe carries the crop and the new develop text */
        {
            PjRenderOptions o = {.seed = 3, .strength = 1.0f, .push = 3.0f, .crop = PJ_CROP_FULL};
            char text[1024];
            pj_recipe_format("super8", "none", NULL, &o, text, sizeof text);
            assert(strstr(text, "\ndevelop=push+3\n"));
            assert(strstr(text, "\ncrop=full\n"));
            o.push = -2.5f; o.cross_process = true; o.crop = PJ_CROP_CAMERA;
            pj_recipe_format("super8", "none", NULL, &o, text, sizeof text);
            assert(strstr(text, "\ndevelop=cross-2.5\n"));
            assert(strstr(text, "\ncrop=camera\n"));
        }
        pj_image_free(wide);
        pj_image_free(card);
    }

    /* 1.37: real lenses. The table is sound; a lens's falloff arrives at
     * the corner as its figures say; barrel and pincushion bend a line
     * their own ways; the edge is softer than the center and sharpens
     * stopped down; the cast, the veil and the image circle are there;
     * and the keys travel by name. */
    {
        assert(pj_glass_count() >= 20);
        for (size_t i = 0; i < pj_glass_count(); ++i) {
            const PjGlassInfo *g = pj_glass_at(i);
            assert(g && g->id && g->name && g->note && g->basis && g->design && g->coating);
            assert(pj_glass_find(g->id) == (int)i + 1 && !strcmp(pj_glass_id((int)i + 1), g->id));
            assert(g->f_open > 0.9f && g->f_open <= g->f_min && g->focal > 5.0f && g->format_diag > 10.0f);
            assert(g->grade == 'A' || g->grade == 'B' || g->grade == 'C');
            for (size_t j = 0; j < i; ++j) assert(strcmp(pj_glass_at(j)->id, g->id));
            PjGlassState open, closed;
            assert(pj_glass_state((int)i + 1, 0.0f, &open) && pj_glass_state((int)i + 1, 8.0f, &closed));
            assert(open.fnumber == g->f_open && closed.fnumber >= g->f_open && closed.fnumber <= g->f_min);
            assert(open.falloff >= closed.falloff - 1e-4f && closed.falloff > 0.0f && open.falloff < 4.0f);
            assert(open.falloff_mid <= open.falloff * 0.5f);
            assert(open.res_center >= open.res_edge && closed.res_edge >= open.res_edge - 1e-3f);
            assert(open.sigma_edge >= open.sigma_center && open.sigma_center > 0.0f);
            assert(open.glow >= closed.glow && open.glow < 0.5f && open.swirl >= closed.swirl && closed.swirl >= 1.0f);
            assert(open.veil > 0.0f && open.veil < 0.1f && fabsf(open.distortion) < 0.1f);
            /* the cast keeps a gray's luminance */
            assert(fabsf(0.2126f * open.tint[0] + 0.7152f * open.tint[1] + 0.0722f * open.tint[2] - 1.0f) < 1e-4f);
            if (g->f_min == g->f_open) assert(closed.falloff == open.falloff && closed.glow == open.glow);
            float stops[12];
            size_t ns = pj_glass_stops((int)i + 1, stops, 12);
            assert(ns >= 1 && stops[0] == g->f_open && stops[ns - 1] <= g->f_min * 1.01f);
            for (size_t k = 1; k < ns; ++k) assert(stops[k] > stops[k - 1]);
        }
        assert(pj_glass_at(pj_glass_count()) == NULL && !pj_glass_state(0, 0.0f, &(PjGlassState){0}));
        assert(pj_glass_find(NULL) == 0 && pj_glass_find("") == 0 && pj_glass_find("none") == 0);
        assert(pj_glass_find("rokkor") == pj_glass_find("rokkor-50") && pj_glass_find("rokkor-50") > 0);
        assert(pj_glass_find("Kinon") == pj_glass_find("kinon-50"));
        assert(pj_glass_find("helios") == -1 && pj_glass_find("nosuchlens") == -1);
        assert(!strcmp(pj_glass_id(0), "none"));
        {
            /* stopping down is a ramp, not a switch: f/2.8 lies between */
            PjGlassState a, b, c;
            int h = pj_glass_find("helios-44");
            pj_glass_state(h, 2.0f, &a); pj_glass_state(h, 2.8f, &b); pj_glass_state(h, 16.0f, &c);
            assert(a.falloff > b.falloff && b.falloff > c.falloff && a.res_edge < b.res_edge);
            assert(fabsf(a.falloff - 1.67f) < 0.01f && fabsf(a.res_center - 38.0f) < 0.6f && fabsf(a.res_edge - 20.0f) < 0.2f);
            /* diffraction: f/16 resolves less than f/8 */
            pj_glass_state(h, 8.0f, &b);
            assert(c.res_center < b.res_center);
            static char json[65536];
            size_t len = pj_glass_json(json, sizeof json);
            assert(len > 2000 && json[0] == '[' && json[len - 1] == ']' && strstr(json, "\"id\":\"rokkor-50\"") && strstr(json, "\"at\":[{\"f\":1.7,"));
            char tiny[64];
            assert(pj_glass_json(tiny, sizeof tiny) == 0);
        }
        /* the keys */
        {
            PjRenderOptions t = {0};
            assert(pj_scene_is_key("glass") && pj_scene_is_key("aperture"));
            assert(pj_scene_set(&t, "glass", "helios-44") && t.glass == (float)pj_glass_find("helios-44"));
            assert(pj_scene_set(&t, "aperture", "2.8") && t.aperture == 2.8f);
            char text[2400];
            pj_recipe_format("35mm-negative", "none", NULL, &t, text, sizeof text);
            assert(strstr(text, "\nglass=helios-44\n") && strstr(text, "\naperture=2.8\n"));
            /* by number too (how a recipe in memory carries it), and a part of a name */
            char num[16];
            snprintf(num, sizeof num, "%d", pj_glass_find("kinon-50"));
            assert(pj_scene_set(&t, "glass", num) && t.glass == (float)pj_glass_find("kinon-50"));
            assert(pj_scene_set(&t, "glass", "takumar") && t.glass == (float)pj_glass_find("takumar-50"));
            assert(!pj_scene_set(&t, "glass", "helios") && !pj_scene_set(&t, "glass", "99") && !pj_scene_set(&t, "glass", "1.5"));
            assert(!pj_scene_set(&t, "glass", "-1") && !pj_scene_set(&t, "aperture", "-1") && !pj_scene_set(&t, "aperture", "64"));
            assert(t.glass == (float)pj_glass_find("takumar-50"));
            assert(pj_scene_set(&t, "glass", "none") && t.glass == 0.0f);
            pj_recipe_format("35mm-negative", "none", NULL, &t, text, sizeof text);
            assert(strstr(text, "\nglass=none\n"));
        }
        const size_t W = 300, H = 200;
        PjRenderOptions base = {.seed = 1, .strength = 1.0f, .color_lut = identity, .film_process = "negative",
                                .grain_amount = -1.0f, .halation = PJ_HALATION_OFF, .crop = PJ_CROP_FULL};
        PjImage *gray = pj_image_new(W, H, &error);
        assert(gray);
        /* falloff, to the figure: a flat gray through the Nikkor, against a
         * flat gray of what the corner should have received, no lens */
        {
            int nk = pj_glass_find("nikkor-50");
            float aps[2] = {0.0f, 4.0f};
            for (int a = 0; a < 2; ++a) {
                PjGlassState st;
                assert(pj_glass_state(nk, aps[a], &st));
                const float v = 0.30f;
                fill_uniform(gray, v);
                PjRenderOptions o = base; o.glass = (float)nk; o.aperture = aps[a];
                PjImage *lens = pj_render(gray, "35mm-negative", &o, &error); assert(lens);
                /* the corner pixel's own radius */
                double dx = 0.5 - 0.5 * (double)W, dy = 0.5 - 0.5 * (double)H;
                double r2 = (dx * dx + dy * dy) / (0.25 * ((double)W * W + (double)H * H));
                float fb = (4.0f * st.falloff - 16.0f * st.falloff_mid) / 3.0f;
                if (fb < -0.5f * st.falloff) fb = -0.5f * st.falloff;
                float stops = (st.falloff - fb) * (float)r2 + fb * (float)(r2 * r2);
                assert(stops > 0.9f * st.falloff && stops <= st.falloff);
                fill_uniform(gray, v * (exp2f(-stops) + st.veil) / (1.0f + st.veil));
                PjImage *want = pj_render(gray, "35mm-negative", &base, &error); assert(want);
                float got = luma_at(lens, 0, 0), ref = luma_at(want, W / 2, H / 2);
                assert(fabsf(got - ref) < 0.01f * ref + 1e-4f);
                /* and the center is the center of no lens at all */
                fill_uniform(gray, v);
                PjImage *plain = pj_render(gray, "35mm-negative", &base, &error); assert(plain);
                assert(fabsf(luma_at(lens, W / 2, H / 2) - luma_at(plain, W / 2, H / 2)) < 0.004f * luma_at(plain, W / 2, H / 2));
                /* half field: what the second figure says */
                if (a == 0) {
                    /* r = 0.5 along the long axis */
                    size_t hx = (size_t)lrint(0.5 * (double)W + 0.5 * 0.5 * sqrt((double)W * W + (double)H * H) * 0.5);
                    float mid = luma_at(lens, hx, H / 2), ctr = luma_at(lens, W / 2, H / 2);
                    assert(mid < ctr && mid > luma_at(lens, 0, 0));
                }
                pj_image_free(plain);
                pj_image_free(want);
                pj_image_free(lens);
            }
            /* wide open is darker in the corner than f/4, and that than none */
            fill_uniform(gray, 0.3f);
            PjRenderOptions o = base; o.glass = (float)nk;
            PjImage *open = pj_render(gray, "35mm-negative", &o, &error);
            o.aperture = 4.0f;
            PjImage *closed = pj_render(gray, "35mm-negative", &o, &error);
            assert(open && closed && luma_at(open, 0, 0) < 0.5f * luma_at(closed, 0, 0));
            /* strength 0 leaves the lens off, half is in between */
            o.aperture = 0.0f; o.strength = 0.5f;
            PjImage *half = pj_render(gray, "35mm-negative", &o, &error);
            assert(half && luma_at(half, 0, 0) > luma_at(open, 0, 0) * 1.5f);
            pj_image_free(half);
            pj_image_free(closed);
            pj_image_free(open);
        }
        /* the cast: the yellowed Takumar takes blue out of a gray; the
         * Nikkor leaves it; the cast survives in a look reduced to color */
        {
            fill_uniform(gray, 0.3f);
            PjRenderOptions o = base;
            PjImage *plain = pj_render(gray, "35mm-negative", &o, &error);
            o.glass = (float)pj_glass_find("takumar-50");
            PjImage *yellow = pj_render(gray, "35mm-negative", &o, &error);
            o.glass = (float)pj_glass_find("nikkor-50");
            PjImage *neutral = pj_render(gray, "35mm-negative", &o, &error);
            assert(plain && yellow && neutral);
            size_t c = ((H / 2) * W + W / 2) * 3;
            const float *p = pj_image_pixels_const(plain), *y = pj_image_pixels_const(yellow), *n = pj_image_pixels_const(neutral);
            float rp = p[c + 2] / p[c], ry = y[c + 2] / y[c], rn = n[c + 2] / n[c];
            assert(ry < 0.85f * rp && fabsf(rn - rp) < 0.01f * rp);
            pj_image_free(neutral);
            pj_image_free(yellow);
            pj_image_free(plain);
            float cube_plain[8 * 3], cube_lens[8 * 3];
            PjRenderOptions q = {.seed = 1, .strength = 1.0f};
            assert(pj_look_cube("35mm-negative", &q, 2, cube_plain, &error));
            q.glass = (float)pj_glass_find("takumar-50");
            assert(pj_look_cube("35mm-negative", &q, 2, cube_lens, &error));
            /* the white node: blue below red with the lens, level without */
            assert(cube_lens[7 * 3 + 2] / cube_lens[7 * 3] < 0.97f * cube_plain[7 * 3 + 2] / cube_plain[7 * 3]);
        }
        /* distortion: a level line above the center bows away from it under
         * barrel (its middle rises) and toward it under pincushion */
        {
            float *px = pj_image_pixels(gray);
            for (size_t y = 0; y < H; ++y)
                for (size_t x = 0; x < W; ++x) {
                    float v = y >= 19 && y <= 21 ? 0.8f : 0.02f;
                    px[(y * W + x) * 3] = px[(y * W + x) * 3 + 1] = px[(y * W + x) * 3 + 2] = v;
                }
            const char *names[3] = {"industar-61", "holga", NULL};
            double bow[3];
            for (int i = 0; i < 3; ++i) {
                PjRenderOptions o = base;
                if (names[i]) { o.glass = (float)pj_glass_find(names[i]); o.aperture = 16.0f; }
                PjImage *out = pj_render(gray, "35mm-negative", &o, &error); assert(out);
                double where[2];
                size_t cols[2] = {W / 2, 12};
                for (int k = 0; k < 2; ++k) {
                    double num = 0.0, den = 0.0;
                    for (size_t y = 2; y < 60; ++y) {
                        double l = luma_at(out, cols[k], y) - luma_at(out, cols[k], 70);
                        if (l < 0.0) l = 0.0;
                        num += l * (double)y; den += l;
                    }
                    assert(den > 0.0);
                    where[k] = num / den;
                }
                bow[i] = where[1] - where[0];      /* + : the middle is higher than the end */
                pj_image_free(out);
            }
            assert(fabs(bow[2]) < 0.15);            /* no lens: level */
            assert(bow[0] > 0.8 && bow[0] < 2.2);   /* 2.8% barrel: about 1.4 px here */
            assert(bow[1] < -0.4);                  /* the meniscus: pincushion */
        }
        /* the edge is softer than the center; stopped down it recovers; a
         * Petzval's edge does not exist */
        {
            const size_t BW = 600, BH = 400;
            PjImage *bars = pj_image_new(BW, BH, &error);
            assert(bars);
            float *px = pj_image_pixels(bars);
            for (size_t y = 0; y < BH; ++y)
                for (size_t x = 0; x < BW; ++x) {
                    float v = ((x / 2 + y / 2) & 1) ? 0.6f : 0.1f;
                    px[(y * BW + x) * 3] = px[(y * BW + x) * 3 + 1] = px[(y * BW + x) * 3 + 2] = v;
                }
            const char *names[4] = {NULL, "kinon-50", "helios-44", "helios-44"};
            float aps[4] = {0.0f, 0.0f, 0.0f, 8.0f};
            double edge[4], center[4];
            for (int i = 0; i < 4; ++i) {
                PjRenderOptions o = base;
                if (names[i]) { o.glass = (float)pj_glass_find(names[i]); o.aperture = aps[i]; }
                PjImage *out = pj_render(bars, "35mm-negative", &o, &error); assert(out);
                for (int k = 0; k < 2; ++k) {
                    size_t x0 = k ? BW / 2 - 16 : 24, y0 = k ? BH / 2 - 16 : 24;
                    double sum = 0.0, sq = 0.0;
                    for (size_t y = y0; y < y0 + 32; ++y)
                        for (size_t x = x0; x < x0 + 32; ++x) { double l = luma_at(out, x, y); sum += l; sq += l * l; }
                    double mean = sum / 1024.0, sd = sqrt(sq / 1024.0 - mean * mean);
                    (k ? center : edge)[i] = sd / mean;       /* contrast, falloff taken out */
                }
                pj_image_free(out);
            }
            assert(center[0] > 0.3 && edge[0] > 0.9 * center[0] - 0.05);   /* no lens: the camera's own, even enough */
            assert(edge[1] < 0.35 * center[1]);                 /* the Petzval */
            assert(center[1] > 0.6 * center[0]);                /* whose center holds */
            assert(edge[2] < 0.9 * center[2]);                  /* the Helios at f/2 */
            assert(edge[3] > edge[2] * 1.15 && center[3] >= center[2]);   /* and at f/8 */
            pj_image_free(bars);
        }
        /* the veil lifts what was black, more from the bare Petzval than
         * from the coated Rokkor; the TV lens's circle ends before the
         * corners of a frame it was never meant for */
        {
            float *px = pj_image_pixels(gray);
            for (size_t y = 0; y < H; ++y)
                for (size_t x = 0; x < W; ++x) {
                    float v = x > W / 2 + 20 ? 0.9f : 0.0f;
                    px[(y * W + x) * 3] = px[(y * W + x) * 3 + 1] = px[(y * W + x) * 3 + 2] = v;
                }
            const char *names[3] = {NULL, "rokkor-50", "kinon-50"};
            float dark[3];
            for (int i = 0; i < 3; ++i) {
                PjRenderOptions o = base;
                if (names[i]) o.glass = (float)pj_glass_find(names[i]);
                PjImage *out = pj_render(gray, "35mm-negative", &o, &error); assert(out);
                dark[i] = patch_luma(out, 40, H / 2 - 4, 8);
                pj_image_free(out);
            }
            assert(dark[1] > dark[0] && dark[2] > dark[1] * 2.0f);
            fill_uniform(gray, 0.3f);
            PjRenderOptions o = base;
            o.glass = (float)pj_glass_find("fujian-25");
            PjImage *tv = pj_render(gray, "35mm-negative", &o, &error);
            o.glass = (float)pj_glass_find("fujian-35");
            PjImage *tv35 = pj_render(gray, "35mm-negative", &o, &error);
            assert(tv && tv35);
            assert(luma_at(tv, 0, 0) < 0.6f * luma_at(tv35, 0, 0) && luma_at(tv, 0, 0) < 0.25f * luma_at(tv, W / 2, H / 2));
            pj_image_free(tv35);
            pj_image_free(tv);
        }
        /* the lens replaces the camera's own: a camera with a heavy vignette
         * of its own is no darker in the corner through the Summicron than
         * the plain 35 mm body is */
        {
            fill_uniform(gray, 0.3f);
            PjRenderOptions o = base;
            o.glass = (float)pj_glass_find("summicron-50"); o.aperture = 8.0f;
            PjImage *a = pj_render(gray, "toy-camera-120", &o, &error);
            PjRenderOptions n = base;
            PjImage *b = pj_render(gray, "toy-camera-120", &n, &error);
            assert(a && b);
            assert(luma_at(a, 2, 2) / luma_at(a, W / 2, H / 2) > luma_at(b, 2, 2) / luma_at(b, W / 2, H / 2));
            pj_image_free(b);
            pj_image_free(a);
        }
        /* the same picture for any number of threads is the pipeline's
         * promise; here: the same picture twice */
        {
            float *px = pj_image_pixels(gray);
            for (size_t i = 0; i < W * H * 3; ++i) px[i] = (float)((i * 2654435761u) % 997) / 997.0f;
            PjRenderOptions o = base;
            o.glass = (float)pj_glass_find("helios-40");
            PjImage *a = pj_render(gray, "35mm-negative", &o, &error), *b = pj_render(gray, "35mm-negative", &o, &error);
            assert(a && b && !memcmp(pj_image_pixels_const(a), pj_image_pixels_const(b), W * H * 3 * sizeof(float)));
            pj_image_free(b);
            pj_image_free(a);
        }
        pj_image_free(gray);
    }

    pj_image_free(instant);
    pj_image_free(flashed);
    pj_image_free(flat);
    pj_lut3d_free(identity);
    pj_image_free(third);
    pj_image_free(second);
    pj_image_free(first);
    pj_image_free(input);
    puts("all tests passed");
    return 0;
}
