# Polajuice — the juice package

**New here? Read [the guide](docs/GUIDE.md)** ([PDF](docs/GUIDE.pdf)): it
starts with one command and a picture, teaches the photography behind
the controls (exposure, tone, color, file formats, film), explains every
option with an example, and ends with advice on style. This README is
the reference and the design notes.

One engine, two front-ends: **polajuice** for stills, **superjuice** for
movies. Both are thin drivers over the same core (`libpolajuice.a`) and
the same four-axis model — camera, film, developing, age — so a look
tuned on a photograph renders identically on every frame of a film, and
`make` builds both binaries from one tree.

Polajuice is a small, modern C library and command-line program for turning
clean digital photographs into modeled photographic processes. It treats a
look as an ordered pipeline—camera, emulsion, development, print/scan and
age—rather than as a bag of unrelated filters.

The engine reads and writes JPEG, PNG and PPM directly; the format is chosen
from the file extension, JPEG loading honors the EXIF orientation tag, and the
only build requirements remain a C17 compiler and `libm` (JPEG/PNG codecs are
the vendored public-domain stb single-header libraries in `third_party/`).
The processing core works in linear floating-point RGB and includes film-like
tone response, color matrices, optical softness, vignette, halation,
luminance-dependent grain, square crops, exact-proportion instant-print
framing, an age stage and standard `.cube` 3D color LUTs. Raw files (Nikon
NEF, DNG) open through a scene-linear door. HEIC is an HEVC image and is
not decoded here by design (an HEVC decoder is the one dependency the
project will not carry); the CLI and `polajuice serve` convert it on the
way in when `heif-convert` (libheif-examples) or ImageMagick is installed,
writing `NAME_from_heic.jpg` beside the source, and refuse it with the
ways in otherwise. TIFF and ICC remain future work.

## Build

```sh
make                 # polajuice, superjuice, libpolajuice.a (C17, no dependencies)
make check           # the test suite
make install         # to ~/.local: binaries, data, man pages, and the film library
make guide           # rebuild docs/GUIDE.pdf and its pictures (python3, Chrome)
make qt              # optional: polajuice-qt, the desktop window (needs Qt 6 or 5)
```

`make install` puts `polajuice`, `superjuice` and `super8ify` in
`~/.local/bin`, the print stocks and the workspace page in
`~/.local/share/polajuice/`, the man pages in `~/.local/share/man/man1/`
(`man polajuice`), and fills `~/.local/share/polajuice/luts/` with the
film library: a library already fetched into the source tree is copied,
the rest is downloaded. `make install-files` is the same without the
network, `make uninstall` removes all of it, `make install PREFIX=/usr/local`
installs system-wide, `make install-dev` adds the header and the static
library. Bash and zsh completion for both tools (commands, options,
cameras and films, read from the binaries) go under `share/` with the
rest; zsh needs that `site-functions` directory on its `fpath`. Installed, the tools run from any directory and find their
assets through `$POLAJUICE_*`, `./data` and `./web` when in a checkout,
`~/.local/share/polajuice`, then the build's datadir; `polajuice paths`
shows the result.

## superjuice: movies

A taxonomy note on movie cameras, because honesty is house policy.
Three tiers: **motion-native** (super8, technicolor-3strip - movie
formats, full stop), **motion-plausible** (the 35mm family - 35mm is
the cinema gauge, and cinestill-night is literally motion-picture
stock), and **motion-counterfactual** (toy-camera-120, disposable-flash,
midcentury-rangefinder, autochrome - cameras that never advanced a
frame in history). superjuice refuses only the instant still cameras, where the output
medium cannot do motion: a Polaroid print is constitutionally a single
frame. History supplies exactly one exception, and it is in the camera
list: **polavision**, Polaroid's 1977 instant movie system - additive-
color phototape in a sealed cassette, self-developed in ninety seconds,
projected dim through its own player, off the market by 1979. Dim,
muted, softly flickering, with Autochrome-descended colored grain: Land's
magnificent folly, and the one true instant movie camera. Counterfactuals roll freely with a one-line disclosure -
"never shot motion; treating it as an imaginary movie camera" - because
they violate history, not physics, and imagining the movie camera
Lumiere never built from his own Autochrome plates is half the fun.

One command, movie in, vintage movie out:

```sh
./superjuice clip.mp4 -c super8 --age 0.3
# -> clip_super8.mp4, audio passed through untouched
```

superjuice drives FFmpeg itself (decoding, H.264 encoding at `--crf 18`
by default, audio passthrough); it needs `ffmpeg` on PATH and tells you
so if it is missing. All the stills options apply: `-f` for the film,
`--develop`, `--crop`, `--age`, `--grain`, `--grainamount`, `--grainsize`, `--glass`, `--aperture`, `--edge`, `--strength`,
`--seed`, `-o` for an explicit output path. For custom pipelines (different codecs, filters, no
re-encode of your choosing), plumbing mode remains: with no input file,
superjuice reads YUV4MPEG2 on stdin and writes it on stdout, and the
engine itself stays dependency-free:

```sh
ffmpeg -v error -i clip.mp4 -f yuv4mpegpipe -pix_fmt yuv420p - \
  | ./superjuice -c super8 --seed 7 \
  | ffmpeg -v error -f yuv4mpegpipe -i - -i clip.mp4 \
           -map 0:v -map 1:a? -c:v libx264 -crf 18 -c:a copy vintage.mp4
```

The temporal axis is what makes footage read as film rather than a
filtered video: **frame-decorrelated grain** (real grain "boils" — every
frame's crystals are new, which falls out of the engine's seeded grain
as `seed ⊕ frame`), **gate weave** (the frame drifts subpixel in the
transport gate), and **exposure flicker** (uneven camera speed). Weave
and flicker are per-camera character — super8 carries the most,
autochrome flickers like the hand-cranked process it was,
technicolor-3strip runs steady as the studio machine it was — and every
camera gets boiling grain. All options match polajuice (`-f`,
`--develop`, `--age`, `--strength`, compatibility rules included);
instant cameras are refused, since a Polaroid is a still print. Stills
rendering is untouched: the temporal stages only run in movie mode, and
polajuice output is bit-identical to 1.1.0. Rough throughput is around
a second per 1080p frame — preview at proxy resolution, render final
overnight, as film labs always did.

### One command to 1962: scripts/super8ify.sh

```sh
scripts/super8ify.sh IMG_5048.MOV
# -> IMG_5048_super8.mp4: 18 fps, 720p, Kodachrome 64, aged, with
#    magnetic-stripe sound if audiotard is installed
```

