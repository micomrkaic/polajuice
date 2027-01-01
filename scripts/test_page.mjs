// Runs web/index.html's module script under node with a minimal DOM stub:
// exercises boot (wasm fetch, camera dropdown, films manifest) and a real
// render through the page's own code path. Run from scripts/.
import { readFile } from "node:fs/promises";
import { fileURLToPath } from "node:url";
import { writeFile, unlink } from "node:fs/promises";

const webDir = new URL("../web/", import.meta.url);
import { mkdir, rm } from "node:fs/promises";
const filmsDir = new URL("films/", webDir);
await mkdir(filmsDir, { recursive: true });
await writeFile(new URL("films.json", filmsDir), JSON.stringify({ families: [
  { name: "Fuji slide", process: "E-6", note: "",
    stocks: [{ stem: "fuji_provia_100f", blurb: "" }] },
  { name: "Polaroid integral", process: "internal", note: "",
    stocks: [{ stem: "polaroid_px-680", blurb: "" }] },
  { name: "Print stocks", process: "print", note: "",
    stocks: [{ stem: "test_print_swap", blurb: "" }] },
]}));
const identityCube = "LUT_3D_SIZE 2\n0 0 0\n1 0 0\n0 1 0\n1 1 0\n0 0 1\n1 0 1\n0 1 1\n1 1 1\n";
await writeFile(new URL("fuji_provia_100f.cube", filmsDir), identityCube);
await writeFile(new URL("polaroid_px-680.cube", filmsDir), identityCube);
await writeFile(new URL("test_print_swap.cube", filmsDir),
  "LUT_3D_SIZE 2\n0 0 0\n0 1 0\n1 0 0\n1 1 0\n0 0 1\n0 1 1\n1 0 1\n1 1 1\n");
process.on("exit", () => {});
const html = await readFile(new URL("index.html", webDir), "utf8");
const js = html.split('<script type="module">')[1].split("</script>")[0];

// --- minimal DOM/browser stubs ---------------------------------------
class Elem {
  constructor(id) { this.id = id; this.options = []; this.children = [];
    this.dataset = {};
    this.value = id === "film" ? "__auto__" : ""; this.textContent = "";
    this.className = ""; this.disabled = true; this.handlers = {};
    this.style = {}; }
  get firstChild() { return this.children[0] ?? null; }
  removeChild(node) {
    this.children = this.children.filter(c => c !== node);
    this.options = this.options.filter(o => o !== node);
  }
  add(opt) { this.options.push(opt); this.children.push(opt);
    if (this.options.length === 1) this.value = opt.value; }
  remove(i) { this.options.splice(i, 1); }
  get selectedOptions() {
    return [this.options.find(o => o.value === this.value) || this.options[0] || { dataset: {} }];
  }
  addEventListener(ev, fn) { this.handlers[ev] = fn; }
  dispatchEvent(ev) { this.handlers[ev.type]?.(ev); }
  append(...nodes) { this.children.push(...nodes); }
  click() {} classListToggle() {}
  get classList() { return { toggle: () => {} }; }
}
const elems = {};
globalThis.document = {
  getElementById: id => elems[id] ??= new Elem(id),
  createElement: () => ({ click: () => {}, textContent: "", innerHTML: "",
                          className: "", src: "", alt: "", loading: "",
                          children: [], handlers: {}, label: "",
                          append(...n) { this.children.push(...n); },
                          addEventListener(ev, fn) { this.handlers[ev] = fn; },
                          dispatchEvent(e) { this.handlers[e.type]?.(e); },
                          set href(v) {}, set download(v) {} }),
};
globalThis.Option = class { constructor(text, value) { this.text = text; this.value = value; this.dataset = {}; } };
globalThis.Event = class { constructor(type) { this.type = type; } };
globalThis.Blob = class { constructor(parts) { this.parts = parts; } };
globalThis.URL.createObjectURL = () => "blob:stub";
globalThis.performance ??= { now: () => Date.now() };
globalThis.FileReader = class {};
// node 22+ ships a localStorage global that warns when touched; the page
// keeps its looks there, so give it a plain in-memory one
{
  const store = new Map();
  globalThis.localStorage = { getItem: k => store.has(k) ? store.get(k) : null,
    setItem: (k, v) => store.set(k, String(v)), removeItem: k => store.delete(k) };
}
globalThis.fetch = async (path) => {
  try {
    const data = await readFile(new URL(path, webDir));
    return { ok: true, arrayBuffer: async () => data.buffer.slice(data.byteOffset, data.byteOffset + data.byteLength),
             json: async () => JSON.parse(data.toString()), text: async () => data.toString() };
  } catch { return { ok: false, arrayBuffer(){throw new Error("404 "+path)},
                     json(){throw new Error("404 "+path)}, text(){throw new Error("404 "+path)} }; }
};

