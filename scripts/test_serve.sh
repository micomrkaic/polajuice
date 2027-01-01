#!/bin/sh
# polajuice serve: start it on a scratch folder, exercise every endpoint
# with curl, compare a served render against the CLI byte for byte, and
# stop it. Skips when curl is missing.
set -eu
cd "$(dirname "$0")/.."
command -v curl >/dev/null 2>&1 || { echo "test_serve: curl not found, skipping"; exit 0; }
[ -x ./polajuice ] || { echo "test_serve: build polajuice first" >&2; exit 1; }
TMP=$(mktemp -d)
PORT=$((20000 + $$ % 20000))
cleanup() { [ -n "${PID:-}" ] && { kill "$PID"; wait "$PID" || true; } 2>/dev/null; rm -rf "$TMP"; rm -rf looks/__test_serve__.recipe; }
trap cleanup EXIT
mkdir -p "$TMP/dir"
cp web/samples/sleeping-cat.jpg "$TMP/dir/cat.jpg"
cp tests/raw/bayer_lj92.dng "$TMP/dir/tiny.dng"
# a HEIC in the folder (a stub) and a stand-in converter first on the
# PATH that writes a known JPEG: the strip lists the HEIC, develop and
# render go through the conversion, the derived JPEG stays out of the
# strip and the batch
printf '\000\000\000\030ftypheic\000\000\000\000mif1heic' > "$TMP/dir/phone.heic"
mkdir -p "$TMP/fakebin"
printf '#!/bin/sh\ncp "%s" "$4"\n' "$TMP/dir/cat.jpg" > "$TMP/fakebin/heif-convert"; chmod +x "$TMP/fakebin/heif-convert"
PATH="$TMP/fakebin:$PATH" ./polajuice serve "$TMP/dir" --port "$PORT" > "$TMP/log" 2>&1 &
PID=$!
for i in 1 2 3 4 5 6 7 8 9 10; do
    curl -s "http://127.0.0.1:$PORT/api/version" > "$TMP/v" 2>/dev/null && break
    sleep 0.3
