#ifndef POLAJUICE_H
#define POLAJUICE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PJ_VERSION_MAJOR 1
#define PJ_VERSION_MINOR 20
#define PJ_VERSION_PATCH 0

typedef struct PjImage PjImage;
typedef struct PjLut3D PjLut3D;

typedef struct {
    char message[256];
} PjError;

/* Sentinel for PjRenderOptions.halation meaning "no halation at all";
 * 0 keeps the preset's default so that zero-initialized options render
 * exactly as before. */
#define PJ_HALATION_OFF (-1.0f)

typedef struct {
    uint64_t seed;
    float strength;
    float age;   /* 0..1 storage-degradation axis: base fog, contrast decay,
                    desaturation, warm-magenta drift. Orthogonal to camera
                    and film; applies after the color stage. */
    float push;  /* development push/pull in stops, PJ_PUSH_MIN..PJ_PUSH_MAX
                    (-3..+4): contrast and grain rise with push, soften
                    with pull. Within -1..+2 the response is linear, as
                    through 1.20; each further stop counts 0.6 (contrast
                    gains saturate, grain keeps coarsening less than
                    linearly). Chemistry, so it applies after the color
                    stage and survives LUTs. Ignored for instant cameras
                    (no user development). Fractional stops are fine. */
    bool cross_process;  /* E-6-in-C-41 style cross development: high
                    contrast, green-yellow highlights, crossed curves.
                    Also ignored for instant cameras. */
    bool color_only; /* render the look's color alone: no softness or
                    format resolution, vignette, halation, flash, grain,
                    edge effects or frame, and no geometry. What a 3D LUT
                    can carry; pj_look_cube() sets it. */
    bool temporal;  /* movie mode: enables per-frame gate weave, exposure
                    flicker, and frame-decorrelated grain for cameras that
                    define them. Stills leave this false and render
                    exactly as before. */
    int64_t frame;  /* frame index when temporal; also usable from a
                    stills front-end to render "frame N of a reel". */
    float motion_scale;  /* scales gate weave and flicker amplitudes;
                    0 uses the default of 1.0. Grain is unaffected.
                    The calibration knob for matching real transports. */
    const PjLut3D *color_lut;
    const PjLut3D *print_lut;   /* optional print/scan stock transform,
                    chained after the film transform - the cinema
                    negative->print model (e.g. Vision3 through 2383). */
    const char *film_process;   /* film process token ("slide", "negative",
                    "bw", "integral", "pack") or NULL when unknown. Age
                    uses it: dye layers fade differently per process. */
    const char *contrast_filter; /* lens contrast filter name applied to the
                    light BEFORE the film: "yellow" (#8), "orange" (#15),
                    "red" (#25), "green" (#58), "blue" (#47), or NULL/
                    "none". Exposure is renormalized (the filter factor a
                    metering camera would apply), so the drama is in the
                    tonal relationships: orange+bw darkens skies, red is
                    violent about it, green lightens foliage. On color
                    stock it is the strong period cast it always was. */
    const char *film_stem;      /* film stock stem (e.g. "ilford_delta_3200")
                    or NULL. Grain derives speed and granularity from it:
                    amount scales ~sqrt(ISO) against the camera's canonical
                    stock, texture by grain family (tabular finer, dye
                    clouds softer, HIE grittier), push suffixes (_+, _++)
                    add stops. NULL leaves the camera's grain untouched. */
    const char *grain_model;    /* "classic" (NULL): additive display noise
                    at the end of the pipeline, as through 1.15.
                    "silver": grain generated from exposure inside the
                    film - binomial grain statistics set the amplitude,
                    and texture follows exposure (low exposure develops
                    only the large fast grains, so shadows run coarse,
                    highlights fine). It sits before the print stock, push
                    and age, which act on it as they act on the image. */
    float ev;       /* exposure adjustment in stops applied to the scene
                    light before anything else. 0 leaves display-referred
                    input untouched. Scene-linear input (raw, --linear)
                    always opens one stop up on top of this, with the
                    sensor's top stop rolled in by a shoulder before the
                    film sees it. */
    float halation; /* scales the camera's halation: 0 means unset (the
                    preset's own amount, so zeroed options render as
                    before), 1 the same, 2 twice the glow, PJ_HALATION_OFF
                    none. The glow is the brightest light scattering back
                    through the base, so it is strongest with raw input,
                    where speculars still exist above white. */
    float edge;     /* development edge effects, 0 (off) .. 2: 1 is a dilute
                    developer, 2 stand development. Developer exhausts
                    locally, so the dense side of a boundary develops
                    denser and a small dense detail more than a large one
                    (border, fringe and Eberhard effects). Nonlinear and
                    asymmetric, unlike an unsharp mask; uniform areas are
                    untouched. Ignored for instant cameras. */
    /* Scene adjustments, applied to the light before the camera stage:
     * all scene-linear, all identity at 0, so zeroed options render as
     * before. They describe the scene and the framing; the film is left
     * to do what it does. */
    float temp;     /* white balance, warm/cool: stops of red-to-blue ratio,
                    +1 a stop warmer (R x sqrt2, B / sqrt2); -2..+2 */
    float tint;     /* green/magenta: +1 a stop toward magenta (G halved
                    against R and B); -1..+1 */
    float black;    /* black point, in scene units of display white: positive
                    crushes (0.02 sends the bottom 2% to black and rescales),
                    negative fogs (lifts everything by that much); -0.1..0.1 */
    float shadows;  /* lift (+) or drop (-) the shadows, in stops at four
                    stops below middle gray, fading to nothing at gray;
                    hue and saturation kept; -2..+2 */
    float highlights; /* moves the raw shoulder's knee: 0 keeps it at 0.75 of
                    display white, -1 brings it down to 0.5 (more headroom
                    rolled in, softer top), +1 raises it to 0.9 (harder);
                    scene-linear input only, since display-referred input
                    has no headroom; -1..+1 */
    float contrast; /* scene contrast: a log gamma about middle gray, +1 is
                    gamma 1.41, -1 is 0.71; applied to luminance, color
                    ratios kept; -1..+1 */
    float grad;     /* graduated neutral-density filter: density in stops at
                    the dark edge, 0..3; the filter you would have put on
                    the lens for that sky */
    float grad_angle; /* where the dark edge is: 0 top, 90 right, 180
                    bottom, 270 left; degrees */
    float grad_pos; /* the transition's center, as an offset from the frame
                    center along the gradient, -0.5..0.5 of the frame; the
                    transition feathers over a quarter of the frame */
    /* Lens and framing, before the scene adjustments: the input is
     * corrected, straightened and trimmed, and everything after sees that
     * frame. All identity at 0. */
    float denoise;  /* chroma denoise, 0..3: the color planes blurred over
                    about 2 px per unit at full size, luminance untouched;
                    for high-ISO raw before the grain models add theirs */
    float distortion; /* radial lens correction, -0.3..0.3: positive undoes
                    barrel (corners pulled in by the lens), negative
                    pincushion; r' = r(1 - k r^2), r in half-diagonals */
    float devignette; /* undo the lens's corner falloff, 0..2 stops at the
                    corners, rising with r^2 */
    float rotate;   /* straighten, degrees, -15..15, positive clockwise;
                    the canvas stays, corners outside come in black - trim
                    them */
    float trim_x, trim_y, trim_w, trim_h; /* a crop of the frame in
                    fractions 0..1 (x, y, width, height), before the
                    camera's format crop; width or height 0 = no trim */
    float keystone_v; /* vertical perspective, -1..1: positive widens the
                    top (a building shot from below, leaning back), negative
                    the bottom; 1 is a 50% stretch of that edge, whose
                    sides run off the frame, so no empty corners */
    float keystone_h; /* horizontal perspective: positive widens the left
                    edge, negative the right */
    float sharpen;  /* capture sharpening, 0..2: an unsharp mask on the
                    luminance over about a pixel at full size, before the
                    optics soften it; for the softness of a demosaic */
    float radial;   /* radial filter: stops inside a soft ellipse, -2..2;
                    +1 lights the subject a stop, -1 takes a stop off it */
    float radial_x, radial_y; /* the ellipse's center, as an offset from the
                    frame center in fractions of the frame, -0.5..0.5 */
    float radial_size; /* its radius as a fraction of the half-diagonal,
                    0.05..1; 0 means the default 0.35; the edge feathers
                    over the outer half of the radius */
    float glass;    /* the lens the picture is taken through: its number in
                    the table of real lenses (pj_glass_at), 1 the first,
                    0 none - the camera's own lens. A float because it
                    travels as a scene key; set it by name with
                    pj_scene_set(o, "glass", "helios-44"). The lens puts
                    its distortion, falloff, softness, glow, swirl, color
                    fringes, veiling glare and cast into the picture,
                    between the light and the film, and replaces the
                    camera's own softness and vignette */
    float aperture; /* the f-number that lens is set to; 0 is wide open.
                    Held to what the lens has (a projection lens has one
                    aperture). Stopping down clears the glow and the
                    corners, as it does */
    float grain_amount; /* the grain's strength relative to the camera's
                    own, less one, so a zeroed struct is the camera's grain:
                    -1 none, 0 the camera's, +1 double (the grainamount key
                    takes the multiplier itself: 0 off, 1 the camera's,
                    2 double, up to 4) */
    float grain_size;  /* the grain's coarseness the same way: -0.5 half
                    the size, 0 the camera's, +1 double (the grainsize key
                    takes the multiplier, 0.5..4). The classic model's
                    grain is never finer than a pixel */
    /* The three colors of light by name, in stops, -2..2: red +1 doubles
     * the red light, green -1 halves the green. They are the same three
     * numbers as ev, temp and tint in other coordinates (ev is their
     * mean, temp is red less blue, tint two thirds of red plus blue less
     * twice green) and are multiplied in with them, in scene light before
     * everything else: here for the photographer who thinks in red, green
     * and blue rather than in warmth and tint. */
    float red, green, blue;
    /* The tone equalizer: PJ_TONE_BANDS bands, each a bell on the scale of
     * scene brightness in stops, as a parametric equalizer's bands sit on
     * the scale of pitch. tone_gain is the lift (+) or cut (-) at the
     * band's center in stops, -2..2; tone_at where the center is, in
     * stops from middle gray after exposure, held less the band's resting
     * place (-4, -2, 0, +2 stops for bands 1..4); tone_width the bell's
     * standard deviation in stops, held less one. So a zeroed struct is
     * four flat bands at their resting places, one stop wide: no change.
     * The gain is found from a pixel's luminance and applied to its three
     * channels alike, in scene light before the film, so hue and
     * saturation enter the film as they were. A gain too large for its
     * width would flatten or reverse the tones, so each band's gain is
     * held to 1.48 times its width, and if bands of opposite sign still
     * add up to a reversal all four are scaled back by one factor
     * (pj_tone_curve reports the limiting). Keys tone1..4, tone1at..4at,
     * tone1width..4width. */
    float tone_gain[4], tone_at[4], tone_width[4];
    float recover;  /* raw highlight reconstruction, 0..1: 0 clips every
                    sensor channel at white (dcraw's default); 1 rebuilds
                    a clipped channel from the unclipped ones so a
                    blown sky goes neutral and keeps its brightness
                    instead of turning cyan or magenta. Read by the raw
                    decoder, not the renderer: pj_raw_set_recover(). */
    int crop;       /* PJ_CROP_CAMERA (0): the camera's own format - the
                    square of the 126 cartridge, the 1.03:1 instant print,
                    the Super 8 gate - cut from the middle of the input,
                    as always. PJ_CROP_FULL: keep the whole input frame at
                    its own aspect; an instant camera then puts its
                    border around the full frame. Cameras without a
                    format crop render the same either way. */
} PjRenderOptions;