// --- load the page module (written beside web/ so ./engine.js resolves) --
const probe = fileURLToPath(new URL("_pagecheck.mjs", webDir));
await writeFile(probe, js);
await import(probe);
await new Promise(r => setTimeout(r, 300));   // let boot() settle
await unlink(probe);

const status = elems["status"].textContent;
if (elems["status"].className === "error") throw new Error("boot errored: " + status);
if (elems["camera"].options.length < 14) throw new Error("camera dropdown not populated");
console.log(`page boot ok: "${status}", ${elems["camera"].options.length} cameras, version ${elems["version"].textContent}`);

// Rendering itself is covered by test_wasm.mjs through the same engine.js;
// here we verify the page wired its handlers.
if (!elems["render"].handlers["click"]) throw new Error("render button not wired");
if (!elems["drop"].handlers["drop"]) throw new Error("drop zone not wired");
if (!elems["helpcameras"] || !(elems["helpcameras"].children?.length >= 26))
  throw new Error("help panel not populated");
if (!(elems["samplestrip"].children?.length >= 6))
  throw new Error("sample strip not populated: " + (elems["samplestrip"].children?.length ?? 0));
console.log(`sample strip: ${elems["samplestrip"].children.length - 1} samples + credit`);
if (!elems["develop"]) throw new Error("develop select absent");
if (!elems["film"].options.length && !elems["film"].children?.length)
  throw new Error("film select not populated");
// compatibility: switching to a sealed camera must empty and disable film
elems["camera"].value = "autochrome";
elems["camera"].handlers["change"]();
if (!elems["film"].disabled) throw new Error("sealed camera did not disable film");
elems["camera"].value = "35mm-slide";
elems["camera"].handlers["change"]();
if (elems["film"].disabled) throw new Error("film select stuck disabled");
console.log("compatibility filtering: sealed disables film, film camera re-enables");
// edge follows develop's instant-camera rule (the fake DOM only knows
// ids the page has touched; presence of the grain select is the real-DOM
// suite's job)
if (!elems["edge"]) throw new Error("edge slider absent");
if (!elems["ev"] || !elems["halation"]) throw new Error("ev or halation slider absent");
elems["camera"].value = "polaroid-600";
elems["camera"].handlers["change"]();
if (!elems["edge"].disabled) throw new Error("instant camera did not disable edge");
elems["camera"].value = "bw-35";
elems["camera"].handlers["change"]();
if (elems["edge"].disabled) throw new Error("edge slider stuck disabled");
console.log("edge slider present; disabled for instant cameras, re-enabled for film");
// the develop list starts at pull-3; the default must still be normal
// (the fake DOM has no option list, so this is a text check on the page)
if (!/<option value="normal" selected>/.test(html)) throw new Error("develop default is not 'normal'");
// 1.21: the format control follows the camera's crop; the recipe and CLI
// line carry crop=full and the extended develop text
if (!elems["crop"]) throw new Error("crop select absent");
elems["camera"].value = "35mm-negative";
elems["camera"].handlers["change"]();
if (!elems["crop"].disabled) throw new Error("crop enabled for a camera without a format crop");
elems["camera"].value = "polaroid-600";
elems["camera"].handlers["change"]();
if (elems["crop"].disabled) throw new Error("crop disabled for an instant camera");
if (!/instant print/.test(elems["cropval"].textContent)) throw new Error("format label missing: " + elems["cropval"].textContent);
elems["crop"].value = "full";
elems["camera"].value = "super8";
elems["camera"].handlers["change"]();
elems["develop"].value = "push+3";
elems["crop"].handlers["change"]();
await new Promise(r => setTimeout(r, 400));
if (!/\ncrop=full\n/.test(elems["recipe"].value)) throw new Error("recipe lacks crop=full:\n" + elems["recipe"].value);
if (!/\ndevelop=push\+3\n/.test(elems["recipe"].value)) throw new Error("recipe lacks develop=push+3");
if (!/--crop full/.test(elems["cli"].textContent) || !/--develop push\+3/.test(elems["cli"].textContent))
  throw new Error("CLI line lacks the new flags: " + elems["cli"].textContent);
