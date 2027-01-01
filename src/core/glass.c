/* glass.c - real lenses: what a known lens does to the picture it forms,
 * at the aperture it is set to.
 *
 * lensdb.c holds profiles for taking a lens's faults OUT of a raw file.
 * This is the other direction: a table of lenses whose character is
 * wanted - a Rokkor wide open, a Helios, a TV lens on a sensor four
 * times the size it was made for, a projector's Petzval - and the model
 * that puts each one's faults IN. The stage itself is apply_glass() in
 * pipeline.c; here are the numbers and how they move with the aperture.
 *
 * What a lens is described by, and where each figure comes from
 * (docs/PRESET_SOURCES.md has the table lens by lens):
 *
 *   distortion  corner displacement as a fraction of the half-diagonal,
 *               positive barrel. From the Lensfun database's measured
 *               calibrations, reduced to one number the way a test chart
 *               states it (the bend of a line along the long edge).
 *   falloff     stops lost at the corner and at half field, at several
 *               apertures: Lensfun's measured vignetting where a
 *               full-frame calibration exists. Two numbers a point, so
 *               the shape is right as well as the depth: wide open the
 *               loss spreads across the frame, a stop down it retreats
 *               to the corners.
 *   resolution  lines per millimetre in the center and at the edge, wide
 *               open and at the best aperture. The Soviet lenses state
 *               theirs in the factory specification; for the others it
 *               is what published tests of the design describe. A lens
 *               resolving R lines/mm is taken as a gaussian that has
 *               fallen to a tenth of its contrast at R, sigma 0.34/R mm;
 *               diffraction (0.42 x wavelength x f-number) adds in
 *               quadrature, so f/16 softens again.
 *   glow        the share of the light in the halo of spherical
 *               aberration wide open, and the halo's size. Falls with
 *               the cube of the aperture: a stop down, a third is left.
 *   swirl       tangential against radial blur at the edge, wide open:
 *               astigmatism and field curvature, what turns a Helios's
 *               or a Petzval's surroundings around the center.
 *   lateral     red and blue magnification against green (Lensfun).
 *   axial       how much wider blue (and, half as much, red) focus than
 *               green wide open: the purple and green edges.
 *   veil        veiling glare: the light that arrives everywhere after
 *               two reflections inside the lens. From the construction:
 *               every pair of air-glass surfaces passes on R^2, R being
 *               4.5% of the light for bare glass, 1.4% single-coated,
 *               0.4% multi-coated, on top of what the barrel scatters
 *               (4%, 1.5%, 0.5%).
 *   tint        what the glass does to the color of the light.
 *   circle      where the image circle ends, in half-diagonals (0: the
 *               lens covers the frame).
 *
 * A lens is described on the format it is used on (its own, or for a TV
 * or projection lens the larger one people put it on), and the picture
 * is taken to be that whole frame. There is no depth in a photograph
 * already taken, so depth of field and the shape of out-of-focus
 * highlights are not here: only what a lens does to a flat subject.
 *
 * Grades: A - measured calibration and maker's resolution; B - measured
 * in part, the rest from tests of the design; C - from published
 * descriptions and the optical design, no bench data found.
 */
#include "polajuice.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

typedef struct { float n, corner, mid; } GlassFalloff;

typedef struct {
    PjGlassInfo info;
    float distortion;
    GlassFalloff falloff[6];
    float res_open_c, res_open_e, res_best_c, res_best_e, n_best;
    float glow, glow_radius;
    float swirl;
    float ca_red, ca_blue;
    float loca;
    float veil;
    float tint[3];
    float circle;
} Glass;

#define FF 43.27f      /* 36 x 24 mm */
#define APSC 28.4f     /* 23.6 x 15.7 mm */
#define MFT 21.6f      /* 17.3 x 13 mm */
#define SIX 79.2f      /* 56 x 56 mm */

