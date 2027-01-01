#include "internal.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* POLAJUICE_PROFILE=1 prints the wall time of every stage to stderr,
 * so a slow render can be read stage by stage on the machine that is
 * slow. Off, the marks cost one getenv per render. */
static int profiling = -1;
static struct timespec profile_last;

static double now_seconds(void)
{
    struct timespec ts;
    timespec_get(&ts, TIME_UTC);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static void stage_mark(const char *name)
{
    if (profiling < 0) {
        const char *env = getenv("POLAJUICE_PROFILE");
        profiling = env && *env && *env != '0';
    }
    if (!profiling) return;
    double t = now_seconds();
    double prev = (double)profile_last.tv_sec + (double)profile_last.tv_nsec * 1e-9;
    if (name) fprintf(stderr, "  %-22s %6.1f ms\n", name, (t - prev) * 1000.0);
    profile_last.tv_sec = (time_t)t;
    profile_last.tv_nsec = (long)((t - (double)profile_last.tv_sec) * 1e9);
}

static float clamp01(float x)
{
    if (x < 0.0f) return 0.0f;
    if (x > 1.0f) return 1.0f;
    return x;
}

static float mixf(float a, float b, float t) { return a + (b - a) * t; }

static float srgb_to_linear(float x) { return pj_srgb_decode(clamp01(x)); }
static float linear_to_srgb(float x) { return pj_srgb_encode(clamp01(x)); }

/* One context shape for every band function: the image, whatever
 * parameters the stage needs, and up to two side buffers. */
typedef struct {
    PjImage *image;
    const PjPreset *preset;
    const PjLut3D *lut;
    float *aux;
    float *aux2;
    float f[12];
    uint64_t seed;
    int flag;
    size_t n;
} Ctx;

/*
 * Scratch pool. Every stage that needs a frame-sized temporary (the
 * blur passes, the halation mask, the grain fields, the edge densities)
 * used to malloc and free it; at 144 MB a frame the allocator hands
 * each one back to the OS, and the next stage pays the page faults
 * again - a third of a render's wall time on a 12 MP frame, in the
 * kernel, where threads serialize. The pool keeps up to a few frame
 * buffers for the life of the process and hands them out in turn, so
 * the pages are faulted once. Slot size follows the largest frame seen.
 */
#define SCRATCH_SLOTS 6
static struct {
    float *slot[SCRATCH_SLOTS];
    bool used[SCRATCH_SLOTS];
    size_t floats;
} scratch;

static void scratch_prepare(size_t floats)
{
    if (floats <= scratch.floats) return;
    for (int i = 0; i < SCRATCH_SLOTS; ++i) { free(scratch.slot[i]); scratch.slot[i] = NULL; }
    scratch.floats = floats;
}

static float *scratch_get(void)
{
    for (int i = 0; i < SCRATCH_SLOTS; ++i)
        if (!scratch.used[i]) {
            if (!scratch.slot[i]) scratch.slot[i] = malloc(scratch.floats * sizeof(float));
            if (!scratch.slot[i]) return NULL;
            scratch.used[i] = true;
            return scratch.slot[i];
        }
    return malloc(scratch.floats * sizeof(float));   /* beyond the pool: plain */
}

static void scratch_put(float *p)
{
    if (!p) return;
    for (int i = 0; i < SCRATCH_SLOTS; ++i)
        if (scratch.slot[i] == p) { scratch.used[i] = false; return; }
    free(p);
}

/* every pooled temporary is at most one frame of RGB floats; a stage
 * asking for a buffer must have had scratch_prepare() run for its
 * image, which pj_render and the scene-to-display helper do */
static float *scratch_frame(size_t width, size_t height)
{
    scratch_prepare(width * height * 3);
    return scratch_get();
}

typedef struct { const PjImage *in; PjImage *out; } CloneCtx;

static void clone_band(size_t y0, size_t y1, void *vctx)
{
    CloneCtx *c = vctx;
    size_t w = c->in->width;
    memcpy(c->out->rgb + y0 * w * 3, c->in->rgb + y0 * w * 3,
           (y1 - y0) * w * 3 * sizeof(float));
}

/* banded so the copy's pages are first touched in parallel */
static PjImage *clone_image(const PjImage *input, PjError *error)
{
    PjImage *copy = pj_image_new(input->width, input->height, error);
    if (!copy) return NULL;
    copy->scene_linear = input->scene_linear;
    CloneCtx c = {input, copy};
    pj_parallel_rows(input->height, clone_band, &c);
    return copy;
}

typedef struct { float *rgb, *temp; size_t width, height; unsigned radius; } BlurCtx;

static void box_blur_rows(size_t y0, size_t y1, void *vctx)
{
    BlurCtx *b = vctx;
    float *rgb = b->rgb, *temp = b->temp;
    size_t width = b->width;
    unsigned radius = b->radius;
    size_t initial_x = radius < width ? radius : width - 1;
    /* three channels in one sweep; each channel's running sum sees the
     * same operations in the same order as a channel-at-a-time sweep */
    for (size_t y = y0; y < y1; ++y) {
        const float *in = rgb + y * width * 3;
        float *out = temp + y * width * 3;
        double sum[3] = {0.0, 0.0, 0.0};
        for (size_t x = 0; x <= initial_x; ++x)
            for (size_t c = 0; c < 3; ++c) sum[c] += in[x * 3 + c];
        size_t count = initial_x + 1;
        for (size_t x = 0; x < width; ++x) {
            double inv_count = (double)count;
            for (size_t c = 0; c < 3; ++c)
                out[x * 3 + c] = (float)(sum[c] / inv_count);
            if (x >= radius) {
                for (size_t c = 0; c < 3; ++c) sum[c] -= in[(x - radius) * 3 + c];
                --count;
            }
            if (x + radius + 1 < width) {
                for (size_t c = 0; c < 3; ++c) sum[c] += in[(x + radius + 1) * 3 + c];
                ++count;
            }
        }
    }
}

/* Vertical pass over a band of columns, swept row by row: each column
 * keeps the same running sum, updated in the same order, as a column-
 * at-a-time walk would (so the result is bit-identical), but memory is
 * touched in row order - the column walk strode width*3 floats per step
 * and was half the render time on a 12 MP frame. */
static void box_blur_cols(size_t x0, size_t x1, void *vctx)
{
    BlurCtx *b = vctx;
    float *rgb = b->rgb, *temp = b->temp;
    size_t width = b->width, height = b->height;
    unsigned radius = b->radius;
    size_t initial_y = radius < height ? radius : height - 1;
    size_t n = (x1 - x0) * 3;
    double *sum = malloc(n * sizeof *sum);
    if (!sum) return;
    for (size_t k = 0; k < n; ++k) sum[k] = 0.0;
    for (size_t y = 0; y <= initial_y; ++y) {
        const float *row = temp + (y * width + x0) * 3;
        for (size_t k = 0; k < n; ++k) sum[k] += row[k];
    }
    size_t count = initial_y + 1;
    for (size_t y = 0; y < height; ++y) {
        float *out = rgb + (y * width + x0) * 3;
        double inv_count = (double)count;
        for (size_t k = 0; k < n; ++k) out[k] = (float)(sum[k] / inv_count);
        if (y >= radius) {
            const float *row = temp + ((y - radius) * width + x0) * 3;
            for (size_t k = 0; k < n; ++k) sum[k] -= row[k];
            --count;
        }
        if (y + radius + 1 < height) {
            const float *row = temp + ((y + radius + 1) * width + x0) * 3;
            for (size_t k = 0; k < n; ++k) sum[k] += row[k];
            ++count;
        }
    }
    free(sum);
}

static void box_blur(float *rgb, size_t width, size_t height, unsigned radius)
{
    if (radius == 0 || width == 0 || height == 0) return;
    float *temp = scratch_frame(width, height);
    if (!temp) return;
    BlurCtx b = {rgb, temp, width, height, radius};
    pj_parallel_rows(height, box_blur_rows, &b);
    pj_parallel_rows(width, box_blur_cols, &b);
    scratch_put(temp);
}

static void softness_band(size_t y0, size_t y1, void *vctx)
{
    Ctx *c = vctx;
    size_t w = c->image->width;
    float blend = c->f[0];
    for (size_t i = y0 * w * 3; i < y1 * w * 3; ++i)
        c->image->rgb[i] = mixf(c->image->rgb[i], c->aux[i], blend);
}

static void apply_softness(PjImage *image, float amount)
{
    if (amount <= 0.01f) return;
    float *blurred = scratch_frame(image->width, image->height);
    if (!blurred) return;
    size_t samples = image->width * image->height * 3;
    memcpy(blurred, image->rgb, samples * sizeof *blurred);
    float diagonal = hypotf((float)image->width, (float)image->height);
    unsigned radius = (unsigned)lrintf(amount * diagonal / 2200.0f);
    if (radius < 1) radius = 1;
    box_blur(blurred, image->width, image->height, radius);
    Ctx ctx = {.image = image, .aux = blurred, .f = {clamp01(amount / 2.0f)}};
    pj_parallel_rows(image->height, softness_band, &ctx);
    scratch_put(blurred);
}

/* The format's resolving power: a gaussian (three box passes) whose
 * MTF falls to a half at `cycles` across the long edge. A gaussian of
 * sigma s has MTF50 at 0.1874/s cycles per pixel, so s = 0.1874 L / cycles;
 * three boxes of radius r have variance r(r+1), hence r from s. */
static void apply_resolution(PjImage *image, float cycles)
{
    if (cycles <= 0.0f) return;
    float longest = (float)(image->width > image->height ? image->width : image->height);
    float sigma = 0.1874f * longest / cycles;
    if (sigma < 0.5f) return;                 /* the input is already coarser */
    unsigned radius = (unsigned)lrintf((sqrtf(4.0f * sigma * sigma + 1.0f) - 1.0f) * 0.5f);
    if (radius < 1) radius = 1;
    for (int pass = 0; pass < 3; ++pass)
        box_blur(image->rgb, image->width, image->height, radius);
}

/* The frame as it reaches the eye off a projector or a telecine: less
 * saturated than the stock on a light table, blacks lifted by flare,
 * the lamp's warmth, a gentler contrast. Display-referred. */
static void projection_band(size_t y0, size_t y1, void *vctx)
{
    Ctx *c = vctx;
    size_t w = c->image->width;
    const float sat = c->f[0], lift = c->f[1], warm = c->f[2], contrast = c->f[3];
    for (size_t i = y0 * w; i < y1 * w; ++i) {
        float *p = c->image->rgb + i * 3;
        float v[3];
        for (int ch = 0; ch < 3; ++ch) v[ch] = linear_to_srgb(clamp01(p[ch]));
        float y = 0.2126f * v[0] + 0.7152f * v[1] + 0.0722f * v[2];
        for (int ch = 0; ch < 3; ++ch) {
            float x = y + sat * (v[ch] - y);
            x = 0.5f + (x - 0.5f) * contrast;
            x = lift + (1.0f - lift) * x;
            v[ch] = x;
        }
        v[0] *= 1.0f + warm; v[1] *= 1.0f + 0.35f * warm; v[2] *= 1.0f - warm;
        for (int ch = 0; ch < 3; ++ch) p[ch] = srgb_to_linear(clamp01(v[ch]));
    }
}

static void apply_projection(PjImage *image, const PjPreset *p, float strength)
{
    if (p->proj_saturation <= 0.0f) return;
    Ctx ctx = {.image = image, .f = {mixf(1.0f, p->proj_saturation, strength), p->proj_lift * strength,
                                     p->proj_warm * strength, mixf(1.0f, p->proj_contrast > 0.0f ? p->proj_contrast : 1.0f, strength)}};
    pj_parallel_rows(image->height, projection_band, &ctx);
}

static void vignette_band(size_t y0, size_t y1, void *vctx)
{
    Ctx *c = vctx;
    PjImage *image = c->image;
    float amount = c->f[0], cx = c->f[1], cy = c->f[2], invx = c->f[3], invy = c->f[4];
    for (size_t y = y0; y < y1; ++y) {
        for (size_t x = 0; x < image->width; ++x) {
            float dx = ((float)x - cx) * invx;
            float dy = ((float)y - cy) * invy;
            /* Quadratic-in-radius falloff (illumination-like).  The old
             * quartic r2*r2 confined the effect to the last few corner
             * pixels: at half field it darkened by amount/16. */
            float r2 = 0.5f * (dx * dx + dy * dy);
            float factor = 1.0f - amount * r2;
            size_t i = (y * image->width + x) * 3;
            image->rgb[i] *= factor;
            image->rgb[i + 1] *= factor;
            image->rgb[i + 2] *= factor;
        }
    }
}

static void apply_vignette(PjImage *image, float amount)
{
    if (amount <= 0.0f) return;
    float cx = ((float)image->width - 1.0f) * 0.5f;
    float cy = ((float)image->height - 1.0f) * 0.5f;
    float invx = cx > 0.0f ? 1.0f / cx : 0.0f;
    float invy = cy > 0.0f ? 1.0f / cy : 0.0f;
    Ctx ctx = {.image = image, .f = {amount, cx, cy, invx, invy}};
    pj_parallel_rows(image->height, vignette_band, &ctx);
}

static void halation_mask_band(size_t y0, size_t y1, void *vctx)
{
    Ctx *c = vctx;
    PjImage *image = c->image;
    float *mask = c->aux;
    for (size_t i = y0 * image->width; i < y1 * image->width; ++i) {
        float r = image->rgb[i * 3];
        float g = image->rgb[i * 3 + 1];
        float b = image->rgb[i * 3 + 2];
        float y = 0.2126f * r + 0.7152f * g + 0.0722f * b;
        float h = fmaxf(0.0f, y - 0.55f) / 0.45f;
        /* soft threshold up to display white; above it (scene-linear
         * input) the mask keeps growing with the light, which is what
         * makes a specular glow more than a white wall does */
        h = h < 1.0f ? h * h * (3.0f - 2.0f * h) : fminf(h, 8.0f);
        mask[i * 3] = h;
        mask[i * 3 + 1] = h;
        mask[i * 3 + 2] = h;
    }
}

static void halation_add_band(size_t y0, size_t y1, void *vctx)
{
    Ctx *c = vctx;
    PjImage *image = c->image;
    const float *mask = c->aux;
    float amount = c->f[0];
    for (size_t i = y0 * image->width; i < y1 * image->width; ++i) {
        float h = mask[i * 3] * amount;
        image->rgb[i * 3] += h;
        image->rgb[i * 3 + 1] += h * 0.22f;
        image->rgb[i * 3 + 2] += h * 0.04f;
    }
}

static void apply_halation(PjImage *image, float amount, unsigned radius)
{
    if (amount <= 0.0f || radius == 0) return;
    float *mask = scratch_frame(image->width, image->height);
    if (!mask) return;
    Ctx ctx = {.image = image, .aux = mask, .f = {amount}};
    pj_parallel_rows(image->height, halation_mask_band, &ctx);
    float diagonal = hypotf((float)image->width, (float)image->height);
    unsigned scaled_radius = (unsigned)lrintf((float)radius * diagonal / 800.0f);
    if (scaled_radius < 1) scaled_radius = 1;
    /* Three box passes approximate a Gaussian and avoid a square halo. */
    box_blur(mask, image->width, image->height, scaled_radius);
    box_blur(mask, image->width, image->height, scaled_radius);
    box_blur(mask, image->width, image->height, scaled_radius);
    pj_parallel_rows(image->height, halation_add_band, &ctx);
    scratch_put(mask);
}

/* Exposure in stops on scene light, before any other stage. */
static void gain_band(size_t y0, size_t y1, void *vctx)
{
    Ctx *c = vctx;
    size_t w = c->image->width;
    float gain = c->f[0];
    for (size_t i = y0 * w * 3; i < y1 * w * 3; ++i) c->image->rgb[i] *= gain;
}

static void gain3_band(size_t y0, size_t y1, void *vctx)
{
    Ctx *c = vctx;
    size_t w = c->image->width;
    const float r = c->f[0], g = c->f[1], b = c->f[2];
    for (size_t i = y0 * w; i < y1 * w; ++i) {
        float *p = c->image->rgb + i * 3;
        p[0] *= r; p[1] *= g; p[2] *= b;
    }
}

static void apply_gain(PjImage *image, float gain)
{
    Ctx ctx = {.image = image, .f = {gain}};
    pj_parallel_rows(image->height, gain_band, &ctx);
}

static void apply_exposure(PjImage *image, float ev)
{
    if (ev == 0.0f) return;
    apply_gain(image, exp2f(ev));
}

/*
 * Scene shoulder: scene-linear input carries light above display white
 * (the sensor's top stop, after the pipeline opens the image one stop
 * up). The film transforms are display-referred and clamp at 1.0, so
 * the headroom is rolled in here, after halation has seen it. Identity
 * below the knee, exponential approach to 1.0 above it; C1 at the knee.
 * Display-referred input never reaches this stage, so 8-bit renders are
 * untouched.
 */
static void shoulder_band(size_t y0, size_t y1, void *vctx)
{
    Ctx *c = vctx;
    PjImage *image = c->image;
    const float knee = c->f[0] > 0.0f ? c->f[0] : 0.75f;
    for (size_t i = y0 * image->width * 3; i < y1 * image->width * 3; ++i) {
        float x = image->rgb[i];
        if (x > knee)
            image->rgb[i] = knee + (1.0f - knee) * (1.0f - expf(-(x - knee) / (1.0f - knee)));
    }
}

static void apply_scene_shoulder(PjImage *image)
{
    Ctx ctx = {.image = image, .f = {0.75f}};
    pj_parallel_rows(image->height, shoulder_band, &ctx);
}

/* the shoulder with a movable knee: highlights -1..+1 -> knee 0.5..0.9 */
static void apply_scene_shoulder_at(PjImage *image, float highlights)
{
    if (highlights == 0.0f) { apply_scene_shoulder(image); return; }
    float h = fmaxf(-1.0f, fminf(1.0f, highlights));
    float knee = h < 0.0f ? 0.75f + 0.25f * h : 0.75f + 0.15f * h;
    Ctx ctx = {.image = image, .f = {knee}};
    pj_parallel_rows(image->height, shoulder_band, &ctx);
}

/* ---- scene adjustments: the light before the camera ------------------ */

/* The color of the light, as three channel gains. White balance moves R
 * and B against G, in stops, and tint moves G against both; red, green
 * and blue are the same three degrees of freedom named by channel, a
 * stop each, and simply add to those in the exponent. */
static void light_gains(const PjRenderOptions *o, float gain[3])
{
    gain[0] = exp2f(o->temp * 0.5f + o->tint * 0.25f + o->red);
    gain[1] = exp2f(-o->tint * 0.5f + o->green);
    gain[2] = exp2f(-o->temp * 0.5f + o->tint * 0.25f + o->blue);
}

static void apply_white_balance(PjImage *image, const PjRenderOptions *o)
{
    if (o->temp == 0.0f && o->tint == 0.0f && o->red == 0.0f && o->green == 0.0f && o->blue == 0.0f) return;
    float gain[3];
    light_gains(o, gain);
    Ctx ctx = {.image = image, .f = {gain[0], gain[1], gain[2]}};
    pj_parallel_rows(image->height, gain3_band, &ctx);
}

/* How far, in stops, a neutral gray travels between the file and the
 * tone equalizer: the exposure, the stop a raw file opens by, and what
 * the color of the light does to a gray's luminance. The bands' centers
 * are counted after all three. */
static float scene_gray_shift(const PjRenderOptions *o, bool scene_linear)
{
    float gain[3];
    light_gains(o, gain);
    return o->ev + (scene_linear ? 1.0f : 0.0f) +
           log2f(0.2126f * gain[0] + 0.7152f * gain[1] + 0.0722f * gain[2]);
}

static void scene_tone_band(size_t y0, size_t y1, void *vctx)
{
    Ctx *c = vctx;
    PjImage *image = c->image;
    const float black = c->f[0], shadows = c->f[1], gamma = c->f[2];
    const bool do_black = black != 0.0f, do_shadows = shadows != 0.0f, do_gamma = gamma != 1.0f;
    const float scale = 1.0f / (1.0f - black);
    const float mid = 0.18f, lmid = log2f(0.18f);
    for (size_t i = y0 * image->width; i < y1 * image->width; ++i) {
        float *p = image->rgb + i * 3;
        if (do_black)
            for (int ch = 0; ch < 3; ++ch) {
                float v = (p[ch] - black) * scale;
                p[ch] = v < 0.0f ? 0.0f : v;
            }
        if (!do_shadows && !do_gamma) continue;
        float y = 0.2126f * p[0] + 0.7152f * p[1] + 0.0722f * p[2];
        if (y <= 1e-6f) continue;
        float gain = 1.0f;
        if (do_shadows) {
            /* full effect four stops under middle gray, none at gray */
            float t = (lmid - log2f(y)) * 0.25f;
            t = t < 0.0f ? 0.0f : (t > 1.0f ? 1.0f : t);
            gain *= exp2f(shadows * t);
        }
        if (do_gamma) {
            float y2 = mid * exp2f((log2f(y) - lmid) * gamma);
            gain *= y2 / y;
        }
        p[0] *= gain; p[1] *= gain; p[2] *= gain;
    }
}

static void apply_scene_tone(PjImage *image, float black, float shadows, float contrast)
{
    if (black == 0.0f && shadows == 0.0f && contrast == 0.0f) return;
    black = fmaxf(-0.1f, fminf(0.1f, black));
    float gamma = exp2f(fmaxf(-1.0f, fminf(1.0f, contrast)) * 0.5f);
    Ctx ctx = {.image = image, .f = {black, shadows, gamma}};
    pj_parallel_rows(image->height, scene_tone_band, &ctx);
}

/*
 * The tone equalizer. A parametric equalizer in audio has a few bands,
 * each a bell with a center frequency, a gain and a width; this is the
 * same thing on the axis of scene brightness in stops. The curve is
 *
 *     out = in + sum_i g_i exp(-(in - c_i)^2 / (2 w_i^2))      (in stops)
 *
 * so a band lifts or cuts the tones near its center and leaves the rest.
 * It rises everywhere as long as the bells' combined slope stays above
 * -1; one bell's steepest slope is 0.607 g/w, so a narrow band with a
 * large gain would fold the tones over. Rather than refuse such settings
 * they are limited in two steps, both leaving the steepest fall a tenth
 * of the original slope. First each band by itself: its gain is held to
 * 1.48 times its width, so no band folds alone and one band's width does
 * not change another's effect. Then, if bands of opposite sign crowd
 * together and their slopes add up past that, all gains are scaled by one
 * factor. The shape asked for, as much of it as can be had.
 *
 * It is a gain found from luminance and applied to R, G and B alike, in
 * scene light after exposure and before everything else: the film then
 * answers a differently lit scene, and the equalizer itself moves no hue.
 */
static const float tone_rest_at[PJ_TONE_BANDS] = {-4.0f, -2.0f, 0.0f, 2.0f};
typedef struct { float gain[PJ_TONE_BANDS], at[PJ_TONE_BANDS], width[PJ_TONE_BANDS]; float limit; } ToneEq;

static float tone_eq_stops(const ToneEq *eq, float x)
{
    float s = 0.0f;
    for (int i = 0; i < PJ_TONE_BANDS; ++i) {
        if (eq->gain[i] == 0.0f) continue;
        float t = (x - eq->at[i]) / eq->width[i];
        s += eq->gain[i] * expf(-0.5f * t * t);
    }
    return s;
}

/* the bands as the options give them, limited; false when all are flat */
static bool tone_eq_resolve(const PjRenderOptions *o, ToneEq *eq)
{
    bool any = false;
    eq->limit = 1.0f;
    if (!o) return false;
    for (int i = 0; i < PJ_TONE_BANDS; ++i) {
        float g = o->tone_gain[i], w = 1.0f + o->tone_width[i];
        eq->gain[i] = g < -2.0f ? -2.0f : (g > 2.0f ? 2.0f : g);
        eq->at[i] = tone_rest_at[i] + o->tone_at[i];
        eq->width[i] = w < 0.3f ? 0.3f : (w > 3.0f ? 3.0f : w);
        if (eq->gain[i] != 0.0f) any = true;
        /* a bell's steepest slope is g / (w sqrt e): hold it to 0.9 */
        float most = 0.9f * 1.6487213f * eq->width[i];
        if (fabsf(eq->gain[i]) > most) {
            float k = most / fabsf(eq->gain[i]);
            if (k < eq->limit) eq->limit = k;
            eq->gain[i] = eq->gain[i] < 0.0f ? -most : most;
        }
    }
    if (!any) return false;
    float worst = 0.0f;
    for (int k = -16 * 32; k <= 16 * 32; ++k) {
        float x = (float)k / 32.0f, slope = 0.0f;
        for (int i = 0; i < PJ_TONE_BANDS; ++i) {
            float t = (x - eq->at[i]) / eq->width[i];
            slope -= eq->gain[i] * t / eq->width[i] * expf(-0.5f * t * t);
        }
        if (slope < worst) worst = slope;
    }
    if (worst < -0.9001f) {
        float k = 0.9f / -worst;
        if (k < eq->limit) eq->limit = k;
        for (int i = 0; i < PJ_TONE_BANDS; ++i) eq->gain[i] *= k;
    }
    return true;
}

#define TONE_LO (-16.0f)
#define TONE_PER_STOP 64
#define TONE_N (24 * TONE_PER_STOP + 1)      /* -16 .. +8 stops about middle gray */

static void tone_eq_band(size_t y0, size_t y1, void *vctx)
{
    Ctx *c = vctx;
    PjImage *image = c->image;
    const float *table = c->aux;
    const float lmid = log2f(0.18f);
    for (size_t i = y0 * image->width; i < y1 * image->width; ++i) {
        float *p = image->rgb + i * 3;
        float y = 0.2126f * p[0] + 0.7152f * p[1] + 0.0722f * p[2];
        if (y <= 1e-6f) continue;
        float u = (log2f(y) - lmid - TONE_LO) * (float)TONE_PER_STOP;
        if (u <= 0.0f || u >= (float)(TONE_N - 1)) continue;   /* past the bells' reach: no change */
        size_t k = (size_t)u;
        float f = u - (float)k;
        float gain = table[k] + (table[k + 1] - table[k]) * f;
        p[0] *= gain; p[1] *= gain; p[2] *= gain;
    }
}

static void apply_tone_eq(PjImage *image, const PjRenderOptions *options)
{
    ToneEq eq;
    if (!tone_eq_resolve(options, &eq)) return;
    float *table = malloc(TONE_N * sizeof *table);
    if (!table) return;
    for (int k = 0; k < TONE_N; ++k)
        table[k] = exp2f(tone_eq_stops(&eq, TONE_LO + (float)k / (float)TONE_PER_STOP));
    Ctx ctx = {.image = image, .aux = table};
    pj_parallel_rows(image->height, tone_eq_band, &ctx);
    free(table);
}

/* graduated ND: density rises across a band a quarter of the frame wide,
 * centered where grad_pos puts it, toward the edge grad_angle names */
static void grad_band(size_t y0, size_t y1, void *vctx)
{
    Ctx *c = vctx;
    PjImage *image = c->image;
    const float stops = c->f[0], dirx = c->f[1], diry = c->f[2], pos = c->f[3];
    const float w = image->width, h = image->height;
    const float half = 0.125f;   /* the transition: +-1/8 of the frame */
    for (size_t y = y0; y < y1; ++y) {
        float fy = ((float)y + 0.5f) / h - 0.5f;
        for (size_t x = 0; x < image->width; ++x) {
            float fx = ((float)x + 0.5f) / w - 0.5f;
            /* signed distance along the gradient: positive toward the dark edge */
            float d = fx * dirx + fy * diry - pos;
            float t = (d + half) / (2.0f * half);
            t = t < 0.0f ? 0.0f : (t > 1.0f ? 1.0f : t);
            t = t * t * (3.0f - 2.0f * t);
            if (t <= 0.0f) continue;
            float g = exp2f(-stops * t);
            float *p = image->rgb + (y * image->width + x) * 3;
            p[0] *= g; p[1] *= g; p[2] *= g;
        }
    }
}

/* radial filter: a soft ellipse of the frame's aspect, stops inside,
 * feathering over the outer half of the radius */
static void radial_band(size_t y0, size_t y1, void *vctx)
{
    Ctx *c = vctx;
    PjImage *image = c->image;
    const float stops = c->f[0], cx = c->f[1], cy = c->f[2], radius = c->f[3];
    const float w = image->width, h = image->height;
    for (size_t y = y0; y < y1; ++y) {
        float fy = (((float)y + 0.5f) / h - 0.5f - cy) * 2.0f;   /* -1..1 across the frame */
        for (size_t x = 0; x < image->width; ++x) {
            float fx = (((float)x + 0.5f) / w - 0.5f - cx) * 2.0f;
            /* the frame's half-diagonal is sqrt2 in these units, so the
             * ellipse of radius r (in half-diagonals) is |(fx,fy)| = r sqrt2 */
            float d = sqrtf(fx * fx + fy * fy) / (radius * 1.41421356f);
            float t = (1.0f - d) / 0.5f;      /* 1 inside half the radius, 0 at the edge */
            t = t < 0.0f ? 0.0f : (t > 1.0f ? 1.0f : t);
            if (t <= 0.0f) continue;
            t = t * t * (3.0f - 2.0f * t);
            float g = exp2f(stops * t);
            float *p = image->rgb + (y * image->width + x) * 3;
            p[0] *= g; p[1] *= g; p[2] *= g;
        }
    }
}

static void apply_radial(PjImage *image, float stops, float cx, float cy, float size)
{
    if (stops == 0.0f) return;
    stops = fmaxf(-2.0f, fminf(2.0f, stops));
    if (size <= 0.0f) size = 0.35f;
    size = fmaxf(0.05f, fminf(1.0f, size));
    Ctx ctx = {.image = image, .f = {stops, fmaxf(-0.5f, fminf(0.5f, cx)), fmaxf(-0.5f, fminf(0.5f, cy)), size}};
    pj_parallel_rows(image->height, radial_band, &ctx);
}

static void apply_grad_nd(PjImage *image, float stops, float angle_deg, float pos)
{
    if (stops <= 0.0f) return;
    stops = fminf(stops, 3.0f);
    /* angle 0: dark edge at the top, so the gradient points up (-y) */
    double a = (double)angle_deg * 3.14159265358979323846 / 180.0;
    float dirx = (float)sin(a), diry = (float)-cos(a);
    pos = fmaxf(-0.5f, fminf(0.5f, pos));
    Ctx ctx = {.image = image, .f = {stops, dirx, diry, pos}};
    pj_parallel_rows(image->height, grad_band, &ctx);
}

/* A straight print from scene-linear input: the stop the pipeline opens
 * raw by, plus ev, then the scene shoulder, and the image becomes
 * display-referred. Display-referred input is left alone. */
void pj_image_scene_to_display(PjImage *image, float ev)
{
    if (!image || !image->scene_linear) return;
    pj_srgb_tables_init();
    apply_exposure(image, ev + 1.0f);
    apply_scene_shoulder(image);
    image->scene_linear = false;
}

/*
 * Anchored shoulder: y = (1+r) x^n / (x^n + r) passes through (0,0) and
 * (1,1) for any r, and the exponent n is solved so that it also passes
 * through (pivot, pivot).  Middle gray is therefore preserved exactly and
 * r only shapes how hard the highlights compress (and, symmetrically, how
 * deep the shadows sit).  The previous unanchored form x(1+r)/(x+r) mapped
 * 0.18 to 0.35-0.47, brightening every preset by more than a stop.
 */
static float film_curve(float x, float contrast, float lift, float rolloff)
{
    const float pivot = 0.18f;
    x = fmaxf(x, 0.000001f);
    x = pivot * exp2f(log2f(x / pivot) * contrast);
    float r = fmaxf(rolloff, 0.05f);
    float n = 1.0f + logf(r / (1.0f + r - pivot)) / logf(pivot);
    float xn = powf(x, n);
    x = (1.0f + r) * xn / (xn + r);
    return lift + (1.0f - lift) * x;
}

/*
 * A single RGB image has no depth map, so this is deliberately a photographic
 * proxy rather than a light transport model.  It combines underexposed ambient
 * with a broad frontal beam whose intensity falls away from the optical axis.
 * Screen-like neutral fill flattens nearby tones and permits the hard, slightly
 * cool highlight response associated with a small on-camera xenon flash.
 */
static float smooth_noise(uint64_t seed, float x, float y);
static void weave_band(size_t y0, size_t y1, void *vctx);

/*
 * Gate weave: the film jitters in the transport gate, so the whole frame
 * translates by a subpixel amount that drifts smoothly over time. Two
 * independent smooth-noise channels drive x and y; bilinear resampling
 * with edge clamp performs the shift.
 */
static void apply_gate_weave(PjImage *image, float amplitude, float period,
                             uint64_t seed, int64_t frame)
{
    if (amplitude <= 0.0f) return;
    if (period < 1.0f) period = 1.0f;
    float t = (float)frame / period;
    float dx = amplitude * (float)image->height *
               smooth_noise(seed ^ UINT64_C(0x57EAFE01), t, 0.25f);
    float dy = amplitude * (float)image->height *
               smooth_noise(seed ^ UINT64_C(0x57EAFE02), t, 0.75f);
    size_t w = image->width, h = image->height;
    float *shifted = scratch_frame(w, h);
    if (!shifted) return;
    Ctx ctx = {.image = image, .aux = shifted, .f = {dx, dy}};
    pj_parallel_rows(h, weave_band, &ctx);
    memcpy(image->rgb, shifted, w * h * 3 * sizeof *shifted);
    scratch_put(shifted);
}

static void weave_band(size_t y0, size_t y1, void *vctx)
{
    Ctx *c = vctx;
    PjImage *image = c->image;
    float *shifted = c->aux;
    float dx = c->f[0], dy = c->f[1];
    size_t w = image->width, h = image->height;
    for (size_t y = y0; y < y1; ++y) {
        float sy = (float)y - dy;
        if (sy < 0.0f) sy = 0.0f;
        if (sy > (float)(h - 1)) sy = (float)(h - 1);
        size_t y0 = (size_t)sy, y1 = y0 + 1 < h ? y0 + 1 : y0;
        float fy = sy - (float)y0;
        for (size_t x = 0; x < w; ++x) {
            float sx = (float)x - dx;
            if (sx < 0.0f) sx = 0.0f;
            if (sx > (float)(w - 1)) sx = (float)(w - 1);
            size_t x0 = (size_t)sx, x1 = x0 + 1 < w ? x0 + 1 : x0;
            float fx = sx - (float)x0;
            for (size_t c = 0; c < 3; ++c) {
                float a = mixf(image->rgb[(y0 * w + x0) * 3 + c],
                               image->rgb[(y0 * w + x1) * 3 + c], fx);
                float b = mixf(image->rgb[(y1 * w + x0) * 3 + c],
                               image->rgb[(y1 * w + x1) * 3 + c], fx);
                shifted[(y * w + x) * 3 + c] = mixf(a, b, fy);
            }
        }
    }
}

/*
 * Film grain character from the stock's stem: first-order but honest.
 * ISO is the largest plausible speed token in the stem (so variant
 * digits don't confuse it); trailing +/- tokens are push/pull stops.
 * Amount scales as sqrt(ISO ratio) against the reference (the camera's
 * canonical stock, so default pairings render unchanged); texture
 * (grain size) follows a gentler fourth-root. Grain families modify:
 * tabular crystals (T-Max, Delta, Acros, XP2) run finer; color dye
 * clouds are softer; HIE is its legendary gritty self.
 */
static int film_iso_of(const char *stem, int *push_stops)
{
    if (push_stops) *push_stops = 0;
    if (!stem) return 0;
    int iso = 0;
    const char *s = stem;
    while (*s) {
        if (*s >= '0' && *s <= '9') {
            int value = 0;
            while (*s >= '0' && *s <= '9') value = value * 10 + (*s++ - '0');
            if (value >= 12 && value <= 6400 && value > iso) iso = value;
        } else ++s;
    }
    if (push_stops) {
        size_t len = strlen(stem);
        while (len && (stem[len-1] == '+' || stem[len-1] == '-')) {
            *push_stops += stem[len-1] == '+' ? 1 : -1;
            --len;
        }
    }
    return iso;
}

static void film_grain_character(const char *stem, const char *ref_stem,
                                 const char *process,
                                 float *amount_mult, float *scale_mult)
{
    *amount_mult = 1.0f;
    *scale_mult = 1.0f;
    if (!stem) return;
    int push = 0, ref_push = 0;
    int iso = film_iso_of(stem, &push);
    int ref = film_iso_of(ref_stem, &ref_push);
    if (iso > 0 && ref > 0) {
        float eff = (float)iso * exp2f((float)push);
        float eff_ref = (float)ref * exp2f((float)ref_push);
        float ratio = eff / eff_ref;
        float a = sqrtf(ratio);
        float s = powf(ratio, 0.20f);
        *amount_mult = a < 0.4f ? 0.4f : (a > 2.5f ? 2.5f : a);
        *scale_mult = s < 0.7f ? 0.7f : (s > 1.6f ? 1.6f : s);
    }
    if (strstr(stem, "t-max") || strstr(stem, "tmax") ||
        strstr(stem, "delta") || strstr(stem, "acros") ||
        strstr(stem, "xp_2") || strstr(stem, "xp2")) {
        *amount_mult *= 0.80f;              /* tabular grain */
        *scale_mult *= 0.85f;
    }
    if (process && (strcmp(process, "bw") != 0)) {
        *amount_mult *= 0.95f;              /* dye clouds, not silver */
        *scale_mult *= 1.05f;
    }
    if (strstr(stem, "hie")) {
        *amount_mult *= 1.40f;              /* the grittiest legend */
        *scale_mult *= 1.25f;
    }
}

/* Exposure flicker: slow per-frame EV jitter from uneven camera speed. */
static void apply_flicker(PjImage *image, float amplitude_ev, uint64_t seed,
                          int64_t frame)
{
    if (amplitude_ev <= 0.0f) return;
    float ev = amplitude_ev *
               smooth_noise(seed ^ UINT64_C(0xF11C4E01),
                            (float)frame / 3.0f, 0.5f);
    apply_gain(image, exp2f(ev));
}

static void flash_band(size_t y0, size_t y1, void *vctx)
{
    Ctx *c = vctx;
    PjImage *image = c->image;
    const PjPreset *p = c->preset;
    float strength = c->f[0], ambient = c->f[1];
    float cx = c->f[2], cy = c->f[3], invx = c->f[4], invy = c->f[5];
    for (size_t y = y0; y < y1; ++y) {
        for (size_t x = 0; x < image->width; ++x) {
            float dx = ((float)x - cx) * invx;
            float dy = ((float)y - cy) * invy;
            float r2 = 0.5f * (dx * dx + dy * dy);
            float beam = 1.0f / (1.0f + p->flash_falloff * r2);
            float gain = ambient * exp2f(p->flash_ev * strength * beam);
            float fill = clamp01(p->flash_fill * strength * beam);
            size_t i = (y * image->width + x) * 3;
            for (size_t c = 0; c < 3; ++c) {
                float cool = c == 2 ? 1.0f + p->flash_cool * strength
                                    : (c == 0 ? 1.0f - 0.35f * p->flash_cool * strength
                                              : 1.0f);
                float base = clamp01(image->rgb[i + c] * gain);
                float flashed = 1.0f - (1.0f - base) * (1.0f - fill * cool);
                image->rgb[i + c] = clamp01(flashed);
            }
        }
    }
}

static void apply_direct_flash(PjImage *image, const PjPreset *p, float strength)
{
    if (p->flash_ev <= 0.0f || strength <= 0.0f) return;
    float ambient = exp2f(p->flash_ambient_ev * strength);
    float cx = ((float)image->width - 1.0f) * 0.5f;
    float cy = ((float)image->height - 1.0f) * 0.5f;
    float invx = cx > 0.0f ? 1.0f / cx : 0.0f;
    float invy = cy > 0.0f ? 1.0f / cy : 0.0f;
    Ctx ctx = {.image = image, .preset = p,
               .f = {strength, ambient, cx, cy, invx, invy}};
    pj_parallel_rows(image->height, flash_band, &ctx);
}

static void channel_gain_band(size_t y0, size_t y1, void *vctx)
{
    Ctx *c = vctx;
    PjImage *image = c->image;
    for (size_t i = y0 * image->width; i < y1 * image->width; ++i) {
        image->rgb[i * 3] *= c->f[0];
        image->rgb[i * 3 + 1] *= c->f[1];
        image->rgb[i * 3 + 2] *= c->f[2];
    }
}

static void apply_input_balance(PjImage *image, const PjPreset *p, float strength)
{
    float exposure = exp2f(p->exposure_ev * strength);
    float red_balance = exp2f(p->temperature * strength);
    float blue_balance = exp2f(-p->temperature * strength);
    float green_balance = exp2f(p->tint * strength);
    Ctx ctx = {.image = image, .f = {exposure * red_balance,
                                     exposure * green_balance,
                                     exposure * blue_balance}};
    pj_parallel_rows(image->height, channel_gain_band, &ctx);
}

static void tone_band(size_t y0, size_t y1, void *vctx)
{
    Ctx *c = vctx;
    PjImage *image = c->image;
    const float s = c->f[3];
    if (s >= 1.0f) {
        for (size_t i = y0 * image->width * 3; i < y1 * image->width * 3; ++i)
            image->rgb[i] = film_curve(image->rgb[i], c->f[0], c->f[1], c->f[2]);
        return;
    }
    for (size_t i = y0 * image->width * 3; i < y1 * image->width * 3; ++i)
        image->rgb[i] += s * (film_curve(image->rgb[i], c->f[0], c->f[1], c->f[2]) - image->rgb[i]);
}

/* The camera's curve at full strength, blended with the input by the
 * strength. (Until 1.30 the parameters were blended instead, toward a
 * roll-off of 1 - which is still a shoulder, so strength 0 was not the
 * input. Strength 1 is unchanged to the bit.) */
static void apply_builtin_tone(PjImage *image, const PjPreset *p, float strength)
{
    float contrast = p->contrast;
    float lift = p->black_lift;
    float rolloff = p->highlight_rolloff;
    Ctx ctx = {.image = image, .f = {contrast, lift, rolloff, strength}};
    pj_parallel_rows(image->height, tone_band, &ctx);
}

/*
 * Lens contrast filter: per-channel transmittance of the classic Wratten
 * set applied to scene light before the film integrates it, with
 * exposure renormalized to keep photometric luminance roughly constant
 * (the filter factor, as a metering camera would compensate). First-
 * order spectral truth on three-channel input.
 */
static bool contrast_filter_of(const char *name, float t[3])
{
    if (!name || !strcmp(name, "none")) return false;
    if (!strcmp(name, "yellow")) { t[0]=1.00f; t[1]=0.95f; t[2]=0.35f; return true; }
    if (!strcmp(name, "orange")) { t[0]=1.00f; t[1]=0.62f; t[2]=0.16f; return true; }
    if (!strcmp(name, "red"))    { t[0]=1.00f; t[1]=0.20f; t[2]=0.04f; return true; }
    if (!strcmp(name, "green"))  { t[0]=0.25f; t[1]=1.00f; t[2]=0.20f; return true; }
    if (!strcmp(name, "blue"))   { t[0]=0.10f; t[1]=0.30f; t[2]=1.00f; return true; }
    return false;
}

bool pj_contrast_filter_known(const char *name)
{
    float t[3];
    return !name || !strcmp(name, "none") || contrast_filter_of(name, t);
}

static void apply_contrast_filter(PjImage *image, const char *name,
                                  float strength)
{
    float t[3];
    if (!contrast_filter_of(name, t)) return;
    float luma = 0.2126f * t[0] + 0.7152f * t[1] + 0.0722f * t[2];
    if (luma < 1e-4f) luma = 1e-4f;
    float gain[3] = { t[0] / luma, t[1] / luma, t[2] / luma };
    if (strength < 1.0f)
        for (int c = 0; c < 3; ++c)
            gain[c] = 1.0f + (gain[c] - 1.0f) * strength;
    Ctx ctx = {.image = image, .f = {gain[0], gain[1], gain[2]}};
    pj_parallel_rows(image->height, channel_gain_band, &ctx);
}

static void color_band(size_t y0, size_t y1, void *vctx)
{
    Ctx *c = vctx;
    PjImage *image = c->image;
    const PjPreset *p = c->preset;
    float strength = c->f[0];
    for (size_t i = y0 * image->width; i < y1 * image->width; ++i) {
        float in[3];
        for (size_t c = 0; c < 3; ++c)
            in[c] = linear_to_srgb(image->rgb[i * 3 + c]);

        float graded[3] = {0};
        for (size_t row = 0; row < 3; ++row) {
            for (size_t col = 0; col < 3; ++col) {
                float m = mixf(row == col ? 1.0f : 0.0f,
                               p->matrix[row * 3 + col], strength);
                graded[row] += m * in[col];
            }
        }
        float y = 0.2126f * graded[0] +
                  0.7152f * graded[1] +
                  0.0722f * graded[2];
        float saturation = mixf(1.0f, p->saturation, strength);
        if (p->monochrome) saturation = 1.0f - strength;
        float shadow_weight = (1.0f - clamp01(y)) * (1.0f - clamp01(y));
        float highlight_weight = clamp01(y) * clamp01(y);
        for (size_t c = 0; c < 3; ++c) {
            float value = y + saturation * (graded[c] - y);
            float target_gamma = p->channel_gamma[c] > 0.0f
                               ? p->channel_gamma[c] : 1.0f;
            value = powf(clamp01(value), mixf(1.0f, target_gamma, strength));
            value += strength * (p->shadow_tint[c] * shadow_weight +
                                 p->highlight_tint[c] * highlight_weight);
            image->rgb[i * 3 + c] = srgb_to_linear(value);
        }
    }
}

static void apply_builtin_color(PjImage *image, const PjPreset *p, float strength)
{
    Ctx ctx = {.image = image, .preset = p, .f = {strength}};
    pj_parallel_rows(image->height, color_band, &ctx);
}

/*
 * Age is a process stage, not a stock property: it must apply whether the
 * color came from the built-in grade or from an external LUT.  Storage fog
 * raises base density with a slight magenta drift (the green-sensitive dye
 * layer degrades fastest in expired C-41), and overall contrast decays.
 * Both are display-referred operations on the developed image.
 */
/*
 * Development: chemistry applied to the formed image, display-referred so
 * it composes with the built-in grade and with LUTs alike. Push raises
 * contrast around the mid and lifts saturation slightly; pull relaxes
 * both. Cross-processing (slide stock through negative chemistry) is a
 * fixed stylization: crossed per-channel curves with green-yellow
 * highlights, cool crushed shadows, high contrast and saturation.
 */
/*
 * Age v2: storage degradation as differential dye fade. Each process
 * family loses its dyes at different rates, so the drift *emerges* from
 * per-channel decay instead of being painted on:
 *   slide (E-6 kin): cyan dye dies fastest -> reds gain, magenta drift
 *   negative (C-41): cyan and yellow fade through the mask -> cool-cyan cast
 *   bw: silver does not fade - fog and a faint warm stain only
 *   integral/pack: crush and yellow-brown ambering of the print
 *   unknown: the conservative generic profile
 * Rates are stylizations of commonly described fade behavior, not
 * densitometry (see PRESET_SOURCES).
 */
typedef struct {
    float fade[3];        /* per-channel density loss at age 1 */
    float fog;            /* base fog amount */
    float fog_color[3];
    float contrast_loss;
    float desat;
} AgeProfile;

static AgeProfile age_profile(const char *process)
{
    /* fade[c] is the rate channel c RISES toward base white as its
     * complementary dye loses density */
    if (process && !strcmp(process, "slide"))       /* cyan dies: R and some
                                                       B rise -> magenta */
        return (AgeProfile){{0.16f, 0.03f, 0.08f}, 0.14f,
                            {0.60f, 0.52f, 0.56f}, 0.16f, 0.14f};
    if (process && !strcmp(process, "negative"))    /* scanned positive goes
                                                       cool-cyan */
        return (AgeProfile){{0.03f, 0.06f, 0.13f}, 0.20f,
                            {0.55f, 0.55f, 0.58f}, 0.22f, 0.24f};
    if (process && !strcmp(process, "bw"))          /* silver holds; fog and
                                                       faint warm stain */
        return (AgeProfile){{0.00f, 0.00f, 0.00f}, 0.16f,
                            {0.58f, 0.555f, 0.52f}, 0.18f, 0.0f};
    if (process && (!strcmp(process, "integral") || !strcmp(process, "pack")))
        return (AgeProfile){{0.14f, 0.10f, 0.03f}, 0.22f,   /* ambering */
                            {0.62f, 0.56f, 0.46f}, 0.24f, 0.20f};
    return (AgeProfile){{0.10f, 0.04f, 0.08f}, 0.18f,       /* generic */
                        {0.58f, 0.53f, 0.57f}, 0.20f, 0.22f};
}

static void develop_band(size_t y0, size_t y1, void *vctx);
/* Push/pull response: linear within the -1..+2 the model was calibrated
 * on (and renders as through 1.20); each stop beyond counts 0.6, since
 * extended pushes buy less contrast per stop (the developer has little
 * left to bring up in the shadows) and the slope would otherwise run
 * away. Shared by development, silver grain and classic grain. */
static float push_effective(float push)
{
    if (push < PJ_PUSH_MIN) push = PJ_PUSH_MIN;
    if (push > PJ_PUSH_MAX) push = PJ_PUSH_MAX;
    if (push > 2.0f) return 2.0f + 0.6f * (push - 2.0f);
    if (push < -1.0f) return -1.0f + 0.6f * (push + 1.0f);
    return push;
}

/* push arrives already through push_effective() */
static void apply_develop(PjImage *image, float push, bool cross)
{
    if (push == 0.0f && !cross) return;
    float contrast = 1.0f + 0.16f * push + (cross ? 0.22f : 0.0f);
    float sat = 1.0f + 0.06f * push + (cross ? 0.28f : 0.0f);
    Ctx ctx = {.image = image, .f = {contrast, sat}, .flag = cross};
    pj_parallel_rows(image->height, develop_band, &ctx);
}

static void develop_band(size_t y0, size_t y1, void *vctx)
{
    Ctx *c = vctx;
    PjImage *image = c->image;
    float contrast = c->f[0], sat = c->f[1];
    bool cross = c->flag;
    for (size_t i = y0 * image->width; i < y1 * image->width; ++i) {
        float display[3];
        for (size_t c = 0; c < 3; ++c)
            display[c] = linear_to_srgb(image->rgb[i * 3 + c]);
        if (cross) {
            /* crossed curves: green gains in highlights, blue sinks in
             * shadows, red steepens through the mids */
            float r = display[0], g = display[1], b = display[2];
            display[0] = clamp01(r + 0.10f * r * (1.0f - r) * (r - 0.35f) * 4.0f);
            display[1] = clamp01(powf(g, 0.88f));
            display[2] = clamp01(powf(b, 1.18f) * 0.96f);
        }
        float luma = 0.2126f * display[0] + 0.7152f * display[1] +
                     0.0722f * display[2];
        for (size_t c = 0; c < 3; ++c) {
            float value = luma + (display[c] - luma) * sat;
            value = 0.45f + (value - 0.45f) * contrast;
            image->rgb[i * 3 + c] = srgb_to_linear(clamp01(value));
        }
    }
}

/* amount 0..1: age via the per-process dye-fade profile. */
static void age_band(size_t y0, size_t y1, void *vctx);
static void apply_age(PjImage *image, float amount, const char *process)
{
    if (amount <= 0.0f) return;
    if (amount > 1.0f) amount = 1.0f;
    AgeProfile prof = age_profile(process);
    float fog = prof.fog * amount;
    float contrast = 1.0f - prof.contrast_loss * amount;
    float desat = prof.desat * amount;
    float keep[3];
    for (size_t c = 0; c < 3; ++c)
        keep[c] = 1.0f - prof.fade[c] * amount;
    Ctx ctx = {.image = image,
               .f = {fog, contrast, desat, keep[0], keep[1], keep[2],
                     prof.fog_color[0], prof.fog_color[1], prof.fog_color[2]}};
    pj_parallel_rows(image->height, age_band, &ctx);
}

static void age_band(size_t y0, size_t y1, void *vctx)
{
    Ctx *c = vctx;
    PjImage *image = c->image;
    float fog = c->f[0], contrast = c->f[1], desat = c->f[2];
    const float *keep = &c->f[3];
    const float *fog_color = &c->f[6];
    for (size_t i = y0 * image->width; i < y1 * image->width; ++i) {
        float display[3];
        for (size_t c = 0; c < 3; ++c)
            display[c] = linear_to_srgb(image->rgb[i * 3 + c]);
        float luma = 0.2126f * display[0] + 0.7152f * display[1] +
                     0.0722f * display[2];
        for (size_t c = 0; c < 3; ++c) {
            /* fading a dye layer lets light through: density decays
             * toward the paper/base white, so value rises toward 1 */
            float value = 1.0f - (1.0f - display[c]) * keep[c];
            value = value + (luma - value) * desat;
            value = value * (1.0f - fog) + fog_color[c] * fog;
            value = 0.5f + (value - 0.5f) * contrast;
            image->rgb[i * 3 + c] = srgb_to_linear(clamp01(value));
        }
    }
}

static void lut_band(size_t y0, size_t y1, void *vctx)
{
    Ctx *c = vctx;
    PjImage *image = c->image;
    const PjLut3D *lut = c->lut;
    float strength = c->f[0];
    for (size_t i = y0 * image->width; i < y1 * image->width; ++i) {
        float original[3];
        float mapped[3];
        for (size_t c = 0; c < 3; ++c) {
            original[c] = linear_to_srgb(image->rgb[i * 3 + c]);
            mapped[c] = original[c];
        }
        pj_lut3d_apply(lut, mapped);
        for (size_t c = 0; c < 3; ++c)
            image->rgb[i * 3 + c] =
                srgb_to_linear(mixf(original[c], mapped[c], strength));
    }
}

static void apply_color_lut(PjImage *image, const PjLut3D *lut, float strength)
{
    if (!lut) return;
    Ctx ctx = {.image = image, .lut = lut, .f = {strength}};
    pj_parallel_rows(image->height, lut_band, &ctx);
}

static uint64_t hash64(uint64_t x)
{
    x ^= x >> 30;
    x *= UINT64_C(0xbf58476d1ce4e5b9);
    x ^= x >> 27;
    x *= UINT64_C(0x94d049bb133111eb);
    return x ^ (x >> 31);
}

static float signed_noise(uint64_t seed, size_t x, size_t y, unsigned channel)
{
    uint64_t key = seed ^ ((uint64_t)x * UINT64_C(0x9e3779b185ebca87)) ^
                   ((uint64_t)y * UINT64_C(0xc2b2ae3d27d4eb4f)) ^
                   ((uint64_t)channel * UINT64_C(0x165667b19e3779f9));
    uint64_t bits = hash64(key);
    return (float)((bits >> 40) * (1.0 / 8388607.5) - 1.0);
}

static float smooth_noise(uint64_t seed, float x, float y)
{
    size_t x0 = (size_t)floorf(x), y0 = (size_t)floorf(y);
    float tx = x - (float)x0, ty = y - (float)y0;
    tx = tx * tx * (3.0f - 2.0f * tx);
    ty = ty * ty * (3.0f - 2.0f * ty);
    float n00 = signed_noise(seed, x0, y0, 0);
    float n10 = signed_noise(seed, x0 + 1, y0, 0);
    float n01 = signed_noise(seed, x0, y0 + 1, 0);
    float n11 = signed_noise(seed, x0 + 1, y0 + 1, 0);
    return mixf(mixf(n00, n10, tx), mixf(n01, n11, tx), ty);
}

static void grain_band(size_t y0, size_t y1, void *vctx)
{
    Ctx *c = vctx;
    PjImage *image = c->image;
    float amount = c->f[0], scale = c->f[1], midtone_bias = c->f[2], chroma = c->f[3];
    uint64_t seed = c->seed;
    for (size_t y = y0; y < y1; ++y) {
        for (size_t x = 0; x < image->width; ++x) {
            size_t i = (y * image->width + x) * 3;
            float luma = 0.2126f * image->rgb[i] +
                         0.7152f * image->rgb[i + 1] +
                         0.0722f * image->rgb[i + 2];
            luma = clamp01(luma);
            float midtone = 4.0f * luma * (1.0f - luma);
            float density = amount * mixf(1.0f, midtone, clamp01(midtone_bias));
            float noise = smooth_noise(seed, (float)x / scale, (float)y / scale);
            /* Display-referred grain, as in the darktable practice cited in
             * PRESET_SOURCES.md.  Adding the noise in linear light made it
             * nearly invisible at these amplitudes after sRGB encoding.
             * grain_chroma blends toward independent per-channel noise:
             * dyed-starch (Autochrome) grain is colored, not gray. */
            for (unsigned c = 0; c < 3; ++c) {
                float n = noise;
                if (chroma > 0.0f) {
                    float channel_noise = smooth_noise(
                        seed + UINT64_C(0x9E3779B97F4A7C15) * (c + 1),
                        (float)x / scale, (float)y / scale);
                    n = mixf(noise, channel_noise, chroma);
                }
                float display = linear_to_srgb(image->rgb[i + c]);
                image->rgb[i + c] =
                    srgb_to_linear(clamp01(display + density * n));
            }
        }
    }
}

static void apply_grain(PjImage *image, float amount, float scale,
                        float midtone_bias, float chroma, uint64_t seed)
{
    if (amount <= 0.0f) return;
    if (scale < 1.0f) scale = 1.0f;
    Ctx ctx = {.image = image, .f = {amount, scale, midtone_bias, chroma}, .seed = seed};
    pj_parallel_rows(image->height, grain_band, &ctx);
}

/*
 * Development edge effects. Developer diffuses and exhausts locally, so
 * development rate depends on how much density is forming nearby. First-
 * order steady state: the local developer strength is 1 - g*Dbar, where
 * Dbar is density averaged over the diffusion length, normalized by the
 * strength a large uniform area would see (1 - g*D):
 *     D' = D * (1 - g*Dbar) / (1 - g*D)
 * Uniform areas map to themselves. The dense side of an edge sees fresher
 * developer (Dbar < D) and gains density (border effect); the thin side
 * loses a little (fringe effect), proportionally less because it had
 * little to lose; a small dense detail gains most (Eberhard). Unlike an
 * unsharp mask this is multiplicative in density and asymmetric.
 *
 * Density proxy: display value of the formed image, bright = dense, which
 * is the negative's orientation - and the first developer of reversal
 * stock develops that same negative silver image. Diffusion length 0.15 mm
 * on a 35mm frame diagonal, scaled with the image so previews stay
 * faithful miniatures. Monochrome stock works on luma and applies one
 * ratio to all channels (silver has no color fringes); color stock works
 * per dye layer, which is also how DIR interimage effects behave.
 */
static void edge_density_band(size_t y0, size_t y1, void *vctx)
{
    Ctx *c = vctx;
    PjImage *image = c->image;
    float *dens = c->aux;
    bool mono = c->flag;
    for (size_t i = y0 * image->width; i < y1 * image->width; ++i) {
        float *px = &image->rgb[i * 3];
        if (mono) {
            float y = 0.2126f * px[0] + 0.7152f * px[1] + 0.0722f * px[2];
            dens[i * 3] = dens[i * 3 + 1] = dens[i * 3 + 2] =
                linear_to_srgb(y);
        } else
            for (size_t c = 0; c < 3; ++c)
                dens[i * 3 + c] = linear_to_srgb(px[c]);
    }
}

static void edge_apply_band(size_t y0, size_t y1, void *vctx)
{
    Ctx *c = vctx;
    PjImage *image = c->image;
    const float *dens = c->aux, *avg = c->aux2;
    bool mono = c->flag;
    float g = c->f[0];
    for (size_t i = y0 * image->width; i < y1 * image->width; ++i) {
        float *px = &image->rgb[i * 3];
        if (mono) {
            float d = dens[i * 3];
            float ratio = (1.0f - g * avg[i * 3]) / (1.0f - g * d);
            float target = clamp01(d * ratio);
            /* one gain in linear light keeps neutral silver neutral */
            float y = 0.2126f * px[0] + 0.7152f * px[1] + 0.0722f * px[2];
            float gain = y > 1e-6f ? srgb_to_linear(target) / y : 0.0f;
            for (size_t c = 0; c < 3; ++c) px[c] = clamp01(px[c] * gain);
        } else
            for (size_t c = 0; c < 3; ++c) {
                float d = dens[i * 3 + c];
                float ratio = (1.0f - g * avg[i * 3 + c]) / (1.0f - g * d);
                px[c] = srgb_to_linear(clamp01(d * ratio));
            }
    }
}

static void apply_edge_effects(PjImage *image, float amount, bool mono)
{
    if (amount <= 0.0f) return;
    if (amount > 2.0f) amount = 2.0f;
    size_t w = image->width, h = image->height, n = w * h;
    float *dens = scratch_frame(w, h);
    float *avg = scratch_frame(w, h);
    if (!dens || !avg) { scratch_put(dens); scratch_put(avg); return; }
    Ctx ctx = {.image = image, .aux = dens, .aux2 = avg, .flag = mono};
    pj_parallel_rows(h, edge_density_band, &ctx);
    memcpy(avg, dens, n * 3 * sizeof *avg);
    float diagonal = hypotf((float)w, (float)h);
    const float diffusion_mm = 0.15f, frame_diagonal_mm = 43.27f;
    unsigned radius = (unsigned)lrintf(diffusion_mm * diagonal /
                                       frame_diagonal_mm);
    if (radius < 1) radius = 1;
    box_blur(avg, w, h, radius);
    box_blur(avg, w, h, radius);
    box_blur(avg, w, h, radius);
    ctx.f[0] = 0.16f * amount;
    pj_parallel_rows(h, edge_apply_band, &ctx);
    scratch_put(dens);
    scratch_put(avg);
}

/*
 * Silver grain: the image is made of grains rather than overlaid by noise.
 * Amplitude: a developed fraction u of the available grains, counted over
 * a small area, fluctuates binomially, std ~ sqrt(u(1-u)); the print/scan
 * slope that falls away at both ends tempers this to (4u(1-u))^0.75, so
 * deep shadows and paper white stay quieter than the midtones but not
 * silent as with the classic u(1-u) window.
 * Texture: grain size follows exposure. Large crystals are the sensitive
 * ones and develop first, so low exposure is carried by the coarse
 * population alone and higher exposure fills in with fine grains; the two
 * independent correlated fields blend with variance-preserving weights.
 * Pushing favors the coarse population further. Color stock has three
 * partly correlated dye layers (the fast top layer grainiest); silver
 * stock one luminance field. Amplitude is calibrated so mid display gray
 * carries the same RMS as the classic model for the same camera and film.
 */
/* Separable Gaussian with fractional sigma for grain-sized kernels, where
 * integer box radii are far too coarse a control (radius 1 already
 * correlates neighbors at 0.9). Edges clamp. */
typedef struct { float *rgb, *temp; const float *kernel; size_t w, h; int radius; } GaussCtx;

static void gauss_h_band(size_t y0, size_t y1, void *vctx)
{
    GaussCtx *g = vctx;
    size_t w = g->w;
    int radius = g->radius;
    for (size_t y = y0; y < y1; ++y)
        for (size_t x = 0; x < w; ++x)
            for (size_t c = 0; c < 3; ++c) {
                float acc = 0.0f;
                for (int k = -radius; k <= radius; ++k) {
                    long xx = (long)x + k;
                    if (xx < 0) xx = 0;
                    if (xx >= (long)w) xx = (long)w - 1;
                    acc += g->kernel[k + radius] * g->rgb[(y * w + (size_t)xx) * 3 + c];
                }
                g->temp[(y * w + x) * 3 + c] = acc;
            }
}

static void gauss_v_band(size_t y0, size_t y1, void *vctx)
{
    GaussCtx *g = vctx;
    size_t w = g->w, h = g->h;
    int radius = g->radius;
    for (size_t y = y0; y < y1; ++y)
        for (size_t x = 0; x < w; ++x)
            for (size_t c = 0; c < 3; ++c) {
                float acc = 0.0f;
                for (int k = -radius; k <= radius; ++k) {
                    long yy = (long)y + k;
                    if (yy < 0) yy = 0;
                    if (yy >= (long)h) yy = (long)h - 1;
                    acc += g->kernel[k + radius] * g->temp[((size_t)yy * w + x) * 3 + c];
                }
                g->rgb[(y * w + x) * 3 + c] = acc;
            }
}

static void gaussian_blur_small(float *rgb, size_t w, size_t h, float sigma)
{
    if (sigma < 0.05f || w == 0 || h == 0) return;
    int radius = (int)ceilf(3.0f * sigma);
    if (radius > 16) radius = 16;
    float kernel[33];
    float total = 0.0f;
    for (int k = -radius; k <= radius; ++k) {
        kernel[k + radius] = expf(-(float)(k * k) / (2.0f * sigma * sigma));
        total += kernel[k + radius];
    }
    for (int k = 0; k <= 2 * radius; ++k) kernel[k] /= total;
    float *temp = scratch_frame(w, h);
    if (!temp) return;
    GaussCtx g = {rgb, temp, kernel, w, h, radius};
    pj_parallel_rows(h, gauss_h_band, &g);
    pj_parallel_rows(h, gauss_v_band, &g);
    scratch_put(temp);
}

typedef struct { float *field; size_t w; uint64_t seed; float inv; } FieldCtx;

static void field_noise_band(size_t y0, size_t y1, void *vctx)
{
    FieldCtx *f = vctx;
    size_t w = f->w;
    for (size_t y = y0; y < y1; ++y)
        for (size_t x = 0; x < w; ++x)
            for (unsigned c = 0; c < 3; ++c)
                f->field[(y * w + x) * 3 + c] =
                    0.5f * (signed_noise(f->seed, x, y, c) +
                            signed_noise(f->seed ^ UINT64_C(0xA5A5F00DCAFE1234),
                                         x, y, c));
}

static void field_scale_band(size_t y0, size_t y1, void *vctx)
{
    FieldCtx *f = vctx;
    for (size_t i = y0 * f->w * 3; i < y1 * f->w * 3; ++i) f->field[i] *= f->inv;
}

static void fill_grain_field(float *field, size_t w, size_t h, uint64_t seed,
                             float sigma)
{
    size_t n = w * h * 3;
    FieldCtx f = {field, w, seed, 0.0f};
    pj_parallel_rows(h, field_noise_band, &f);
    gaussian_blur_small(field, w, h, sigma);
    /* the RMS is a reduction: serial, in order, so the result is the
     * same at any thread count */
    double sum2 = 0.0;
    for (size_t i = 0; i < n; ++i) sum2 += (double)field[i] * field[i];
    f.inv = sum2 > 0.0 ? (float)(1.0 / sqrt(sum2 / (double)n)) : 0.0f;
    pj_parallel_rows(h, field_scale_band, &f);
}

/* k = 1: one shared field; k = 0: independent layers. Unit variance kept. */
typedef struct { float *field; float k, norm; } CoupleCtx;

/* bands over pixels, not rows: the field has no geometry here */
static void couple_band(size_t p0, size_t p1, void *vctx)
{
    CoupleCtx *cc = vctx;
    float *field = cc->field, k = cc->k, norm = cc->norm;
    if (k >= 1.0f) {
        for (size_t i = p0; i < p1; ++i) {
            float m = (field[i * 3] + field[i * 3 + 1] + field[i * 3 + 2]) /
                      sqrtf(3.0f);
            field[i * 3] = field[i * 3 + 1] = field[i * 3 + 2] = m;
        }
        return;
    }
    for (size_t i = p0; i < p1; ++i) {
        float *f = &field[i * 3];
        float m = (f[0] + f[1] + f[2]) / 3.0f;
        for (size_t c = 0; c < 3; ++c)
            f[c] = ((1.0f - k) * f[c] + k * m) * norm;
    }
}

static void couple_layers(float *field, size_t pixels, float k)
{
    if (k <= 0.0f) return;
    CoupleCtx cc = {field, k, 0.0f};
    if (k < 1.0f)
        cc.norm = 1.0f / sqrtf((1.0f - k) * (1.0f - k) +
                               (2.0f * k - k * k) / 3.0f);
    pj_parallel_rows(pixels, couple_band, &cc);
}

static float classic_grain_rms(float scale, float midtone_bias)
{
    if (scale < 1.0f) scale = 1.0f;
    double sum2 = 0.0;
    for (size_t y = 0; y < 64; ++y)
        for (size_t x = 0; x < 64; ++x) {
            float v = smooth_noise(UINT64_C(0x5CA1AB1E), (float)x / scale,
                                   (float)y / scale);
            sum2 += (double)v * v;
        }
    float l = srgb_to_linear(0.5f);
    return mixf(1.0f, 4.0f * l * (1.0f - l), clamp01(midtone_bias)) *
           (float)sqrt(sum2 / 4096.0);
}

static void silver_coarse_band(size_t y0, size_t y1, void *vctx)
{
    Ctx *c = vctx;
    PjImage *image = c->image;
    float *coarse = c->aux;
    bool mono = c->flag;
    float amplitude = c->f[0], exposure_power = c->f[4];
    const float *weight = &c->f[1];
    for (size_t i = y0 * image->width; i < y1 * image->width; ++i) {
        const float *px = &image->rgb[i * 3];
        float y = mono ? linear_to_srgb(0.2126f * px[0] + 0.7152f * px[1] +
                                        0.0722f * px[2]) : 0.0f;
        for (size_t c = 0; c < 3; ++c) {
            float u = mono ? y : linear_to_srgb(px[c]);
            float t = powf(clamp01(u), exposure_power);
            float shape = powf(4.0f * u * (1.0f - u), 0.75f);
            coarse[i * 3 + c] *= amplitude * weight[c] * shape *
                                 sqrtf(1.0f - t);
        }
    }
}

static void silver_fine_band(size_t y0, size_t y1, void *vctx)
{
    Ctx *c = vctx;
    PjImage *image = c->image;
    const float *coarse = c->aux, *fine = c->aux2;
    bool mono = c->flag;
    float amplitude = c->f[0], exposure_power = c->f[4];
    const float *weight = &c->f[1];
    for (size_t i = y0 * image->width; i < y1 * image->width; ++i) {
        float *px = &image->rgb[i * 3];
        float y = mono ? linear_to_srgb(0.2126f * px[0] + 0.7152f * px[1] +
                                        0.0722f * px[2]) : 0.0f;
        float display[3];
        for (size_t c = 0; c < 3; ++c) {
            display[c] = linear_to_srgb(px[c]);
            float u = mono ? y : display[c];
            float t = powf(clamp01(u), exposure_power);
            float shape = powf(4.0f * u * (1.0f - u), 0.75f);
            float grain = coarse[i * 3 + c] +
                          fine[i * 3 + c] * amplitude * weight[c] * shape *
                          sqrtf(t);
            display[c] += grain;
        }
        for (size_t c = 0; c < 3; ++c)
            px[c] = srgb_to_linear(clamp01(display[c]));
    }
}

static void apply_silver_grain(PjImage *image, float amount, float scale,
                               float midtone_bias, float chroma, bool mono,
                               float push, uint64_t seed)
{
    if (amount <= 0.0f) return;
    size_t w = image->width, h = image->height, n = w * h;
    float amplitude = amount * classic_grain_rms(scale, midtone_bias);
    if (scale < 0.5f) scale = 0.5f;
    /* Gaussian sigmas in pixels: neighbor correlation exp(-1/(4 s^2)) is
     * about 0.2 for the fine population and 0.65 for the coarse one at
     * scale 1.25 (the classic model sits near 0.33). */
    float coarse_sigma = 0.60f * scale;
    float fine_sigma = 0.30f * scale;
    float k = mono ? 1.0f : 0.70f * (1.0f - clamp01(chroma));
    float weight[3] = {1.0f, 1.0f, 1.0f};
    if (!mono) {   /* fast top (blue-sensitive) layer grainiest; luma RMS kept */
        const float raw[3] = {1.00f, 0.92f, 1.18f};
        float luma = 0.2126f * raw[0] + 0.7152f * raw[1] + 0.0722f * raw[2];
        for (size_t c = 0; c < 3; ++c) weight[c] = raw[c] / luma;
    }
    float exposure_power = 1.0f + 0.35f * fmaxf(0.0f, push);

    float *coarse = scratch_frame(w, h);
    if (!coarse) return;
    fill_grain_field(coarse, w, h, seed ^ UINT64_C(0xC0A45E6A1B), coarse_sigma);
    couple_layers(coarse, n, k);
    Ctx ctx = {.image = image, .aux = coarse, .flag = mono,
               .f = {amplitude, weight[0], weight[1], weight[2], exposure_power}};
    /* coarse contribution first, from the untouched image; frees one
     * field's worth of memory before the fine field exists */
    pj_parallel_rows(h, silver_coarse_band, &ctx);
    float *fine = scratch_frame(w, h);
    if (!fine) { scratch_put(coarse); return; }
    fill_grain_field(fine, w, h, seed ^ UINT64_C(0xF1AE6A1B), fine_sigma);
    couple_layers(fine, n, k);
    ctx.aux2 = fine;
    pj_parallel_rows(h, silver_fine_band, &ctx);
    scratch_put(fine);
    scratch_put(coarse);
}

float pj_grain_rms(float scale)
{
    return classic_grain_rms(scale, 0.0f);
}

bool pj_grain_model_known(const char *name)
{
    return !name || !strcmp(name, "classic") || !strcmp(name, "silver");
}

/* Where the picture lands: the crop taken from the input and, for an
 * instant camera, where that crop sits inside the print's border. One
 * arithmetic for the render and for anyone who needs to line the output
 * up with the input (the page's wipe does). */
static void aspect_rect(size_t in_w, size_t in_h, double aspect, PjGeometry *g)
{
    size_t width = in_w;
    size_t height = (size_t)lrint((double)width / aspect);
    if (height > in_h) {
        height = in_h;
        width = (size_t)lrint((double)height * aspect);
    }
    if (width < 1) width = 1;
    if (height < 1) height = 1;
    g->crop_x = (in_w - width) / 2;
    g->crop_y = (in_h - height) / 2;
    g->crop_w = width;
    g->crop_h = height;
}

static void preset_geometry(const PjPreset *preset, size_t in_w, size_t in_h, int crop,
                            PjGeometry *g)
{
    memset(g, 0, sizeof *g);
    g->in_w = in_w; g->in_h = in_h;
    g->crop_w = in_w; g->crop_h = in_h;
    double img_w = preset->frame_image_w_mm > 0 ? preset->frame_image_w_mm : 78.94;
    double img_h = preset->frame_image_h_mm > 0 ? preset->frame_image_h_mm : 76.80;
    if (crop != PJ_CROP_FULL) {
        if (preset->instant_frame)
            aspect_rect(in_w, in_h, img_w / img_h, g);
        else if (preset->square_crop) {
            size_t side = in_w < in_h ? in_w : in_h;
            g->crop_x = (in_w - side) / 2;
            g->crop_y = (in_h - side) / 2;
            g->crop_w = g->crop_h = side;
        } else if (preset->crop_aspect > 0.0f)
            aspect_rect(in_w, in_h, (double)preset->crop_aspect, g);
    }
    g->out_w = g->crop_w; g->out_h = g->crop_h;
    if (preset->instant_frame) {
        double out_w = preset->frame_outer_w_mm > 0 ? preset->frame_outer_w_mm : 88.47;
        double out_h = preset->frame_outer_h_mm > 0 ? preset->frame_outer_h_mm : 107.52;
        g->out_w = (size_t)lrint((double)g->crop_w * out_w / img_w);
        g->out_h = (size_t)lrint((double)g->crop_h * out_h / img_h);
        g->place_x = (g->out_w - g->crop_w) / 2;
        g->place_y = g->place_x;
    }
}

/* the frame after rotate (same canvas) and trim, in the file's pixels */
static void trim_rect(size_t in_w, size_t in_h, const PjRenderOptions *o,
                      size_t *x, size_t *y, size_t *w, size_t *h)
{
    *x = 0; *y = 0; *w = in_w; *h = in_h;
    if (!o || o->trim_w <= 0.0f || o->trim_h <= 0.0f) return;
    double tx = fmax(0.0, fmin(1.0, (double)o->trim_x)), ty = fmax(0.0, fmin(1.0, (double)o->trim_y));
    double tw = fmax(0.0, fmin(1.0 - tx, (double)o->trim_w)), th = fmax(0.0, fmin(1.0 - ty, (double)o->trim_h));
    size_t cx = (size_t)lrint(tx * (double)in_w), cy = (size_t)lrint(ty * (double)in_h);
    size_t cw = (size_t)lrint(tw * (double)in_w), ch = (size_t)lrint(th * (double)in_h);
    if (cw < 4 || ch < 4 || cx + cw > in_w || cy + ch > in_h) return;
    *x = cx; *y = cy; *w = cw; *h = ch;
}

static bool needs_resample(const PjRenderOptions *o)
{
    return o && (o->rotate != 0.0f || o->distortion != 0.0f || o->devignette != 0.0f ||
                 o->keystone_v != 0.0f || o->keystone_h != 0.0f);
}

bool pj_render_geometry(const char *preset_name, size_t in_w, size_t in_h, int crop,
                        PjGeometry *g)
{
    const PjPreset *preset = pj_find_preset(preset_name);
    if (!preset || !g) return false;
    preset_geometry(preset, in_w, in_h, crop, g);
    g->orig_w = in_w; g->orig_h = in_h;
    return true;
}

bool pj_render_geometry_opt(const char *preset_name, size_t in_w, size_t in_h,
                            const PjRenderOptions *options, PjGeometry *g)
{
    const PjPreset *preset = pj_find_preset(preset_name);
    if (!preset || !g) return false;
    size_t tx, ty, tw, th;
    trim_rect(in_w, in_h, options, &tx, &ty, &tw, &th);
    preset_geometry(preset, tw, th, options ? options->crop : PJ_CROP_CAMERA, g);
    g->orig_w = in_w; g->orig_h = in_h;
    g->trim_x = tx; g->trim_y = ty;
    g->rotate = options ? options->rotate : 0.0f;
    return true;
}

static PjImage *crop_to(const PjImage *input, const PjGeometry *g, PjError *error);

/* ---- preparing the input: denoise, lens, straighten, trim -------------- */

typedef struct {
    const PjImage *in; PjImage *out;
    double cx, cy;            /* center */
    double cosr, sinr;        /* inverse rotation */
    double k;                 /* distortion */
    double vig;               /* devignette stops */
    double inv_halfdiag;
    double kv, kh;            /* keystone: the stretch of the widened edge */
} ResampleCtx;

static void resample_band(size_t y0, size_t y1, void *vctx)
{
    ResampleCtx *c = vctx;
    const PjImage *in = c->in;
    PjImage *out = c->out;
    size_t w = in->width, h = in->height;
    for (size_t y = y0; y < y1; ++y) {
        for (size_t x = 0; x < w; ++x) {
            double dx = (double)x + 0.5 - c->cx, dy = (double)y + 0.5 - c->cy;
            /* undo the rotation: the output is the input turned clockwise */
            double rx = c->cosr * dx + c->sinr * dy;
            double ry = -c->sinr * dx + c->cosr * dy;
            /* undo the perspective: the widened edge is sampled from a
             * narrower band of the input (its sides run off the frame),
             * the other edge from the input as it is */
            if (c->kv != 0.0) {
                double t = 0.5 - ry / (double)h;            /* 1 at the top, 0 at the bottom */
                if (c->kv < 0.0) t = 1.0 - t;
                rx /= 1.0 + 0.5 * fabs(c->kv) * t;
            }
            if (c->kh != 0.0) {
                double t = 0.5 - rx / (double)w;            /* 1 at the left, 0 at the right */
                if (c->kh < 0.0) t = 1.0 - t;
                ry /= 1.0 + 0.5 * fabs(c->kh) * t;
            }
            /* undo the distortion: sample closer in for barrel */
            double r2 = (rx * rx + ry * ry) * c->inv_halfdiag * c->inv_halfdiag;
            double s = 1.0 - c->k * r2;
            double sx = c->cx + rx * s - 0.5, sy = c->cy + ry * s - 0.5;
            float *o = out->rgb + (y * w + x) * 3;
            if (sx < 0.0 || sy < 0.0 || sx > (double)(w - 1) || sy > (double)(h - 1)) {
                o[0] = o[1] = o[2] = 0.0f;
                continue;
            }
            size_t x0 = (size_t)sx, y0s = (size_t)sy;
            size_t x1 = x0 + 1 < w ? x0 + 1 : x0, y1s = y0s + 1 < h ? y0s + 1 : y0s;
            float fx = (float)(sx - (double)x0), fy = (float)(sy - (double)y0s);
            const float *p00 = in->rgb + (y0s * w + x0) * 3, *p01 = in->rgb + (y0s * w + x1) * 3;
            const float *p10 = in->rgb + (y1s * w + x0) * 3, *p11 = in->rgb + (y1s * w + x1) * 3;
            float gain = 1.0f;
            if (c->vig != 0.0) {
                double sr2 = ((sx + 0.5 - c->cx) * (sx + 0.5 - c->cx) + (sy + 0.5 - c->cy) * (sy + 0.5 - c->cy))
                             * c->inv_halfdiag * c->inv_halfdiag;
                gain = exp2f((float)(c->vig * sr2));
            }
            for (int ch = 0; ch < 3; ++ch) {
                float top = p00[ch] + (p01[ch] - p00[ch]) * fx;
                float bot = p10[ch] + (p11[ch] - p10[ch]) * fx;
                o[ch] = (top + (bot - top) * fy) * gain;
            }
        }
    }
}

typedef struct { PjImage *image; float *chroma; } DenoiseCtx;

static void chroma_split_band(size_t y0, size_t y1, void *vctx)
{
    DenoiseCtx *c = vctx;
    size_t w = c->image->width;
    for (size_t i = y0 * w; i < y1 * w; ++i) {
        const float *p = c->image->rgb + i * 3;
        float y = 0.2126f * p[0] + 0.7152f * p[1] + 0.0722f * p[2];
        float *q = c->chroma + i * 3;
        q[0] = p[0] - y; q[1] = p[1] - y; q[2] = p[2] - y;
    }
}

static void chroma_join_band(size_t y0, size_t y1, void *vctx)
{
    DenoiseCtx *c = vctx;
    size_t w = c->image->width;
    for (size_t i = y0 * w; i < y1 * w; ++i) {
        float *p = c->image->rgb + i * 3;
        const float *q = c->chroma + i * 3;
        float y = 0.2126f * p[0] + 0.7152f * p[1] + 0.0722f * p[2];
        for (int ch = 0; ch < 3; ++ch) {
            float v = y + q[ch];
            p[ch] = v < 0.0f ? 0.0f : v;
        }
    }
}

/* chroma denoise: the color differences blurred, luminance kept exactly
 * (the weighted sum of the differences is zero, and a blur of zero is
 * zero) */
static void apply_chroma_denoise(PjImage *image, float amount)
{
    if (amount <= 0.0f) return;
    unsigned radius = (unsigned)lrintf(fminf(amount, 3.0f) * 2.0f);
    if (radius == 0) return;
    float *chroma = scratch_frame(image->width, image->height);
    if (!chroma) return;
    DenoiseCtx ctx = {image, chroma};
    pj_parallel_rows(image->height, chroma_split_band, &ctx);
    box_blur(chroma, image->width, image->height, radius);
    box_blur(chroma, image->width, image->height, radius);
    pj_parallel_rows(image->height, chroma_join_band, &ctx);
    scratch_put(chroma);
}

typedef struct { PjImage *image; const float *blurred; float amount; } SharpenCtx;

static void sharpen_band(size_t y0, size_t y1, void *vctx)
{
    SharpenCtx *c = vctx;
    size_t w = c->image->width;
    for (size_t i = y0 * w; i < y1 * w; ++i) {
        float *p = c->image->rgb + i * 3;
        const float *b = c->blurred + i * 3;
        float y = 0.2126f * p[0] + 0.7152f * p[1] + 0.0722f * p[2];
        float yb = 0.2126f * b[0] + 0.7152f * b[1] + 0.0722f * b[2];
        float d = y - yb;
        if (fabsf(d) < 0.002f) continue;          /* leave the noise floor alone */
        float target = y + c->amount * d;
        if (target < 0.0f) target = 0.0f;
        float g = y > 1e-6f ? target / y : 1.0f;  /* luminance only: the ratios stay */
        p[0] *= g; p[1] *= g; p[2] *= g;
    }
}

/* capture sharpening: an unsharp mask on the luminance over about a
 * pixel at full size (two box blurs of radius 1 approximate a small
 * gaussian), scaled with the image so a preview sharpens like the
 * export; 1.0 adds the difference once */
static void apply_sharpen(PjImage *image, float amount)
{
    if (amount <= 0.0f) return;
    float *blurred = scratch_frame(image->width, image->height);
    if (!blurred) return;
    memcpy(blurred, image->rgb, image->width * image->height * 3 * sizeof(float));
    double diag = sqrt((double)image->width * image->width + (double)image->height * image->height);
    unsigned radius = diag > 3000.0 ? (unsigned)lrint(diag / 3000.0) : 1;
    box_blur(blurred, image->width, image->height, radius);
    box_blur(blurred, image->width, image->height, radius);
    SharpenCtx ctx = {image, blurred, fminf(amount, 2.0f) * 0.8f};
    pj_parallel_rows(image->height, sharpen_band, &ctx);
    scratch_put(blurred);
}

/* The input as the camera will see it: denoised, lens-corrected,
 * straightened, trimmed. NULL options or all-zero fields hand back a
 * clone, so renders without them are untouched. */
static PjImage *prepare_input(const PjImage *input, const PjRenderOptions *o, PjError *error)
{
    PjImage *work = NULL;
    if (needs_resample(o)) {
        work = pj_image_new(input->width, input->height, error);
        if (!work) return NULL;
        work->scene_linear = input->scene_linear;
        double a = (double)o->rotate * 3.14159265358979323846 / 180.0;
        double hd = 0.5 * sqrt((double)input->width * (double)input->width + (double)input->height * (double)input->height);
        ResampleCtx rc = {input, work, 0.5 * (double)input->width, 0.5 * (double)input->height,
                          cos(a), sin(a), (double)o->distortion, (double)o->devignette, 1.0 / hd,
                          fmax(-1.0, fmin(1.0, (double)o->keystone_v)), fmax(-1.0, fmin(1.0, (double)o->keystone_h))};
        pj_parallel_rows(input->height, resample_band, &rc);
    }
    size_t tx, ty, tw, th;
    trim_rect(input->width, input->height, o, &tx, &ty, &tw, &th);
    const PjImage *src = work ? work : input;
    PjImage *result;
    if (tw != input->width || th != input->height) {
        PjGeometry t = {.crop_x = tx, .crop_y = ty, .crop_w = tw, .crop_h = th};
        result = crop_to(src, &t, error);
        if (result) result->scene_linear = input->scene_linear;
        pj_image_free(work);
    } else if (work) result = work;
    else result = clone_image(input, error);
    if (!result) return NULL;
    if (o) apply_chroma_denoise(result, o->denoise);
    if (o) apply_sharpen(result, o->sharpen);
    return result;
}

size_t pj_geometry_format(const PjGeometry *g, char *buf, size_t size)
{
    int n = snprintf(buf, size, "# geometry in=%zu,%zu crop=%zu,%zu,%zu,%zu place=%zu,%zu out=%zu,%zu"
                                " orig=%zu,%zu trim=%zu,%zu rot=%g\n",
                     g->in_w, g->in_h, g->crop_x, g->crop_y, g->crop_w, g->crop_h,
                     g->place_x, g->place_y, g->out_w, g->out_h,
                     g->orig_w ? g->orig_w : g->in_w, g->orig_h ? g->orig_h : g->in_h,
                     g->trim_x, g->trim_y, (double)g->rotate);
    return n < 0 ? 0 : (size_t)n;
}

static PjImage *crop_to(const PjImage *input, const PjGeometry *g, PjError *error)
{
    PjImage *crop = pj_image_new(g->crop_w, g->crop_h, error);
    if (!crop) return NULL;
    for (size_t y = 0; y < g->crop_h; ++y)
        memcpy(&crop->rgb[y * g->crop_w * 3],
               &input->rgb[((y + g->crop_y) * input->width + g->crop_x) * 3],
               g->crop_w * 3 * sizeof(float));
    return crop;
}

static PjImage *instant_frame(const PjImage *input, const PjGeometry *g, PjError *error)
{
    size_t left = g->place_x, top = g->place_y;
    PjImage *framed = pj_image_new(g->out_w, g->out_h, error);
    if (!framed) return NULL;
    size_t pixels = framed->width * framed->height;
    for (size_t i = 0; i < pixels; ++i) {
        framed->rgb[i * 3] = 0.91f;
        framed->rgb[i * 3 + 1] = 0.89f;
        framed->rgb[i * 3 + 2] = 0.84f;
    }
    for (size_t y = 0; y < input->height; ++y)
        memcpy(&framed->rgb[((y + top) * framed->width + left) * 3],
               &input->rgb[y * input->width * 3],
               input->width * 3 * sizeof(float));
    return framed;
}

/*
 * The lens (src/core/glass.c has the table and what each figure means).
 * Three passes over the frame:
 *
 *   1. the blur. A lens is sharper in the middle than at the edge, and
 *      blue and red focus a little wider than green, so every pixel and
 *      channel has its own gaussian. The frame is blurred in steps, each
 *      a level of known variance, and a pixel takes the two levels its
 *      own variance lies between, in the proportion that gives it that
 *      variance. The last level, blurred on to the size of the
 *      spherical-aberration halo, is the glow.
 *   2. the veil: a thumbnail of the frame, blurred across a quarter of
 *      it, and the frame's mean - the light that reaches everywhere.
 *   3. the geometry, with the light: each pixel looks up where the lens
 *      put it (distortion, and for red and blue their own magnification),
 *      gathers along the arc about the center when the lens smears that
 *      way (the swirl), and is dimmed by the falloff, cut by the image
 *      circle, tinted, and given its share of the veil.
 */
typedef struct {
    size_t w;
    const float *level;
    float *acc;
    double cx, cy, inv_hd;
    float sc[3], se[3];       /* sigma in pixels at the center and the edge, by channel */
    float v_prev, v_here, v_next;
    bool first, last;
} GlassBlurCtx;

static void glass_accumulate_band(size_t y0, size_t y1, void *vctx)
{
    GlassBlurCtx *c = vctx;
    size_t w = c->w;
    for (size_t y = y0; y < y1; ++y) {
        double dy = ((double)y + 0.5 - c->cy) * c->inv_hd;
        for (size_t x = 0; x < w; ++x) {
            double dx = ((double)x + 0.5 - c->cx) * c->inv_hd;
            float r2 = (float)(dx * dx + dy * dy);
            size_t i = (y * w + x) * 3;
            for (int ch = 0; ch < 3; ++ch) {
                float s = c->sc[ch] + (c->se[ch] - c->sc[ch]) * r2;
                float v = s * s, wgt;
                if (v <= c->v_here)
                    wgt = c->first ? 1.0f : (v - c->v_prev) / (c->v_here - c->v_prev);
                else
                    wgt = c->last ? 1.0f : 1.0f - (v - c->v_here) / (c->v_next - c->v_here);
                if (wgt <= 0.0f) { if (c->first) c->acc[i + ch] = 0.0f; continue; }
                if (c->first) c->acc[i + ch] = wgt * c->level[i + ch];
                else c->acc[i + ch] += wgt * c->level[i + ch];
            }
        }
    }
}

static void gaussian_blur_small(float *rgb, size_t w, size_t h, float sigma);

typedef struct { const float *src; float *dst; size_t w, h, sw, sh; unsigned f; } GlassScaleCtx;

static void glass_shrink_band(size_t y0, size_t y1, void *vctx)
{
    GlassScaleCtx *c = vctx;
    unsigned f = c->f;
    for (size_t y = y0; y < y1; ++y)
        for (size_t x = 0; x < c->sw; ++x) {
            size_t xa = x * f, xb = xa + f < c->w ? xa + f : c->w;
            size_t ya = y * f, yb = ya + f < c->h ? ya + f : c->h;
            float sum[3] = {0.0f, 0.0f, 0.0f};
            for (size_t yy = ya; yy < yb; ++yy) {
                const float *p = c->src + (yy * c->w + xa) * 3;
                for (size_t xx = xa; xx < xb; ++xx, p += 3) { sum[0] += p[0]; sum[1] += p[1]; sum[2] += p[2]; }
            }
            float inv = 1.0f / (float)((xb - xa) * (yb - ya));
            float *o = c->dst + (y * c->sw + x) * 3;
            o[0] = sum[0] * inv; o[1] = sum[1] * inv; o[2] = sum[2] * inv;
        }
}

static void glass_grow_band(size_t y0, size_t y1, void *vctx)
{
    GlassScaleCtx *c = vctx;
    float inv = 1.0f / (float)c->f;
    for (size_t y = y0; y < y1; ++y) {
        float sy = ((float)y + 0.5f) * inv - 0.5f;
        if (sy < 0.0f) sy = 0.0f;
        size_t ya = (size_t)sy;
        if (ya > c->sh - 1) ya = c->sh - 1;
        size_t yb = ya + 1 < c->sh ? ya + 1 : ya;
        float fy = sy - (float)ya;
        if (fy > 1.0f) fy = 1.0f;
        for (size_t x = 0; x < c->w; ++x) {
            float sx = ((float)x + 0.5f) * inv - 0.5f;
            if (sx < 0.0f) sx = 0.0f;
            size_t xa = (size_t)sx;
            if (xa > c->sw - 1) xa = c->sw - 1;
            size_t xb = xa + 1 < c->sw ? xa + 1 : xa;
            float fx = sx - (float)xa;
            if (fx > 1.0f) fx = 1.0f;
            const float *p00 = c->src + (ya * c->sw + xa) * 3, *p01 = c->src + (ya * c->sw + xb) * 3;
            const float *p10 = c->src + (yb * c->sw + xa) * 3, *p11 = c->src + (yb * c->sw + xb) * 3;
            float *o = c->dst + (y * c->w + x) * 3;
            for (int ch = 0; ch < 3; ++ch) {
                float top = p00[ch] + (p01[ch] - p00[ch]) * fx;
                float bot = p10[ch] + (p11[ch] - p10[ch]) * fx;
                o[ch] = top + (bot - top) * fy;
            }
        }
    }
}

/* A gaussian of any size, in place. Small ones are the exact kernel. A
 * wide one is made where it is cheap: the frame averaged down by 2, 4
 * or 8, blurred there, and brought back up. Averaging down and
 * interpolating up are blurs themselves (variances (f^2-1)/12 and f^2/6
 * in full-size pixels), and the kernel in between is narrowed by that
 * much, so the total is the sigma asked for. */
static void glass_blur(float *rgb, size_t w, size_t h, float sigma)
{
    if (sigma < 0.05f) return;
    unsigned f = sigma < 2.4f ? 1 : sigma < 6.0f ? 2 : sigma < 14.0f ? 4 : 8;
    while (f > 1 && (w / f < 8 || h / f < 8)) f /= 2;
    if (f == 1) {
        if (sigma <= 5.0f) { gaussian_blur_small(rgb, w, h, sigma); return; }
        unsigned radius = (unsigned)lrintf((sqrtf(4.0f * sigma * sigma + 1.0f) - 1.0f) * 0.5f);
        if (radius < 1) radius = 1;
        for (int pass = 0; pass < 3; ++pass) box_blur(rgb, w, h, radius);
        return;
    }
    size_t sw = (w + f - 1) / f, sh = (h + f - 1) / f;
    float *small = scratch_frame(w, h);
    if (!small) return;
    GlassScaleCtx c = {rgb, small, w, h, sw, sh, f};
    pj_parallel_rows(sh, glass_shrink_band, &c);
    float extra = ((float)(f * f) - 1.0f) / 12.0f + (float)(f * f) / 6.0f;
    float rest = sigma * sigma - extra;
    float inner = sqrtf(rest > 0.01f ? rest : 0.01f) / (float)f;
    if (inner <= 5.0f) gaussian_blur_small(small, sw, sh, inner);
    else {
        unsigned radius = (unsigned)lrintf((sqrtf(4.0f * inner * inner + 1.0f) - 1.0f) * 0.5f);
        for (int pass = 0; pass < 3; ++pass) box_blur(small, sw, sh, radius < 1 ? 1 : radius);
    }
    c.src = small;
    c.dst = rgb;
    pj_parallel_rows(h, glass_grow_band, &c);
    scratch_put(small);
}

typedef struct { size_t w; float *acc; const float *halo; float g[3]; } GlassGlowCtx;

static void glass_glow_band(size_t y0, size_t y1, void *vctx)
{
    GlassGlowCtx *c = vctx;
    for (size_t i = y0 * c->w; i < y1 * c->w; ++i)
        for (int ch = 0; ch < 3; ++ch)
            c->acc[i * 3 + ch] += (c->halo[i * 3 + ch] - c->acc[i * 3 + ch]) * c->g[ch];
}

#define GLASS_VEIL_MAX 64
typedef struct {
    PjImage *out;
    const float *src;
    double cx, cy, inv_hd;
    float k;                  /* distortion */
    float fa, fb;             /* falloff: stops = fa r^2 + fb r^4 */
    float circle;
    float smear;              /* tangential sigma in pixels at the corner */
    float ca[3];              /* magnification of each channel, less one */
    float tint[3];
    float veil;               /* share of the mean light */
    float mean[3];
    const float *thumb;       /* the blurred thumbnail */
    size_t tw, th;
} GlassMapCtx;

static inline void glass_sample(const float *src, size_t w, size_t h, double sx, double sy,
                                int ch0, int ch1, float weight, float *acc)
{
    if (sx < 0.0) sx = 0.0;
    if (sy < 0.0) sy = 0.0;
    if (sx > (double)(w - 1)) sx = (double)(w - 1);
    if (sy > (double)(h - 1)) sy = (double)(h - 1);
    size_t x0 = (size_t)sx, y0 = (size_t)sy;
    size_t x1 = x0 + 1 < w ? x0 + 1 : x0, y1 = y0 + 1 < h ? y0 + 1 : y0;
    float fx = (float)(sx - (double)x0), fy = (float)(sy - (double)y0);
    const float *p00 = src + (y0 * w + x0) * 3, *p01 = src + (y0 * w + x1) * 3;
    const float *p10 = src + (y1 * w + x0) * 3, *p11 = src + (y1 * w + x1) * 3;
    for (int ch = ch0; ch <= ch1; ++ch) {
        float top = p00[ch] + (p01[ch] - p00[ch]) * fx;
        float bot = p10[ch] + (p11[ch] - p10[ch]) * fx;
        acc[ch] += weight * (top + (bot - top) * fy);
    }
}

static void glass_map_band(size_t y0, size_t y1, void *vctx)
{
    GlassMapCtx *c = vctx;
    PjImage *out = c->out;
    size_t w = out->width, h = out->height;
    /* seven taps along the arc, three quarters of a sigma apart */
    static const float tap[4] = {1.0f, 0.7548f, 0.3247f, 0.0796f};
    const float tap_norm = 1.0f / (1.0f + 2.0f * (0.7548f + 0.3247f + 0.0796f));
    const float norm = 1.0f / (1.0f + c->veil);
    /* without color fringes the three channels share one lookup */
    const int groups = c->ca[0] == 0.0f && c->ca[2] == 0.0f ? 1 : 3;
    for (size_t y = y0; y < y1; ++y) {
        for (size_t x = 0; x < w; ++x) {
            double dx = (double)x + 0.5 - c->cx, dy = (double)y + 0.5 - c->cy;
            double rpx2 = dx * dx + dy * dy;
            double r2 = rpx2 * c->inv_hd * c->inv_hd;
            /* where the lens took this point from: barrel pulls the
             * corners in, so they come from further out - scaled so the
             * corner stays the corner and nothing is sampled off the frame */
            double s = c->k > 0.0f ? (1.0 + (double)c->k * r2) / (1.0 + (double)c->k)
                                   : 1.0 + (double)c->k * r2;
            float gain = exp2f(-(c->fa * (float)r2 + c->fb * (float)(r2 * r2)));
            if (c->circle > 0.0f) {
                /* the circle's edge: gone over a twelfth of the half-diagonal */
                float t = ((float)sqrt(r2) - (c->circle - 0.05f)) / 0.085f;
                t = t < 0.0f ? 0.0f : t > 1.0f ? 1.0f : t;
                gain *= 1.0f - t * t * (3.0f - 2.0f * t);
            }
            float sx = c->smear * (float)r2;
            bool arc = sx > 0.35f && rpx2 > 4.0;
            double ct = 1.0, st = 0.0;
            if (arc) { double th = 0.75 * (double)sx / sqrt(rpx2); ct = cos(th); st = sin(th); }
            float px[3] = {0.0f, 0.0f, 0.0f};
            for (int g = 0; g < groups; ++g) {
                int ch0 = groups == 1 ? 0 : g, ch1 = groups == 1 ? 2 : g;
                double m = s / (1.0 + (double)c->ca[ch0]);
                double bx = dx * m, by = dy * m;
                glass_sample(c->src, w, h, c->cx + bx - 0.5, c->cy + by - 0.5, ch0, ch1, 1.0f, px);
                if (!arc) continue;
                double ax = bx, ay = by, qx = bx, qy = by;
                for (int j = 1; j <= 3; ++j) {
                    double nx = ax * ct - ay * st, ny = ax * st + ay * ct;
                    ax = nx; ay = ny;
                    nx = qx * ct + qy * st; ny = -qx * st + qy * ct;
                    qx = nx; qy = ny;
                    glass_sample(c->src, w, h, c->cx + ax - 0.5, c->cy + ay - 0.5, ch0, ch1, tap[j], px);
                    glass_sample(c->src, w, h, c->cx + qx - 0.5, c->cy + qy - 0.5, ch0, ch1, tap[j], px);
                }
            }
            float veil[3] = {0.0f, 0.0f, 0.0f};
            if (c->veil > 0.0f) {
                double u = ((double)x + 0.5) / (double)w * (double)c->tw - 0.5;
                double v = ((double)y + 0.5) / (double)h * (double)c->th - 0.5;
                glass_sample(c->thumb, c->tw, c->th, u, v, 0, 2, 1.0f, veil);
            }
            float *o = out->rgb + (y * w + x) * 3;
            float k = gain * (arc ? tap_norm : 1.0f);
            for (int ch = 0; ch < 3; ++ch)
                o[ch] = (px[ch] * k * c->tint[ch] + c->veil * 0.5f * (c->mean[ch] + veil[ch])) * norm;
        }
    }
}

/* the lens's cast alone: what is left of it in a look reduced to color */
static void apply_glass_tint(PjImage *image, const PjGlassState *g, float strength)
{
    Ctx ctx = {.image = image, .f = {1.0f + (g->tint[0] - 1.0f) * strength,
                                     1.0f + (g->tint[1] - 1.0f) * strength,
                                     1.0f + (g->tint[2] - 1.0f) * strength}};
    if (ctx.f[0] == 1.0f && ctx.f[1] == 1.0f && ctx.f[2] == 1.0f) return;
    pj_parallel_rows(image->height, gain3_band, &ctx);
}

static bool glass_of(const PjRenderOptions *o, PjGlassState *g)
{
    return o && o->glass >= 1.0f && pj_glass_state((int)o->glass, o->aperture, g);
}

static void apply_glass(PjImage *image, const PjRenderOptions *options, float strength)
{
    PjGlassState g;
    if (strength <= 0.0f || !glass_of(options, &g)) return;
    size_t w = image->width, h = image->height;
    if (w < 8 || h < 8) return;
    double diag = sqrt((double)w * (double)w + (double)h * (double)h);
    double hd = 0.5 * diag;

    /* the veil first: it is made of the light that came in, not of the
     * picture the lens goes on to form */
    float *thumb = malloc(2 * GLASS_VEIL_MAX * GLASS_VEIL_MAX * 3 * sizeof(float));
    if (!thumb) return;
    float *tmp = thumb + GLASS_VEIL_MAX * GLASS_VEIL_MAX * 3, mean[3] = {0.0f, 0.0f, 0.0f};
    size_t tw = w >= h ? GLASS_VEIL_MAX : (size_t)lrint((double)GLASS_VEIL_MAX * (double)w / (double)h);
    size_t th = h >= w ? GLASS_VEIL_MAX : (size_t)lrint((double)GLASS_VEIL_MAX * (double)h / (double)w);
    if (tw < 2) tw = 2;
    if (th < 2) th = 2;
    float veil = g.veil * strength;
    if (veil > 0.0f) {
        for (size_t ty = 0; ty < th; ++ty)
            for (size_t tx = 0; tx < tw; ++tx) {
                size_t xa = tx * w / tw, xb = (tx + 1) * w / tw, ya = ty * h / th, yb = (ty + 1) * h / th;
                if (xb <= xa) xb = xa + 1;
                if (yb <= ya) yb = ya + 1;
                /* a sparse average is enough for light this diffuse */
                size_t stepx = (xb - xa) / 8 + 1, stepy = (yb - ya) / 8 + 1, count = 0;
                double sum[3] = {0.0, 0.0, 0.0};
                for (size_t yy = ya; yy < yb; yy += stepy)
                    for (size_t xx = xa; xx < xb; xx += stepx) {
                        const float *p = image->rgb + (yy * w + xx) * 3;
                        /* a specular far above white would light the whole frame */
                        for (int ch = 0; ch < 3; ++ch) sum[ch] += p[ch] < 0.0f ? 0.0f : p[ch] > 4.0f ? 4.0f : p[ch];
                        ++count;
                    }
                for (int ch = 0; ch < 3; ++ch) {
                    thumb[(ty * tw + tx) * 3 + ch] = (float)(sum[ch] / (double)count);
                    mean[ch] += thumb[(ty * tw + tx) * 3 + ch];
                }
            }
        for (int ch = 0; ch < 3; ++ch) mean[ch] /= (float)(tw * th);
        /* across a quarter of the frame */
        float sig = 0.25f * 0.5f * hypotf((float)tw, (float)th);
        int rad = (int)ceilf(2.5f * sig);
        for (int pass = 0; pass < 2; ++pass) {
            const float *src = pass ? tmp : thumb;
            float *dst = pass ? thumb : tmp;
            for (size_t ty = 0; ty < th; ++ty)
                for (size_t tx = 0; tx < tw; ++tx) {
                    float acc[3] = {0.0f, 0.0f, 0.0f}, tot = 0.0f;
                    for (int kk = -rad; kk <= rad; ++kk) {
                        long xx = (long)tx + (pass ? 0 : kk), yy = (long)ty + (pass ? kk : 0);
                        if (xx < 0) xx = 0;
                        if (yy < 0) yy = 0;
                        if (xx >= (long)tw) xx = (long)tw - 1;
                        if (yy >= (long)th) yy = (long)th - 1;
                        float wk = expf(-(float)(kk * kk) / (2.0f * sig * sig));
                        for (int ch = 0; ch < 3; ++ch) acc[ch] += wk * src[((size_t)yy * tw + (size_t)xx) * 3 + ch];
                        tot += wk;
                    }
                    for (int ch = 0; ch < 3; ++ch) dst[(ty * tw + tx) * 3 + ch] = acc[ch] / tot;
                }
        }
    }

    /* the blur, by channel: blue focuses widest, red between */
    float chan[3] = {1.0f + 0.5f * g.loca, 1.0f, 1.0f + g.loca};
    float root = sqrtf(strength);
    GlassBlurCtx b = {.w = w, .cx = 0.5 * (double)w, .cy = 0.5 * (double)h, .inv_hd = 1.0 / hd};
    float vmin = 1e30f, vmax = 0.0f;
    for (int ch = 0; ch < 3; ++ch) {
        b.sc[ch] = g.sigma_center * (float)diag * chan[ch] * root;
        b.se[ch] = g.sigma_edge * (float)diag * chan[ch] * root;
        if (b.se[ch] < b.sc[ch]) b.se[ch] = b.sc[ch];
        if (b.sc[ch] * b.sc[ch] < vmin) vmin = b.sc[ch] * b.sc[ch];
        if (b.se[ch] * b.se[ch] > vmax) vmax = b.se[ch] * b.se[ch];
    }
    float glow = g.glow * strength;
    float halo = g.glow_radius * (float)hd;              /* pixels */
    bool blur = vmax >= 0.04f, glows = glow > 0.002f && halo >= 0.3f;
    float *acc = scratch_frame(w, h);
    if (!acc) { free(thumb); return; }
    size_t samples = w * h * 3;
    if (blur || glows) {
        float *level = scratch_frame(w, h);
        if (!level) { scratch_put(acc); free(thumb); return; }
        memcpy(level, image->rgb, samples * sizeof *level);
        float var[8];
        int levels = 1;
        var[0] = 0.0f;
        if (blur) {
            float v1 = vmin < 0.09f ? 0.09f : vmin;
            if (v1 > vmax) v1 = vmax;
            /* a level about every two and a half sigmas: between them a
             * pixel is a sharper core inside a wider skirt, which is how
             * a lens's own spot looks */
            int steps = vmax / v1 < 1.2f ? 1 : 1 + (int)ceilf(logf(vmax / v1) / logf(6.0f));
            if (steps > 6) steps = 6;
            for (int i2 = 1; i2 <= steps; ++i2)
                var[levels++] = steps == 1 ? vmax : v1 * powf(vmax / v1, (float)(i2 - 1) / (float)(steps - 1));
        }
        b.level = level;
        b.acc = acc;
        for (int i2 = 0; i2 < levels; ++i2) {
            b.first = i2 == 0;
            b.last = i2 == levels - 1;
            b.v_prev = i2 ? var[i2 - 1] : 0.0f;
            b.v_here = var[i2];
            b.v_next = b.last ? var[i2] : var[i2 + 1];
            pj_parallel_rows(h, glass_accumulate_band, &b);
            if (!b.last) glass_blur(level, w, h, sqrtf(var[i2 + 1] - var[i2]));
        }
        if (glows) {
            float have = var[levels - 1];
            if (halo * halo > have) glass_blur(level, w, h, sqrtf(halo * halo - have));
            GlassGlowCtx gc = {w, acc, level, {glow * (1.0f + 0.3f * g.loca), glow, glow * (1.0f + 0.6f * g.loca)}};
            for (int ch = 0; ch < 3; ++ch) if (gc.g[ch] > 0.9f) gc.g[ch] = 0.9f;
            pj_parallel_rows(h, glass_glow_band, &gc);
        }
        scratch_put(level);
    } else memcpy(acc, image->rgb, samples * sizeof *acc);
    stage_mark("lens blur");

    /* the falloff's shape from its two measured points */
    float corner = g.falloff * strength, mid = g.falloff_mid * strength;
    float fb = (4.0f * corner - 16.0f * mid) / 3.0f;
    if (fb < -0.5f * corner) fb = -0.5f * corner;         /* never brightening outward */
    GlassMapCtx m = {.out = image, .src = acc, .cx = 0.5 * (double)w, .cy = 0.5 * (double)h, .inv_hd = 1.0 / hd,
                     .k = g.distortion * strength, .fa = corner - fb, .fb = fb,
                     .circle = strength >= 0.999f ? g.circle : 0.0f,
                     .smear = sqrtf(g.swirl * g.swirl - 1.0f) * g.sigma_edge * (float)diag * root,
                     .ca = {g.ca_red * strength, 0.0f, g.ca_blue * strength},
                     .veil = veil, .mean = {mean[0], mean[1], mean[2]}, .thumb = thumb, .tw = tw, .th = th};
    for (int ch = 0; ch < 3; ++ch) m.tint[ch] = 1.0f + (g.tint[ch] - 1.0f) * strength;
    pj_parallel_rows(h, glass_map_band, &m);
    scratch_put(acc);
    free(thumb);
    stage_mark("lens");
}

PjImage *pj_render(const PjImage *input, const char *preset_name,
                   const PjRenderOptions *options, PjError *error)
{
    if (!input || !input->rgb) {
        pj_set_error(error, "no input image");
        return NULL;
    }
    const PjPreset *preset = pj_find_preset(preset_name);
    if (!preset) {
        pj_set_error(error, "unknown preset '%s'", preset_name ? preset_name : "");
        return NULL;
    }
    pj_srgb_tables_init();
    float strength = options ? options->strength : 1.0f;
    uint64_t seed = options ? options->seed : UINT64_C(0x504f4c414a554943);
    const PjLut3D *lut = options ? options->color_lut : NULL;
    strength = clamp01(strength);
    const bool co = options && options->color_only;

    stage_mark(NULL);
    PjImage *prepared = prepare_input(input, options, error);
    if (!prepared) return NULL;
    PjImage *image;
    PjGeometry geom;
    preset_geometry(preset, prepared->width, prepared->height,
                    co ? PJ_CROP_FULL : options ? options->crop : PJ_CROP_CAMERA, &geom);
    if (geom.crop_w == prepared->width && geom.crop_h == prepared->height)
        image = prepared;
    else {
        image = crop_to(prepared, &geom, error);
        pj_image_free(prepared);
    }
    if (!image) return NULL;
    image->scene_linear = input->scene_linear;   /* crops start fresh */
    stage_mark("prepare");

    bool temporal = options && options->temporal;
    int64_t frame = options ? options->frame : 0;
    if (temporal) {
        float motion = options && options->motion_scale > 0.0f
                     ? options->motion_scale : 1.0f;
        apply_gate_weave(image, preset->weave * strength * motion,
                         preset->weave_period, seed, frame);
        apply_flicker(image, preset->flicker_ev * strength * motion,
                      seed, frame);
    }
    if (options) {
        /* the light: white balance and the filter on the lens */
        apply_white_balance(image, options);
        apply_grad_nd(image, options->grad, options->grad_angle, options->grad_pos);
        apply_radial(image, options->radial, options->radial_x, options->radial_y, options->radial_size);
    }
    {
        float ev = options ? options->ev : 0.0f;
        if (image->scene_linear) ev += 1.0f;   /* raw opens a stop up */
        apply_exposure(image, ev);
    }
    apply_tone_eq(image, options);
    if (options) apply_scene_tone(image, options->black, options->shadows, options->contrast);
    stage_mark("crop+clone+exposure");
    apply_contrast_filter(image,
                          options ? options->contrast_filter : NULL,
                          strength);
    if (!co) apply_direct_flash(image, preset, strength);
    stage_mark("filter+flash");
    /* a named lens takes the place of the camera's own: its softness and
     * its vignette go, the format's resolving power stays */
    PjGlassState glass;
    const bool lens = glass_of(options, &glass);
    if (lens && !co) apply_glass(image, options, strength);
    else if (lens) apply_glass_tint(image, &glass, strength);
    if (!co) {
        if (!lens) apply_softness(image, preset->softness * strength);
        if (strength >= 0.999f) apply_resolution(image, preset->resolve);
        else if (strength > 0.0f && preset->resolve > 0.0f) apply_resolution(image, preset->resolve / strength);
    }
    stage_mark("softness");
    if (!co && !lens) apply_vignette(image, preset->vignette * strength);
    stage_mark("vignette");
    if (!co) {
        float h = options ? options->halation : 0.0f;
        float scale = h == 0.0f ? 1.0f : (h < 0.0f ? 0.0f : h);
        apply_halation(image, preset->halation * strength * scale,
                       preset->halation_radius);
    }
    stage_mark("halation");
    if (image->scene_linear) apply_scene_shoulder_at(image, options ? options->highlights : 0.0f);
    apply_input_balance(image, preset, strength);
    stage_mark("shoulder+balance");
    if (lut)
        apply_color_lut(image, lut, strength);
    else {
        apply_builtin_tone(image, preset, strength);
        apply_builtin_color(image, preset, strength);
    }
    apply_projection(image, preset, strength);
    stage_mark(lut ? "film LUT" : "tone+color");
    {
        const char *process = options ? options->film_process : NULL;
        bool mono = preset->monochrome ||
                    (process && !strcmp(process, "bw"));
        bool silver = options && options->grain_model &&
                      !strcmp(options->grain_model, "silver");
        float push = options ? push_effective(options->push) : 0.0f;
        bool cross = options ? options->cross_process : false;
        float edge = options && !co ? options->edge * strength : 0.0f;
        if (preset->instant_frame) { push = 0.0f; cross = false; edge = 0.0f; }
        if (mono) cross = false;   /* crossed color curves mean nothing on B&W */
        uint64_t grain_seed = temporal
            ? seed ^ ((uint64_t)frame * UINT64_C(0x9E3779B97F4A7C15))
            : seed;
        float film_amount = 1.0f, film_scale = 1.0f;
        film_grain_character(options ? options->film_stem : NULL,
                             preset->default_film, process,
                             &film_amount, &film_scale);

        /* a format that states its resolving power sizes its grain to
         * the frame as well (grain_scale is then in pixels of a 6000-wide
         * frame), so a still and a 720-line movie frame carry the same
         * grain relative to the picture */
        if (preset->resolve > 0.0f) {
            float longest = (float)(image->width > image->height ? image->width : image->height);
            film_scale *= longest / 6000.0f;
        }
        /* the photographer's own say over the grain, on top of camera,
         * film and development: how much and how coarse (1 and 1 unset) */
        float user_amount = options ? 1.0f + options->grain_amount : 1.0f;
        float user_size = options ? 1.0f + options->grain_size : 1.0f;
        if (user_amount < 0.0f) user_amount = 0.0f;
        if (user_size < 0.25f) user_size = 0.25f;
        if (user_size != 1.0f && user_amount > 0.0f) {
            /* size alone: smoothing the noise over more pixels lowers its
             * deviation, so the amount is raised to hold the RMS where
             * the camera had it - coarser, not also weaker */
            float base = preset->grain_scale * film_scale;
            float r0 = classic_grain_rms(base, 0.0f);
            float r1 = classic_grain_rms(base * user_size, 0.0f);
            if (r1 > 0.0f) user_amount *= r0 / r1;
        }
        film_amount *= user_amount;
        film_scale *= user_size;
        /* the film is developed: edge effects, then (silver) its grain */
        apply_edge_effects(image, edge, mono);
        stage_mark("edge");
        if (silver && !co) {
            /* develop's contrast gain already amplifies grain formed
             * before it, so push adds less here than in classic */
            float silver_gain = 1.0f + 0.30f * fmaxf(0.0f, push)
                                     + 0.15f * fminf(0.0f, push);
            apply_silver_grain(image,
                               preset->grain * strength * silver_gain *
                                   film_amount,
                               preset->grain_scale * film_scale,
                               preset->grain_midtone_bias,
                               preset->grain_chroma, mono, push, grain_seed);
        }
        stage_mark("silver grain");
        /* optional print/scan stock, chained after the film transform */
        if (options && options->print_lut)
            apply_color_lut(image, options->print_lut, strength);
        apply_develop(image, push, cross);
        float age = preset->fade * strength + (options ? options->age : 0.0f);
        apply_age(image, age, process);
        stage_mark("print+develop+age");
        if (!silver && !co) {
            /* pushed development coarsens grain; pulling calms it */
            float grain_gain = 1.0f + 0.45f * fmaxf(0.0f, push)
                                    + 0.15f * fminf(0.0f, push);
            apply_grain(image,
                        preset->grain * strength * grain_gain * film_amount,
                        preset->grain_scale * film_scale,
                        preset->grain_midtone_bias,
                        preset->grain_chroma, grain_seed);
        }
    }

    stage_mark("classic grain");
    if (preset->instant_frame && !co) {
        PjImage *framed = instant_frame(image, &geom, error);
        pj_image_free(image);
        return framed;
    }
    return image;
}

/* a look reduced to what it does to a color: nothing that depends on
 * where a pixel is or on its neighbors */
static PjRenderOptions color_only_options(const PjRenderOptions *options)
{
    PjRenderOptions o = {.seed = 1, .strength = 1.0f};
    if (options) o = *options;
    o.color_only = true;
    o.temporal = false;
    o.crop = PJ_CROP_FULL;
    o.grad = 0.0f; o.radial = 0.0f; o.denoise = 0.0f; o.sharpen = 0.0f;
    o.distortion = 0.0f; o.devignette = 0.0f; o.rotate = 0.0f;
    o.keystone_v = o.keystone_h = 0.0f;
    o.trim_x = o.trim_y = o.trim_w = o.trim_h = 0.0f;
    o.edge = 0.0f;
    return o;
}

bool pj_tone_curve(const char *preset, const PjRenderOptions *options, bool scene_linear,
                   int n, float x_lo, float x_hi, float *ref, float *live,
                   float handles[PJ_TONE_BANDS][2], float *limit, PjError *error)
{
    if (n < 2 || n > 4096 || !(x_hi > x_lo) || !ref || !live) {
        pj_set_error(error, "tone curve: 2..4096 points over a rising range");
        return false;
    }
    PjRenderOptions with = color_only_options(options);
    PjRenderOptions rest = with;
    rest.ev = 0.0f; rest.black = 0.0f; rest.shadows = 0.0f; rest.contrast = 0.0f; rest.highlights = 0.0f;
    for (int i = 0; i < PJ_TONE_BANDS; ++i) rest.tone_gain[i] = 0.0f;
    ToneEq eq;
    bool bands = tone_eq_resolve(&with, &eq);
    if (limit) *limit = bands ? eq.limit : 1.0f;
    /* where each band sits on the file's own scale: its center is counted
     * after exposure, and a raw file opens a stop up before that */
    float shift = scene_gray_shift(&with, scene_linear);
    if (!isfinite(shift)) { pj_set_error(error, "tone curve: the exposure is not a number"); return false; }
    float hx[PJ_TONE_BANDS];
    for (int i = 0; i < PJ_TONE_BANDS; ++i)
        hx[i] = tone_rest_at[i] + with.tone_at[i] - shift;
    size_t total = (size_t)n + PJ_TONE_BANDS;
    pj_srgb_tables_init();
    for (int pass = 0; pass < 2; ++pass) {
        PjImage *ramp = pj_image_new(total, 1, error);
        if (!ramp) return false;
        ramp->scene_linear = scene_linear;
        for (size_t k = 0; k < total; ++k) {
            float x = k < (size_t)n ? x_lo + (x_hi - x_lo) * (float)k / (float)(n - 1) : hx[k - (size_t)n];
            float v = 0.18f * exp2f(x);
            ramp->rgb[k * 3] = ramp->rgb[k * 3 + 1] = ramp->rgb[k * 3 + 2] = v;
        }
        PjImage *out = pj_render(ramp, preset, pass == 0 ? &rest : &with, error);
        pj_image_free(ramp);
        if (!out) return false;
        if (out->width != total || out->height != 1) {
            pj_image_free(out);
            pj_set_error(error, "the look changed the ramp's shape");
            return false;
        }
        float *dst = pass == 0 ? ref : live;
        for (size_t k = 0; k < total; ++k) {
            const float *p = out->rgb + k * 3;
            float y = pj_srgb_encode(clamp01(0.2126f * p[0] + 0.7152f * p[1] + 0.0722f * p[2]));
            if (k < (size_t)n) dst[k] = y;
            else if (pass == 1 && handles) {
                handles[k - (size_t)n][0] = hx[k - (size_t)n];
                handles[k - (size_t)n][1] = y;
            }
        }
        pj_image_free(out);
    }
    return true;
}

size_t pj_tone_curve_json(const char *preset, const PjRenderOptions *options, bool scene_linear,
                          char *out, size_t size, PjError *error)
{
    enum { N = 97 };
    const float x0 = -9.0f, x1 = 2.5f;
    float ref[N], live[N], handles[PJ_TONE_BANDS][2], limit = 1.0f;
    if (!pj_tone_curve(preset, options, scene_linear, N, x0, x1, ref, live, handles, &limit, error))
        return 0;
    size_t at = 0;
    #define PUT(...) do { int k_ = snprintf(out + at, at < size ? size - at : 0, __VA_ARGS__); \
                          if (k_ < 0 || at + (size_t)k_ >= size) { pj_set_error(error, "tone curve: buffer too small"); return 0; } \
                          at += (size_t)k_; } while (0)
    PUT("{\"x0\":%g,\"x1\":%g,\"n\":%d,\"ref\":[", (double)x0, (double)x1, N);
    for (int i = 0; i < N; ++i) PUT("%s%.4f", i ? "," : "", (double)ref[i]);
    PUT("],\"live\":[");
    for (int i = 0; i < N; ++i) PUT("%s%.4f", i ? "," : "", (double)live[i]);
    PUT("],\"handles\":[");
    for (int i = 0; i < PJ_TONE_BANDS; ++i)
        PUT("%s[%.4f,%.4f]", i ? "," : "", (double)handles[i][0], (double)handles[i][1]);
    PjRenderOptions none = {0};
    PUT("],\"limit\":%.4f,\"shift\":%.4f}",
        (double)limit, (double)scene_gray_shift(options ? options : &none, scene_linear));
    #undef PUT
    return at;
}