elems["crop"].value = "camera"; elems["develop"].value = "normal";
console.log("format control follows the camera; crop and develop ride in the recipe and CLI line");
// 1.24: the scene sliders ride in the recipe and the CLI line
for (const id of ["temp", "tint", "black", "shadows", "highlights", "contrast", "grad", "gradangle", "gradpos"])
  if (!elems[id]) throw new Error(id + " slider absent");
elems["temp"].value = "0.5"; elems["grad"].value = "1.5"; elems["gradangle"].value = "90";
elems["temp"].handlers["input"]();
await new Promise(r => setTimeout(r, 400));
if (!/\ntemp=0.5\n/.test(elems["recipe"].value) || !/\ngrad=1.5\n/.test(elems["recipe"].value) || !/\ngradangle=90\n/.test(elems["recipe"].value))
  throw new Error("recipe lacks the scene keys:\n" + elems["recipe"].value);
if (!/--temp 0.5 .*--grad 1.5 --gradangle 90/.test(elems["cli"].textContent)) throw new Error("CLI line lacks scene flags: " + elems["cli"].textContent);
elems["temp"].value = "0"; elems["grad"].value = "0"; elems["gradangle"].value = "0";
console.log("scene sliders present; keys in the recipe and the CLI line");
// 1.25: trim margins become x,y,w,h; rotate rides along
for (const id of ["denoise", "distortion", "devignette", "rotate", "trimleft", "trimtop", "trimright", "trimbottom"])
  if (!elems[id]) throw new Error(id + " control absent");
elems["trimleft"].value = "10"; elems["trimtop"].value = "5"; elems["trimright"].value = "20"; elems["trimbottom"].value = "15";
elems["rotate"].value = "-2.5";
elems["trimleft"].handlers["input"]();
await new Promise(r => setTimeout(r, 400));
if (!/\ntrimx=0.1\n/.test(elems["recipe"].value) || !/\ntrimy=0.05\n/.test(elems["recipe"].value) ||
    !/\ntrimw=0.7\n/.test(elems["recipe"].value) || !/\ntrimh=0.8\n/.test(elems["recipe"].value) || !/\nrotate=-2.5\n/.test(elems["recipe"].value))
  throw new Error("recipe lacks the framing keys:\n" + elems["recipe"].value);
if (!/--rotate -2.5/.test(elems["cli"].textContent) || !/--trimw 0.7/.test(elems["cli"].textContent)) throw new Error("CLI line lacks framing flags: " + elems["cli"].textContent);
elems["trimleft"].value = "0"; elems["trimtop"].value = "0"; elems["trimright"].value = "0"; elems["trimbottom"].value = "0"; elems["rotate"].value = "0";
console.log("lens and framing controls present; trim margins map to x,y,w,h in the recipe and CLI line");
// 1.27: keystone, sharpen, recover, radial controls; the lens row; cross
// disabled on a black-and-white camera
for (const id of ["keystonev", "keystoneh", "sharpen", "recover", "radial", "radialx", "radialy", "radialsize", "lensapply"])
  if (!elems[id]) throw new Error(id + " control absent");