#define PJ_CROP_CAMERA 0
#define PJ_CROP_FULL 1
/* "camera" or "full" -> PJ_CROP_*; -1 for anything else. */
int pj_crop_parse(const char *name);
const char *pj_crop_name(int crop);

/* Where the picture lands in a render: the crop taken from an in_w x
 * in_h input (full input when the camera has no format crop or crop is
 * PJ_CROP_FULL) and where that crop sits in the out_w x out_h output -
 * at the origin, except inside an instant print's border. Crop and
 * output are at the input's pixel scale. */
typedef struct {
    size_t in_w, in_h;          /* the prepared frame (after rotate and trim) */
    size_t crop_x, crop_y, crop_w, crop_h;
    size_t place_x, place_y;
    size_t out_w, out_h;
    size_t orig_w, orig_h;      /* the file's frame, before preparation */
    size_t trim_x, trim_y;      /* where the prepared frame sits in it */
    float rotate;               /* degrees clockwise applied about its center */
} PjGeometry;
bool pj_render_geometry(const char *preset, size_t in_w, size_t in_h, int crop,
                        PjGeometry *g);
/* The same with the lens and framing options applied first (rotate and
 * trim change the frame the camera sees). */
bool pj_render_geometry_opt(const char *preset, size_t in_w, size_t in_h,
                            const PjRenderOptions *options, PjGeometry *g);
