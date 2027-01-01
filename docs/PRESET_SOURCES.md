# Preset sources and rationale

The values in `src/core/presets.c` are conservative engineering defaults, not
secret manufacturer formulas. Manufacturers normally publish qualitative
behavior and sensitometric curves, not Lightroom-style slider settings. Where
color accuracy matters, Polajuice accepts standard `.cube` 3D LUTs rather than
pretending that a 3x3 matrix is a complete stock emulation.

## Common implementation practice

- G'MIC's Color Presets and Simulate Film filters provide more than 1,100 color
  CLUTs and downloadable HaldCLUT/`.cube` files. Its instant-consumer collection
  includes Polaroid Px-680, Px-70, Px-100UV and warm/cold/push-pull variants:
  <https://gmic.eu/color_presets/>
  <https://gmic.eu/color_presets/instant_consumer_sample_1.html>
- RawTherapee documents HaldCLUT film simulation as the mechanism for matching
  global tonal and color changes to reference looks:
  <https://rawpedia.rawtherapee.com/Film_Simulation>
- darktable applies film grain to the L channel in display-referred Lab and
  exposes coarseness, strength and midtone bias. Polajuice 0.1.1 therefore uses
  one luminance noise field and a midtone-bias parameter, not independent RGB
  noise:
  <https://docs.darktable.org/usermanual/development/en/module-reference/processing-modules/grain/>

## Polaroid-style instant print

Changes from 0.1.0:

- Grain amplitude: `0.028` -> `0.0015`.
- Halation: `0.09` -> `0.006`.
- Saturation: `0.86` -> `1.04` plus channel gamma, cross-channel matrix and
  split shadow/highlight color.
- Tone response now uses deeper shadows, stronger contrast and a warmer creamy
  highlight tint.
- The frame now follows the published 600/i-Type dimensions instead of an
  approximate border.

Rationale:

- Polaroid's official dimensions are 78.94 x 76.80 mm for the image and
  88.47 x 107.52 mm overall. The engine uses these ratios rather than the common
  rounded "79 mm square in an 88 x 107 mm sheet" description:
  <https://support.polaroid.com/hc/en-us/articles/115012363647-What-are-Polaroid-photo-dimensions>
- A measured Color 600 review describes the film as virtually grainless but
  softer than conventional film, with roughly 3.5 stops of measured latitude:
  <https://www.analog.cafe/r/polaroid-600-colour-film-review-kxll>
- A laboratory/camera retailer's review characterizes Color 600 as having rich
  color, higher contrast, deeper blocked shadows and warm creamy highlights:
  <https://bluemooncameracodex.com/film-fridays/ffpolaroid600>

For established color processing, use the G'MIC `Polaroid Px-680` or
`Polaroid Px-680 Warm` `.cube` with `--lut`. The built-in scalar grade is a
restrained fallback, not a substitute for the CLUT.

## Consumer color negative

Kodak describes Gold 200 as warm and saturated while retaining fine grain and
high sharpness. The preset consequently uses low grain (`0.006`), minimal
softness, gentle saturation and a small warm highlight bias:
<https://kodakprofessional.com/sites/default/files/wysiwyg/E7022-1.pdf>

## Slide and Super 8

Kodak describes Ektachrome E100/100D as extremely fine grained, exceptionally
sharp, neutral in gray and skin reproduction, with only moderately enhanced
saturation. Both presets now have much lower grain, halation and saturation
than version 0.1.0:

- <https://www.kodak.com/en/still-film/product/professional/ektachrome-e100-film/>
- <https://www.kodak.com/content/products-brochures/Film/Super-8-EKTACHROME-100D-Color-Reversal-Film-Technical-data.pdf>

Super 8 (reworked in 1.28.0). The earlier preset softened by about a
pixel whatever the input, so a 24 MP still came out as sharp as it went
in, and its canonical stock was Ektachrome 100 VS, the most saturated
slide film in the library. Three things changed:

- **Resolution follows the frame.** The preset states what the format
  resolves: 145 cycles across the frame at MTF50, which is about
  25 lp/mm on a 5.8 mm frame - Kodachrome 40 through a consumer zoom,
  hand-held. It is applied as a gaussian of that width, so a 6000-pixel
  still and a 720-line movie frame soften alike. (The stock alone
  resolves more; the lens, focus and gate do not.)
- **Grain follows the frame** as well: about 3.5 px on a 6000-wide
  frame, scaled with the image, since the grain is enlarged with the
  picture.