elems["keystonev"].value = "0.3"; elems["sharpen"].value = "1"; elems["radial"].value = "-0.5"; elems["radialsize"].value = "0.5"; elems["recover"].value = "1";
elems["keystonev"].handlers["input"]();
await new Promise(r => setTimeout(r, 400));
for (const k of ["keystonev=0.3", "sharpen=1", "radial=-0.5", "radialsize=0.5", "recover=1"])
  if (!new RegExp("\\n" + k + "\\n").test(elems["recipe"].value)) throw new Error("recipe lacks " + k + ":\n" + elems["recipe"].value);
if (!/--keystonev 0.3\b/.test(elems["cli"].textContent) || !/--recover 1/.test(elems["cli"].textContent)) throw new Error("CLI line lacks 1.27 flags: " + elems["cli"].textContent);
elems["keystonev"].value = "0"; elems["sharpen"].value = "0"; elems["radial"].value = "0"; elems["radialsize"].value = "0"; elems["recover"].value = "0";
elems["develop"].add({ value: "normal" }); elems["develop"].add({ value: "cross" }); elems["develop"].add({ value: "cross+1" });
elems["develop"].value = "cross";
elems["camera"].value = "bw-35";
elems["camera"].handlers["change"]();
if (!elems["develop"].options.find(o => o.value === "cross").disabled) throw new Error("cross not disabled on bw-35");
if (elems["develop"].value !== "normal") throw new Error("develop not reset from cross on bw-35: " + elems["develop"].value);
elems["camera"].value = "35mm-slide";
elems["camera"].handlers["change"]();
if (elems["develop"].options.find(o => o.value === "cross").disabled) throw new Error("cross stuck disabled on a color camera");
console.log("1.27 controls present; keys in the recipe and CLI line; cross disabled on B&W");
// 1.35: red, green and blue sliders beside warm/cool and tint
for (const id of ["red", "green", "blue"]) if (!elems[id] || !elems[id + "val"]) throw new Error(id + " control absent");
elems["red"].value = "0.4"; elems["blue"].value = "-0.25";
elems["red"].handlers["input"]();
await new Promise(r => setTimeout(r, 400));
if (!/--red 0\.4 --blue -0\.25\b/.test(elems["cli"].textContent)) throw new Error("CLI line lacks the channel flags: " + elems["cli"].textContent);
if (!/\nred=0\.4\ngreen=0\nblue=-0\.25\n/.test(elems["recipe"].value)) throw new Error("recipe lacks the channels:\n" + elems["recipe"].value);
if (elems["redval"].textContent !== "+0.40" || elems["blueval"].textContent !== "−0.25" && elems["blueval"].textContent !== "-0.25") throw new Error("channel labels: " + elems["redval"].textContent + " / " + elems["blueval"].textContent);
elems["red"].value = "0"; elems["blue"].value = "0";
elems["red"].handlers["input"]();
console.log("red, green and blue: sliders present, carried to the CLI line and recipe");
// 1.34: the tone equalizer. Twelve sliders behind the graph; flat bands stay
// off the CLI line wherever they sit only if untouched; a lift is carried
for (let i = 1; i <= 4; ++i) for (const s of ["", "at", "width"]) if (!elems[`tone${i}${s}`]) throw new Error(`tone${i}${s} control absent`);
if (!elems["tonegraph"] || !elems["tonegraph"].handlers["pointerdown"]) throw new Error("tone graph not wired");
if (/--tone\d/.test(elems["cli"].textContent)) throw new Error("CLI line names the tone bands at rest: " + elems["cli"].textContent);
if (!/\ntone1=0\ntone1at=-4\ntone1width=1\n/.test(elems["recipe"].value)) throw new Error("recipe at rest lacks the tone bands:\n" + elems["recipe"].value);
/* the stand-in sliders start empty; the curve wants numbers where the real ones have them */
for (const [id, v] of [["ev", "0"], ["strength", "1"], ["age", "0"], ["edge", "0"], ["halation", "1"], ["develop", "normal"], ["grain", "classic"]])
  if (elems[id].value === "") elems[id].value = v;