/* One comment line for a JPEG's recipe comment:
 * "# geometry in=W,H crop=X,Y,W,H place=X,Y out=W,H\n" */
size_t pj_geometry_format(const PjGeometry *g, char *buf, size_t size);

/* The scene adjustments as named, ranged floats, for every front end
 * that reads them as text: pj_scene_keys() lists them, pj_scene_set()
 * parses "key=value" style pairs into the options (false when the key
 * is not a scene key or the value is out of range). */
typedef struct { const char *key; float lo, hi;
                 float neutral;   /* the value that changes nothing: 0 for
                                     all but the multipliers, which rest at 1 */
} PjSceneKey;
const PjSceneKey *pj_scene_keys(size_t *count);
bool pj_scene_is_key(const char *key);
bool pj_scene_set(PjRenderOptions *o, const char *key, const char *value);
float pj_scene_get(const PjRenderOptions *o, const char *key);

#define PJ_PUSH_MIN (-3.0f)
#define PJ_PUSH_MAX (4.0f)
/* Development mode text <-> options: "normal", "cross", "push+N",
 * "pull-N", "cross+N", "cross-N" (N in stops, fractional allowed, within
 * PJ_PUSH_MIN..PJ_PUSH_MAX). pj_develop_parse returns false and leaves
 * the outputs alone for anything else; pj_develop_format writes the
 * shortest text that reads back to the same values. */