- **Projected color.** A stage after the film (LUT or scalar engine):
  saturation 0.74, blacks lifted 3.5% by flare, a little lamp warmth,
  contrast 0.92 - the frame as it comes off a projector or a telecine,
  not the stock on a light table. The scalar tone was calmed to match
  (contrast 1.08, saturation 0.96) and the canonical stock is now
  kodak_kodachrome_64, the nearest library stock to Kodachrome 40.

The figures were chosen from three bracketed candidates (190/145/110
cycles); they are an estimate from the format's geometry and published
resolving power, not a measurement of a reel.

## Black and white documentary

Ilford describes HP5 Plus as ISO 400, fine grained, medium contrast and wide in
exposure latitude. The preset now uses medium rather than hard contrast and
reduces grain from `0.060` to `0.010`:
<https://www.ilfordphoto.com/hp5-plus-35mm>

## Disposable and toy cameras

These are primarily camera/lens models, not claims about a particular emulsion.
Their distinctive parameters are optical softness, vignette and flash/corner
behavior. Grain and color remain restrained so the lens model does not become
an excuse for indiscriminate noise. The Lomo LC-A description supports punchy
contrast, saturation and shadowed vignettes as recognizable toy-camera traits:
<https://shop.lomography.com/us/lomo-lc-a-120-film-camera>

Version 0.1.2 makes direct flash a lighting stage rather than a small global
white-balance adjustment. The preset uses `-0.60 EV` ambient, a `+1.00 EV`
center-weighted beam and `0.18` neutral fill. These are conservative rendering
defaults, not camera calibration constants. The structure is grounded in:

- the inverse-square principle: doubling flash distance reduces illumination
  by four (two stops):
  <https://westcottu.com/mastering-flash-photography-5-lighting-principles-for-beginners>
- the practical consequence that direct flash exposes correctly at only one
  subject distance, producing strong foreground/background separation:
  <https://www.scantips.com/lights/flashbasics.html>
- the familiar disposable-camera outcome of harsh shadows and blown highlights
  at close range:
  <https://www.digitalcameraworld.com/cameras/compact-cameras/flashback-one35-v2-review-this-retro-disposable-camera-dupe-is-so-good-i-didnt-miss-my-iphone-snapshots>

With no depth map, a 2D center falloff is necessarily a proxy. It is intentionally
documented as such rather than presented as a physical reconstruction.

## What remains uncalibrated

The included scalar recipes have not yet been fitted from paired ColorChecker
captures. A defensible stock calibration requires the same chart and scenes
photographed digitally and on the target stock, controlled development and
scanning, then a held-out validation set. Until that exists, the project labels
its built-in values as sourced approximations and supports established external
CLUTs for serious color matching.

## CineStill-style night stock (0.2.0)

CineStill 800T is Kodak Vision3 500T with the remjet anti-halation backing
removed, which is precisely why its halos are so pronounced; halation
physics and its red-orange color are described in the Dehancer halation
article and similar colorist references. The preset therefore carries the
engine's strongest halation (0.18, radius 9), cool tungsten balance and
teal-shadow/warm-highlight split toning as a scalar approximation. For
color accuracy pair it with a CineStill 800T CLUT (e.g. PictureFX).

## Age axis (0.7.0; introduced as the expired-film preset in 0.2.0)

Storage degradation of C-41 negatives commonly presents as raised base fog,
lowered contrast, desaturation and a color drift often toward magenta as the
green-sensitive layer degrades fastest. Age is a process axis, not a camera:
`--age 0..1` applies fog, contrast decay, desaturation and a slight warm
drift display-referred after the color stage, so aging composes with any
camera and any film LUT. Amounts are conservative rendering defaults, not
measurements of a specific storage history.

## Instant expansion (0.8.0)

polaroid-sx70 shares the 600's integral geometry but models the earlier
chemistry and slower lens: softer, warmer, lower contrast; canonical film
polaroid_px-70. polaroid-packfilm models peel-apart Land-camera prints:
3 1/4 x 4 1/4 in outer (83 x 108 mm) with a roughly even thin border and a
72.9 x 95.2 mm image area, punchier contrast; canonical film polaroid_669.
Geometry uses the engine's per-preset frame millimeter fields; dimensions
are nominal print sizes, not measurements of specific film batches.

## 1920s-1950s color (0.8.0)