elems["tone2"].value = "0.75"; elems["tone2at"].value = "-1.5";
elems["tone2"].handlers["input"]();
await new Promise(r => setTimeout(r, 500));
if (!/--tone2 0\.75 --tone2at -1\.5\b/.test(elems["cli"].textContent)) throw new Error("CLI line lacks the tone band: " + elems["cli"].textContent);
if (!/\ntone2=0\.75\ntone2at=-1\.5\n/.test(elems["recipe"].value)) throw new Error("recipe lacks the tone band:\n" + elems["recipe"].value);
if (elems["tone2val"].textContent !== "+0.75 at -1.5, 1.00 wide") throw new Error("tone band label: " + elems["tone2val"].textContent);
if (!/data-band="2"/.test(elems["tonegraph"].innerHTML || "") || !/<path /.test(elems["tonegraph"].innerHTML)) throw new Error("tone graph not drawn from the engine's curve");
elems["tonereset"].handlers["click"]();
await new Promise(r => setTimeout(r, 300));
if (elems["tone2"].value !== "0" || elems["tone2at"].value !== "-2") throw new Error("flatten all left band 2 at " + elems["tone2"].value + " / " + elems["tone2at"].value);
console.log("tone equalizer: twelve controls, graph drawn from the engine, lift carried to the CLI line and recipe, flatten all");
// 1.32: grain amount and size. At rest (1 and 1) they stay off the CLI
// line; amount 0 is a setting and must appear, in the line and the recipe
for (const id of ["grainamount", "grainsize"]) if (!elems[id]) throw new Error(id + " control absent");
elems["grainamount"].value = "1"; elems["grainsize"].value = "1";
elems["grainamount"].handlers["input"]();
await new Promise(r => setTimeout(r, 400));
if (/--grain(amount|size)/.test(elems["cli"].textContent)) throw new Error("CLI line names the grain controls at rest: " + elems["cli"].textContent);
if (!/\ngrainamount=1\n/.test(elems["recipe"].value) || !/\ngrainsize=1\n/.test(elems["recipe"].value)) throw new Error("recipe at rest lacks grainamount=1/grainsize=1:\n" + elems["recipe"].value);
elems["grainamount"].value = "0"; elems["grainsize"].value = "2.5";
elems["grainamount"].handlers["input"]();
await new Promise(r => setTimeout(r, 400));
if (!/--grainamount 0\b/.test(elems["cli"].textContent) || !/--grainsize 2.5\b/.test(elems["cli"].textContent)) throw new Error("CLI line lacks the grain flags: " + elems["cli"].textContent);
if (!/\ngrainamount=0\n/.test(elems["recipe"].value) || !/\ngrainsize=2.5\n/.test(elems["recipe"].value)) throw new Error("recipe lacks grainamount=0/grainsize=2.5:\n" + elems["recipe"].value);
if (elems["grainamountval"].textContent !== "none") throw new Error("grain amount 0 not labelled none: " + elems["grainamountval"].textContent);
elems["grainamount"].value = "1"; elems["grainsize"].value = "1";
elems["grainamount"].handlers["input"]();
console.log("grain amount and size: sliders present, at rest off the CLI line, 0 carried as a setting");
// a dropped HEIC is told by its bytes and refused with the ways in, not sent to the engine
{
  const heic = new Uint8Array([0,0,0,24, 0x66,0x74,0x79,0x70, 0x68,0x65,0x69,0x63, 0,0,0,0, 0x6d,0x69,0x66,0x31, 0x68,0x65,0x69,0x63]);
  globalThis.FileReader = class { readAsArrayBuffer(f) { this.result = f.bytes.buffer; this.onload(); } };
  const before = elems["status"].textContent;
  elems["drop"].handlers["drop"]({ preventDefault() {}, dataTransfer: { files: [{ name: "IMG_0001.HEIC", bytes: heic }] } });
  await new Promise(r => setTimeout(r, 300));
  if (!/HEIC/.test(elems["status"].textContent) || !/heif-convert/.test(elems["status"].textContent))
    throw new Error("dropped HEIC not refused with the ways in: " + elems["status"].textContent);
  console.log("dropped HEIC refused by content with the ways in");
}