bool pj_develop_parse(const char *text, float *push, bool *cross);
void pj_develop_format(float push, bool cross, char *buf, size_t size);

PjImage *pj_image_new(size_t width, size_t height, PjError *error);

/* Format chosen from the file extension: .ppm, .png, .jpg/.jpeg are
 * display-referred 8-bit sRGB decoded to linear; .nef and .dng are raw
 * camera files decoded to scene-linear RGB (sensor white at 1.0, headroom
 * above it kept). JPEG and raw loading honor the orientation tag. */
PjImage *pj_image_load(const char *path, PjError *error);
/* A 16-bit (or 8-bit) PNG or uncompressed RGB TIFF taken as scene-linear
 * with no gamma decode: for dcraw -4 -T and similar linear exports. */
PjImage *pj_image_load_linear(const char *path, PjError *error);
/* Copy the per-image flags (scene-linear) from one image to another. */
void pj_image_copy_flags(PjImage *to, const PjImage *from);
/* True when the image came through a scene-linear door. */
bool pj_image_is_scene_linear(const PjImage *image);
/* One line describing the structure of the last raw file loaded
 * (container, layout, bit depth, compression, tiling, camera). */
const char *pj_raw_description(void);

/* What a camera does that a 3D LUT cannot carry, for exporters that
 * hand those parts to a host's own modules. Amounts as the presets hold
 * them: grain as a display-referred deviation (0.024 is a 35mm
 * negative), grain_scale in pixels (of a 6000-wide frame when the
 * format states its resolution), resolve in cycles across the frame at
 * MTF50 (0 = none stated). */