bool pj_look_cube(const char *preset, const PjRenderOptions *options, int n, float *out, PjError *error)
{
    if (n < 2 || n > 129 || !out) { pj_set_error(error, "cube size must be 2..129"); return false; }
    PjRenderOptions o = color_only_options(options);
    /* the lattice as an image: n*n wide (green by blue), n... laid out so
     * that index = r + n*(g + n*b) reads straight across */
    size_t nn = (size_t)n;
    PjImage *lattice = pj_image_new(nn * nn, nn, error);
    if (!lattice) return false;
    pj_srgb_tables_init();
    for (size_t b = 0; b < nn; ++b)
        for (size_t g = 0; g < nn; ++g)
            for (size_t r = 0; r < nn; ++r) {
                float *p = lattice->rgb + ((b * nn + g) * nn + r) * 3;
                p[0] = pj_srgb_decode((float)r / (float)(n - 1));
                p[1] = pj_srgb_decode((float)g / (float)(n - 1));
                p[2] = pj_srgb_decode((float)b / (float)(n - 1));
            }
    PjImage *graded = pj_render(lattice, preset, &o, error);
    pj_image_free(lattice);
    if (!graded) return false;
    bool ok = graded->width == nn * nn && graded->height == nn;
    if (ok)
        for (size_t i = 0; i < nn * nn * nn * 3; ++i)
            out[i] = pj_srgb_encode(clamp01(graded->rgb[i]));
    else pj_set_error(error, "the look changed the lattice's shape");
    pj_image_free(graded);
    return ok;
}