The script drives the whole reel: video through superjuice (frame rate,
proxy scale, gate, grain, weave), sound through
[audiotard](https://github.com/micomrkaic/audiotard) - the same
dependency-free C17 philosophy applied to audio: tape wow and flutter,
hiss, a small tube amp, projector-speaker bandwidth. Every choice is an
environment knob (CAMERA, FILM, AGE, SEED, FPS, HEIGHT, WOW, FLUTTER,
SILENT=yes for period-correct silence); without audiotard, set
SILENT=yes or let a soundless input produce a silent reel naturally.
Super 8 was silent for most people anyway - the stripe is the luxury
option, then as now.

Building requires only a C17 compiler and `libm` (see Build above);
`make wasm` builds the same engine for the browser (wasi-sdk; see
docs/WEB.md). The web build renders entirely client-side — drop a photo on the page,
pick a camera and film, download the result; pixels are byte-identical to
the CLI for the same inputs and seed.

## Use

List the nine built-in cameras and their canonical films:

```sh
./polajuice cameras
```

A look is a **camera** plus a **film**. The camera (`-c`) is the format and
process archetype: optics, grain, flash, framing, age. The film (`-f`) is the
color chemistry, a `.cube` 3D LUT named by stock and found automatically in
the film library (`data/luts/` in a checkout, `~/.local/share/polajuice/luts/`
once installed, populated by `make fetch-luts` / `make install`; override the
location with `$POLAJUICE_FILMS`). Every camera has a canonical film applied
by default when installed, so the everyday command is just:

```sh
./polajuice apply IMG_2041.jpg -c polaroid-600
# -> IMG_2041_polaroid-600.jpg, graded through polaroid_px-680.cube
```

Choose a different stock by name (case-insensitive substring; exact stem
wins; ambiguity lists candidates) or by path, list what is installed with
`polajuice films [filter]`, or force the built-in scalar color engine:

```sh
./polajuice apply IMG_2041.jpg -c 35mm-negative -f portra_800
./polajuice apply IMG_2041.jpg -c bw-35 -f ./my_custom.cube
./polajuice apply IMG_2041.jpg -c polaroid-600 --no-film
```

The output format follows the output extension; when `--output` is omitted
the result lands next to the input as `<input>_<camera>.<ext>` in the
input's own format. The 0.3.x flags `-p/--preset/--lut` remain as quiet
aliases.

Apply a commonly used film-emulation LUT for the stock tone/color transform
while retaining Polajuice's preset-specific lighting, input balance, optical,
grain and framing stages. Supplying a LUT replaces the entire built-in stock
stage so its tone curve is not applied twice; it no longer suppresses direct
flash or other camera stages:

```sh
./polajuice apply IMG_2041.jpg -c polaroid-600 -f px-70 -o polaroid.jpg
```

G'MIC publishes downloadable `.cube` versions of its established film CLUTs,
including Polaroid Px-680, Px-70 and warm/cold variants:

<https://gmic.eu/color_presets/instant_consumer_sample_1.html>

Download `.cube` packs for all preset families into `data/luts/`
(G'MIC publishes them in `.cube` form directly); add `--rawtherapee` to
`scripts/fetch_luts.sh` to also fetch and convert the 402 MB RawTherapee
HaldCLUT collection via `tools/haldclut2cube.py`:

```sh
make fetch-luts
```

Partial-strength render:

```sh
./polajuice apply IMG_2041.jpg -c polaroid-600 --strength 0.75
```

Sample photos ship in `web/samples/` (six of the author's own, CC BY 4.0):
the web page shows them as a click-to-load strip with a suggested camera
per photo, and CLI users can run e.g.
`./polajuice apply web/samples/classic-jaguar.jpg -c technicolor-3strip`.

HEIC goes through an installed converter on the way in (see *HEIC from
a phone* below). JPEG, PNG and PPM are treated as 8-bit sRGB at the
boundary and converted to linear RGB for processing; they render
exactly as they did before raw input existed.

### The scene: adjustments before the camera

Nine knobs act on the light before the camera stage, all scene-linear,
all identity at zero, so they describe the scene and the framing and
leave the film to do what it does. `--temp` and `--tint` are white
balance in stops of channel ratio (+1 temp a stop warmer); `--red`,
`--green` and `--blue` are the same light named by channel, a stop each
(+1 doubles that color; all three up one is `--ev 1`), for those who
think in the three colors rather than in warmth and tint; `--black`
sets the black point (crush or fog); `--shadows` lifts or drops the
bottom stops with a soft knee, hue and saturation kept; `--highlights`
moves the raw shoulder's knee (scene-linear input only, since a JPEG
has no headroom); `--contrast` is a log gamma about middle gray on
luminance; `--grad`, `--gradangle` and `--gradpos` are a graduated
neutral-density filter - the one you would have put on the lens for
that sky - with its density, its dark edge and where the transition
sits. The page has them in the Scene group, the recipe carries them
as keys, brackets step the ones that matter (warm/cool, shadows,
contrast, grad). Not here, deliberately: saturation, curves, split
toning, local brushes - the film's business, or another program's.

### Lens and framing

Before the scene: `--denoise` blurs the color planes over about 2 px
per unit at full size and leaves luminance alone (for high-ISO raw,
before the grain models add their own); `--distortion` is a radial
correction (+ undoes the barrel of a wide zoom, - pincushion);
`--devignette` lifts the corners by that many stops; `--rotate`
straightens in degrees (+ clockwise; the corners outside come in
black); `--trimx/--trimy/--trimw/--trimh` cut a window of the frame in
fractions, before the camera's format crop. The page's *Lens &
framing* group has them, with the trim as four margins. The geometry
line records the trim and the straightening, so the wipe lays the
original over a straightened, trimmed render turned and offset to
match.

Added in 1.27: `--keystonev`/`--keystoneh` correct perspective (+
widens the top, or the left, edge; the stretched edge's sides run off
the frame, so there are no empty corners to trim); `--sharpen` is
capture sharpening, an unsharp mask on luminance over about a pixel at
full size, for the softness of a demosaic; `--radial` with
`--radialx/--radialy/--radialsize` is a radial filter, stops inside a
soft ellipse (+1 lights the cat's face a stop); `--recover` rebuilds
clipped raw channels from the unclipped ones so a blown sky goes
neutral and bright instead of cyan; and `--lens auto` reads the raw's
lens and focal length and sets `--distortion`/`--devignette` from a
small profile table (24-120/4, 50/1.4G, 18-55 VR, Z 24-70/4 S; see
docs/PRESET_SOURCES.md) where you left them at zero - `polajuice
inspect` shows what it would set, and the page offers it as *apply
profile*. Cross-processing on a black-and-white camera is dropped with
a note (nothing to cross), and the page greys it out.

### A real lens: `--glass`

A camera here has always had a lens of its own: a softness and a vignette
that belong to the format. `--glass NAME` puts a particular lens on
instead, with what that lens does at the aperture it is set to.

```sh
polajuice lenses
polajuice lenses rokkor
polajuice apply photo.jpg -c 35mm-negative --glass rokkor-50 -o rokkor.jpg
polajuice apply photo.jpg -c bw-35 --glass helios-44 --aperture 2.8 -o helios.jpg
polajuice apply photo.jpg -c 35mm-slide --glass kinon -o petzval.jpg
```

Twenty lenses: the Minolta MD Rokkor 50mm f/1.7, the Helios-44-2 and
Helios-40-2, the yellowed Super-Takumar 50mm f/1.4, the Nikkor and Canon
FD 50mm f/1.4, the Jena Tessar, two Industars, the Domiplan triplet, the
Mir-1B, the Summicron as a well-corrected reference, the Jupiter-8 and
Jupiter-3 Sonnars, the Holga's plastic meniscus, two Fujian C-mount
television lenses on sensors several times the size they were made for,
and three projection lenses with no diaphragm - a Meyer Kinon Petzval, a
Meopta Meostigmat f/1.3 and the Pentacon AV slide-projector triplet.

What a lens brings, and where it sits in the chain (after the light and
the filter, before the film):

| | |
|---|---|
| distortion | barrel or pincushion, the corners kept on the frame |
| falloff | stops lost at the corner *and* at half field, per aperture, so the shape is right: wide open it spreads, a stop down it has retreated to the corners |
| softness | a blur that grows from center to edge, from the lens's lines per millimetre; diffraction softens it again at f/16 |
| glow | the halo of spherical aberration wide open; a third of it is left a stop down |
| swirl | the tangential smear of astigmatism and field curvature toward the edge |
| color fringes | red and blue magnified differently from green; and blue focusing wider than green wide open |
| veil | veiling glare: a share of the frame's light laid over everything, most from bare glass |
| cast | the color of the glass (the Takumar's browned thorium element) |
| image circle | where it ends, for a lens on a bigger format than its own |

`--aperture F` sets the f-number; 0, the default, is wide open, where a
lens has the most character. `polajuice lenses NAME` prints the lens stop
by stop:

```
Helios-44-2 58mm f/2  (--glass helios-44)
  stop by stop
    f/     corners    half field   center    edge      glow    swirl
           (stops)    (stops)      (l/mm)    (l/mm)    (%)
    2      -1.67      -0.49        38        20        16.0    1.80
    2.8    -0.85      -0.08        46        29        5.8     1.57
    4      -0.46      -0.08        50        33        2.0     1.40
    8      -0.43      -0.08        53        37        0.2     1.20
```

The figures are measurements where measurements exist and say so where
they do not. Each lens has a grade: **A**, its distortion, falloff and
color fringes measured on its own format (the Lensfun database) and its
resolution from the factory specification; **B**, some of that; **C**,
none - the TV and projection lenses mostly, described from published
accounts and the optical design. `docs/PRESET_SOURCES.md` has the table,
lens by lens, and how each calibration became one number.

Two limits, both stated rather than hidden. A photograph already taken
has no depth, so depth of field and the shape of out-of-focus highlights
are not emulated: this is what a lens does to a flat subject. And a lens
is described on one format - its own, or for a TV lens the larger one
people put it on - and the picture is taken to be that whole frame.

The named lens replaces the camera's own softness and vignette; the
format's resolving power and everything the film does stay. It is in the
recipe (`glass=helios-44`, `aperture=2.8`), in superjuice and
`super8ify.sh` (`GLASS=`, `APERTURE=`), on the page (*Real lens*, with
the aperture's stops and a bracket across all twenty), and in the Qt
window's *Lens* tab. A LUT or darktable style made from a look carries
the lens's cast and nothing else of it, since nothing else of a lens is
a color.

### Looks for other programs: 3D LUTs and darktable styles

A look's color - white balance, exposure, the film (LUT or scalar
engine), print stock, development, age, a Super 8 frame's projected
color - can leave polajuice as a standard `.cube`:

```sh
polajuice lut -c 35mm-negative -f kodak_portra_400 --temp 0.3 -o portra_warm.cube
polajuice lut --recipe photo_super8.jpg -o reel.cube        # from any rendered JPEG
```

It is made by running a lattice (33 points a side; `--size` changes
it) through the pipeline with everything spatial left out, sRGB in and
sRGB out, so any editor with a LUT module applies it to a finished,
display-referred picture. Grain, softness, halation, vignette and the
frame are not color and are not in it.

For darktable there is more:

```sh
polajuice darktable --recipe photo_super8.jpg -o reel --install
```

writes `reel.cube` and `reel.dtstyle`. The style loads the cube in
darktable's *3D LUT* module and sets darktable's own *grain*,
*vignette* and - for a format that states its resolution, like Super 8
- *lowpass* from the camera, calibrated against polajuice's render on
a 24 MP frame. `--install` puts the cube under darktable's 3D lut root
folder (read from `darktablerc`; it tells you how to set one if there
is none) and the style in darktable's `styles/` folder; importing it
is darktable's step: lighttable > styles > import. Apply it after your
own development of the picture; it sits late in the pipeline, after
the tone mapping. Not carried: halation, a direct flash's falloff, the
instant print's frame, graduated and radial filters. Parameter layouts
are darktable 4.6's (newer releases upgrade them on import); checked
there end to end - darktable's render of the style lands within about
2/255 of polajuice's in color.

### The tone equalizer

The scene controls bend the tone curve in fixed ways: `--ev` slides it,
`--contrast` turns it, `--shadows` lifts its left half. The tone
equalizer reaches one part of it and leaves the rest alone. It is a
parametric equalizer on the scale of scene brightness instead of pitch:
four bands, each a bell with a lift, a center and a width.

    polajuice apply street.jpg -c 35mm-slide --tone1 1.2 --tone1width 1.5 --tone4 -0.7

`--tone1` .. `--tone4` are the lifts in stops (-2..2, minus cuts);
`--tone1at` .. `--tone4at` the centers in stops from middle gray (-8..4,
resting at -4, -2, 0 and +2); `--tone1width` .. `--tone4width` the
widths in stops (0.3..3, resting at 1). In stops,

    out = in + sum over bands of  lift * exp(-(in - center)^2 / (2 width^2))

It runs after `--ev` and before everything else, as a gain found from a
pixel's luminance and applied to its three channels alike: the film then
answers a differently lit scene, and the equalizer itself moves no hue
(a color's R:G:B ratios are unchanged to four digits, tested). A flat
band is no change to the bit wherever it sits. Centers are counted after
exposure, so the bands follow the middle gray you chose.

A bell's steepest slope is 0.607 lift/width; past -1 the curve would
fold and a darker tone come out brighter than a lighter one. So a band
is held to 1.48 stops per stop of width, and if bands of opposite sign
crowd together and still add up to a fold, all four are scaled back by
one factor. The steepest fall always keeps a tenth of the original
slope. `polajuice curves --table` prints the resulting curve, the bands
and whether one was held.

On the page the equalizer is a graph: the look's tone curve as the
engine computes it (`pj_tone_curve`; dashed with the tone controls at
rest, solid as set) with the four bands as numbered handles. Dragging
one sideways moves its center, up and down changes its lift (a stop per
28 graph units, the same everywhere on the curve), the wheel its width;
a double-click flattens it. The handles sit on the file's own scale, the
band's center less the exposure (and less the stop a raw file opens by).
The twelve values are recipe keys like any other, `superjuice` options
and `super8ify` variables, and they are in an exported LUT and darktable
style, being tone.

### Seeing what a film does: `polajuice curves`

A 3D LUT is not a curve, so one chart cannot show it. `curves` runs the
look's whole color path through a lattice and draws six views in one
SVG:

```sh
polajuice curves -c 35mm-negative -f kodak_portra_400 -o portra.svg
polajuice curves -c 35mm-negative -f kodak_portra_400 --vs kodak_gold_200 -o portra_vs_gold.svg --table
```

1. **Gray ramp** - R, G and B out against gray in: contrast, toe and
   shoulder, and where the three lines part, the color cast there.
2. **Around the hue circle** - how many degrees each hue is turned and
   how its chroma is scaled, with the hues named on the axis.
3. **Color plane** - an arrow from each color to where it goes.
4. **ColorChecker patches** - the move of each of the 24 patches as
   numbers: lightness, chroma %, hue degrees. `--table` prints these to
   the terminal (alone, without `-o`, if that is all you want).

5. **Spectral sensitivity of the rendered brightness** against
   wavelength, with the eye's V(λ) dotted for reference: how strongly
   light of each wavelength drives the result's brightness. A red
   filter on a black-and-white camera moves the curve toward red and
   takes it to nothing in the blue; an unfiltered panchromatic look
   sits on the eye's curve.
6. **By wavelength, the color** - white light with monochromatic light
   of each wavelength mixed in (excitation purity 0.20, the purest sRGB
   can hold at every wavelength) is followed through the look: how many
   nanometres its dominant wavelength moves, and how its purity is
   scaled. Given for 445-645 nm, outside which the hue of light barely
   changes with wavelength.

`--table` prints both as numbers per wavelength as well. A caution a
physicist will want up front: an RGB pipeline holds three numbers of a
spectrum, so the sensitivity in panel 5 is necessarily a combination of
the observer's three color-matching functions (it is computed from the
look's response to each primary around a middle gray: S(λ) = g · M
c̄(λ)). It is what the look does to a camera's rendering of each
wavelength, not a film's measured spectral sensitivity, and it is blind
to whatever sRGB does not encode - an infrared stock's infrared, for
one. CIE 1931 observer by the analytic fit of Wyman, Sloan and Shirley
(2013).

`--vs FILM` overlays the same look on another stock in thin lines and
adds its columns to the table (`--vs none` is the built-in scalar
engine). Hue and chroma are CIELAB's. Nothing in the chart depends on
telling colors apart: lines are labelled and dashed differently, and
the table is numbers. It takes the look as `apply` does, a recipe or a
rendered JPEG included.

### HEIC from a phone

An iPhone's default HEIC is an HEVC frame in an ISO-BMFF box. Three
ways in, in order of preference: shoot ProRAW (DNG, decoded natively),
or set Settings → Camera → Formats → *Most Compatible* for JPEG; let
polajuice convert it - with `heif-convert` (Debian/Ubuntu:
`libheif-examples`; Fedora: `libheif-tools`; Homebrew: `libheif`),
`heif-dec`, ImageMagick's `magick`/`convert` or macOS's `sips` on the
PATH, `polajuice apply photo.HEIC …`, `inspect` and the served
workspace convert the file once to `photo_from_heic.jpg` beside it
(reused while it is newer than the source, never listed in the strip
or picked up by a batch) and go on from there; or convert by hand with
the same tools. The browser page cannot call a converter, so it tells
the file by its `ftyp` box - whatever the extension - and says so; a
HEIC renamed `.jpg` is caught the same way everywhere.

### Raw input: the scene-linear door

`.nef` (Nikon) and `.dng` (Adobe, iPhone, most converters) open through
a second door that decodes the sensor data itself: dependency-free
TIFF walking, lossless JPEG and Nikon's Huffman scheme, black and white
levels, the as-shot white balance, the camera's color matrix (from the
DNG, or a small per-model table for NEF) and a bilinear demosaic. The
D610 path is verified against LibRaw over a whole frame (mean
difference 2e-5 in linear sRGB); other Nikon bodies use the same
dcraw matrices, unverified here.

```sh
./polajuice apply DSC_0412.NEF -c 35mm-negative -f portra_400
./polajuice apply IMG_0033.dng -c super8 --ev -0.5 --halation 1.5
./polajuice develop DSC_0412.NEF            # the straight print, no look
./polajuice inspect DSC_0412.NEF            # clipped fraction, mean level
./polajuice apply scan.tif --linear -c bw-35 # dcraw -4 -T, darktable linear
```

What changes with raw is where the highlights are. An 8-bit file has
already been through a tone curve and clipped at white, so halation and
the film curve work on a plateau. Raw comes in scene-linear with the
sensor's white at 1.0; the pipeline opens it one stop up, so that white
sits a stop above display white, and rolls that top stop in with a
shoulder after halation has seen it and before the film transforms,
which are display-referred. `--ev` moves from there. The practical
advice stands: expose a stop under in the camera and let the shoulder
bring the highlights back.

`--linear` takes a 16-bit PNG or uncompressed RGB TIFF as scene-linear
with no gamma decode, for exports that are already linear. A 16-bit file
from an ordinary converter is not that: it is display-referred with
better quantization, and goes through the normal door.

`--halation 0..2` scales the camera's glow on any input; it is at its
strongest from raw, where speculars still exist above white. Flash
cameras (the instant presets) clip at the flash stage before halation,
so they see less of the headroom.

Sensors read out masked columns and rows around the picture (the D610
delivers 6080x4028 for a 6016x4016 image), and the door cuts to the
image area before anything sees the samples: DNG's ActiveArea and
DefaultCrop tags, Nikon's CropHiSpeed in the MakerNote, and for the
bodies that write that tag without a crop (the D610 among them) a
table of image areas with the masked side read from the data (the
D610 masks 46 columns at the right, nothing else). The border never
reaches the demosaic, the statistics or the print.

The demosaic is bilinear, which fringes at hard high-contrast edges;
the camera softness stage and film grain cover most of it, and an
adaptive demosaic is on the roadmap. Clipped sensor channels are clipped
to neutral white (dcraw's default), not reconstructed.

## Presets

Presets are camera/format/process archetypes; film-stock color belongs in a
3D LUT paired with the matching archetype (see `data/presets/README.md` for
the pairing table).

- `35mm-negative` - clean 35mm color negative (was `consumer-35-warm`)
- `35mm-slide` - 35mm reversal slide (was `slide-classic`)
- `polaroid-600` - integral instant print with frame (was `polaroid-classic`)
- `super8` - 1.36:1 projector-aperture gate, coarse grain, halation (was `super8-classic`)
- `disposable-flash` - direct on-camera flash, dark falloff, soft lens
- `bw-35` - 35mm ISO 400 black-and-white (was `bw-documentary`)
- `toy-camera-120` - square, heavy vignette, plastic-lens softness
- `cinestill-night` - remjet-stripped cine stock rig, strong red halation
- `polaroid-sx70` - the earlier integral Polaroid: warmer, dreamier, slower
- `polaroid-packfilm` - peel-apart Land-camera prints, thin even border
- `midcentury-rangefinder` - late-30s/40s 35mm, uncoated-lens flare,
  canonical Kodachrome 64
- `technicolor-3strip` - the beam-splitter cinema camera: Academy gate,
  saturated dye-transfer color, near-zero grain
- `autochrome` - Lumiere plates, 1907-1930s: pastel palette, soft plate
  optics and pointillist *colored* grain (per-channel noise, the engine's
  `grain_chroma` axis)

## Architecture: the darkroom model

A render decomposes the way a film workflow does:

    raw   -> decode (NEF/DNG: black, white, white balance, matrix,
             demosaic; scene-linear, sensor white = 1.0)
          -> +1 stop and `--ev`
          -> halation (`--halation`), on the real highlights
          -> scene shoulder (rolls the top stop in; 8-bit input skips
             this stage and renders as before)
          -> L (a real lens, `--glass`: distortion, falloff, softness,
                glow, swirl, fringes, veil, cast - in place of the
                camera's own softness and vignette)
    image -> F (film color transform, a measured .cube LUT)
          -> E (development edge effects, `--edge`: developer exhaustion
                at boundaries - border, fringe and Eberhard effects)
          -> G (silver grain, `--grain silver`: the grains that form the
                image, coarse in the shadows and fine in the highlights)
          -> P (optional print/scan stock, a second chained LUT)
          -> develop (push/pull/cross chemistry)
          -> A (age: per-process differential dye fade)
          -> S (spatial effects: classic grain, halation, softness,
                vignette, flash, frames - always the camera's, never
                baked into cubes)

Two grain models. `--grain classic` (the default, unchanged since 1.0)
lays display noise over the finished picture at the end. `--grain
silver` generates the grain inside the film: developed-fraction
statistics set the amplitude (binomial, so paper white and deep black
stay quiet), and texture follows exposure - the large fast crystals
develop first, so low exposure is carried by the coarse population
alone and higher exposure fills in with fine grain. Because it forms
before the print stock, push and age, those act on it as they act on
the image: pushing favors the coarse population, an aged print carries
fogged grain. Color stock gets three partly correlated dye-cloud layers,
the fast blue-sensitive top layer grainiest; silver stock one luminance
field. Mid gray carries the same RMS in both models for the same camera
and film, so switching changes texture, not noisiness.

Two numbers set the grain itself, in either model. `--grainamount N`
is how much: a multiplier of what the camera, the film and the
development give, 0 none, 1 their own (the default), 2 double, up to 4.
`--grainsize N` is how coarse: a multiplier of the camera's grain size,
0.5 to 4, with the strength held - at 2 the same deviation is spread
over clumps twice as wide. On a flat gray field through `35mm-negative`
the grain's deviation is 1.7/255 at the default, 3.4 at
`--grainamount 2` and still 1.7 at `--grainsize 2`, where the
correlation between neighboring pixels goes from 0.03 to 0.65.
Classic grain is never finer than a pixel of the render, so a size
under 1 shows on the coarse cameras, with `--grain silver` and on big
pictures. Both are recipe keys, sliders on the page, `superjuice`
options, and go into the darktable style.

`--edge 0..2` is the developer running out where density forms.
Developer exhausts locally, so the dense side of a boundary sees
fresher developer and gains density (border effect), the thin side
loses a little (fringe), and a small dense detail gains most
(Eberhard). It is a first-order steady state, `D' = D (1 - g Dbar) /
(1 - g D)` with `Dbar` the density averaged over a 0.15 mm diffusion
length on a 35mm diagonal: multiplicative in density and asymmetric,
unlike an unsharp mask, and a uniform area maps exactly to itself. 1 is
a dilute developer, 2 stand development. Silver stock works on luma and
applies one gain to all channels; color stock works per dye layer, which
is how DIR-coupler interimage effects behave. Ignored for instant
cameras.

`--print NAME|FILE` chains a print emulsion after the film - the cinema
negative->print model (Vision3 through Kodak 2383 territory); print
stocks live in their own catalog category and their own selector on the
web, never mixed into the film list. Three clearly-labeled `synthetic_*`
placeholder prints ship in `data/prints/` (generated stylizations, not
measurements - the honest kind of battery included); measured 2383-class
cubes supersede them the moment they land in the library. LUT sampling uses tetrahedral
interpolation (the industry standard; better neutral-axis and hue
behavior than trilinear at the same cost).

Aging is per-process differential dye fade rather than a uniform wash:
slide films drift red-magenta as the cyan dye dies first, C-41 scans go
cool, instant prints amber, and black-and-white silver does not fade at
all - it only fogs, with a faint warm stain. The film's process (or the
camera's, when it implies exactly one) selects the profile, so the same
age slider tells a different, chemically plausible story on every
stock. Rates are stylizations of commonly described fade behavior, not
densitometry; sourcing honesty per look is tracked in
docs/PRESET_SOURCES.md, including which cubes are measured-from-film
versus inspired-by.

## Camera and film compatibility

Not every camera takes every film, and Polajuice enforces the physics
rather than letting nonsense pairings render silently. Three tiers:

**Sealed processes take no film at all.** For `autochrome` (Lumiere
plates) and `technicolor-3strip` (dye-transfer cinema), the process *is*
the medium - "Provia in an Autochrome" describes nothing that could
exist. The CLI refuses a `-f` for them with an explanation, and the web
page disables the film selector.

**Every other camera declares which film processes it accepts**, and only
matching films are offered or allowed:

| camera | takes |
|---|---|
| 35mm-negative, cinestill-night | color negative (C-41) |
| 35mm-slide, super8 | slide (E-6/K-14) |
| bw-35 | black-and-white |
| disposable-flash | color negative, black-and-white |
| midcentury-rangefinder, toy-camera-120 | slide, negative, black-and-white |
| polaroid-600, polaroid-sx70 | Polaroid integral only |
| polaroid-packfilm | peel-apart pack film only |
| autochrome, technicolor-3strip | none (sealed) |

The film's process is inferred from its place in the film library
(colorslide is slide, negative_old/new are C-41, and so on, with
stem-based overrides for instant stocks); a cube supplied by path from
outside the library has an unknowable process and is never blocked. On
the web, the film dropdown is rebuilt per camera to show only compatible
families - and enforcement is engine-deep, not just interface-deep: the
WebAssembly engine performs the same compatibility check itself, so the
artifact refuses nonsense pairings even when asked directly, exactly as
the CLI binary does. The full camera x family matrix is frozen as a
test that runs on every build; `polajuice cameras`, `describe` and the help panel all print a
"films:" line so nothing is left to guessing.

**Deliberate mismatches remain available, because darkrooms allowed
them.** `--any-film` bypasses every check - lomo culture is built on
wrong film in wrong places, and the engine should not be more dogmatic
than a lab. The one historically famous mismatch has first-class
support instead: slide stock through negative chemistry is exactly what
`--develop cross` emulates, and the film catalog's Cross-processed
family carries measured CLUTs of the real thing. Anachronisms (Portra
800 in the midcentury-rangefinder) pass freely: the film loads, and
history's blushes are not the engine's business.

One classification note for honesty's sake: `cinestill-night` is
physically a film trick (Vision3 cine stock with its anti-halation layer
removed) shot in an ordinary 35mm body; it lives in the camera list
because halation is an optical rendering trait, and it accepts C-41
negative films accordingly.

Development is its own axis too: `--develop` takes `normal`, `push+N`
or `pull-N` for any number of stops from -3 to +4 (`push+1.5` is fine),
`cross` (E-6 slide through C-41 chemistry) or `cross+N` for a pushed
cross process. A push is the net look of film shot N stops under and
developed N stops longer - the brightness comes out even, so it goes on
a normally exposed picture without touching `--ev` - and what it leaves
is more contrast and coarser grain; pull relaxes both, and cross gives
the shifted-color lomo signature; all apply after
the color stage so they compose with any film LUT, and all are refused
with a note for instant cameras, whose development happens inside the
film unit. Within -1..+2 the response is linear and renders exactly as
earlier versions did; each further stop counts 0.6 of one, the way a
third and fourth stop of push buy less contrast than the first two (the
developer has little left to bring up in the shadows) while the grain
keeps coarsening.

Every camera with a format of its own - the square of a 126 cartridge,
the 1.03:1 instant print, the 1.36:1 Super 8 gate, the Academy gate -
cuts that format from the middle of the input, which loses the edges of
a 3:2 or 4:3 frame. `--crop full` keeps the whole input at its own
aspect instead; an instant camera then puts its border around the full
frame. Cameras without a format crop are the same either way, and the
choice rides in the recipe as `crop=`. The
web page groups the film library into historical families (Kodachrome,
Ektachrome, the Portra generations, the Ilford speed ladder, the
Polaroid chemistries and more) with process labels and notes.

### The connoisseur tier

The staged catalog covers the icons from the standard fetch; the deep
cuts - Ektar, Acros, Scala, the infrareds (SFX, HIE, Rollei IR),
redscale, Natura - live in the RawTherapee Film Simulation Collection,
a 402 MB archive of largely measured-from-film HaldCLUTs. One command
unlocks them:

```sh
sh scripts/fetch_luts.sh --rawtherapee   # needs python3 + Pillow
```

The catalog is self-completing: those families are declared as glob
patterns, so whatever the collection's exact stems turn out to be, the
next release stages them into their proper process families - Ektar
beside the Portras, Acros beside Neopan 1600 (which ships in the
standard packs and is staged as of this release), the infrareds in
their own family. Nothing to edit; fetch, release, they appear.

Aging is not a camera: `--age 0..1` (a slider on the web) is a third axis
alongside camera and film - base fog with magenta drift, contrast decay
and desaturation that composes with any camera and any film, applied
after the color stage so it survives LUTs. `polajuice describe CAMERA`
and `polajuice cameras` print trait summaries generated from each
preset's own parameters, so the help always matches what renders.

The scalar defaults are conservative structural recipes grounded in the sources
listed in `docs/PRESET_SOURCES.md`; they are not presented as manufacturer
calibration data. Exact color emulation should use a reference 3D LUT. This is
the standard approach used by G'MIC and RawTherapee because a small collection
of saturation and white-balance sliders cannot describe film color adequately.

## The workspace and recipes

The page at <https://micomrkaic.github.io/polajuice/> is a workspace:
controls on the left grouped the way the pipeline runs (scene, camera,
film, development), a live preview that re-renders on every change,
original / A / current views with a pin for A/B comparison, a 1:1
toggle, a strip of loaded images and the samples, and the recipe.

A recipe is the whole look as `key=value` text (docs/RECIPES.md). The
engine writes it into every JPEG it saves, the page reads it back from
the render and shows it with the equivalent `polajuice apply` line, and
the CLI replays it:

```sh
polajuice apply IN.jpg --recipe look.recipe       # a saved look
polajuice apply IN.jpg --recipe render.jpg        # any polajuice JPEG
polajuice apply IN.jpg --recipe look.recipe --ev 0   # flags after it win
polajuice inspect render.jpg                      # shows what made it
```

Tune in the page, keep the look under a name, save the .recipe, run
the folder from the shell. `superjuice --recipe` and `RECIPE=` in
super8ify take the same files.

### Undo

Every change to the look on the page can be taken back: **undo** and
**redo** buttons above the picture, Ctrl+Z and Ctrl+Shift+Z (Cmd on a
Mac; Ctrl+Y redoes too), in the browser-only page and under `polajuice
serve` alike. A step is a *settled* state of the controls, not an event:
the controls must have been still for 350 ms, so dragging a slider across
its range is one step, and undoing in the middle of a gesture first makes
that gesture a step. A state is held as its recipe text (plus the film
menu's own choice, since "the camera's film" and that film by name are
one recipe and two intentions, and a loaded `.cube`, which a recipe names
but does not carry), and is put back through the same door a loaded
recipe comes in by. That is why everything is covered without each
control knowing about undo: the history listens at the one place every
change to the look passes, the refresh of the recipe box.

The buttons' tooltips say what a step would change ("undo: shadows 0.5
to 0"). The history is of the look, not of pictures, so it survives
choosing another photograph; it keeps 200 steps and lasts as long as the
page. The shortcuts work while a slider has the focus, which is when
they are wanted, and stand aside in a box of text, which has an undo of
its own.

### Comparing looks: wipe, histogram, loupe, bracket

Four tools on the view, all page-side (renders are unchanged):

- **Wipe** (`w`): two images and a divider, nothing else. The right
  side is the view (original / A / current, the buttons); the left side
  is the image chosen in the *left:* dropdown. Both are laid in one
  frame at the input's pixel scale so the two pictures coincide (a
  Polaroid's picture on the original's, a Super 8 band on its rows),
  each clipped to its side of the divider, and the stage shows through
  where an image has no pixels. Choosing for the left what is on view
  moves the choice to its counterpart, and the dropdown shows it. The comparison image is laid on the picture, not the box: the
  engine writes where the picture landed (crop and placement) as a
  comment line after the recipe in every JPEG, so a Polaroid's border,
  a Super 8 gate or the 126 square all line up, and two cameras with
  different formats compare on the picture.
- **Histogram and clipping**: a per-channel log histogram of what is
  shown, with the share of pixels clipped at white per channel and
  crushed at black; the *clipping* button paints them on the view, red
  for white and blue for black. On the native engine a raw input also
  reports the sensor's own numbers (mean in stops below sensor white,
  share at sensor white), so print clipping and sensor clipping are
  told apart.
- **Loupe** (`l`): a 320 px window at 1:1 of what is on view at full
  size - the current look, A, or the original (a raw's straight print)
  - for judging grain and edge effects without rendering full size by
  hand; each full-size image is made once per look.
- **Bracket**: nine renders of the current look stepping one knob
  (exposure, develop, strength, age, halation, edge, the scene and
  lens knobs) in a grid over the view; click a cell to take that
  value. On the native engine the nine take about a second; in the
  browser engine they take their time.
- **Contact sheet**: the bracket's *film stocks* axis renders the
  current look once per stock the camera takes - every C-41 negative
  for a 35mm camera, say - in one grid; click a cell to take that
  stock. The question it answers is "Portra or Gold on this one?"

### `polajuice serve`: the workspace on the native engine

The page on GitHub renders in WebAssembly, single-threaded. Served by
polajuice itself, it renders here, on every core, and sees your disk:

```sh
polajuice serve ~/Pictures/raw          # http://localhost:8000
make serve DIR=~/Pictures/raw           # the same
```

The page probes for the server on load and, finding it, sends every
render to it (the header says "native engine, N threads"). The
folder's images fill the strip (raw ones shown as straight prints),
"Export next to source" writes the full-size JPEG beside the original
with the recipe embedded, "Apply to folder" runs the current look on
every image, and kept looks are files in `looks/` under the served
directory, so they travel with the pictures. The page comes from the
installed web directory (or `web/` in a checkout; `--web PATH` overrides). A served render is byte-identical to the CLI's,
which the test suite checks. The server binds 127.0.0.1 only; a custom
.cube loaded in the page still renders in wasm, since the server has
no file for it.

### `polajuice-qt`: the same engine in a desktop window

![polajuice-qt: a photograph through a Helios-44-2, the lens tab open](docs/qt-window.jpg)

The page needs a browser and, for speed, a server beside it. `polajuice-qt`
is the third way in: a Qt window with the engine linked into it.

```sh
make qt
./polajuice-qt ~/Pictures/raw
make install-qt
```

It needs Qt's development files and a C++17 compiler (Debian and Ubuntu:
`apt install qt6-base-dev`; Fedora: `dnf install qt6-qtbase-devel`; macOS:
`brew install qt`); Qt 6 is preferred and Qt 5.15 will do (the tests pass on both). It is
optional and nothing else depends on it: `make`, `make check` and the
release are as they were, still C17 with no dependencies. `make install-qt`
adds the program, its man page and an entry for the applications menu.

What it is: the picture, and beside it the look in five tabs in the order
the light meets them - *Look* (camera, film, print stock, frame, exposure,
development, grain), *Light* (white balance both ways, the filter, tone,
the graduated and radial filters), *Tone* (the engine's tone curve with
the equalizer's four bands as handles to drag), *Lens* (a real lens and
its aperture, and the corrections) and *Frame* (straighten, keystone,
trim). Every slider has a box to type in, says what it does when the
pointer rests on it, and goes back to rest on a double-click of its name.
Above the tabs, the histogram and the share of the picture clipped. The
preview follows the controls at the size the window shows. Undo and redo
are steps of settled states, as on the page. *Open folder* puts a
folder's photographs in a strip; *Export* writes the full-size JPEG or
PNG; *Apply to folder* renders a whole folder with the look, each result
beside its source as `NAME_CAMERA.jpg`.

Comparing, as on the page (and with its keys):

![The wipe: a straightened Polaroid, border and all, against the file it came from](docs/qt-wipe.jpg)

- **Original / A / Current** choose what is on view. *Pin as A* (`P`)
  keeps the picture and its look; change things, and `A` flips between
  the pinned look and the new one. *Take A's look* puts the controls
  back. Holding `\` shows the file as it came.
- **Wipe** (`W`): two pictures under a divider you drag - the current
  look against the original, or against A - laid over each other from the
  engine's own geometry, so the photographs coincide even when one is an
  instant print with its border, a square crop, or a straightened and
  trimmed frame (the other is turned and offset to match).
- **Loupe** (`L`): a 300-pixel window under the pointer on the full-size
  render, one pixel to one, of whichever picture it is over. The full
  render is made once per look, and only while the pointer is on the
  picture, so it does not hold the preview up while you work the sliders.
  *Actual size* is the whole view at full size instead.
- **Bracket** (`B`): a grid of small renders stepping the control chosen
  beside the button - exposure, development, strength, age, halation,
  warm/cool, shadows, contrast, grain, the aperture of the real lens, and
  the rest - around its present value; click a picture to take that value.
  Two of the choices are **contact sheets**: every film the camera takes,
  and every real lens.
- **Looks** keeps the look under a name (`Ctrl+K`) and brings it back.
  A kept look is the file `looks/NAME.recipe` beside the pictures, which
  is where `polajuice serve` keeps and finds them too: a look kept in the
  window is in the page's list, and the other way about.

What it is not: a second implementation. The window holds a look as the
recipe's key=value pairs and hands them to the code the command line and
`polajuice serve` use (`src/cli/look.c`), so an export from the window is
the CLI's export to the byte, and `make check-qt` holds it to that. A
look made in the window is saved as a recipe and replayed anywhere
(`polajuice apply IN --recipe look.recipe`, `superjuice`, the page); a
recipe from anywhere, or any JPEG polajuice rendered, loads into the
window. *Copy the command* gives the `polajuice apply` line for the
picture on view. A control the engine gains later appears in the window
without being asked for, under its key's name, because the sliders are
checked against the engine's own table of keys.

Not in it: the page's clipping overlay, and a loaded `.cube` that is not
in the film library (name it with `polajuice apply -f FILE.cube`).

## Speed

Every image stage runs in row bands on one thread per core (POSIX
threads; `POLAJUICE_THREADS=N` overrides, 1 = serial). A band computes
exactly what the serial loop computed for those rows, in the same
order, so the output is bit-identical at any thread count - the test
suite renders at 1, 2 and 5 threads and compares bytes, and the wasm
engine, which has no threads, matches the native CLI byte for byte.
The sRGB transfer, which the pipeline crosses five or six times per
render, goes through 8192-cell interpolated tables instead of `powf`
(error under 2e-5, a hundredth of an 8-bit level; 8-bit input decodes
exactly). Against 1.17.1 a PNG render differs by at most one level on
a few thousandths of a percent of samples; JPEG output can show larger
local differences because a one-level change perturbs a DCT block.
The references in `tests/ref/` were rendered by 1.17.1 and pin this.
`POLAJUICE_PROFILE=1` prints every stage's wall time to stderr.
Raw decoding runs tile-parallel with banded conversion passes, and
JPEG output goes through polajuice's own band-parallel baseline
encoder (stb's arithmetic, so the same pixels; restart markers join
the bands, and the band height is fixed so the file does not depend
on the thread count).

## Design principles

- Deterministic output for a given seed, independent of traversal order.
- Luminance-only, midtone-biased grain rather than colored pixel noise.
- Direct-flash lighting is separate from film-stock color.
- Processing in the domain appropriate to the effect.
- A small public C API with no backend types exposed.
- Scalar reference implementations before SIMD optimization.
- Presets composed from camera, stock, processing, output and age components.
- No global mutable state.

See `docs/ARCHITECTURE.md`, `docs/PRESET_SOURCES.md` and `docs/ROADMAP.md`.

## License

GNU General Public License version 3 or later. See `COPYING`.

## Annex: which controls are the same control

polajuice has some thirty controls and fewer degrees of freedom. This
annex says which controls are *collinear* - exactly the same operation
in other coordinates - and which are *functionally linked* - different
operations that move the same thing in the picture. The identities were
checked on the engine itself (through `polajuice lut` and renders of
test fields); the figures are from those runs, and the exact ones are
pinned by the test suite.

### A. Exact identities

**1. `--filter` is `--ev`, `--temp` and `--tint` together.** All four
multiply the three channels by constants, so they live in one
three-dimensional space of channel gains. In stops,

    red   =  ev + temp/2 + tint/4
    green =  ev          - tint/2
    blue  =  ev - temp/2 + tint/4

and a lens filter is one fixed point in that space (its transmittances
divided by their luminance, so a filter never moves a gray). Solved for
the five filters:

| filter | ev | temp | tint | reachable with the sliders |
|---|---|---|---|---|
| yellow | -0.405 | +1.515 | -0.911 | yes: identical to 0.001/255 |
| orange | -0.528 | +2.644 | -0.843 | no (temp stops at 2) |
| red | -0.842 | +4.644 | 0 | no |
| green | -1.087 | +0.322 | -2.881 | no (tint stops at 1) |
| blue | +0.013 | -3.322 | +0.101 | no |

So `--filter yellow` and `--ev -0.405 --temp 1.515 --tint -0.911` are
the same picture, and on a black-and-white camera `--temp` and `--tint`
*are* a continuously variable filter: warm is yellow-orange, cool is
blue. The identity holds while `--black`, `--shadows` and `--contrast`
are zero (they sit between the exposure and the filter). One
difference: `--strength` scales the filter and leaves `--temp`,
`--tint` and `--ev` alone.

**1a. `--red`, `--green` and `--blue` are `--ev`, `--temp` and `--tint`,
without conditions.** The three equations above read left to right are
the definition of the channel controls: they are the channel gains
themselves, a stop each, and add to the other three in the exponent.
Solved the other way,

    ev   = (red + green + blue) / 3
    temp =  red - blue
    tint = (red + blue - 2 green) * 2/3

so `--red 1 --green 1 --blue 1` is `--ev 1` and `--red 0.5 --blue -0.5`
is `--temp 1`, both to the pixel, and `--red 0.5 --green -0.25 --blue
0.25` is `--ev 0.1667 --temp 0.25 --tint 0.8333` to one level's rounding
(two products of gains against one). Unlike the filter, all six sit
before the tone controls, so the identity does not depend on `--black`,
`--shadows` or `--contrast`. They exist because red, green and blue are
how a beginner thinks about color, and because three numbers read off a
gray patch can be corrected channel by channel; they add no freedom.

**2. `--shadows` is `--contrast`, from middle gray to four stops under
it.** Both scale the luminance in log space about middle gray (0.18);
contrast everywhere, shadows only below gray, saturating four stops
down. In that range

    --shadows s    is    --contrast c   with   c = 2 log2(1 - s/4)

(to 0.000/255 on the lattice: `--shadows -0.5` and `--contrast 0.34`
agree there; above gray they differ by up to 20/255, since only
contrast acts). The pair therefore spans two things, the slope below
gray and the slope above it, and `--contrast c --shadows 4(2^(c/2) - 1)`
is a contrast change confined to the tones above middle gray:
`--contrast 0.5 --shadows 0.757` leaves everything within four stops
under gray untouched.

**3. `--ev`, `--grad`, `--radial`, `--devignette` and the camera's own
vignette are one operation.** Each multiplies the light by a gain;
they differ only in where: everywhere, across an edge, inside an
ellipse, rising or falling with the square of the distance from the
center. So `--devignette` cancels a camera's vignette exactly at

    devignette = -log2(1 - vignette)

| cameras | their vignette | `--devignette` that removes it |
|---|---|---|
| 35mm-slide | 0.04 | 0.059 |
| technicolor-3strip | 0.05 | 0.074 |
| 35mm-negative, polaroid-600, cinestill-night | 0.06 | 0.089 |
| super8, polaroid-packfilm | 0.08 | 0.120 |
| bw-35, polaroid-sx70 | 0.10 | 0.152 |
| midcentury-rangefinder | 0.14 | 0.218 |
| autochrome | 0.15 | 0.234 |
| disposable-flash | 0.18 | 0.286 |
| polavision | 0.20 | 0.322 |
| toy-camera-120 | 0.45 | 0.862 |

(measured on a flat field for three of them: the corner comes back to
within 0.002 stops). This is exact with `--crop full`; with the
camera's own crop the correction is made on the whole input frame and
the vignette on the cropped one, so it is close but not exact. A raw
file's built-in stop (`.nef`/`.dng` open one stop up) is the same
`--ev` again.

**4. `--crop camera` is a centered `--trim` with `--crop full`.** The
camera's format crop and a trim to the same rectangle give the same
pixels, byte for byte (checked for 35mm-negative and super8), as long
as the margins are whole pixels; a half-pixel margin is rounded down by
the crop and to the nearest by the trim, which can shift the frame by
one pixel. `--trimw` or `--trimh` at 0 means no trim, whatever the
other three say.

### B. Functionally linked

**Brightness is moved by more than `--ev`.** On a middle gray:

| control | moves middle gray by |
|---|---|
| `--tint +1` / `-1` | -0.24 / +0.32 stops |
| `--temp +1` / `-1` | +0.09 / -0.05 stops |
| `--black +0.05` / `-0.05` | -0.38 / +0.27 stops |
| `--contrast`, `--shadows`, any `--filter` | 0 (they pivot on gray, or are normalized) |

So a strong tint or black-point change wants an `--ev` correction with
it; contrast, shadows and filters do not.

**Contrast has four controls and one camera.** `--contrast` (a power
law on scene luminance about middle gray, before the film),
`--develop` (push: +16% display contrast per stop about a fixed pivot,
+6% saturation, coarser grain; pull the reverse), `--age` (contrast
lost about mid-scale, with fog and fading), the camera's own curve, and
`--strength`, which blends that curve in. They are not interchangeable
- the first keeps the colors' ratios, development steepens each
channel and so saturates - but they all turn the same knob first.

**A push already contains its underexposure.** On film a push is
never done alone: the roll is shot N stops under and developed N stops
longer, and the two cancel at middle gray. `--develop push+N` is that
net result - the brightness comes out even, and what is left is what
the longer development leaves behind: +16% contrast a stop, +6%
saturation, coarser grain, each stop beyond +2 counting for 0.6. It is
applied to a normally exposed picture, with `--ev` left where the
picture looks right. Adding `--ev -N` to it counts the underexposure
twice: `--ev -1 --develop push+1` puts a mid-gray patch 19 lightness
units under, against 17 for `--ev -1` alone - darker and harder, not
truer. (What this leaves approximate: a pushed negative's shadows are
empty because underexposure put them on the film's toe; here the
contrast pivot stands in for that.)

**`--ev` decides what several other controls can do.** It places the
tones on the film's curve, so it changes contrast and saturation as
well as brightness. Halation feeds on highlights: on one test scene its
contribution was nil at `--ev -1` and grew by 70% from `--ev 0` to
`--ev +1`. On a raw file `--highlights` (the shoulder's knee) and
`--recover` (clipped channels rebuilt) act only on what `--ev` pushes
toward white.

**The black level has five hands on it.** `--black` (scene light,
before the film), `--shadows` (the tones under gray), `--age` (fog
lifts it), the camera's own black, and for Super 8 the projection
stage's lift. `--black` and `--age` pull in opposite directions at
opposite ends of the pipeline.

**Saturation has no control of its own.** It is set by the film and
moved, as a side effect, by `--develop` (push up, pull down, cross
strongly up), `--age` (down), `--strength`, the print stock, and Super
8's projection stage (down).

**Sharpness is settled by the camera, not by `--sharpen`.**
`--sharpen` and `--denoise` act on the input; the camera's softness
and, for a format with a stated resolution, its blur come after and
are much wider. Sharpening at 2 changed a 35mm-negative render by
3.6/255 on average and a Super 8 render by 0.6: five sixths of it is
lost under the format's own resolution. `--edge` (development edge
effects) raises contrast at edges too, after the blur, and survives.

**Grain** is the camera's amount times the film's character times
`--strength` times `--grainamount`, raised by a push and lowered by a
pull: five things multiplying one number, so `--grainamount 0.5` and a
camera with half the grain are the same picture. `--grainsize` is kept
off that axis on purpose - it rescales the amount so that the deviation
stays put and only the clump size moves - which makes amount and size
independent to within a few percent. `--grain` picks the model and
`--seed` only the pattern.

**Geometry is one resampling.** `--rotate`, `--distortion`,
`--keystonev` and `--keystoneh` are applied together and each trims or
stretches the frame, so they interact at the edges: a rotation trims
to the largest clean rectangle, and what `--trim` then removes is
measured on what is left.

### C. Controls that do nothing where they do not apply

| control | has no effect |
|---|---|
| `--highlights`, `--recover`, `--lens auto` | on anything but a raw file |
| `--develop`, `--edge` | on instant cameras |
| `--develop cross` | on a black-and-white camera or film |
| `--halation` | where nothing in the frame is bright enough to bleed |
| `--film`, `--any-film` | with `--no-film`; on sealed-process cameras |
| `--trimx`, `--trimy` | while `--trimw` or `--trimh` is 0 |
| `--gradangle`, `--gradpos`; `--radialx`, `--radialy`, `--radialsize` | while `--grad`; `--radial` is 0 |
| `--tone1at`, `--tone1width` (and 2, 3, 4) | while that band's `--tone1` is 0: to the bit |
| `--aperture` | without `--glass`; on a lens with no diaphragm (the projection lenses, the Holga) |

### D. What is actually independent

For the color of a picture, the twelve scene controls - `--ev`, `--temp`,
`--tint`, `--red`, `--green`, `--blue`, `--filter`, `--black`,
`--shadows`, `--contrast`, `--highlights`, `--recover` - span eight
dimensions (the three channel controls and the filter lie in the space
of the first three), six of them on a non-raw. Beyond those
the look is a handful of choices rather than dials: camera, film,
print stock, development, age, strength. Everything else is where
(crop, trim, straighten, perspective, the graduated and radial
filters) or texture (grain, softness, halation, edge effects).
`polajuice curves` shows what any combination does, and two
combinations whose charts and tables agree are the same edit.

The tone equalizer adds twelve numbers and no dimension of color. It
bends the one tone curve that `--ev`, `--black`, `--shadows` and
`--contrast` already bend, with more freedom in its shape, and so it is
linked to all four by construction: bands raised together act as
exposure, a cut below middle gray with a lift above it as contrast, a
wide lift on the left as `--shadows`. None of these is an exact identity
(a sum of bells is not a constant, a line or a ramp), which is the
reason to keep the simple controls for the simple jobs and the bands for
what they cannot reach. The tone table of `polajuice curves --table` is
the arbiter: two settings with the same table are the same edit.