typedef struct {
    float grain, grain_scale, grain_midtone_bias;
    float vignette, softness, resolve, halation;
    bool monochrome, instant, flash;
} PjPresetCharacter;
bool pj_preset_character(const char *name, PjPresetCharacter *out);

/* The color of a look as a 3D LUT: an n x n x n lattice of sRGB-encoded
 * input values run through the pipeline with everything spatial left
 * out (see color_only), sRGB-encoded out. out holds n*n*n*3 floats, red
 * fastest - the order a .cube file lists them. n is 2..129. What the
 * lattice cannot carry (grain, softness, halation, vignette, the frame)
 * is for the host's own modules. */
bool pj_look_cube(const char *preset, const PjRenderOptions *options, int n, float *out, PjError *error);

/* true when the file is HEIC/HEIF/AVIF by content (an ISO-BMFF ftyp box
 * with a HEIF brand), whatever its extension; such a file is refused
 * with a message naming the ways in, since HEVC is not decoded here */
bool pj_image_is_heif(const char *path);

/* Raw highlight reconstruction for the next decode (the recover option;
 * see PjRenderOptions). A process-wide setting, because the decoder
 * runs before any look is known. */
void pj_raw_set_recover(float amount);
float pj_raw_recover(void);

/* The lens of the last raw decoded, from EXIF (FocalLength, FNumber,
 * LensSpecification/LensModel) or the Nikon MakerNote's lens tag. The
 * spec is "min-max focal, max aperture at each": 24-120 f/4 is
 * {24,120,4,4}. have is false for a manual lens or a non-raw input. */
typedef struct {
    bool have;
    float min_focal, max_focal, max_ap_min, max_ap_max;
    float focal, fnumber;      /* as shot; 0 when unknown */
    char model[64];            /* LensModel when the file names it */
} PjRawLens;
bool pj_raw_last_lens(PjRawLens *out);

/* Lens profiles: distortion and corner falloff of a known lens at the
 * shot's focal length and aperture, in the units of the distortion and
 * devignette options. Returns the profile's name, NULL when the lens
 * has none; out values approximate, from published test charts. */
const char *pj_lens_profile(const PjRawLens *lens, float *distortion, float *devignette);
/* The straight print: opens a scene-linear image the stop the pipeline
 * would (plus ev), rolls the headroom in with the scene shoulder, and
 * marks it display-referred. No camera, no film. Display-referred input
 * is untouched. */
void pj_image_scene_to_display(PjImage *image, float ev);
bool pj_image_save(const PjImage *image, const char *path, PjError *error);

/* Box-average downscale in linear light so the long edge is at most
 * max_dim pixels; returns the input untouched when already small enough.
 * The pipeline is resolution-aware, so a downscaled render is a faithful
 * miniature of the full-size one. */
PjImage *pj_image_downscale(PjImage *image, size_t max_dim, PjError *error);

PjImage *pj_image_load_ppm(const char *path, PjError *error);
bool pj_image_save_ppm(const PjImage *image, const char *path, PjError *error);
void pj_image_free(PjImage *image);

size_t pj_image_width(const PjImage *image);
size_t pj_image_height(const PjImage *image);
float *pj_image_pixels(PjImage *image);
const float *pj_image_pixels_const(const PjImage *image);

PjLut3D *pj_lut3d_load_cube(const char *path, PjError *error);
void pj_lut3d_free(PjLut3D *lut);
size_t pj_lut3d_size(const PjLut3D *lut);
void pj_lut3d_apply(const PjLut3D *lut, float rgb[3]);

size_t pj_preset_count(void);
const char *pj_preset_name(size_t index);
const char *pj_preset_description(const char *name);
/* Canonical film-stock LUT stem for a camera preset, or NULL when the
 * scalar engine carries the look (e.g. expired-film). */
