// The workspace in a real browser: Chromium through Playwright when both
// are available (the sandbox and any machine that ran 'npx playwright
// install'), otherwise skipped. Serves web/ itself. Checks the things the
// fake-DOM suite cannot: a render after a click, the recipe read back from
// the engine's JPEG, a slider triggering a re-render, A/B pinning, and a
// kept look surviving a reload.
import { createServer } from "node:http";
import { readFile } from "node:fs/promises";
import { extname, join } from "node:path";
import { fileURLToPath } from "node:url";

const webDir = fileURLToPath(new URL("../web/", import.meta.url));
let chromium;
try { ({ chromium } = await import("playwright")); }
catch (e) { console.log("test_workspace: playwright not installed, skipping"); process.exit(0); }
const exe = process.env.PLAYWRIGHT_CHROMIUM || "";
const types = { ".html": "text/html", ".js": "text/javascript", ".wasm": "application/wasm",
                ".json": "application/json", ".jpg": "image/jpeg", ".cube": "text/plain" };
/* a two-stock film library for the contact sheet: a manifest and tiny
 * cubes (a 2-point identity and a 2-point warm one), served in place of
 * the staged films the sandbox does not have */
const cubeText = warm => "TITLE \"test\"\nLUT_3D_SIZE 2\n0 0 0\n1 0 0\n0 1 0\n1 1 0\n0 0 1\n1 0 1\n0 1 1\n1 1 1\n"
  .replace(/^1 1 1$/m, warm ? "1 0.95 0.85" : "1 1 1");
const fakeFilms = {
  families: [{ name: "Test negatives", process: "C-41", note: "", stocks: [{ stem: "test_neg_a", blurb: "" }, { stem: "test_neg_b", blurb: "" }] },
             { name: "Test slides", process: "E-6", note: "", stocks: [{ stem: "test_slide", blurb: "" }] }] };
const server = createServer(async (req, res) => {
  try {
    const url = decodeURIComponent(req.url.split("?")[0]);
    if (url === "/films/films.json") { res.writeHead(200, { "content-type": "application/json" }); res.end(JSON.stringify(fakeFilms)); return; }
    if (/^\/films\/test_.*\.cube$/.test(url)) { res.writeHead(200, { "content-type": "text/plain" }); res.end(cubeText(/_b|slide/.test(url))); return; }
    const path = join(webDir, url.replace(/^\/+/, "") || "index.html");
    const data = await readFile(path);
    res.writeHead(200, { "content-type": types[extname(path)] || "application/octet-stream" });
    res.end(data);
  } catch (e) { res.writeHead(404); res.end(); }
});
await new Promise(r => server.listen(0, r));
const port = server.address().port;
let browser;
try {
  browser = await chromium.launch(exe ? { executablePath: exe, args: ["--no-sandbox"] } : { args: ["--no-sandbox"] });
} catch (e) { console.log("test_workspace: no usable Chromium, skipping (" + String(e).split("\n")[0] + ")"); server.close(); process.exit(0); }
const fail = m => { console.error("test_workspace:", m); process.exit(1); };
const page = await browser.newPage({ viewport: { width: 1400, height: 900 } });
const errors = [];
page.on("pageerror", e => errors.push(String(e)));
await page.goto(`http://127.0.0.1:${port}/index.html`);
await page.waitForFunction(() => document.getElementById("status").textContent.startsWith("ready"), null, { timeout: 30000 });
await page.click("#samplestrip figure");
await page.waitForFunction(() => /rendered in/.test(document.getElementById("status").textContent), null, { timeout: 60000 });
if (await page.$eval("#viewB", e => e.className) !== "on") fail("the first render did not bring the view to current");
const recipe = await page.$eval("#recipe", e => e.value);
if (!recipe.startsWith("# polajuice recipe")) fail("recipe box not filled from the render");
if (!/\ndevelop=normal\n/.test(recipe)) fail("default development is not normal: " + recipe);
if (!/camera=polaroid-600/.test(recipe)) fail("recipe does not carry the sample's camera");
const cli = await page.$eval("#cli", e => e.textContent);
if (!/^polajuice apply .* -c polaroid-600/.test(cli)) fail("CLI line wrong: " + cli);
await page.$eval("#ev", e => { e.value = "1"; e.dispatchEvent(new Event("input", { bubbles: true })); });
await page.waitForFunction(() => /\nev=1\n/.test(document.getElementById("recipe").value), null, { timeout: 60000 });
await page.click("#pinA");
if (await page.$eval("#viewA", e => e.disabled)) fail("pin A did not enable the A view");
await page.selectOption("#camera", "super8");
await page.waitForFunction(() => /camera=super8/.test(document.getElementById("recipe").value), null, { timeout: 60000 });
await page.waitForFunction(() => /rendered in/.test(document.getElementById("status").textContent) &&
  /super8/.test(document.getElementById("aftercap").textContent), null, { timeout: 60000 });