// THE regression: pick an instant camera, then click a sample that suggests
// a slide camera; the film dropdown must be rebuilt for the new camera.
elems["camera"].value = "polaroid-600";
elems["camera"].handlers["change"]();
const beach = elems["samplestrip"].children.find(
    f => f.children?.some?.(c => /Driftwood/.test(c.textContent ?? "")));
if (!beach) throw new Error("beach sample not found in strip");
beach.handlers["click"]();
await new Promise(r => setTimeout(r, 200));
if (elems["camera"].value !== "35mm-slide")
  throw new Error("sample did not switch camera: " + elems["camera"].value);
const offered = elems["film"].children
    .flatMap(n => n.children?.length ? n.children : [n])
    .map(o => o.value ?? "").join(" ");
if (/polaroid_px/.test(offered))
  throw new Error("SAMPLE-CLICK LEAK: integral stock offered on slide camera");
console.log("sample-click compatibility resync verified");

// A REAL render through the page's own click handler - the test that
// guards the full path: sample bytes -> film resolution (canonical) ->
// family/process lookup -> cube fetch -> engine render -> status line.
elems["camera"].value = "polaroid-600";
elems["camera"].handlers["change"]();
elems["film"].value = "__auto__";
await elems["render"].handlers["click"]();
if (elems["status"].className === "error")
  throw new Error("page render failed: " + elems["status"].textContent);
if (!/rendered in/.test(elems["status"].textContent))
  throw new Error("render did not complete: " + elems["status"].textContent);
if (!/polaroid_px-680/.test(elems["status"].textContent))
  throw new Error("canonical film not applied: " + elems["status"].textContent);
if (!elems["after"].src) throw new Error("rendered image not shown");
console.log(`page render through click handler ok: "${elems["status"].textContent}"`);

// and the sealed path end-to-end: autochrome renders scalar, no film
elems["camera"].value = "autochrome";
elems["camera"].handlers["change"]();
await elems["render"].handlers["click"]();
if (elems["status"].className === "error")
  throw new Error("sealed render failed: " + elems["status"].textContent);
if (!/scalar engine/.test(elems["status"].textContent))
  throw new Error("sealed camera should render scalar: " + elems["status"].textContent);
console.log("sealed-camera render ok (scalar engine)");

// print stocks: offered in the print selector only, never as films;
// rendering with one selected must go through
const filmOffered = elems["film"].children
    .flatMap(n => n.children?.length ? n.children : [n])
    .map(o => o.value ?? "").join(" ");
if (/test_print_swap/.test(filmOffered))
  throw new Error("print stock leaked into the film dropdown");
if (!elems["print"].options.some(o => o.value === "test_print_swap"))
  throw new Error("print selector not populated");
elems["camera"].value = "35mm-negative";
elems["camera"].handlers["change"]();
elems["film"].value = "__none__";
elems["print"].value = "test_print_swap";
await elems["render"].handlers["click"]();
if (elems["status"].className === "error")
  throw new Error("print render failed: " + elems["status"].textContent);