static const Glass glasses[] = {
    /* ---- SLR normals and their kin ---- */
    {{"rokkor-50", "Minolta MD Rokkor 50mm f/1.7", "slr", "double Gauss, 6 elements in 5 groups", "multi-coated",
      "the standard lens of the XD and X-700 years: soft glow and dark corners wide open, clean by f/4",
      "distortion, falloff and color fringes from the Minolta AF 50mm f/1.7 of the same formula (Lensfun, APS-C; "
      "LensTip -0.30%), carried to the full frame; resolution as tests of the design describe it",
      50.0f, 1.7f, 16.0f, FF, 6, 5, 'B'},
     0.010f, {{1.7f, 1.80f, 0.45f}, {2.8f, 0.80f, 0.08f}, {4.0f, 0.40f, 0.07f}, {8.0f, 0.35f, 0.07f}},
     48.0f, 30.0f, 70.0f, 52.0f, 5.6f, 0.10f, 0.0018f, 1.25f, 7.0e-5f, -1.5e-4f, 0.35f, 0.006f,
     {1.0f, 0.995f, 0.975f}, 0.0f},
    {{"helios-44", "Helios-44-2 58mm f/2", "slr", "double Gauss after the Zeiss Biotar, 6 elements in 4 groups", "single-coated",
      "the Soviet kit lens that swirls: sharp low-contrast center, edges turning about it, warm and flary",
      "distortion, falloff and color fringes measured on the full frame (Lensfun); 38/20 lines/mm from the "
      "factory specification; field curvature and axial color as OpticalLimits found them",
      58.0f, 2.0f, 16.0f, FF, 6, 4, 'A'},
     -0.0045f, {{2.0f, 1.67f, 0.49f}, {2.8f, 0.85f, 0.08f}, {4.0f, 0.46f, 0.08f}, {8.0f, 0.43f, 0.08f}},
     38.0f, 20.0f, 55.0f, 38.0f, 8.0f, 0.16f, 0.0022f, 1.8f, 7.0e-5f, -1.7e-4f, 0.6f, 0.020f,
     {1.0f, 0.99f, 0.955f}, 0.0f},
    {{"helios-40", "Helios-40-2 85mm f/1.5", "slr", "double Gauss after the Biotar 75mm f/1.5, 6 elements in 4 groups", "single-coated",
      "the heavy portrait Helios: a glowing f/1.5 and the strongest swirl of any lens made for 35 mm",
      "distortion, falloff and color fringes measured on the full frame (Lensfun); 32/16 lines/mm from "
      "Fotokinotehnika (1981)",
      85.0f, 1.5f, 22.0f, FF, 6, 4, 'A'},
     0.0016f, {{1.5f, 1.69f, 0.46f}, {2.0f, 1.03f, 0.07f}, {2.8f, 0.46f, 0.03f}, {4.0f, 0.25f, 0.05f}, {5.6f, 0.20f, 0.06f}},
     32.0f, 16.0f, 50.0f, 34.0f, 8.0f, 0.26f, 0.0030f, 2.0f, 3.0e-6f, 1.0e-6f, 0.6f, 0.022f,
     {1.0f, 0.99f, 0.955f}, 0.0f},
    {{"takumar-50", "Super-Takumar 50mm f/1.4 (yellowed)", "slr", "double Gauss, 7 elements in 6 groups, one of thorium glass", "single-coated",
      "the radioactive Takumar as it is found today: its thorium element browned, so a yellow cast over a soft f/1.4",
      "distortion and color fringes of the Super-Takumar, falloff of the SMC Takumar of the same optics, both "
      "measured on the full frame (Lensfun); the cast is that of a yellowed copy, which sunlight clears",
      50.0f, 1.4f, 16.0f, FF, 7, 6, 'B'},
     0.0179f, {{1.4f, 2.28f, 0.57f}, {2.0f, 1.47f, 0.09f}, {2.8f, 0.88f, 0.06f}, {4.0f, 0.35f, 0.08f}},
     40.0f, 22.0f, 68.0f, 48.0f, 5.6f, 0.18f, 0.0025f, 1.3f, 1.5e-4f, -1.1e-4f, 0.5f, 0.028f,
     {1.0f, 0.93f, 0.70f}, 0.0f},
    {{"nikkor-50", "Nikkor 50mm f/1.4 AI-S", "slr", "double Gauss, 7 elements in 6 groups", "multi-coated",
      "the fast Nikon normal: two and a half stops down in the corners at f/1.4, nearly even by f/4",
      "distortion, falloff and color fringes measured on the full frame (Lensfun); resolution as tests of the "
      "design describe it",
      50.0f, 1.4f, 16.0f, FF, 7, 6, 'B'},
     0.0147f, {{1.4f, 2.47f, 0.61f}, {2.0f, 1.51f, 0.09f}, {2.8f, 0.76f, 0.09f}, {4.0f, 0.32f, 0.09f}},
     42.0f, 24.0f, 72.0f, 52.0f, 5.6f, 0.16f, 0.0022f, 1.25f, 6.9e-5f, -1.8e-5f, 0.45f, 0.007f,
     {1.0f, 1.0f, 1.0f}, 0.0f},
    {{"canon-fd-50", "Canon FD 50mm f/1.4 S.S.C.", "slr", "double Gauss, 7 elements in 6 groups", "multi-coated",
      "Canon's standard of the F-1 years: much like the Nikkor, its corners slower to open up",
      "distortion, falloff and color fringes measured on the full frame (Lensfun); resolution as tests of the "
      "design describe it",
      50.0f, 1.4f, 16.0f, FF, 7, 6, 'B'},
     0.0138f, {{1.4f, 2.54f, 0.58f}, {2.0f, 1.52f, 0.06f}, {2.8f, 0.94f, 0.04f}, {4.0f, 0.63f, 0.06f}, {5.6f, 0.39f, 0.06f}},
     44.0f, 25.0f, 72.0f, 52.0f, 5.6f, 0.15f, 0.0022f, 1.25f, 2.0e-5f, 1.9e-4f, 0.45f, 0.007f,
     {1.0f, 1.0f, 1.0f}, 0.0f},
    /* ---- four elements, three elements ---- */
    {{"tessar-50", "Carl Zeiss Jena Tessar 50mm f/2.8", "slr", "Tessar, 4 elements in 3 groups", "single-coated",
      "the eagle eye: crisp in the middle at any aperture, its edges arriving only by f/8",
      "distortion and color fringes measured on the full frame (Lensfun); falloff after the Industar-61 of the "
      "same design and speed; resolution as tests of the design describe it",
      50.0f, 2.8f, 22.0f, FF, 4, 3, 'B'},
     0.0086f, {{2.8f, 1.40f, 0.36f}, {4.0f, 0.75f, 0.14f}, {5.6f, 0.55f, 0.14f}},
     45.0f, 22.0f, 65.0f, 42.0f, 8.0f, 0.05f, 0.0015f, 1.35f, 7.0e-5f, -5.0e-5f, 0.15f, 0.018f,
     {1.0f, 0.995f, 0.97f}, 0.0f},
    {{"industar-50", "Industar-50-2 50mm f/3.5", "slr", "Tessar type, 4 elements in 3 groups", "single-coated",
      "the Zenit's pancake: slow, sharp in the center, two stops down at the corners wide open",
      "distortion, falloff and color fringes measured on the full frame (Lensfun); 57/26 lines/mm from "
      "Fotokinotehnika (1981)",
      50.0f, 3.5f, 16.0f, FF, 4, 3, 'A'},
     0.0128f, {{3.5f, 1.96f, 0.54f}, {4.0f, 1.67f, 0.34f}, {5.6f, 0.99f, 0.13f}, {8.0f, 0.72f, 0.13f}},
     57.0f, 26.0f, 62.0f, 36.0f, 8.0f, 0.03f, 0.0015f, 1.3f, -3.7e-5f, 4.0e-5f, 0.1f, 0.018f,
     {1.0f, 0.99f, 0.96f}, 0.0f},
    {{"industar-61", "Industar-61 L/Z 50mm f/2.8", "slr", "Tessar type with lanthanum glass, 4 elements in 3 groups", "multi-coated",
      "the lanthanum Tessar that focuses to 30 cm: even sharpness, a clear barrel curve to its lines",
      "distortion, falloff and color fringes measured on the full frame (Lensfun); 42/30 lines/mm from the "
      "factory specification",
      50.0f, 2.8f, 16.0f, FF, 4, 3, 'A'},
     0.0284f, {{2.8f, 1.31f, 0.36f}, {4.0f, 0.70f, 0.14f}, {5.6f, 0.56f, 0.15f}},
     42.0f, 30.0f, 60.0f, 42.0f, 8.0f, 0.04f, 0.0015f, 1.2f, 2.2e-5f, -4.9e-5f, 0.12f, 0.006f,
     {1.0f, 1.0f, 0.98f}, 0.0f},
    {{"domiplan", "Meyer-Optik Domiplan 50mm f/2.8", "slr", "Cooke triplet, 3 elements in 3 groups", "single-coated",
      "three elements and no more: a sharp middle, soft glowing corners at f/2.8, respectable by f/8",
      "distortion and color fringes measured on the full frame (Lensfun); the rest from reviews of this lens "
      "and of triplets of its speed",
      50.0f, 2.8f, 22.0f, FF, 3, 3, 'B'},
     -0.0031f, {{2.8f, 1.50f, 0.40f}, {4.0f, 0.80f, 0.15f}, {8.0f, 0.50f, 0.12f}},
     38.0f, 15.0f, 60.0f, 35.0f, 8.0f, 0.10f, 0.0020f, 1.5f, 7.0e-5f, -1.3e-4f, 0.3f, 0.018f,
     {1.0f, 0.995f, 0.97f}, 0.0f},
    /* ---- wide ---- */
    {{"mir-1", "Mir-1B 37mm f/2.8", "slr", "retrofocus after the Zeiss Flektogon, 6 elements in 5 groups", "single-coated",
      "the Grand Prix wide angle of Brussels 1958: dark corners that never quite clear, colored edges",
      "distortion, falloff and color fringes measured on the full frame (Lensfun); 55/35 lines/mm from "
      "Fotokinotehnika (1981)",
      37.0f, 2.8f, 16.0f, FF, 6, 5, 'A'},
     0.0164f, {{2.8f, 2.28f, 0.58f}, {4.0f, 1.36f, 0.20f}, {5.6f, 1.17f, 0.21f}, {8.0f, 0.96f, 0.23f}},
     55.0f, 35.0f, 62.0f, 42.0f, 8.0f, 0.06f, 0.0018f, 1.3f, 7.2e-4f, -3.9e-4f, 0.2f, 0.024f,
     {1.0f, 0.99f, 0.955f}, 0.0f},
    /* ---- rangefinder lenses ---- */
    {{"summicron-50", "Leica Summicron-M 50mm f/2", "rangefinder", "double Gauss, 6 elements in 4 groups", "multi-coated",
      "the reference: what a well-corrected lens still does - a little falloff, almost nothing else",
      "distortion and color fringes measured on the full frame (Lensfun); falloff and resolution typical of "
      "the design",
      50.0f, 2.0f, 16.0f, FF, 6, 4, 'B'},
     0.0023f, {{2.0f, 1.80f, 0.45f}, {2.8f, 0.80f, 0.10f}, {5.6f, 0.50f, 0.10f}},
     60.0f, 38.0f, 80.0f, 60.0f, 5.6f, 0.05f, 0.0015f, 1.15f, -1.0e-5f, -1.3e-4f, 0.2f, 0.0055f,
     {1.0f, 1.0f, 1.0f}, 0.0f},
    {{"jupiter-8", "Jupiter-8 50mm f/2", "rangefinder", "Sonnar, 6 elements in 3 groups", "single-coated",
      "the Soviet Sonnar: few surfaces, so little flare for its age; gentle, warm, soft at the edges",
      "30/14 lines/mm from Fotokinotehnika (1981); the rest from the Sonnar design and reviews",
      50.0f, 2.0f, 22.0f, FF, 6, 3, 'B'},
     0.008f, {{2.0f, 1.50f, 0.45f}, {2.8f, 0.90f, 0.12f}, {4.0f, 0.50f, 0.10f}, {8.0f, 0.40f, 0.10f}},
     30.0f, 14.0f, 50.0f, 32.0f, 8.0f, 0.18f, 0.0028f, 1.3f, 1.0e-4f, -1.0e-4f, 0.5f, 0.018f,
     {1.0f, 0.985f, 0.94f}, 0.0f},
    {{"jupiter-3", "Jupiter-3 50mm f/1.5", "rangefinder", "Sonnar, 7 elements in 3 groups", "single-coated",
      "the f/1.5 Sonnar: wide open a veil of glow over a sharp core, the portrait look of the 1950s",
      "30/14 lines/mm from Fotokinotehnika (1981); the rest from the Sonnar design and reviews",
      50.0f, 1.5f, 22.0f, FF, 7, 3, 'B'},
     0.008f, {{1.5f, 2.00f, 0.55f}, {2.0f, 1.40f, 0.20f}, {2.8f, 0.80f, 0.10f}, {4.0f, 0.50f, 0.10f}},
     30.0f, 14.0f, 50.0f, 32.0f, 8.0f, 0.28f, 0.0035f, 1.35f, 1.0e-4f, -1.0e-4f, 0.6f, 0.018f,
     {1.0f, 0.985f, 0.94f}, 0.0f},
    /* ---- one piece of plastic ---- */
    {{"holga", "Holga 60mm f/8", "toy", "a single plastic meniscus", "uncoated",
      "one molded lens on 6 x 6 film: a small sharp-enough middle, smeared dark corners, color at every edge",
      "a meniscus marked f/8 that works near f/13 (Wikipedia); the figures from what one uncorrected "
      "element does and from published pictures, no bench data",
      60.0f, 8.0f, 8.0f, SIX, 1, 1, 'C'},
     -0.020f, {{8.0f, 2.20f, 0.55f}},
     15.0f, 2.5f, 15.0f, 2.5f, 8.0f, 0.22f, 0.0040f, 1.6f, 6.0e-4f, -9.0e-4f, 1.0f, 0.045f,
     {1.0f, 1.0f, 0.97f}, 0.0f},
    /* ---- television lenses on sensors they were not made for ---- */
    {{"fujian-35", "Fujian 35mm f/1.7 TV lens", "cctv", "C-mount closed-circuit television lens, made for a 2/3-inch tube", "single-coated",
      "a security-camera lens on APS-C, three times its format: a sharp island in the middle, the rest curving away",
      "distortion and color fringes measured on Micro Four Thirds (Lensfun), carried to APS-C; field "
      "curvature and falloff as reviews describe them (corners one to three stops down)",
      35.0f, 1.7f, 16.0f, APSC, 0, 0, 'B'},
     0.026f, {{1.7f, 2.50f, 0.50f}, {2.8f, 1.80f, 0.30f}, {5.6f, 1.30f, 0.25f}},
     35.0f, 6.0f, 45.0f, 9.0f, 4.0f, 0.15f, 0.0030f, 2.2f, 3.0e-4f, 1.0e-3f, 0.2f, 0.025f,
     {1.0f, 1.0f, 0.98f}, 0.0f},
    {{"fujian-25", "Fujian 25mm f/1.4 TV lens", "cctv", "C-mount closed-circuit television lens, made for a 1/2-inch sensor", "single-coated",
      "the same idea taken further, on Micro Four Thirds: black corners, heavy veiling flare, a strong swirl",
      "from reviews (corners of Micro Four Thirds dark, heavy flare, high field curvature); no bench data",
      25.0f, 1.4f, 16.0f, MFT, 0, 0, 'C'},
     0.030f, {{1.4f, 3.00f, 0.60f}, {2.8f, 2.40f, 0.45f}, {5.6f, 2.00f, 0.35f}},
     30.0f, 5.0f, 40.0f, 8.0f, 4.0f, 0.22f, 0.0040f, 2.4f, 4.0e-4f, 1.2e-3f, 0.3f, 0.040f,
     {1.0f, 1.0f, 0.98f}, 0.94f},
    /* ---- projection lenses: no diaphragm, made to throw a flat film
     * onto a flat wall ---- */
    {{"kinon-50", "Meyer Kinon Superior 50mm f/1.6", "projector", "Petzval, 4 elements in 3 groups, from a 1930s cine projector", "uncoated",
      "a projector's Petzval on the full frame: a sharp center and nothing else sharp, the rest in rotation",
      "from published accounts of adapted projection Petzvals (center sharp, no sharp edges, no diaphragm, "
      "not quite covering the frame); no bench data",
      50.0f, 1.6f, 1.6f, FF, 4, 3, 'C'},
     -0.010f, {{1.6f, 2.60f, 0.50f}},
     40.0f, 5.0f, 40.0f, 5.0f, 1.6f, 0.08f, 0.0020f, 2.8f, 2.0e-4f, -3.0e-4f, 0.5f, 0.070f,
     {1.0f, 0.985f, 0.93f}, 1.0f},
    {{"meostigmat-50", "Meopta Meostigmat 50mm f/1.3", "projector", "fast 35 mm cinema projection lens, not a Petzval", "single-coated",
      "a cinema projector's f/1.3, fixed there: glow everywhere, sharp only near the middle",
      "from published accounts of the adapted lens (just covers the frame, no diaphragm, soft off-center); "
      "no bench data",
      50.0f, 1.3f, 1.3f, FF, 0, 0, 'C'},
     0.010f, {{1.3f, 2.30f, 0.60f}},
     42.0f, 9.0f, 42.0f, 9.0f, 1.3f, 0.25f, 0.0040f, 2.0f, 1.0e-4f, -2.0e-4f, 0.5f, 0.021f,
     {1.0f, 0.995f, 0.97f}, 1.03f},
    {{"pentacon-av-80", "Pentacon AV 80mm f/2.8", "projector", "Cooke triplet from a slide projector, 3 elements in 3 groups", "single-coated",
      "the slide projector's triplet, the poor man's Trioplan: a painterly glow at its only aperture",
      "from published accounts of the adapted lens (reasonable sharpness, glow on light parts, covers with "
      "room to spare); no bench data",
      80.0f, 2.8f, 2.8f, FF, 3, 3, 'C'},
     -0.003f, {{2.8f, 0.70f, 0.15f}},
     35.0f, 20.0f, 35.0f, 20.0f, 2.8f, 0.16f, 0.0030f, 1.3f, 1.0e-4f, -2.0e-4f, 0.3f, 0.018f,
     {1.0f, 1.0f, 0.98f}, 0.0f},
};