autochrome: the Lumiere Autochrome process (1907-1930s) formed color
additively through dyed potato-starch grains, giving a pastel palette and
visibly *colored* pointillist grain; early plates without anti-halation
backing also halate. Modeled with the grain_chroma axis (independent
per-channel noise), heavy soft-plate optics, 4:3 crop and reduced
saturation. midcentury-rangefinder: late-1930s-40s folding/rangefinder
35mm with uncoated optics (veiling flare modeled as lifted blacks and
reduced contrast); canonical film kodak_kodachrome_64.
technicolor-3strip: the beam-splitter camera and dye-transfer printing,
1.375:1 Academy gate, high saturation with controlled skin tones and
near-zero grain. All three are stylizations built from process
descriptions, not colorimetric measurements.

## Development axis (1.0.0)

Push/pull processing changes development time to trade exposure for
contrast and grain; the model raises display-referred contrast around the
mid, lifts saturation slightly, and multiplies grain amplitude with push.
Cross-processing (E-6 slide stock developed in C-41) is modeled as crossed
per-channel curves - green gaining in highlights, blue sinking in shadows -
with raised contrast and saturation, matching the commonly described lomo
signature. Both are stylizations of the process, not sensitometric
measurements, and both are refused for instant cameras, where development
is sealed inside the film unit. The measured alternative also exists: the
film catalog's Cross-processed family carries actual xpro CLUTs.

## The darkroom release (1.5.0)

Tetrahedral LUT interpolation replaces trilinear (standard practice;
identical lattice data, better behavior between lattice points). The
print axis chains a second .cube after the film transform, mirroring
cinema negative->print workflows; three synthetic print stocks ship as
labeled placeholders (see data/prints/README.md and
tools/make_print_cubes.py): parametric stylizations of projection-print,
consumer-lab and archival-neutral behavior, generated rather than
measured, so the chain is demonstrable out of the box. Measured print
cubes (PictureFX 2383-class) supersede them when supplied.

Age v2 models storage degradation as per-channel density decay toward
base white, with rates per process family: slide loses cyan fastest
(red-magenta drift), scanned C-41 goes cool, instant prints amber,
black-and-white silver holds density and only fogs with a faint warm
stain. These are stylizations of widely described fade behavior, not
densitometric measurements of specific stocks.

A vocabulary note adopted from the difference between film
characterization and film-inspired grading: the G'MIC/RawTherapee cube
collections used here derive from measured film references; the scalar
engines (autochrome, technicolor-3strip, and every camera's no-film
fallback) are process-informed stylizations. Each look's entry above
says which it is.

## polavision (1.8.0)

Polavision (1977-79) used additive color: a microscopic linear RGB
filter screen over black-and-white emulsion, Autochrome's principle at
movie speed, in a sealed self-developing cassette. The additive screen
transmitted little light, so the projected image was dim, muted and
low-contrast, with visible colored grain structure. The preset is a
process-informed stylization of period descriptions and surviving
transfers: reduced exposure and saturation, lifted blacks, strong
chroma grain, Super-8-gauge gate, and motion character (weave, player
flicker) tuned to the home-movie register. No measured characterization
of Polavision phototape is known to exist; this is the inspired-by tier
and says so.

## Grain speed and granularity (1.13.0)

Grain amount and texture derive from the film stock rather than the
camera alone. The stem's ISO (largest plausible speed token; trailing
+/- tokens count as push/pull stops, so measured push variants earn
their grain) scales amount as the square root of the speed ratio
against the camera's canonical stock - default pairings therefore
render exactly as before - and grain size by a gentler fourth root.
Grain families modify: tabular crystals (T-Max, Delta, Acros, XP2) run
finer, color dye clouds soften, HIE keeps its legendary grit. This is
a first-order model of granularity-versus-speed, not measured RMS
granularity; the camera retains the format's magnification character.

## Contrast filters (1.15.0)

The classic Wratten rack - #8 yellow, #15 orange, #25 red, #58 green,
#47 blue - as per-channel transmittances applied to scene light before
the film stage, exposure renormalized by the photometric filter factor
(as a metering camera compensated). On three-channel input this is the
correct first-order spectral model: orange and red darken blue skies
through black-and-white film exactly as they did on Tri-X; green
lightens foliage. On color stock the result is the strong cast those
filters always produced there. Transmittance triplets are stylized from
published Wratten band curves, not measured.

## Silver grain and development edge effects (1.16.0)