const char *pj_preset_default_film(const char *name);
/* Human-readable trait summary generated from the preset's own parameters
 * (framing, flash, lens, halation, grain, ...). Returns buffer, or NULL
 * for an unknown camera. */
char *pj_preset_traits(const char *name, char *buffer, size_t size);
/* True for integral/peel-apart instant cameras, whose development is
 * inside the film unit: push/pull and cross-processing do not apply. */
bool pj_preset_is_instant(const char *name);
/* true when the camera records in black and white (cross-processing
 * is meaningless there and is dropped) */
bool pj_preset_is_monochrome(const char *name);
/* The camera's format crop as a short label ("square", "1.03:1 instant
 * print", "1.36:1 gate"), or NULL when the camera keeps the input's
 * frame - the cameras PjRenderOptions.crop makes a difference to. */
const char *pj_preset_format(const char *name);
/* Film-process compatibility. Process tokens: "slide", "negative", "bw",
 * "integral", "pack". A sealed-process camera (autochrome,
 * technicolor-3strip) accepts none. pj_preset_film_processes writes a
 * human-readable list ("" for sealed) and returns buffer, or NULL for an
 * unknown camera. */
bool pj_preset_accepts_film(const char *camera, const char *process);
char *pj_preset_film_processes(const char *camera, char *buffer, size_t size);
/* The camera's sole process token when it accepts exactly one (e.g.
 * 35mm-slide -> "slide", polaroid-600 -> "integral"), else NULL. Used to
 * default the age profile when no film supplies a process. */
const char *pj_preset_primary_process(const char *camera);
bool pj_contrast_filter_known(const char *name);
/* True for NULL, "classic" and "silver". */
#define PJ_TONE_BANDS 4
/* The tone curve of a look, for drawing: n grays, evenly spaced in stops
 * from x_lo to x_hi about middle gray as the file holds them, through the
 * look's color path (no grain, glow, softness or frame). 'ref' is the
 * look with its tone controls at rest (ev, black, shadows, contrast,
 * highlights and the equalizer); 'live' is with them. Both are the
 * rendered luminance, sRGB-encoded, 0..1. 'handles', if not NULL, gets
 * for each equalizer band where it sits on the live curve: x in the same
 * file stops (its center less the exposure) and y. 'limit', if not NULL,
 * gets the smallest factor any band's gain was scaled by to keep the
 * curve rising (1 when nothing was limited). scene_linear says the file is a
 * raw one, which opens a stop up and has a shoulder above white. */
bool pj_tone_curve(const char *preset, const PjRenderOptions *options, bool scene_linear,
                   int n, float x_lo, float x_hi, float *ref, float *live,
                   float handles[PJ_TONE_BANDS][2], float *limit, PjError *error);
/* The same as JSON, for a page to draw: 97 points from 9 stops under
 * middle gray to white (2.5 over). {"x0":,"x1":,"n":,"ref":[..],
 * "live":[..],"handles":[[x,y],..],"limit":,"shift":} where shift is the
 * exposure (and a raw file's stop) between the file's scale and the
 * bands'. Returns the length written, 0 on failure. */
size_t pj_tone_curve_json(const char *preset, const PjRenderOptions *options, bool scene_linear,
                          char *out, size_t size, PjError *error);
bool pj_grain_model_known(const char *name);

/* Real lenses (src/core/glass.c): the table PjRenderOptions.glass counts
 * into. */