#define GLASS_COUNT (sizeof glasses / sizeof glasses[0])

size_t pj_glass_count(void) { return GLASS_COUNT; }

const PjGlassInfo *pj_glass_at(size_t i)
{
    return i < GLASS_COUNT ? &glasses[i].info : NULL;
}

static bool contains_nocase(const char *hay, const char *needle)
{
    size_t n = strlen(needle);
    for (; *hay; ++hay) {
        size_t k = 0;
        while (k < n && hay[k] && tolower((unsigned char)hay[k]) == tolower((unsigned char)needle[k])) ++k;
        if (k == n) return true;
    }
    return false;
}

int pj_glass_find(const char *name)
{
    if (!name || !*name || !strcmp(name, "none") || !strcmp(name, "-")) return 0;
    for (size_t i = 0; i < GLASS_COUNT; ++i)
        if (!strcmp(glasses[i].info.id, name)) return (int)i + 1;
    /* a part of the id or of the name, if only one lens has it */
    int found = -1;
    for (size_t i = 0; i < GLASS_COUNT; ++i)
        if (contains_nocase(glasses[i].info.id, name) || contains_nocase(glasses[i].info.name, name)) {
            if (found > 0) return -1;
            found = (int)i + 1;
        }
    return found;
}

const char *pj_glass_id(int index)
{
    return index >= 1 && (size_t)index <= GLASS_COUNT ? glasses[index - 1].info.id : "none";
}

