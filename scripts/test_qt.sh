#!/bin/sh
# The Qt front end, without a display (Qt's offscreen platform): its
# controls agree with the engine; what it exports is what the command
# line writes, to the byte; it starts from a recipe and from --set; it
# says no to what the engine would say no to; it draws a window.
set -eu
cd "$(dirname "$0")/.."
[ -x ./polajuice-qt ] || { echo "test_qt: build it first (make qt)" >&2; exit 1; }
[ -x ./polajuice ] || { echo "test_qt: build polajuice first" >&2; exit 1; }
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
export QT_QPA_PLATFORM=offscreen
export XDG_RUNTIME_DIR="$TMP/run" XDG_CONFIG_HOME="$TMP/config"
mkdir -p "$TMP/run" "$TMP/lib/colorslide" "$TMP/dir"
chmod 700 "$TMP/run"
printf 'TITLE "t"\nLUT_3D_SIZE 2\n0 0 0\n0 1 0\n1 0 0\n1 1 0\n0 0 1\n0 1 1\n1 0 1\n1 1 1\n' > "$TMP/lib/colorslide/fuji_provia_100f.cube"
export POLAJUICE_FILMS="$TMP/lib"
python3 - "$TMP/dir/in.ppm" "$TMP/dir/two.ppm" <<'PY'
import sys
w, h = 240, 160
for n, path in enumerate(sys.argv[1:]):
    with open(path, "wb") as f:
        f.write(b"P6 %d %d 255\n" % (w, h))
        f.write(bytes(v for y in range(h) for x in range(w)
                      for v in ((x * 255 // (w - 1)) ^ (n * 90), (y * 255 // (h - 1)), 255 if (x // 6 + y // 6) % 2 else 40)))
PY
IN="$TMP/dir/in.ppm"
QT() { timeout 180 ./polajuice-qt "$@" 2> "$TMP/err.txt"; }

QT --selftest || { cat "$TMP/err.txt"; echo "test_qt: the self-test failed"; exit 1; }

# an export is the command line's export
QT "$IN" --set camera=bw-35 --set film=none --set glass=helios-44 --set aperture=2.8 --set ev=0.3 --set seed=7 \
   --render-to "$TMP/gui.jpg" || { cat "$TMP/err.txt"; echo "test_qt: --render-to failed"; exit 1; }
./polajuice apply "$IN" -c bw-35 --no-film --glass helios-44 --aperture 2.8 --ev 0.3 --seed 7 -o "$TMP/cli.jpg" >/dev/null 2>&1
cmp -s "$TMP/gui.jpg" "$TMP/cli.jpg" || { echo "test_qt: the window's export differs from the command line's"; exit 1; }
./polajuice inspect "$TMP/gui.jpg" | grep -q '^glass=helios-44$' || { echo "test_qt: the export carries no recipe"; exit 1; }

# with a film from the library, a tone band, and as a PNG
QT "$IN" --set camera=35mm-slide --set film=fuji_provia_100f --set tone2=0.5 --set grainamount=0 --set seed=3 \
   --render-to "$TMP/gui.png" || { cat "$TMP/err.txt"; echo "test_qt: --render-to with a film failed"; exit 1; }
./polajuice apply "$IN" -c 35mm-slide -f fuji_provia_100f --tone2 0.5 --grainamount 0 --seed 3 -o "$TMP/cli.png" >/dev/null 2>&1
cmp -s "$TMP/gui.png" "$TMP/cli.png" || { echo "test_qt: the window's PNG differs from the command line's"; exit 1; }

# it starts from a recipe, here the one a render carries, and --set goes on top
QT "$IN" --recipe "$TMP/cli.jpg" --set aperture=8 --render-to "$TMP/gui2.jpg" || { cat "$TMP/err.txt"; echo "test_qt: --recipe failed"; exit 1; }
./polajuice apply "$IN" --recipe "$TMP/cli.jpg" --aperture 8 -o "$TMP/cli2.jpg" >/dev/null 2>&1
cmp -s "$TMP/gui2.jpg" "$TMP/cli2.jpg" || { echo "test_qt: a recipe replays differently in the window"; exit 1; }

# what the engine refuses, it refuses, and says
if QT "$IN" --set glass=leitz-thambar --render-to "$TMP/no.jpg"; then echo "test_qt: an unknown lens was accepted"; exit 1; fi
grep -q 'leitz-thambar' "$TMP/err.txt" || { echo "test_qt: the refusal does not name the lens"; exit 1; }
if QT "$IN" --set camera=35mm-slide --set film=nosuchfilm --render-to "$TMP/no.jpg"; then echo "test_qt: a film not in the library was accepted"; exit 1; fi
if QT "$TMP/dir/nosuch.jpg" --render-to "$TMP/no.jpg"; then echo "test_qt: a missing file was accepted"; exit 1; fi
[ ! -e "$TMP/no.jpg" ] || { echo "test_qt: a refused render was written"; exit 1; }

# a folder opens on its first photograph, and the window draws
QT "$TMP/dir" --set camera=35mm-negative --set film=none --tab 3 --screenshot "$TMP/shot.png" || { cat "$TMP/err.txt"; echo "test_qt: --screenshot failed"; exit 1; }
python3 - "$TMP/shot.png" <<'PY' || { echo "test_qt: the screenshot is not a window"; exit 1; }
import struct, sys, zlib
data = open(sys.argv[1], "rb").read()
assert data[:8] == b"\x89PNG\r\n\x1a\n"
w, h = struct.unpack(">II", data[16:24])
assert w >= 900 and h >= 600, (w, h)
assert len(data) > 20000, len(data)      # a blank window compresses to almost nothing
PY
# the paths the mouse would take, walked without one: a look pinned as A
# and compared; the wipe and where its divider is; the loupe's full-size
# render; a bracket of nine and a cell taken from it; a look kept by name
# and brought back; actual size; then the folder through the look, each
# result beside its source and the command line's to the byte. A second
# run leaves the exports out
QT "$TMP/dir" --set camera=bw-35 --set film=none --set glass=kinon-50 --set seed=9 --exercise || { cat "$TMP/err.txt"; echo "test_qt: --exercise failed"; exit 1; }
for f in in two; do
    [ -f "$TMP/dir/${f}_bw-35.jpg" ] || { echo "test_qt: apply to folder did not write ${f}_bw-35.jpg"; exit 1; }
    ./polajuice apply "$TMP/dir/$f.ppm" -c bw-35 --no-film --glass kinon-50 --seed 9 -o "$TMP/$f.cli.jpg" >/dev/null 2>&1
    cmp -s "$TMP/dir/${f}_bw-35.jpg" "$TMP/$f.cli.jpg" || { echo "test_qt: apply to folder wrote a different ${f}_bw-35.jpg than the command line"; exit 1; }
done
QT "$TMP/dir" --set camera=bw-35 --set film=none --exercise || { cat "$TMP/err.txt"; echo "test_qt: the second --exercise failed"; exit 1; }
[ ! -e "$TMP/dir/in_bw-35_bw-35.jpg" ] || { echo "test_qt: apply to folder rendered its own renders"; exit 1; }
[ -f "$TMP/dir/looks/exercise look.recipe" ] || { echo "test_qt: the kept look is not a file in looks/ beside the pictures"; exit 1; }
./polajuice apply "$IN" --recipe "$TMP/dir/looks/exercise look.recipe" -o "$TMP/kept.jpg" >/dev/null 2>&1 || { echo "test_qt: the command line cannot read a look the window kept"; exit 1; }
rm -f "$TMP/dir"/*_bw-35.jpg

# the wipe, the loupe and a contact sheet each draw (the walk above has
# already checked what they hold)
for show in wipe loupe bracket:glass bracket:develop; do
    QT "$IN" --set camera=polaroid-600 --set film=none --set rotate=3 --show "$show" --screenshot "$TMP/show.png" || { cat "$TMP/err.txt"; echo "test_qt: --show $show failed"; exit 1; }
    [ -s "$TMP/show.png" ] || { echo "test_qt: --show $show drew nothing"; exit 1; }
    rm -f "$TMP/show.png"
done

# install-qt puts the program, its man page and a menu entry under a
# prefix, and uninstall takes them away
make -s install-qt PREFIX="$TMP/prefix" >/dev/null
for f in bin/polajuice-qt share/man/man1/polajuice-qt.1 share/applications/polajuice-qt.desktop; do
    [ -f "$TMP/prefix/$f" ] || { echo "test_qt: install-qt did not install $f"; exit 1; }
done
grep -q "@VERSION@" "$TMP/prefix/share/man/man1/polajuice-qt.1" && { echo "test_qt: man page version not stamped"; exit 1; }
"$TMP/prefix/bin/polajuice-qt" --version | grep -q "$(cat VERSION)" || { echo "test_qt: --version does not say $(cat VERSION)"; exit 1; }
make -s uninstall PREFIX="$TMP/prefix" >/dev/null
[ ! -e "$TMP/prefix/bin/polajuice-qt" ] && [ ! -e "$TMP/prefix/share/applications/polajuice-qt.desktop" ] || { echo "test_qt: uninstall left the Qt front end behind"; exit 1; }
echo "qt ok: controls agree with the engine; exports byte-identical to the CLI (JPEG, PNG, from a recipe); refusals; a window drawn; A, wipe, loupe, bracket, kept looks, actual size and apply-to-folder; installs and uninstalls"