done
grep -q '"native":true' "$TMP/v" || { echo "test_serve: server did not come up"; cat "$TMP/log"; exit 1; }
curl -s "http://127.0.0.1:$PORT/api/cameras" | grep -q '"name":"super8"' || { echo "test_serve: cameras endpoint"; exit 1; }
curl -s "http://127.0.0.1:$PORT/api/files" | grep -q 'cat.jpg' || { echo "test_serve: files endpoint"; exit 1; }
curl -s "http://127.0.0.1:$PORT/api/files" | grep -q 'phone.heic' || { echo "test_serve: HEIC not listed"; exit 1; }
curl -s -o "$TMP/heic_dev.jpg" "http://127.0.0.1:$PORT/api/develop?name=phone.heic&max=200"
./polajuice inspect "$TMP/heic_dev.jpg" | grep -q "^width: 200$\|^height: 200$" || { echo "test_serve: HEIC develop through the converter failed"; cat "$TMP/log"; exit 1; }
[ -s "$TMP/dir/phone_from_heic.jpg" ] || { echo "test_serve: no derived JPEG beside the served HEIC"; exit 1; }
curl -s "http://127.0.0.1:$PORT/api/files" | grep -q 'phone_from_heic' && { echo "test_serve: the derived JPEG is listed as a source"; exit 1; }
curl -s -o "$TMP/heic_r.jpg" "http://127.0.0.1:$PORT/api/render?name=phone.heic&camera=super8&film=none&seed=3&max=0"
curl -s -o "$TMP/cat_r.jpg" "http://127.0.0.1:$PORT/api/render?name=cat.jpg&camera=super8&film=none&seed=3&max=0"
cmp -s "$TMP/heic_r.jpg" "$TMP/cat_r.jpg" || { echo "test_serve: HEIC render differs from its JPEG's"; exit 1; }
curl -s -o "$TMP/page" -w '%{content_type}' "http://127.0.0.1:$PORT/" | grep -q text/html || { echo "test_serve: page not served"; exit 1; }
curl -s -o "$TMP/dev.jpg" "http://127.0.0.1:$PORT/api/develop?name=tiny.dng&max=48"
[ -s "$TMP/dev.jpg" ] || { echo "test_serve: develop of a raw failed"; exit 1; }
# the served render equals the CLI render of the same look
curl -s -o "$TMP/srv.jpg" -X POST "http://127.0.0.1:$PORT/api/render?name=cat.jpg&camera=super8&film=none&ev=-0.5&halation=1.5&grain=silver&edge=1&seed=7&filter=orange"
./polajuice apply "$TMP/dir/cat.jpg" -c super8 --no-film --ev -0.5 --halation 1.5 --grain silver --edge 1 --seed 7 --filter orange -o "$TMP/cli.jpg" >/dev/null 2>&1
cmp -s "$TMP/srv.jpg" "$TMP/cli.jpg" || { echo "test_serve: served render differs from the CLI"; exit 1; }
# crop and the extended development reach the engine (url-encoded '+')
curl -s -o "$TMP/srv2.jpg" -X POST "http://127.0.0.1:$PORT/api/render?name=cat.jpg&camera=super8&film=none&crop=full&develop=push%2B3&seed=7"
./polajuice apply "$TMP/dir/cat.jpg" -c super8 --no-film --crop full --develop push+3 --seed 7 -o "$TMP/cli2.jpg" >/dev/null 2>&1
cmp -s "$TMP/srv2.jpg" "$TMP/cli2.jpg" || { echo "test_serve: crop/develop render differs from the CLI"; exit 1; }
curl -s "http://127.0.0.1:$PORT/api/cameras" | grep -q '"format":"1.36:1 gate"' || { echo "test_serve: camera list lacks the format label"; exit 1; }
# scene adjustments through the query, byte-identical to the CLI
curl -s -o "$TMP/srv3.jpg" -X POST "http://127.0.0.1:$PORT/api/render?name=cat.jpg&camera=super8&film=none&seed=7&temp=0.5&grad=1&gradangle=90&shadows=-0.5&contrast=0.3"
./polajuice apply "$TMP/dir/cat.jpg" -c super8 --no-film --seed 7 --temp 0.5 --grad 1 --gradangle 90 --shadows -0.5 --contrast 0.3 -o "$TMP/cli3.jpg" >/dev/null 2>&1
cmp -s "$TMP/srv3.jpg" "$TMP/cli3.jpg" || { echo "test_serve: scene render differs from the CLI"; exit 1; }
curl -s -X POST "http://127.0.0.1:$PORT/api/render?name=cat.jpg&camera=super8&temp=5" | grep -q error || { echo "test_serve: temp=5 accepted"; exit 1; }
curl -s -o "$TMP/srv4.jpg" -X POST "http://127.0.0.1:$PORT/api/render?name=cat.jpg&camera=35mm-negative&film=none&seed=7&rotate=3&trimx=0.1&trimy=0.1&trimw=0.8&trimh=0.8&distortion=0.05"
./polajuice apply "$TMP/dir/cat.jpg" -c 35mm-negative --no-film --seed 7 --rotate 3 --trimx 0.1 --trimy 0.1 --trimw 0.8 --trimh 0.8 --distortion 0.05 -o "$TMP/cli4.jpg" >/dev/null 2>&1
cmp -s "$TMP/srv4.jpg" "$TMP/cli4.jpg" || { echo "test_serve: lens render differs from the CLI"; exit 1; }
# the inspect numbers for a file in the folder
curl -s "http://127.0.0.1:$PORT/api/stats?name=tiny.dng" | grep -q '"scene_linear":true' || { echo "test_serve: stats of a raw lacks scene_linear"; exit 1; }
curl -s "http://127.0.0.1:$PORT/api/stats?name=cat.jpg" | grep -q '"stops_below_white"' || { echo "test_serve: stats of a jpeg lacks the mean"; exit 1; }
# 1.27: the lens field (null for the synthetic raw, which names none), the
# monochrome flag, and a recover render that differs from the clipped one
curl -s "http://127.0.0.1:$PORT/api/stats?name=tiny.dng" | grep -q '"lens":null' || { echo "test_serve: stats of the synthetic raw should carry lens:null"; exit 1; }
curl -s "http://127.0.0.1:$PORT/api/cameras" | grep -q '"name":"bw-35"[^}]*"monochrome":true' || { echo "test_serve: bw-35 not flagged monochrome"; exit 1; }
curl -s "http://127.0.0.1:$PORT/api/render?name=tiny.dng&camera=35mm-negative&film=none&max=0" -o "$TMP/clip.jpg"
curl -s "http://127.0.0.1:$PORT/api/render?name=tiny.dng&camera=35mm-negative&film=none&max=0&recover=1" -o "$TMP/recon.jpg"
cmp -s "$TMP/clip.jpg" "$TMP/recon.jpg" && { echo "test_serve: recover=1 rendered the same as recover=0"; exit 1; }
./polajuice inspect "$TMP/recon.jpg" | grep -q '^recover=1$' || { echo "test_serve: served recipe lacks recover"; exit 1; }
./polajuice apply "$TMP/dir/tiny.dng" -c 35mm-negative --no-film --recover 1 -o "$TMP/recon_cli.jpg" >/dev/null 2>&1
cmp -s "$TMP/recon.jpg" "$TMP/recon_cli.jpg" || { echo "test_serve: served recover render differs from the CLI"; exit 1; }
# 1.37: real lenses. /api/lenses is the engine's table; a lens and its
# aperture are query parameters, by name, and the served picture is the CLI's
curl -s "http://127.0.0.1:$PORT/api/lenses" | python3 -c "import sys, json; d = json.load(sys.stdin); assert len(d) >= 20 and any(l['id'] == 'rokkor-50' for l in d)" || { echo "test_serve: /api/lenses is not the lens table"; exit 1; }
curl -s "http://127.0.0.1:$PORT/api/render?name=cat.jpg&camera=35mm-negative&film=none&max=0&glass=helios-44&aperture=4" -o "$TMP/lens.jpg"
./polajuice apply "$TMP/dir/cat.jpg" -c 35mm-negative --no-film --glass helios-44 --aperture 4 -o "$TMP/lens_cli.jpg" >/dev/null 2>&1
cmp -s "$TMP/lens.jpg" "$TMP/lens_cli.jpg" || { echo "test_serve: served lens render differs from the CLI"; exit 1; }
./polajuice inspect "$TMP/lens.jpg" | grep -q '^glass=helios-44$' || { echo "test_serve: served recipe lacks the lens"; exit 1; }
curl -s -o /dev/null -w '%{http_code}' "http://127.0.0.1:$PORT/api/render?name=cat.jpg&camera=35mm-negative&film=none&glass=nosuchlens" | grep -q '^4' || { echo "test_serve: an unknown lens was accepted"; exit 1; }
# 1.35: red, green and blue are query parameters like any scene key
curl -s "http://127.0.0.1:$PORT/api/render?name=cat.jpg&camera=35mm-negative&film=none&max=0&red=0.4&green=-0.2&blue=0.1" -o "$TMP/rgb.jpg"
./polajuice apply "$TMP/dir/cat.jpg" -c 35mm-negative --no-film --red 0.4 --green -0.2 --blue 0.1 -o "$TMP/rgb_cli.jpg" >/dev/null 2>&1
cmp -s "$TMP/rgb.jpg" "$TMP/rgb_cli.jpg" || { echo "test_serve: served red/green/blue render differs from the CLI"; exit 1; }
curl -s "http://127.0.0.1:$PORT/api/tonecurve?camera=35mm-negative&film=none&red=1&green=1&blue=1" | grep -q '"shift":1.0000' || { echo "test_serve: red, green and blue up a stop do not shift the bands a stop"; exit 1; }
# 1.34: the tone equalizer. Its bands are query parameters of a render (the
# served picture is the CLI's), and /api/tonecurve gives the look's curve
# for the page's graph without needing a picture
curl -s "http://127.0.0.1:$PORT/api/render?name=cat.jpg&camera=35mm-negative&film=none&max=0&tone2=1&tone2at=-1.5&tone4=-0.5" -o "$TMP/tone.jpg"
./polajuice apply "$TMP/dir/cat.jpg" -c 35mm-negative --no-film --tone2 1 --tone2at -1.5 --tone4 -0.5 -o "$TMP/tone_cli.jpg" >/dev/null 2>&1
cmp -s "$TMP/tone.jpg" "$TMP/tone_cli.jpg" || { echo "test_serve: served tone render differs from the CLI"; exit 1; }
curl -s "http://127.0.0.1:$PORT/api/tonecurve?camera=35mm-negative&film=none&ev=0.5&tone2=1" > "$TMP/curve.json"
python3 - "$TMP/curve.json" <<'PY' || { echo "test_serve: /api/tonecurve is not the curve"; cat "$TMP/curve.json"; exit 1; }
import json, sys
d = json.load(open(sys.argv[1]))
assert d["n"] == 97 and len(d["ref"]) == 97 and len(d["live"]) == 97 and len(d["handles"]) == 4, d.keys()
assert d["x0"] == -9 and d["x1"] == 2.5 and d["limit"] == 1 and d["shift"] == 0.5
assert d["handles"][1][0] == -2.5                       # band 2 at -2, less half a stop of exposure
assert all(b >= a - 1e-3 for a, b in zip(d["live"], d["live"][1:]))
assert max(l - r for l, r in zip(d["live"], d["ref"])) > 0.05
PY
curl -s "http://127.0.0.1:$PORT/api/tonecurve?camera=35mm-negative&film=none&raw=1" | grep -q '"shift":1.0000' || { echo "test_serve: raw=1 does not shift the bands a stop"; exit 1; }
curl -s -o /dev/null -w '%{http_code}' "http://127.0.0.1:$PORT/api/tonecurve?camera=35mm-negative&film=none&tone1=9" | grep -q '^4' || { echo "test_serve: tone1=9 was accepted"; exit 1; }
curl -s -o /dev/null -w '%{http_code}' "http://127.0.0.1:$PORT/api/tonecurve?camera=nonesuch" | grep -q '^4' || { echo "test_serve: an unknown camera gave a curve"; exit 1; }
# 1.32: grain amount and size are query parameters; 0 is a setting (no
# grain), not the absence of one, and the served render is the CLI's
curl -s "http://127.0.0.1:$PORT/api/render?name=cat.jpg&camera=35mm-negative&film=none&max=0" -o "$TMP/gdef.jpg"
curl -s "http://127.0.0.1:$PORT/api/render?name=cat.jpg&camera=35mm-negative&film=none&max=0&grainamount=1&grainsize=1" -o "$TMP/gone.jpg"
curl -s "http://127.0.0.1:$PORT/api/render?name=cat.jpg&camera=35mm-negative&film=none&max=0&grainamount=0" -o "$TMP/gnone.jpg"
curl -s "http://127.0.0.1:$PORT/api/render?name=cat.jpg&camera=35mm-negative&film=none&max=0&grainamount=2&grainsize=2" -o "$TMP/gbig.jpg"
cmp -s "$TMP/gdef.jpg" "$TMP/gone.jpg" || { echo "test_serve: grainamount=1&grainsize=1 is not the default"; exit 1; }
cmp -s "$TMP/gdef.jpg" "$TMP/gnone.jpg" && { echo "test_serve: grainamount=0 rendered the camera's grain"; exit 1; }
./polajuice inspect "$TMP/gnone.jpg" | grep -q '^grainamount=0$' || { echo "test_serve: served recipe lacks grainamount=0"; exit 1; }
./polajuice apply "$TMP/dir/cat.jpg" -c 35mm-negative --no-film --grainamount 2 --grainsize 2 -o "$TMP/gbig_cli.jpg" >/dev/null 2>&1
cmp -s "$TMP/gbig.jpg" "$TMP/gbig_cli.jpg" || { echo "test_serve: served grain render differs from the CLI"; exit 1; }
curl -s -o /dev/null -w '%{http_code}' "http://127.0.0.1:$PORT/api/render?name=cat.jpg&camera=35mm-negative&film=none&grainsize=9" | grep -q '^4' || { echo "test_serve: grainsize=9 was accepted"; exit 1; }
# a dropped image travels in the body
curl -s -o "$TMP/body.jpg" -X POST --data-binary "@$TMP/dir/cat.jpg" "http://127.0.0.1:$PORT/api/render?ext=jpg&camera=super8&film=none&ev=-0.5&halation=1.5&grain=silver&edge=1&seed=7&filter=orange"
cmp -s "$TMP/body.jpg" "$TMP/cli.jpg" || { echo "test_serve: body render differs"; exit 1; }
# export writes next to the source; batch skips exports
curl -s -X POST "http://127.0.0.1:$PORT/api/export?name=cat.jpg&camera=super8&film=none" | grep -q '"written"' || { echo "test_serve: export"; exit 1; }
[ -f "$TMP/dir/cat_super8.jpg" ] || { echo "test_serve: export file missing"; exit 1; }
curl -s "http://127.0.0.1:$PORT/api/files" | grep -q 'cat_super8' && { echo "test_serve: export listed as a source"; exit 1; }
curl -s -X POST "http://127.0.0.1:$PORT/api/batch?camera=bw-35&film=none" | grep -q '"count":3' || { echo "test_serve: batch count"; exit 1; }
[ -f "$TMP/dir/phone_bw-35.jpg" ] || { echo "test_serve: batch skipped the HEIC"; exit 1; }
# looks as files
printf 'camera=super8\nev=1\n' | curl -s -X PUT --data-binary @- "http://127.0.0.1:$PORT/api/looks?name=__test_serve__" | grep -q '"ok"' || { echo "test_serve: save look"; exit 1; }
[ -f looks/__test_serve__.recipe ] || { echo "test_serve: look file missing"; exit 1; }
curl -s "http://127.0.0.1:$PORT/api/looks" | grep -q '__test_serve__' || { echo "test_serve: looks listing"; exit 1; }
curl -s -X DELETE "http://127.0.0.1:$PORT/api/looks?name=__test_serve__" | grep -q '"ok"' || { echo "test_serve: delete look"; exit 1; }
# refusals
curl -s "http://127.0.0.1:$PORT/api/file?name=../Makefile" | grep -q error || { echo "test_serve: path escape accepted"; exit 1; }
curl -s -X POST "http://127.0.0.1:$PORT/api/render?name=cat.jpg&camera=nope" | grep -q error || { echo "test_serve: bad camera accepted"; exit 1; }
echo "serve ok: endpoints, served render byte-identical to the CLI, export, batch, looks, refusals"