bool pj_glass_state(int index, float aperture, PjGlassState *out)
{
    if (index < 1 || (size_t)index > GLASS_COUNT || !out) return false;
    const Glass *g = &glasses[index - 1];
    float open = g->info.f_open, n = aperture;
    if (!(n > 0.0f) || n < open) n = open;
    if (n > g->info.f_min) n = g->info.f_min;
    float stops = 2.0f * log2f(n / open);          /* stops closed down */
    float closed = open / n;                        /* 1 wide open, falling */

    memset(out, 0, sizeof *out);
    out->fnumber = n;
    out->distortion = g->distortion;

    /* falloff: between the measured apertures along the stops, held past the last */
    const GlassFalloff *f = g->falloff;
    int count = 0;
    while (count < 6 && f[count].n > 0.0f) ++count;
    out->falloff = f[count - 1].corner;
    out->falloff_mid = f[count - 1].mid;
    if (n <= f[0].n) { out->falloff = f[0].corner; out->falloff_mid = f[0].mid; }
    else for (int i = 0; i + 1 < count; ++i)
        if (n >= f[i].n && n <= f[i + 1].n) {
            float t = log2f(n / f[i].n) / log2f(f[i + 1].n / f[i].n);
            out->falloff = f[i].corner + (f[i + 1].corner - f[i].corner) * t;
            out->falloff_mid = f[i].mid + (f[i + 1].mid - f[i].mid) * t;
            break;
        }

    /* resolution: most of the gain comes in the first stop */
    float t = 0.0f;
    if (g->n_best > open) {
        t = log2f(n / open) / log2f(g->n_best / open);
        t = t < 0.0f ? 0.0f : t > 1.0f ? 1.0f : sqrtf(t);
    }
    out->res_center = g->res_open_c + (g->res_best_c - g->res_open_c) * t;
    out->res_edge = g->res_open_e + (g->res_best_e - g->res_open_e) * t;
    float diffraction = 0.42f * 0.00055f * n;      /* mm */
    float sc = hypotf(0.34f / out->res_center, diffraction);
    float se = hypotf(0.34f / out->res_edge, diffraction);
    out->sigma_center = sc / g->info.format_diag;
    out->sigma_edge = se / g->info.format_diag;
    /* what those blurs resolve, diffraction included */
    out->res_center = 0.34f / sc;
    out->res_edge = 0.34f / se;

    out->glow = g->glow * closed * closed * closed;
    out->glow_radius = g->glow_radius;
    out->swirl = 1.0f + (g->swirl - 1.0f) * closed;
    out->ca_red = g->ca_red;
    out->ca_blue = g->ca_blue;
    out->loca = g->loca * closed * closed;
    out->veil = g->veil;
    /* the cast, with a gray's luminance held: the meter reads through the lens */
    float y = 0.2126f * g->tint[0] + 0.7152f * g->tint[1] + 0.0722f * g->tint[2];
    for (int c = 0; c < 3; ++c) out->tint[c] = g->tint[c] / y;
    out->circle = g->circle;
    (void)stops;
    return true;
}