`--grain silver` is a first-order model of granularity, not measured
RMS granularity curves. Amplitude follows binomial statistics of the
developed fraction, tempered to `(4u(1-u))^0.75` for the print/scan
slope that falls away at both ends. Texture follows exposure through
two correlated Gaussian fields, coarse (sigma 0.6 x the camera's grain
scale) and fine (0.3 x), blended with variance-preserving weights
`sqrt(1-t)` and `sqrt(t)` where `t` is display value raised to a power
that grows with push; the physics is that the large fast crystals
develop first. Color stock couples three layers at 0.7 minus the
camera's `grain_chroma`, with the blue-sensitive top layer weighted
1.18 relative to red 1.00 and green 0.92 (luma RMS preserved). The
absolute amplitude is calibrated to match the classic model's RMS at
mid gray for the same camera and film, so the film-stem grain ladder
of 1.14.0 carries over unchanged.

`--edge` is the steady-state local developer exhaustion model
`D' = D (1 - g Dbar) / (1 - g D)`, `g = 0.16 x amount`, with `Dbar`
a triple box blur of display density over a 0.15 mm diffusion length
on the 35mm diagonal (three box passes approximate a Gaussian). The
diffusion length and `g` are stylized from the published order of
magnitude of adjacency effects in dilute and stand development, not
fitted to microdensitometer traces.

## The scene-linear door (1.17.0)

Decoders follow the public references: TIFF 6.0 and the DNG 1.4
specification for the container, levels and color tags; ITU T.81 for
lossless JPEG (process 14, predictors 1-7, point transform); and Dave
Coffin's dcraw for Nikon's compressed scheme - the six Huffman trees,
the `vpred`/`hpred` predictor layout, the linearization curve and split
row of the lossy variant, and `maximum = curve[max-1]`. The camera->sRGB
recipe is dcraw's: `cam_rgb = ColorMatrix(XYZ->cam) x (sRGB->XYZ)`,
rows normalized to sum 1, inverted.

NEF carries no color matrix. The table in `src/core/rawdec.c` holds
Adobe-style matrices (x1e4) for the D610/D600, D3200, D3300, D750,
D7000, D800 and D90, checked against LibRaw's `colordata.cpp` (the
dcraw `adobe_coeff` table) in 1.22.2; the D610 entry had been wrong
before that. The D610 path as a whole - Nikon decoder, black (none:
the D610 subtracts it in camera), as-shot WB, matrix, image-area crop
- was then compared with LibRaw over a full 24 MP frame: mean absolute
difference 1.7e-5 in linear sRGB, i.e. LibRaw's 16-bit quantization.
A wrong entry shifts hue a little, never brightness or neutrals (the
recipe forces camera white to RGB white). Add models from the same
table.

1.27.0 adds the Z family from the same file: Z f, Z fc, Z 6 (also the
Z 6 II) and Z 5. None has been checked against a file here; the Z f
entry is the one that matters for this project and awaits a NEF (the
Z f's lossless-compressed NEF is the format the decoder knows; its
High Efficiency NEFs are a licensed codec and are refused). The Z f's
image-area entry (6048x4032 out of the 6064x4040 Z 6 readout) is a
fallback only used when the file declares no crop.

## Lens profiles (1.27.0)

`src/core/lensdb.c` holds, per lens, the corner distortion (as the
fraction the distortion option undoes: 0.033 for 3.3% barrel) and the
corner falloff in stops wide open at a few focal lengths, interpolated
between them; falloff at smaller apertures decays as (f_open/f)^1.5,
floored at a fifth, which tracks published charts to about a quarter
stop. The figures are read off review test charts (Photozone /
OpticalLimits, Lenstip, DxOMark) and rounded, not measured here:
AF-S 24-120mm f/4G ED VR, AF-S 50mm f/1.4G, AF-S DX 18-55mm f/3.5-5.6G
VR, and for the Z f the NIKKOR Z 24-70mm f/4 S, Z 40mm f/2 and Z 28mm
f/2.8. A lens is matched by its EXIF specification (focal range and
maximum apertures: LensSpecification, or Nikon's unencrypted lens tag
0x84), which needs no serial-number decryption; a manual lens records
none and gets no profile. They are a starting point for the sliders.

## Real lenses (1.37.0)

`--glass NAME` takes the picture through a real lens; `src/core/glass.c`
holds the table and `apply_glass()` in `src/core/pipeline.c` the stage.
This is the opposite direction from the lens profiles above: those take a
lens's faults out of a raw file, these put a chosen lens's faults in.