typedef struct {
    const char *id;       /* what a recipe and --glass say: "rokkor-50" */
    const char *name;     /* "Minolta MD Rokkor 50mm f/1.7" */
    const char *kind;     /* "slr", "rangefinder", "toy", "cctv", "projector" */
    const char *design;   /* the optical design, in a phrase */
    const char *coating;  /* "uncoated", "single-coated", "multi-coated" */
    const char *note;     /* what it looks like, in a line */
    const char *basis;    /* where its figures come from */
    float focal;          /* mm */
    float f_open, f_min;  /* widest and smallest aperture; equal when the
                             lens has no diaphragm */
    float format_diag;    /* diagonal of the format it is described on, mm */
    int elements, groups; /* 0 when not known */
    char grade;           /* 'A' measured, 'B' measured in part, 'C' described */
} PjGlassInfo;
size_t pj_glass_count(void);
const PjGlassInfo *pj_glass_at(size_t index0);     /* 0-based; NULL past the end */
/* A lens by its id, or by any part of its id or name that only one lens
 * has ("rokkor", "kinon"): its number, 1-based; 0 for NULL, "" and
 * "none"; -1 when unknown or ambiguous. */
int pj_glass_find(const char *name);
const char *pj_glass_id(int index);                /* "none" for 0 */
/* What the lens does at an aperture (0: wide open). */
typedef struct {
    float fnumber;            /* the aperture in effect */
    float distortion;         /* corner displacement, fraction of the
                                 half-diagonal; positive barrel */
    float falloff, falloff_mid; /* stops lost at the corner, at half field */
    float res_center, res_edge; /* lines/mm, diffraction included */
    float sigma_center, sigma_edge; /* the blur, as a fraction of the diagonal */
    float glow, glow_radius;  /* share of the light in the halo; its sigma
                                 in half-diagonals */
    float swirl;              /* tangential : radial blur at the edge */
    float ca_red, ca_blue;    /* magnification against green, less one */
    float loca;               /* extra blur of blue against green (red half) */
    float veil;               /* veiling glare, share of the mean light */
    float tint[3];            /* the cast, a gray's luminance held */
    float circle;             /* image circle in half-diagonals, 0 covers */
} PjGlassState;
bool pj_glass_state(int index, float aperture, PjGlassState *out);
/* The apertures to offer for a lens: its widest, then the full stops it
 * has. Returns how many were written. */
size_t pj_glass_stops(int index, float *stops, size_t max);
/* The table as JSON, for a page's menu: [{"id","name","kind","design",
 * "coating","note","focal","open","min","grade","distortion","at":[{"f",
 * "falloff","center","edge","glow","swirl"},..]},..], "at" being what
 * the lens does at each of its stops. Returns the length, 0 when the
 * buffer is too small (32 kB is enough). */
size_t pj_glass_json(char *out, size_t size);
/* The deviation of unit-amount classic grain at a grain size in pixels
 * (1 at one pixel, falling to about three quarters as the noise is
 * spread over more of them): what holds the strength still when only the
 * size changes, and what an exporter needs to do the same. */
float pj_grain_rms(float scale);

PjImage *pj_render(const PjImage *input,
                   const char *preset_name,
                   const PjRenderOptions *options,
                   PjError *error);

/* The recipe: the whole look as key=value text (docs/RECIPES.md).
 * film and print are library stems or "none" (the scalar engine / no
 * print). Writes at most size bytes, returns the length it needed. */
size_t pj_recipe_format(const char *camera, const char *film,
                        const char *print, const PjRenderOptions *options,
                        char *buf, size_t size);
bool pj_recipe_is_recipe(const char *text);

/* Text carried with the image: the recipe, embedded as a JPEG comment
 * on save so any render can be replayed with --recipe out.jpg. The
 * image keeps its own copy. NULL clears it. */
bool pj_image_set_comment(PjImage *image, const char *text);
const char *pj_image_comment(const PjImage *image);
/* The recipe embedded in a JPEG file, or NULL; the caller frees. */
char *pj_jpeg_read_comment(const char *path);
/* The quality of the JPEGs pj_image_write makes from here on, 1..100
 * (92 unless set; out-of-range values are clamped). It sets how coarsely
 * the picture is quantized - the file's size against its fidelity - and
 * nothing about the look. */
void pj_jpeg_set_quality(int quality);

const char *pj_version_string(void);
/* Threads the pipeline will use (cores, or POLAJUICE_THREADS). */
unsigned pj_thread_count(void);

#ifdef __cplusplus
}
#endif

#endif