/* the full stops a lens has, from wide open: its own widest first */
size_t pj_glass_stops(int index, float *stops, size_t max)
{
    static const float scale[] = {1.0f, 1.4f, 2.0f, 2.8f, 4.0f, 5.6f, 8.0f, 11.0f, 16.0f, 22.0f, 32.0f};
    if (index < 1 || (size_t)index > GLASS_COUNT || !max) return 0;
    const PjGlassInfo *g = &glasses[index - 1].info;
    size_t n = 0;
    stops[n++] = g->f_open;
    for (size_t i = 0; i < sizeof scale / sizeof scale[0] && n < max; ++i)
        if (scale[i] > g->f_open * 1.12f && scale[i] <= g->f_min * 1.01f) stops[n++] = scale[i];
    return n;
}

size_t pj_glass_json(char *out, size_t size)
{
    size_t used = 0;
    int n = snprintf(out, size, "[");
    if (n < 0) return 0;
    used = (size_t)n;
    for (size_t i = 0; i < GLASS_COUNT && used < size; ++i) {
        const PjGlassInfo *g = &glasses[i].info;
        n = snprintf(out + used, size - used,
                     "%s{\"id\":\"%s\",\"name\":\"%s\",\"kind\":\"%s\",\"design\":\"%s\",\"coating\":\"%s\","
                     "\"note\":\"%s\",\"focal\":%g,\"open\":%g,\"min\":%g,\"grade\":\"%c\",\"distortion\":%g,\"at\":[",
                     i ? "," : "", g->id, g->name, g->kind, g->design, g->coating, g->note,
                     (double)g->focal, (double)g->f_open, (double)g->f_min, g->grade,
                     (double)glasses[i].distortion);
        if (n < 0 || used + (size_t)n >= size) return 0;
        used += (size_t)n;
        float stops[12];
        size_t count = pj_glass_stops((int)i + 1, stops, 12);
        for (size_t k = 0; k < count; ++k) {
            PjGlassState st;
            pj_glass_state((int)i + 1, stops[k], &st);
            n = snprintf(out + used, size - used,
                         "%s{\"f\":%g,\"falloff\":%.2f,\"center\":%.0f,\"edge\":%.0f,\"glow\":%.3f,\"swirl\":%.2f}",
                         k ? "," : "", (double)stops[k], (double)st.falloff, (double)st.res_center,
                         (double)st.res_edge, (double)st.glow, (double)st.swirl);
            if (n < 0 || used + (size_t)n >= size) return 0;
            used += (size_t)n;
        }
        n = snprintf(out + used, size - used, "]}");
        if (n < 0 || used + (size_t)n >= size) return 0;
        used += (size_t)n;
    }
    if (used + 2 > size) return 0;
    out[used++] = ']';
    out[used] = '\0';
    return used;
}