await page.click("#viewA");
if (!/^A — /.test(await page.$eval("#aftercap", e => e.textContent))) fail("A view caption wrong");
// a render is what the knobs asked to see: it brings the view to current, caption and all
await page.click("#viewOriginal");
if (!/^original — /.test(await page.$eval("#aftercap", e => e.textContent))) fail("original view caption wrong");
await page.$eval("#ev", e => { e.value = "0.5"; e.dispatchEvent(new Event("input", { bubbles: true })); });
await page.waitForFunction(() => /\nev=0.5\n/.test(document.getElementById("recipe").value) && /rendered in/.test(document.getElementById("status").textContent), null, { timeout: 60000 });
try { await page.waitForFunction(() => document.getElementById("viewB").className === "on", null, { timeout: 10000 }); }
catch (e) { fail("a render did not bring the view to current"); }
if (!/^rendered — /.test(await page.$eval("#aftercap", e => e.textContent))) fail("caption did not follow the render: " + await page.$eval("#aftercap", e => e.textContent));
await page.click("#viewB");

// 1.23: histogram from the view, clipping overlay, wipe divider, bracket sheet, loupe
await page.waitForFunction(() => /clipped high/.test(document.getElementById("histtext").textContent), null, { timeout: 30000 });
await page.click("#clipwarn");
await page.waitForFunction(() => document.getElementById("clipcanvas").style.display === "block", null, { timeout: 30000 });
await page.click("#clipwarn");
await page.click("#wipe");
if (await page.$eval("#wipeimg", e => e.style.display) !== "block") fail("wipe did not show the comparison image");
const vp = await page.$eval("#view", e => { const r = e.getBoundingClientRect(); return { x: r.left, y: r.top, w: r.width, h: r.height }; });
await page.mouse.move(vp.x + vp.w * 0.25, vp.y + vp.h * 0.5);
await page.mouse.down();
await page.mouse.move(vp.x + vp.w * 0.25, vp.y + vp.h * 0.5 + 2);
await page.mouse.up();
// at 25% the view keeps only its right three quarters and the left image its left quarter
const frame = await page.evaluate(() => window.__polajuice.frame());
if (!frame) fail("no composed frame while wiping");
const frac = (frame.divider - frame.frameLeft) / frame.frameWidth;
if (Math.abs(frac - 0.25) > 0.03) fail("wipe divider did not follow the pointer to 25%: " + frac.toFixed(3));
const vClip = parseFloat((await page.$eval("#view", e => e.style.clipPath)).match(/inset\(0(?:px)? 0(?:px)? 0(?:px)? ([\d.]+)px\)/)[1]);
if (!(vClip > 0)) fail("the view is not clipped left of the divider");
// the comparison image is laid at the input's scale on the render's
// picture area: for super8 (a gate crop of a 4:3 photo) it is taller than
// the view and clipped top and bottom; the recipe carries no geometry line
if (/# geometry/.test(await page.$eval("#recipe", e => e.value))) fail("geometry line leaked into the recipe box");
const ovH = await page.$eval("#wipeimg", e => parseFloat(e.style.height));
const viewH = await page.$eval("#view", e => e.clientHeight);
if (!(ovH > viewH * 1.05)) fail(`wipe image not laid at input scale on super8: overlay ${ovH} vs view ${viewH}`);
const ovClip = await page.$eval("#wipeimg", e => e.style.clipPath);
if (!/^inset\(0(?:px)? [\d.]+px 0(?:px)? 0(?:px)?\)$/.test(ovClip)) fail("left image clip is not the divider alone: " + ovClip);
await page.selectOption("#wipeagainst", "A");
if (!/blob:/.test(await page.$eval("#wipeimg", e => e.src))) fail("wipe against A shows no image");
await page.keyboard.press("w");
if (await page.$eval("#wipeimg", e => e.style.display) !== "none") fail("w key did not close the wipe");

// Placement across views, comparisons and formats: for the image on
// view S and the other image O, the input's center pixel must land on
// the same screen point through both. A is the polaroid pinned above
// (instant border, 1.03:1 crop); the current goes through every format.
async function checkWipeAlignment(label) {
  const res = await page.evaluate(() => {
    const H = window.__polajuice;
    const S = H.shownInfo(), O = H.imageInfo(H.leftKind());
    if (!S || !O) return { skip: true };
    if (document.getElementById("wipeagainst").value !== O.kind) return { lie: true, sel: document.getElementById("wipeagainst").value, O: O.kind };
    const vEl = document.getElementById("view");
    const r = { left: parseFloat(vEl.style.left), top: parseFloat(vEl.style.top), width: parseFloat(vEl.style.width) };
    const ov = document.getElementById("wipeimg");
    if (ov.style.display !== "block") return { hidden: true, S: S.kind, O: O.kind };
    if (!(r.width > 0)) return { hidden: true, S: S.kind, O: O.kind };
    const sc = r.width / S.geometry.outW;
    /* the file's center: invariant under straightening, which is about it */
    const p = [S.geometry.origW / 2, S.geometry.origH / 2];
    const viaS = [r.left + (S.geometry.placeX + p[0] - S.geometry.trimX - S.geometry.cropX) * sc,
                  r.top + (S.geometry.placeY + p[1] - S.geometry.trimY - S.geometry.cropY) * sc];
    const ovL = parseFloat(ov.style.left), ovT = parseFloat(ov.style.top), ovW = parseFloat(ov.style.width);
    const so = ovW / O.geometry.outW;
    const viaO = [ovL + (O.geometry.placeX + p[0] - O.geometry.trimX - O.geometry.cropX) * so,
                  ovT + (O.geometry.placeY + p[1] - O.geometry.trimY - O.geometry.cropY) * so];
    return { S: S.kind, O: O.kind, dx: viaS[0] - viaO[0], dy: viaS[1] - viaO[1], scale: so / sc };
  });
  if (res.skip) fail(label + ": no images to compare");
  if (res.lie) fail(label + `: dropdown says ${res.sel} but the left is ${res.O}`);
  if (res.hidden) fail(label + `: wipe hidden for ${res.S} vs ${res.O}`);
  if (Math.abs(res.dx) > 0.75 || Math.abs(res.dy) > 0.75 || Math.abs(res.scale - 1) > 1e-3)
    fail(label + `: misaligned ${res.S} vs ${res.O}: dx ${res.dx.toFixed(2)} dy ${res.dy.toFixed(2)} scale ${res.scale.toFixed(4)}`);
  return `${res.S}/${res.O}`;
}
const formats = [["35mm-negative", "camera"], ["toy-camera-120", "camera"], ["super8", "camera"],
                 ["polaroid-600", "camera"], ["polaroid-600", "full"], ["polaroid-packfilm", "full"]];
let checked = [];
for (const [cam, crop] of formats) {
  await page.selectOption("#camera", cam);
  if (!await page.$eval("#crop", e => e.disabled)) await page.selectOption("#crop", crop);
  await page.waitForFunction(([c, k]) => new RegExp("camera=" + c + "\\n").test(document.getElementById("recipe").value) &&
      new RegExp("crop=" + k + "\\n").test(document.getElementById("recipe").value) &&
      /rendered in/.test(document.getElementById("status").textContent), [cam, crop], { timeout: 60000 });
  await page.waitForTimeout(300);
  await page.click("#wipe");
  for (const v of ["viewB", "viewOriginal", "viewA"]) {
    await page.click("#" + v);
    for (const against of ["original", "A", "B"]) {
      await page.selectOption("#wipeagainst", against);
      checked.push(await checkWipeAlignment(`${cam}/${crop} view=${v} vs=${against}`));
      /* the fit is on the pictures: the larger of the two fills the viewport
       * on one axis whatever border the print adds (a Polaroid's full-frame
       * print used to shrink the photo against a slide) */
      const fill = await page.evaluate(() => {
        const H = window.__polajuice, S = H.shownInfo(), f = H.frame(), vp = document.getElementById("viewport");
        const O = H.imageInfo(H.leftKind());
        const k = S.geometry.origW / O.geometry.origW;
        const pw = Math.max(S.geometry.cropW, O.geometry.cropW * k), ph = Math.max(S.geometry.cropH, O.geometry.cropH * k);
        return Math.max(pw * f.sc / vp.clientWidth, ph * f.sc / vp.clientHeight);
      });
      if (fill < 0.97 || fill > 1.001) fail(`${cam}/${crop} view=${v} vs=${against}: pictures fill ${(fill * 100).toFixed(1)}% of the viewport, not all of it`);
    }
  }
  await page.click("#wipe");
}
// 1:1 shows the full-size render, not the preview: on the Polaroid the
// view grows past the preview's width, and the wipe lays the original
// (at its own full size) on it
await page.selectOption("#camera", "polaroid-600");
await page.waitForFunction(() => /camera=polaroid-600\n/.test(document.getElementById("recipe").value) && /rendered in/.test(document.getElementById("status").textContent), null, { timeout: 60000 });
const previewW = await page.$eval("#view", e => e.naturalWidth);
await page.click("#one2one");
const fullW = await (await page.waitForFunction(w => document.getElementById("view").naturalWidth > w * 1.2 && document.getElementById("view").naturalWidth, previewW, { timeout: 120000 })).jsonValue();
await page.click("#wipe"); await page.selectOption("#wipeagainst", "original");
await page.waitForFunction(() => { const H = window.__polajuice; const f = H.frame(); const O = H.imageInfo(H.leftKind());
  return f && H.shownInfo().full && O && O.full && f.sc === 1; }, null, { timeout: 60000 });
checked.push(await checkWipeAlignment("1:1 polaroid view=B vs=original"));
if (Math.abs(await page.evaluate(() => window.__polajuice.frame().sc) - 1) > 1e-6) fail("1:1 wipe frame is not at scale 1");
await page.click("#wipe");
await page.click("#one2one");
await page.waitForFunction(w => document.getElementById("view").naturalWidth === w, previewW, { timeout: 60000 });
console.log(`1:1 ok: full render ${fullW}px wide against a ${previewW}px preview, wipe at scale 1`);
await page.click("#viewB");
await page.selectOption("#camera", "super8");
await page.waitForFunction(() => /camera=super8\n/.test(document.getElementById("recipe").value) && /rendered in/.test(document.getElementById("status").textContent), null, { timeout: 60000 });
console.log(`wipe placement ok: ${formats.length} formats x 3 views x 3 comparisons (${[...new Set(checked)].join(", ")})`);
// 1.24: a scene slider re-renders, lands in the recipe, and brackets
await page.$eval("#temp", e => { e.value = "0.6"; e.dispatchEvent(new Event("input", { bubbles: true })); });
await page.waitForFunction(() => /\ntemp=0.6\n/.test(document.getElementById("recipe").value) && /rendered in/.test(document.getElementById("status").textContent), null, { timeout: 60000 });
if (!/--temp 0.6/.test(await page.$eval("#cli", e => e.textContent))) fail("CLI line lacks --temp");
await page.$eval("#temp", e => { e.value = "0"; e.dispatchEvent(new Event("input", { bubbles: true })); });
await page.waitForFunction(() => /\ntemp=0\n/.test(document.getElementById("recipe").value), null, { timeout: 60000 });
// 1.36: undo and redo, by the keyboard with the slider still holding the
// focus (which is when it is wanted) and by the buttons; a camera change
// goes back with its film choice; the re-render follows
{
  const val = id => page.$eval("#" + id, e => e.value);
  const move = async (id, v) => {
    await page.focus("#" + id);
    await page.$eval("#" + id, (e, v) => { e.value = v; e.dispatchEvent(new Event("input", { bubbles: true })); e.dispatchEvent(new Event("change", { bubbles: true })); }, v);
    await page.waitForTimeout(600);
  };
  const ev0 = await val("ev"), cam0 = await val("camera"), film0 = await val("film");
  await move("ev", "0.8");
  await move("contrast", "0.4");
  await page.keyboard.press("Control+z");
  if (await val("contrast") !== "0" || await val("ev") !== "0.8") fail("Ctrl+Z from a focused slider: contrast " + await val("contrast") + ", ev " + await val("ev"));
  await page.keyboard.press("Control+z");
  if (parseFloat(await val("ev")) !== parseFloat(ev0)) fail("second Ctrl+Z left ev at " + await val("ev"));
  await page.keyboard.press("Control+Shift+z");
  await page.keyboard.press("Control+y");
  if (await val("ev") !== "0.8" || await val("contrast") !== "0.4") fail("redo by Ctrl+Shift+Z then Ctrl+Y: ev " + await val("ev") + ", contrast " + await val("contrast"));
  if (!await page.$eval("#redo", e => e.disabled)) fail("redo still offered at the newest step");
  await page.waitForFunction(() => /\nev=0\.8\n/.test(document.getElementById("recipe").value) && /\ncontrast=0\.4\n/.test(document.getElementById("recipe").value) && /rendered in/.test(document.getElementById("status").textContent), null, { timeout: 60000 });
  await page.selectOption("#camera", cam0 === "bw-35" ? "35mm-slide" : "bw-35");
  await page.waitForTimeout(600);
  await page.click("#undo");
  if (await val("camera") !== cam0 || await val("film") !== film0) fail("undo of a camera change: " + await val("camera") + " / " + await val("film"));
  if (!/^undid camera /.test(await page.$eval("#undonote", e => e.textContent))) fail("undo note: " + await page.$eval("#undonote", e => e.textContent));
  await page.click("#undo");
  await page.click("#undo");
  if (parseFloat(await val("ev")) !== parseFloat(ev0) || await val("contrast") !== "0") fail("undo back to the start: ev " + await val("ev") + ", contrast " + await val("contrast"));
  await page.waitForFunction(() => !/\ncontrast=0\.4\n/.test(document.getElementById("recipe").value) && /rendered in/.test(document.getElementById("status").textContent), null, { timeout: 60000 });
  /* typing in a text box keeps the browser's own undo */
  await page.focus("#seed");
  await page.keyboard.press("Control+z");
  if (await val("contrast") !== "0" || !(await page.$eval("#redo", e => !e.disabled))) fail("Ctrl+Z in a text box moved the look's history");
}
// 1.34: the tone equalizer. The graph is drawn from the engine's curve with
// four numbered handles; dragging one up and sideways sets its band's lift
// and center, re-renders, and comes back in the recipe; flatten all undoes it
await page.waitForFunction(() => document.querySelectorAll("#tonegraph g.handle").length === 4, null, { timeout: 30000 });
await page.$eval("#tonegraph", e => e.scrollIntoView({ block: "center" }));
await page.waitForTimeout(300);
{
  /* two curves: the look with its tone controls at rest, and as set (the
   * steps above may have left an exposure, so they need not coincide) */
  const before = await page.$$eval("#tonegraph path", ps => ps.map(p => p.getAttribute("d")));
  if (before.length !== 2) fail("tone graph: expected the resting and the set curve, got " + before.length + " paths");
  const c = await page.$eval('#tonegraph g.handle[data-band="2"] circle', e => { const r = e.getBoundingClientRect(); return { x: r.x + r.width / 2, y: r.y + r.height / 2 }; });
  await page.mouse.move(c.x, c.y);
  await page.mouse.down();
  await page.mouse.move(c.x + 8, c.y - 12, { steps: 4 });
  await page.mouse.move(c.x + 16, c.y - 24, { steps: 4 });
  await page.mouse.up();
  await page.waitForFunction(() => {
    const m = /\ntone2=([-0-9.]+)\ntone2at=([-0-9.]+)\n/.exec(document.getElementById("recipe").value);
    return m && parseFloat(m[1]) > 0.3 && parseFloat(m[2]) > -2 && /rendered in/.test(document.getElementById("status").textContent);
  }, null, { timeout: 60000 });
  if (!/--tone2 [0-9.]+ --tone2at -[0-9.]+/.test(await page.$eval("#cli", e => e.textContent))) fail("CLI line lacks the dragged tone band");
  await page.waitForFunction(was => { const p = document.querySelectorAll("#tonegraph path"); return p.length === 2 && p[0].getAttribute("d") === was[0] && p[1].getAttribute("d") !== was[1]; }, before, { timeout: 30000 });
  if (!/^\+[0-9.]+ at -[0-9.]+, 1\.00 wide$/.test(await page.$eval("#tone2val", e => e.textContent))) fail("tone band label: " + await page.$eval("#tone2val", e => e.textContent));
  await page.click("#tonereset");
  await page.waitForFunction(() => /\ntone2=0\ntone2at=-2\ntone2width=1\n/.test(document.getElementById("recipe").value) && /rendered in/.test(document.getElementById("status").textContent), null, { timeout: 60000 });
  await page.waitForFunction(was => { const p = document.querySelectorAll("#tonegraph path"); return p.length === 2 && p[1].getAttribute("d") === was[1]; }, before, { timeout: 30000 });
}
// 1.32: the grain sliders rest at 1; amount 0 is a setting, shown as "none",
// and comes back in the recipe of the render it made
if (!/\ngrainamount=1\ngrainsize=1\n/.test(await page.$eval("#recipe", e => e.value))) fail("recipe at rest lacks grainamount=1, grainsize=1");
await page.$eval("#grainamount", e => { e.value = "0"; e.dispatchEvent(new Event("input", { bubbles: true })); });
await page.$eval("#grainsize", e => { e.value = "2"; e.dispatchEvent(new Event("input", { bubbles: true })); });
await page.waitForFunction(() => /\ngrainamount=0\ngrainsize=2\n/.test(document.getElementById("recipe").value) && /rendered in/.test(document.getElementById("status").textContent), null, { timeout: 60000 });
if (await page.$eval("#grainamountval", e => e.textContent) !== "none") fail("grain amount 0 is not labelled none");
if (!/--grainamount 0 --grainsize 2/.test(await page.$eval("#cli", e => e.textContent))) fail("CLI line lacks the grain flags");
await page.$eval("#grainamount", e => { e.value = "1"; e.dispatchEvent(new Event("input", { bubbles: true })); });
await page.$eval("#grainsize", e => { e.value = "1"; e.dispatchEvent(new Event("input", { bubbles: true })); });
await page.waitForFunction(() => /\ngrainamount=1\ngrainsize=1\n/.test(document.getElementById("recipe").value) && /rendered in/.test(document.getElementById("status").textContent), null, { timeout: 60000 });
// 1.37: the real lens. The menu holds the engine's lenses in groups; a lens
// re-renders and is in the recipe and the command; the aperture menu is that
// lens's stops; undo takes the lens off again; the bracket can step the
// aperture and lay out every lens
{
  await page.$eval("#glass", e => { e.closest("details").open = true; });
  const lensCount = await page.$$eval("#glass option", os => os.length);
  const groups = await page.$$eval("#glass optgroup", gs => gs.map(g => g.label));
  if (lensCount < 21 || groups.length !== 5 || !groups.includes("Projection lenses")) fail("lens menu: " + lensCount + " options, groups " + groups.join(" | "));
  if (!(await page.$eval("#aperture", e => e.disabled))) fail("the aperture is not disabled without a lens");
  await page.selectOption("#glass", "helios-44");
  await page.waitForFunction(() => /\nglass=helios-44\naperture=0\n/.test(document.getElementById("recipe").value) && /rendered in/.test(document.getElementById("status").textContent), null, { timeout: 60000 });
  const stops = await page.$$eval("#aperture option", os => os.map(o => o.value));
  if (stops.join() !== "0,2.8,4,5.6,8,11,16") fail("aperture menu for the Helios: " + stops);
  if (!/^Double Gauss after the Zeiss Biotar.*At f\/2: corners 1\.7 stops down, 38\/20 lines\/mm.*\(A: measured\)$/.test(await page.$eval("#glassinfo", e => e.textContent))) fail("lens note: " + await page.$eval("#glassinfo", e => e.textContent));
  const open = await page.$eval("#after", e => e.src);
  await page.selectOption("#aperture", "8");
  await page.waitForFunction(was => /\naperture=8\n/.test(document.getElementById("recipe").value) && /rendered in/.test(document.getElementById("status").textContent) && document.getElementById("after").src !== was, open, { timeout: 60000 });
  if (!/--glass helios-44 --aperture 8\b/.test(await page.$eval("#cli", e => e.textContent))) fail("CLI line lacks the lens: " + await page.$eval("#cli", e => e.textContent));
  if (await page.$eval("#apertureval", e => e.textContent) !== "f/8") fail("aperture label: " + await page.$eval("#apertureval", e => e.textContent));
  /* the bracket over the aperture: one cell a stop, the current one marked */
  await page.selectOption("#bracketaxis", "aperture");
  await page.click("#bracket");
  await page.waitForFunction(() => /click a cell/.test(document.getElementById("status").textContent), null, { timeout: 120000 });
  const caps = await page.$$eval("#sheetgrid figcaption", cs => cs.map(c => c.textContent));
  if (caps.join() !== "wide open,f/2.8,f/4,f/5.6,f/8,f/11,f/16") fail("aperture bracket: " + caps);
  if (await page.$eval("#sheetgrid figure.cur figcaption", c => c.textContent) !== "f/8") fail("the aperture bracket does not mark the current stop");
  await page.click("#sheetgrid figure:nth-child(2)");
  await page.waitForFunction(() => /\naperture=2\.8\n/.test(document.getElementById("recipe").value), null, { timeout: 60000 });
  /* undo: back to f/8, then wide open, then no lens; the aperture menu follows */
  await page.waitForTimeout(600);
  await page.click("#undo");
  if (await page.$eval("#aperture", e => e.value) !== "8") fail("undo of the aperture: " + await page.$eval("#aperture", e => e.value));
  await page.click("#undo");
  await page.click("#undo");
  if (await page.$eval("#glass", e => e.value) !== "none" || !(await page.$eval("#aperture", e => e.disabled))) fail("undo of the lens: " + await page.$eval("#glass", e => e.value));
  await page.waitForFunction(() => /\nglass=none\naperture=0\n/.test(document.getElementById("recipe").value) && /rendered in/.test(document.getElementById("status").textContent), null, { timeout: 60000 });
  /* a projection lens: one aperture, and nothing to bracket but itself */
  await page.selectOption("#glass", "kinon-50");
  await page.waitForFunction(() => /\nglass=kinon-50\n/.test(document.getElementById("recipe").value) && /rendered in/.test(document.getElementById("status").textContent), null, { timeout: 60000 });
  if (!(await page.$eval("#aperture", e => e.disabled)) || (await page.$$eval("#aperture option", os => os.length)) !== 1) fail("a projection lens offers apertures");
  await page.selectOption("#glass", "none");
  await page.waitForFunction(() => /\nglass=none\n/.test(document.getElementById("recipe").value) && /rendered in/.test(document.getElementById("status").textContent), null, { timeout: 60000 });
  await page.selectOption("#bracketaxis", "ev");
}
// 1.25: a straightened, trimmed render wipes against the original with the
// left image rotated back about the file's center and offset by the trim
await page.$eval("#rotate", e => { e.value = "5"; e.dispatchEvent(new Event("input", { bubbles: true })); });
await page.$eval("#trimleft", e => { e.value = "10"; e.dispatchEvent(new Event("input", { bubbles: true })); });
await page.waitForFunction(() => /\nrotate=5\n/.test(document.getElementById("recipe").value) && /\ntrimx=0.1\n/.test(document.getElementById("recipe").value) && /rendered in/.test(document.getElementById("status").textContent), null, { timeout: 60000 });
await page.waitForTimeout(300);
await page.click("#wipe"); await page.selectOption("#wipeagainst", "original");
await page.waitForTimeout(300);
{
  const t = await page.$eval("#wipeimg", e => e.style.transform);
  if (!/rotate\(5deg\)/.test(t)) fail("left image not turned with the straightened render: " + t);
  const fr = await page.evaluate(() => window.__polajuice.frame());
  const S = await page.evaluate(() => window.__polajuice.shownInfo().geometry);
  if (!(S.trimX > 0 && S.rot === 5)) fail("shown geometry lacks trim/rot: " + JSON.stringify(S));
  if (!fr) fail("no frame while wiping a trimmed render");
  const al = await checkWipeAlignment("rotate+trim view=B vs=original");
  if (!al) fail("alignment check skipped for the trimmed render");
}
await page.click("#wipe");
await page.$eval("#rotate", e => { e.value = "0"; e.dispatchEvent(new Event("input", { bubbles: true })); });
await page.$eval("#trimleft", e => { e.value = "0"; e.dispatchEvent(new Event("input", { bubbles: true })); });
await page.waitForFunction(() => /\nrotate=0\n/.test(document.getElementById("recipe").value) && /\ntrimw=0\n/.test(document.getElementById("recipe").value) && /rendered in/.test(document.getElementById("status").textContent), null, { timeout: 60000 });
// 1.27: the contact sheet renders every stock the camera takes (the two
// C-41 test negatives for 35mm-negative, the slide left out) and a click
// takes the stock; a radial bracket runs like the others
await page.selectOption("#camera", "35mm-negative");
await page.waitForFunction(() => /camera=35mm-negative\n/.test(document.getElementById("recipe").value) && /rendered in/.test(document.getElementById("status").textContent), null, { timeout: 60000 });
const stocks = await page.$eval("#film", e => [...e.options].map(o => o.value).filter(v => !v.startsWith("__")));
if (stocks.join() !== "test_neg_a,test_neg_b") fail("film select for 35mm-negative lists " + stocks.join() + ", expected the two C-41 test stocks");
await page.selectOption("#bracketaxis", "film");
await page.click("#bracket");
await page.waitForFunction(() => /contact sheet — 2 stocks/.test(document.getElementById("sheethead").textContent), null, { timeout: 60000 });
await page.waitForFunction(() => /bracket: film — click/.test(document.getElementById("status").textContent), null, { timeout: 120000 });
const sheetCells = await page.$$eval("#sheetgrid figure img", imgs => imgs.filter(i => i.src.startsWith("blob:")).length);
if (sheetCells !== 2) fail("contact sheet rendered " + sheetCells + " of 2 stocks");
const sheetCaps = await page.$$eval("#sheetgrid figcaption", c => c.map(e => e.textContent));
if (sheetCaps.join() !== "test_neg_a,test_neg_b") fail("contact sheet captions: " + sheetCaps.join());
await page.click("#sheetgrid figure:nth-child(2)");
await page.waitForFunction(() => document.getElementById("film").value === "test_neg_b", null, { timeout: 10000 });
await page.waitForFunction(() => /\nfilm=test_neg_b\n/.test(document.getElementById("recipe").value), null, { timeout: 60000 });
await page.selectOption("#film", "__auto__");
await page.selectOption("#bracketaxis", "radial");
await page.click("#bracket");
await page.waitForFunction(() => /bracket: radial — click/.test(document.getElementById("status").textContent), null, { timeout: 120000 });
if (await page.$$eval("#sheetgrid figure img", imgs => imgs.filter(i => i.src.startsWith("blob:")).length) !== 9) fail("radial bracket did not render 9 cells");
await page.keyboard.press("Escape");
await page.selectOption("#camera", "super8");
await page.waitForFunction(() => /camera=super8\n/.test(document.getElementById("recipe").value) && /rendered in/.test(document.getElementById("status").textContent), null, { timeout: 60000 });
console.log("contact sheet ok: 2 stocks rendered and taken by click; radial bracket ok");
await page.selectOption("#bracketaxis", "ev");
await page.click("#bracket");
await page.waitForFunction(() => /bracket: ev — click/.test(document.getElementById("status").textContent), null, { timeout: 120000 });
const cells = await page.$$eval("#sheetgrid figure img", imgs => imgs.filter(i => /blob:/.test(i.src)).length);
if (cells !== 9) fail("bracket rendered " + cells + " of 9 cells");
const evBefore = parseFloat(await page.$eval("#ev", e => e.value));
await page.click("#sheetgrid figure:nth-child(9)");
await page.waitForFunction(() => document.getElementById("sheet").className === "", null, { timeout: 5000 });
const evWant = String(+(evBefore + 1).toFixed(2));
if (await page.$eval("#ev", e => e.value) !== evWant) fail("bracket cell did not set exposure: " + await page.$eval("#ev", e => e.value) + " wanted " + evWant);
await page.waitForFunction(w => new RegExp("\\nev=" + w + "\\n").test(document.getElementById("recipe").value), evWant, { timeout: 60000 });
await page.click("#loupe-btn");
await page.waitForFunction(() => /loupe: full size \d+×\d+ ready/.test(document.getElementById("status").textContent), null, { timeout: 120000 });
/* the viewport may have been re-laid out since vp was measured, and a
 * render scheduled by the bracket click can land between moves: aim at
 * the view itself and keep nudging until the loupe is up */
{
  const vr = await page.$eval("#view", e => e.getBoundingClientRect().toJSON());
  let up = false;
  for (let i = 0; i < 40 && !up; ++i) {
    await page.mouse.move(vr.x + vr.width * 0.5 + (i % 2), vr.y + vr.height * 0.5);
    await page.waitForTimeout(250);
    up = await page.$eval("#loupe", e => e.style.display === "block");
  }
  if (!up) fail("loupe did not show over the current render: " + await page.$eval("#status", e => e.textContent));
}
const bg = await page.$eval("#loupe", e => e.style.backgroundSize);
if (!/\d+px \d+px/.test(bg)) fail("loupe has no full-size image: " + bg);
// the loupe shows what is on view: the original at its own full size, A at full size
await page.click("#viewOriginal");
/* the original's full size may already be cached (1:1 used it), so wait on the loupe itself */
for (let i = 0; i < 40 && !/^original 1:1 of/.test(await page.$eval("#loupecap", e => e.textContent)); ++i) {
  await page.mouse.move(vp.x + vp.w * 0.5 + (i % 2), vp.y + vp.h * 0.5);
  await page.waitForTimeout(500);
}
if (!/^original 1:1 of/.test(await page.$eval("#loupecap", e => e.textContent))) fail("loupe over the original never showed");
const origNat = await page.$eval("#view", e => e.naturalWidth + "×" + e.naturalHeight);
if (!(await page.$eval("#loupecap", e => e.textContent)).includes(origNat)) fail("loupe over the original is not the original's size");
await page.click("#viewA");
for (let i = 0; i < 240 && !/^A 1:1 of/.test(await page.$eval("#loupecap", e => e.textContent)); ++i) {
  await page.mouse.move(vp.x + vp.w * 0.5 + (i % 2), vp.y + vp.h * 0.5);
  await page.waitForTimeout(500);
}
if (!/^A 1:1 of/.test(await page.$eval("#loupecap", e => e.textContent))) fail("loupe over A never showed");
await page.click("#viewB");
await page.keyboard.press("l");
await page.$eval("#ev", e => { e.value = "1"; e.dispatchEvent(new Event("input", { bubbles: true })); });
await page.waitForFunction(() => /\nev=1\n/.test(document.getElementById("recipe").value), null, { timeout: 60000 });

await page.fill("#presetname", "ws test");
await page.click("#presetsave");
await page.reload();
await page.waitForFunction(() => document.getElementById("status").textContent.startsWith("ready"), null, { timeout: 30000 });
const kept = await page.$$eval("#presets option", os => os.map(o => o.value));
if (!kept.includes("ws test")) fail("kept look did not survive a reload");
await page.selectOption("#presets", "ws test");
await page.waitForTimeout(200);
if (await page.$eval("#camera", e => e.value) !== "super8") fail("restored look did not set the camera");
if (await page.$eval("#ev", e => e.value) !== "1") fail("restored look did not set exposure");
const real = errors.filter(e => !/404/.test(e));
if (real.length) fail("page errors: " + real.join(" | "));
await browser.close();
server.close();
console.log("workspace in Chromium ok: render, recipe from the JPEG, live re-render, A/B, histogram, clipping, wipe, bracket, loupe, undo, tone equalizer, real lens, kept looks");