console.log("print axis in-page ok (selector separate, render passes)");
// 1.37: the real lens. The menu is filled from the engine's table; a lens
// goes into the recipe and the command by name; the aperture menu holds
// that lens's stops; a recipe puts both back; a lens this engine does not
// have is said so and left off
{
  const names = elems["glass"].children.flatMap(n => n.children?.length ? n.children : [n]).map(o => o.value ?? "");
  if (names.length < 21 || names[0] !== "none" || !names.includes("rokkor-50") || !names.includes("kinon-50"))
    throw new Error("lens menu: " + names.join(" "));
  if (!/\nglass=none\naperture=0\n/.test(elems["recipe"].value)) throw new Error("recipe at rest lacks the lens keys:\n" + elems["recipe"].value);
  if (/--glass|--aperture/.test(elems["cli"].textContent)) throw new Error("CLI line names a lens at rest: " + elems["cli"].textContent);
  elems["glass"].value = "helios-44";
  elems["glass"].handlers["change"]();
  const stops = elems["aperture"].options.map(o => o.value);
  if (stops[0] !== "0" || !stops.includes("2.8") || !stops.includes("16") || stops.includes("1.4")) throw new Error("aperture menu for the Helios: " + stops);
  if (!/\nglass=helios-44\naperture=0\n/.test(elems["recipe"].value)) throw new Error("recipe with a lens:\n" + elems["recipe"].value);
  if (!/--glass helios-44\b/.test(elems["cli"].textContent) || /--aperture/.test(elems["cli"].textContent)) throw new Error("CLI line with a lens: " + elems["cli"].textContent);
  if (!/At f\/2: corners 1\.7 stops down, 38\/20 lines\/mm/.test(elems["glassinfo"].textContent) || !/swirl/.test(elems["glassinfo"].textContent))
    throw new Error("lens note: " + elems["glassinfo"].textContent);
  elems["aperture"].value = "8";
  elems["aperture"].handlers["change"]();
  if (!/\naperture=8\n/.test(elems["recipe"].value) || !/--glass helios-44 --aperture 8\b/.test(elems["cli"].textContent)) throw new Error("aperture 8: " + elems["cli"].textContent);
  if (!/At f\/8: corners 0\.4 stops down, 53\/37 lines/.test(elems["glassinfo"].textContent) || /At f\/8: [^.]*swirl/.test(elems["glassinfo"].textContent)) throw new Error("lens note at f/8: " + elems["glassinfo"].textContent);
  if (elems["apertureval"].textContent !== "f/8") throw new Error("aperture label: " + elems["apertureval"].textContent);
  await elems["render"].handlers["click"]();
  if (elems["status"].className === "error") throw new Error("render through a lens failed: " + elems["status"].textContent);
  /* a projection lens has one aperture, and the one set does not survive it */
  elems["glass"].value = "kinon-50";
  elems["glass"].handlers["change"]();
  if (elems["aperture"].options.length !== 1 || !elems["aperture"].disabled || !/\naperture=0\n/.test(elems["recipe"].value))
    throw new Error("a projection lens's aperture menu: " + elems["aperture"].options.map(o => o.value));
  /* a recipe puts lens and stop back, in that order: through the load
   * button, as a file would come */
  const load = async text => {
    await elems["loadrecipe"].handlers["change"]({ target: { files: [{ name: "a.recipe", arrayBuffer: async () => new TextEncoder().encode(text).buffer }], value: "" } });
  };
  await load(elems["recipe"].value.replace("glass=kinon-50", "glass=rokkor-50").replace("aperture=0", "aperture=4"));
  if (elems["glass"].value !== "rokkor-50" || elems["aperture"].value !== "4" || elems["aperture"].disabled) throw new Error("recipe applied: " + elems["glass"].value + " " + elems["aperture"].value);
  if (!/\nglass=rokkor-50\naperture=4\n/.test(elems["recipe"].value)) throw new Error("recipe after loading one:\n" + elems["recipe"].value);
  await load(elems["recipe"].value.replace("glass=rokkor-50", "glass=leitz-thambar"));
  if (elems["glass"].value !== "none") throw new Error("an unknown lens was kept: " + elems["glass"].value);
  if (!/leitz-thambar/.test(elems["status"].textContent)) throw new Error("an unknown lens was not said: " + elems["status"].textContent);
  /* a recipe from before the lens existed leaves no lens on */
  elems["glass"].value = "holga"; elems["glass"].handlers["change"]();
  await load(elems["recipe"].value.split("\n").filter(l => !/^(glass|aperture)=/.test(l)).join("\n"));
  if (elems["glass"].value !== "none" || !/\nglass=none\n/.test(elems["recipe"].value)) throw new Error("an old recipe kept the lens: " + elems["glass"].value);
  console.log("real lens in-page: menu from the engine, stops per lens, recipe and command by name");
}
// 1.36: undo and redo. A settled state of the controls is a step; undo puts
// the one before it back through the recipe; a change that has not settled
// yet is still its own step; a new change forgets what was undone
{
  const pause = ms => new Promise(r => setTimeout(r, ms));
  if (!elems["undo"].handlers["click"] || !elems["redo"].handlers["click"]) throw new Error("undo/redo not wired");
  await pause(500);                                   /* whatever the tests above did has settled */
  elems["ev"].value = "0.7"; elems["ev"].handlers["input"]();
  await pause(500);
  if (elems["undo"].disabled) throw new Error("undo still disabled after a change");
  if (!/^undo: ev [-0-9.]+ to [-0-9.]+ /.test(elems["undo"].title)) throw new Error("undo title does not say what it would undo: " + elems["undo"].title);
  elems["shadows"].value = "0.5"; elems["shadows"].handlers["input"]();
  elems["undo"].handlers["click"]();                  /* at once: the unsettled change is a step too */
  if (parseFloat(elems["shadows"].value) !== 0 || elems["ev"].value !== "0.7") throw new Error("undo of an unsettled change: shadows " + elems["shadows"].value + ", ev " + elems["ev"].value);
  if (!/\nshadows=0\n/.test(elems["recipe"].value) || !/\nev=0\.7\n/.test(elems["recipe"].value)) throw new Error("recipe after undo:\n" + elems["recipe"].value);
  if (/--shadows/.test(elems["cli"].textContent) || !/--ev 0\.7\b/.test(elems["cli"].textContent)) throw new Error("CLI line after undo: " + elems["cli"].textContent);
  if (elems["redo"].disabled || !/^undid shadows 0\.5 to 0$/.test(elems["undonote"].textContent)) throw new Error("after undo: redo " + elems["redo"].disabled + ", note '" + elems["undonote"].textContent + "'");
  elems["undo"].handlers["click"]();
  if (parseFloat(elems["ev"].value) === 0.7) throw new Error("second undo left ev at 0.7");
  elems["redo"].handlers["click"]();
  elems["redo"].handlers["click"]();
  if (elems["ev"].value !== "0.7" || elems["shadows"].value !== "0.5" || !elems["redo"].disabled) throw new Error("redo twice: ev " + elems["ev"].value + ", shadows " + elems["shadows"].value + ", redo disabled " + elems["redo"].disabled);
  elems["undo"].handlers["click"]();
  elems["contrast"].value = "0.3"; elems["contrast"].handlers["input"]();
  await pause(500);
  if (!elems["redo"].disabled) throw new Error("a new change did not forget the undone step");
  elems["undo"].handlers["click"]();
  if (parseFloat(elems["contrast"].value) !== 0 || parseFloat(elems["shadows"].value) !== 0 || elems["ev"].value !== "0.7") throw new Error("undo after a new change");
  /* a render must not count as a change, nor an undo as one */
  await elems["render"].handlers["click"]();
  await pause(500);
  if (elems["redo"].disabled) throw new Error("rendering after an undo threw the redo away");
  console.log("undo and redo: steps settle, unsettled changes count, redo survives a render and dies with a new change");
}
console.log(`help panel: ${elems["helpcameras"].children.length / 2} cameras described`);
await rm(filmsDir, { recursive: true, force: true });
console.log("page handlers wired and render path exercised in-page");