### What is measured, what is stated by the maker, and what is not

Each lens carries a grade, shown by `polajuice lenses`:

- **A** - distortion, falloff and lateral color measured on the lens's own
  format, and the resolution from the maker's specification.
- **B** - some of those measured; the rest from published tests of the
  lens or of its design.
- **C** - no bench data found: the figures follow published descriptions
  and what the optical design does.

Three kinds of figure are in the table and it matters which is which:

1. **Measured** (distortion, falloff by aperture, lateral color): from the
   Lensfun database's calibrations, which are fitted to photographs taken
   with one copy of the lens. <https://github.com/lensfun/lensfun>
   (`data/db/*.xml`; the database is CC BY-SA 3.0, and these figures are
   derived from it).
2. **Maker's** (center and edge resolution of the Soviet lenses, in lines
   per millimetre): the factory specification, as collected from
   *Fotokinotehnika* (1981) at <https://esp.iki.fi/soviet-lenses.html> and
   for the Helios-44-2 and Industar-61 L/Z at
   <https://allphotolenses.com/lenses/item/c_133.html> and
   <https://allphotolenses.com/lenses/item/c_343.html>. The sources do not
   say at what aperture or on what film; they are taken as wide open, which
   is how such specifications were written.
3. **Set by judgment** (glow, swirl, axial color, and the resolution of the
   lenses with no maker's figure): chosen to agree with what published
   tests and sample pictures show, on the same scale as the maker's
   figures. They are not measurements and are the first thing to correct
   when a bench figure turns up.

### How a calibration becomes one number

- **Distortion.** Lensfun stores a polynomial in the radius. It is reduced
  to what a test chart reports - how far a line along the long edge bends,
  the corner against the middle of the edge (`f(corner)/f(edge) - 1`) - and
  that to the corner's displacement as a fraction of the half-diagonal for
  a pure third-order lens (`k = -TV / 0.692` on a 3:2 frame). The check:
  the Minolta AF 50mm f/1.7 gives -0.28% this way and LensTip measured
  -0.30% on the same format
  (<https://www.lenstip.com/121.6-article-A_history_of_Sony_Alpha_-_Minolta_AF_50_mm_f_1.7_versus_Sony_DT_50_mm_f_1.8_SAM_Distortion.html>).
  A calibration made on a smaller sensor than the lens's format is carried
  outward with the square of the crop factor.
- **Falloff.** Lensfun's vignetting polynomial gives the loss at the corner
  and at half field for each calibrated aperture; both are kept, so the
  shape is right (wide open the loss spreads across the frame; a stop down
  it has retreated to the corners). The stage uses
  `stops(r) = a r^2 + b r^4` through those two points and interpolates
  between apertures along the stops. Only full-frame calibrations are used
  as they stand: the same lens calibrated on APS-C cannot be extended to
  the corners of the full frame by its polynomial (the Helios-44M-4 reads
  0.75 stops at the APS-C corner and 1.73 at the full-frame corner; the
  polynomial fitted on APS-C would predict 0.70).
- **Lateral color.** Lensfun's red and blue magnifications against green,
  with the cubic term folded in at the corner.
- **Resolution to blur.** A lens resolving R lines/mm is taken as a
  gaussian whose contrast has fallen to a tenth at R: sigma = 0.34 / R mm.
  Diffraction, 0.42 x 0.55 um x f-number, adds in quadrature. Between wide
  open and the best aperture the resolution rises with the square root of
  the stops closed, since most of the gain comes in the first stop.
- **Veiling glare.** From the construction: each pair of air-glass
  surfaces returns R^2 of the light to the film, with R = 4.5% for bare
  glass, 1.4% for a single coating and 0.4% for a multi-coating, added to
  what the barrel scatters (4%, 1.5%, 0.5%). Six elements in four groups,
  single-coated: 28 pairs x 0.0002 + 0.015 = 2.0%. The TV lenses are set
  higher, as their reviews describe.
- **Glow** falls with the cube of the aperture, **axial color** with its
  square, **swirl** in proportion.

### Lens by lens

| Lens (`--glass`) | Grade | Measured | From elsewhere |
| --- | --- | --- | --- |
| `rokkor-50` Minolta MD Rokkor 50mm f/1.7 | B | distortion, lateral color and APS-C falloff of the Minolta AF 50mm f/1.7, the same 6-element, 5-group formula (Lensfun `slr-konica-minolta.xml`) | full-frame falloff: the APS-C 0.76 stops scaled by the 2.3 the Helios shows between the two formats; 6 elements in 5 groups, multi-coated (<https://minolta.su/minolta-md-50mm-f1-7/>, <https://kenrockwell.com/minolta/5017.htm>); resolution set by judgment |
| `helios-44` Helios-44-2 58mm f/2 | A | distortion, falloff at f/2 to f/16, lateral color, full frame (Lensfun `slr-ussr.xml`, Helios-44) | 38/20 lines/mm (allphotolenses); field curvature "quite high", axial color "massive" at f/2, 1.7 EV of falloff at f/2 agreeing with Lensfun's 1.67 (<https://opticallimits.com/vintage/vintage-lens-test-helios-44m-4-58mm-f-2/>) |
| `helios-40` Helios-40-2 85mm f/1.5 | A | distortion, falloff at f/1.5 to f/22, lateral color, full frame (Lensfun) | 32/16 lines/mm (Fotokinotehnika) |
| `takumar-50` Super-Takumar 50mm f/1.4 | B | distortion and lateral color (Lensfun `slr-pentax.xml`, Super-Takumar); falloff of the SMC Takumar 50mm f/1.4, full frame | the yellow cast of a browned thorium element, up to a stop and more of light lost in bad copies (<https://fstoppers.com/historical/why-your-vintage-lens-might-be-radioactive-717878>); the cast's depth and the resolution set by judgment |
| `nikkor-50` Nikkor 50mm f/1.4 AI-S | B | distortion, falloff at f/1.4 to f/4, lateral color, full frame (Lensfun `slr-nikon.xml`) | resolution set by judgment |
| `canon-fd-50` Canon FD 50mm f/1.4 S.S.C. | B | distortion, falloff at f/1.4 to f/5.6, lateral color, full frame (Lensfun `slr-canon.xml`) | resolution set by judgment |
| `tessar-50` Carl Zeiss Jena Tessar 50mm f/2.8 | B | distortion, lateral color, full frame (Lensfun `slr-zeiss.xml`) | falloff after the Industar-61, the same design at the same speed; resolution set by judgment |
| `industar-50` Industar-50-2 50mm f/3.5 | A | distortion, falloff at f/3.5 to f/8, lateral color, full frame (Lensfun) | 57/26 lines/mm (Fotokinotehnika) |
| `industar-61` Industar-61 L/Z 50mm f/2.8 | A | distortion, falloff at f/2.8 to f/8, lateral color, full frame (Lensfun `misc.xml`) | 42/30 lines/mm (allphotolenses) |
| `domiplan` Meyer-Optik Domiplan 50mm f/2.8 | B | distortion, lateral color, full frame (Lensfun `misc.xml`) | a triplet at f/2.8: center adequate, contrast low, corners poor, good by f/8 (<https://phillipreeve.net/blog/review-ttartisan-100mm-f-2-8-a-modern-and-affordable-trioplan>) |
| `mir-1` Mir-1B 37mm f/2.8 | A | distortion, falloff at f/2.8 to f/8, lateral color, full frame (Lensfun) | 55/35 lines/mm (Fotokinotehnika, Mir-1) |
| `summicron-50` Leica Summicron-M 50mm f/2 | B | distortion, lateral color, full frame (Lensfun `rf-leica.xml`) | falloff and resolution set by judgment, as a well-corrected f/2 Gauss |
| `jupiter-8` Jupiter-8 50mm f/2 | B | - | 30/14 lines/mm (Fotokinotehnika); the rest from the Sonnar design (six elements in three groups: few surfaces, so little veiling glare) |
| `jupiter-3` Jupiter-3 50mm f/1.5 | B | - | 30/14 lines/mm (Fotokinotehnika); the rest from the Sonnar design |
| `holga` Holga 60mm f/8 | C | - | a single plastic meniscus marked f/8 that works near f/13, on 56 x 56 mm film (<https://en.wikipedia.org/wiki/Holga>); everything else from what one uncorrected element does |
| `fujian-35` Fujian 35mm f/1.7 | B | distortion and lateral color on Micro Four Thirds (Lensfun `misc.xml`, Fujian 35mm f/1.7), carried to APS-C | made for a 2/3-inch tube with an 11 mm image circle (<https://forum.mflenses.com/fujian-35mm-f-1-6-c-mount-for-aps-c-t77426,start,25.html>); "very extreme" field curvature, a small sharp center, low fringing (<https://lensporn.blogspot.com/2011/12/review-fujian-35mm-f17-c-mount-cctv.html>); corners one to three stops down (<https://www.dpreview.com/forums/post/41562775>) |
| `fujian-25` Fujian 25mm f/1.4 | C | - | made for a 1/2-inch sensor; heavy vignetting in the corners of Micro Four Thirds, heavy veiling flare, high field curvature (<https://lenscraze.blogspot.com/2013/12/tv-lens-25-mm-114-aka-fujian-c-mount.html>, <https://allphotolenses.com/lenses/item/c_1899.html>) |
| `kinon-50` Meyer Kinon Superior 50mm f/1.6 | C | - | a projector's Petzval: no diaphragm, sharp in the center only, no sharp edges over the full image circle, not quite covering the full frame at infinity (<https://phillipreeve.net/blog/projector-lenses-reviving-the-joy-of-old-petzval-lenses-guest-article/>, <https://www.35mmc.com/05/08/2026/projector-lenses-my-drug-of-choice/>) |
| `meostigmat-50` Meopta Meostigmat 50mm f/1.3 | C | - | a cinema projection lens, not a Petzval, that "virtually covers" the full frame and is soft off-center (the same phillipreeve.net article) |
| `pentacon-av-80` Pentacon AV 80mm f/2.8 | C | - | a slide projector's Cooke triplet without a diaphragm; reasonable sharpness, glow on light parts, soap-bubble highlights (the 35mmc article; <https://allphotolenses.com/lenses/item/c_4130.html>) |

### What is not emulated

A photograph already taken has no depth. Depth of field, the shape of
out-of-focus highlights (soap bubbles, cat's eyes, the swirl of a
*background*) and focus breathing are therefore not here. What a lens does
to a flat subject is: the swirl that remains is the tangential smear of
astigmatism and field curvature toward the edge of the frame. Flare
*ghosts* (the images of the aperture opposite a light source) are not
drawn; the veil is. Each lens is described on one format, and the picture
is taken to be that whole frame.

## Highlight reconstruction (1.27.0)

The raw door clipped every sensor channel at white (dcraw's default),
which paints a blown sky cyan or magenta once the white-balance gains
differ. With `recover` above 0 a clipped channel is rebuilt toward the
mean of the unclipped ones (the ones still carrying the light): the
highlight goes neutral and keeps its brightness, up to 1.6x sensor
white, which the scene shoulder then rolls in. Where every channel is
gone the pixel is held at that cap, so a blown core never reads darker
than its reconstructed rim. The amount blends between the two, and 0
is byte-identical to earlier releases.

The image area of bodies that declare none in CropHiSpeed comes from
a table keyed by model and raw size. The D600/D610 line is measured:
of the 6080x4028 readout, the rightmost 46 columns are masked (8 black
reference columns at 600, 6 junk columns, 32 dummy columns at 1) and
no rows; the picture is 6034x4028, as LibRaw delivers. The side of the
masked band is read from the samples by the band's darkest line.

Opening raw one stop up is a choice, not a measurement: cameras place
middle gray roughly 2.5-3.5 stops below sensor white, so +1 lands it
near sRGB's 0.18 for a typically exposed frame and leaves a stop of
headroom for the shoulder. The shoulder is identity to 0.75 and
`k + (1-k)(1 - e^{-(x-k)/(1-k)})` above, C1 at the knee, asymptote 1.

Highlight handling: a sensor channel at white is clipped to neutral
white after white balance (dcraw's mode 0). The synthetic test files in
`tests/raw/` are generated by `tools/make_test_raws.py`; the DNGs
declare `ColorMatrix1 = XYZ->sRGB` so the recipe composes to the
identity and decoded pixels must equal the scene exactly.

## Threads and the sRGB tables (1.18.0)

No model change. The transfer tables replace powf with linear
interpolation on 8192 cells; the encode curve's steep region lies
inside its linear segment (below 0.0031308, the first 25 cells), so the
worst interpolation error, just past the knee, is under 2e-5. The
8-bit decode uses an exact 256-entry table. Row-band threading changes
no arithmetic; the vertical box-blur pass was rewritten to sweep rows
while keeping each column's running sum and update order, which is why
it stays bit-identical and runs several times faster.
