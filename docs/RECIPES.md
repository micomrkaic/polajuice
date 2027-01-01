# Recipes

A recipe is the whole look as text: one `key=value` per line, `#`
comments, blank lines ignored. The engine writes it, embeds it in every
JPEG it saves, and the page shows the one it read back from the last
render. `key=value` sources into a shell, which is why it is not JSON.

    # polajuice recipe 1
    camera=super8
    film=kodak_kodachrome_64
    print=none
    filter=orange
    strength=1
    develop=normal
    age=0.25
    grain=silver
    edge=1
    ev=-0.5
    halation=1.5
    seed=7
    crop=camera
    temp=0
    tint=0
    red=0
    green=0
    blue=0
    black=0
    shadows=0
    highlights=0
    contrast=0
    grad=0
    gradangle=0
    gradpos=0
    radial=0
    radialx=0
    radialy=0
    radialsize=0
    denoise=0
    sharpen=0
    recover=0
    distortion=0
    devignette=0
    rotate=0
    keystonev=0
    keystoneh=0
    trimx=0
    trimy=0
    trimw=0
    trimh=0
    grainamount=1
    grainsize=1
    tone1=0
    tone1at=-4
    tone1width=1
    (and the same three lines for bands 2, 3 and 4)
    glass=none
    aperture=0

| key | values |
|---|---|
| camera | a camera name from `polajuice cameras` |
| film | a library stem, `none` (scalar engine) or `auto` (the camera's canonical stock) |
| print | a print-stock stem or `none` |
| filter | `none`, `yellow`, `orange`, `red`, `green`, `blue` |
| strength | 0..1 |
| develop | `normal`, `push+N`, `pull-N` (N stops, -3..+4, fractions allowed: `push+1.5`), `cross`, `cross+N` |
| age | 0..1 |
| grain | `classic`, `silver` |
| edge | 0..2 |
| ev | -4..4 |
| halation | 0..2 (0 off, 1 the camera's own) |
| seed | integer |
| crop | `camera` (the camera's own format cut from the middle) or `full` (keep the whole input frame; an instant camera borders the full frame) |
| temp | white balance, warm(+)/cool(-) in stops of red-to-blue ratio, -2..2 |
| tint | magenta(+)/green(-), -1..1 |
| red, green, blue | more(+)/less(-) of that color of light, in stops, -2..2. The same three adjustments as ev, temp and tint in other coordinates; they add up |
| black | black point in scene units: crush(+)/fog(-), -0.1..0.1 |
| shadows | lift(+)/drop(-) the shadows, stops at four stops under gray, -2..2 |
| highlights | the raw shoulder's knee: softer(-)/harder(+), -1..1; scene-linear input only |
| contrast | scene contrast about middle gray, -1..1 |
| grad | graduated ND density at the dark edge, stops, 0..3 |
| gradangle | the dark edge: 0 top, 90 right, 180 bottom, 270 left |
| gradpos | the transition's center, offset from the frame center, -0.5..0.5 |
| denoise | chroma denoise, 0..3 (about 2 px per unit at full size), luminance untouched |
| distortion | radial lens correction, -0.3..0.3: + undoes barrel, - pincushion |
| devignette | undo the lens's corner falloff, stops at the corners, 0..2 |
| rotate | straighten, degrees, -15..15, + clockwise; corners outside come in black |
| trimx, trimy, trimw, trimh | a crop of the frame in fractions, before the camera's format crop; width or height 0 = none |
| radial | radial filter: stops inside a soft ellipse, -2..2; feathers over the outer half of the radius |
| radialx, radialy | the ellipse's center, offset from the frame center in fractions of the frame, -0.5..0.5 |
| radialsize | its radius in half-diagonals, 0.05..1; 0 means 0.35 |
| sharpen | capture sharpening, 0..2: an unsharp mask on luminance over about a pixel at full size |
| recover | raw highlight reconstruction, 0..1: clipped sensor channels rebuilt from the unclipped ones instead of clipped at white (raw input only) |
| keystonev | vertical perspective, -1..1: + widens the top edge, - the bottom; 1 is a 50% stretch of that edge, its sides running off the frame |
| keystoneh | horizontal perspective, -1..1: + widens the left edge, - the right |
| grainamount | how much grain, 0..4, a multiplier of the camera's, film's and development's own: 0 none, **1 unchanged**, 2 double |
| grainsize | how coarse the grain, 0.5..4, a multiplier of the camera's grain size at the same strength: **1 unchanged** |

| tone1, tone2, tone3, tone4 | the tone equalizer's four bands: stops of lift (+) or cut (-) at the band's center, -2..2 |
| tone1at .. tone4at | the band's center in stops from middle gray after exposure, -8..4; **at rest -4, -2, 0 and 2** |
| tone1width .. tone4width | the band's width in stops, 0.3..3; **at rest 1** |
| glass | a real lens the picture is taken through: an id from `polajuice lenses` (`rokkor-50`, `helios-44`, `kinon-50` ...) or `none`. A part of a name that fits one lens is accepted and written back as the id |
| aperture | the f-number that lens is set to; 0 is wide open. Held to the apertures the lens has. Does nothing without `glass` |

Every key rests at 0 except `halation`, `grainamount` and `grainsize`,
which are multipliers and rest at 1, and the tone bands' places and
widths, which rest where the table says. A recipe written before 1.32
has no grain keys and reads as 1 and 1; one written before 1.34 has no
tone keys and reads as four flat bands; one written before 1.37 has no
lens and reads as `glass=none`. `glass` is the one scene key whose value
is a name.

The lens profile (`--lens auto`, the page's *apply profile*) is not a
key: it resolves to `distortion` and `devignette` values at render time,
and those are what the recipe records, so a recipe replays the same on
any input.

A JPEG's comment carries one more line after the recipe,
`# geometry in=W,H crop=X,Y,W,H place=X,Y out=W,H orig=W,H trim=X,Y
rot=D`: the frame the camera saw (after straightening and trim), the
crop it took from it and where that sits in the output (inside an
instant print's border, say), the file's own frame, where the trim
sits in it and the straightening applied. It is a comment, so recipe
readers skip it; the page uses it to line comparisons up.

Every key is optional: a partial recipe sets what it names and leaves
the rest to the defaults, or to flags.

## Replaying

    polajuice apply IN.jpg --recipe look.recipe
    polajuice apply IN.jpg --recipe render.jpg        # any JPEG polajuice saved
    polajuice apply IN.jpg --recipe look.recipe --ev 0   # flags after it override
    polajuice apply IN.jpg -c super8 ... --save-recipe look.recipe
    polajuice inspect render.jpg                        # prints the embedded recipe
    superjuice clip.mp4 --recipe look.recipe
    RECIPE=look.recipe sh scripts/super8ify.sh clip.mov  # only knobs you set go on top

The recipe rides in the JPEG as a COM segment right after the JFIF
header, so it survives any tool that preserves comments and is lost by
any that re-encodes. PNG and PPM output carry no recipe (yet).

## The page

The workspace page writes nothing it did not get from the engine: the
recipe box shows the comment read back from the last render's JPEG.
"save .recipe" downloads it; "load…" takes a .recipe file or a
polajuice JPEG; "keep" stores it under a name in the browser's local
storage; the equivalent `polajuice apply` command line is shown
alongside for terminal work and batch runs.
