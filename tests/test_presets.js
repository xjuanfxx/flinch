// Tests for "scripts/Convert Twitch Presets.jsx", with presets made here from scratch.
// Usage: node tests/test_presets.js
"use strict";
const fs = require("fs"), path = require("path"), vm = require("vm");
const root = path.join(__dirname, "..");
const mod = {exports: {}};
vm.runInNewContext(fs.readFileSync(path.join(root, "scripts", "Convert Twitch Presets.jsx"), "utf8"),
                   {module: mod, escape, unescape});
const {convert, parse, write, params} = mod.exports;

let failures = 0;
function check(ok, what) {
    if (ok) return;
    failures++;
    console.error("FAILED: " + what);
}

// ----- Building presets -----
const chunk = (id, data) => ({id, data});
const list = (type, kids) => ({id: "LIST", list: type, kids});
const u32 = (n) => String.fromCharCode((n >>> 24) & 255, (n >>> 16) & 255, (n >>> 8) & 255, n & 255);
const f64 = (x) => { const b = Buffer.alloc(8); b.writeDoubleBE(x); return b.toString("latin1"); };
const mn = (name) => chunk("tdmn", name.padEnd(40, "\0"));
const text = (id, s, modern) => {
    const t = Buffer.from(s, "utf8").toString("latin1");
    return chunk(id, modern ? "Utf8" + u32(t.length) + t + (t.length % 2 ? "\0" : "") : t + "\0");
};
const T = (id) => "Videocopilot Twitch-" + String(id).padStart(4, "0");
const F = (id) => "XJFX Flinch-" + String(id).padStart(4, "0");
// Order of the parameters in Twitch's panel.
const TWITCH = [0, 2, 1, 64, 7, 4, 5, 6, 8, 9, 65, 66, 10, 11, 15, 13, 16, 63, 67, 12, 33, 34, 35, 39, 40, 59, 41, 36,
                37, 38, 60, 42, 43, 17, 18, 19, 3, 20, 21, 22, 23, 24, 25, 68, 26, 27, 28, 29, 30, 78, 79, 82, 31, 32,
                44, 45, 46, 49, 61, 62, 77, 14, 50, 51, 52, 56, 54, 55, 53, 57, 58];

// Flags of a popup, without and with keyframes.
const STATIC = "\xdb\x99\0\x01\0\x01\0\0\0\x01\0\x04" + "x".repeat(47) + "\x04\x04" + "\0".repeat(63);
const KEYED = "\xdb\x99\0\x01\0\0\0\0\0\x01\0\x04" + "x".repeat(47) + "\x04\x04" + "\0".repeat(7) + "\x01" + "\0".repeat(55);

// `values`: {twitch id: number | {keys: [numbers]} | {value, expr}}. Other parameters hold 1000 + id.
function twitchPreset({modern = false, name = "Twitch", title = "Twitch", values = {}, extra = [], tail = ""} = {}) {
    const defs = [chunk("parn", u32(TWITCH.length + extra.length))], streams = [chunk("tdsb", u32(1)), text("tdsn", name, modern)];
    for (const id of TWITCH.concat(extra)) {
        const v = values[id] === undefined ? 1000 + id : values[id];
        defs.push(mn(T(id)), chunk("pard", String.fromCharCode(id).repeat(148)));
        if (id === 15) defs.push(text("pdnm", "Mirror| Tile| Ignore| Expand", modern));
        const keyed = v.keys !== undefined;
        const kids = [chunk("tdsb", u32(1)), text("tdsn", "P" + id, modern),
                      chunk("tdb4", keyed ? KEYED : STATIC)];
        if (keyed) kids.push(list("list", [chunk("lhd3", "\0\xd0\x0b\xee" + "head" + u32(v.keys.length) + u32(1) + u32(48) + "\0".repeat(32)),
                                           chunk("ldat", v.keys.map((k, i) => u32(i) + "\x01\x01\0\0" + f64(k) + "k".repeat(32)).join(""))]));
        else kids.push(chunk("cdat", f64(v.value === undefined ? v : v.value) + "\0".repeat(32)));
        if (v.expr) kids.push(modern ? chunk("Utf8", Buffer.from(v.expr, "utf8").toString("latin1")) : chunk("expr", v.expr + "\0"));
        streams.push(mn(T(id)), list("tdbs", kids));
    }
    streams.push(mn("ADBE Group End"));
    const fnam = modern ? text("fnam", title, true) : chunk("fnam", title.padEnd(48, "\0"));
    return preset([effectPath("Videocopilot Twitch"), text("tdsn", name, modern),
                   list("sspc", [fnam, list("parT", defs), list("tdgp", streams)])], tail);
}
const effectPath = (match) => list("tdsp", [chunk("tdot", u32(0)), list("tdsi", [mn("ADBE Effect Parade")]), list("tdsi", [mn(match)])]);
const slider = (expr, modern) => [effectPath("ADBE Slider Control"), text("tdsn", "Speed ctrl", modern),
    list("sspc", [chunk("fnam", "Slider Control".padEnd(48, "\0")), list("parT", [chunk("parn", u32(1)), mn("ADBE Slider Control-0001"), chunk("pard", "s".repeat(148))]),
                  list("tdgp", [mn("ADBE Slider Control-0001"), list("tdbs", [chunk("tdb4", "y".repeat(124)), chunk("cdat", f64(15).padEnd(40, "\0")),
                                modern ? chunk("Utf8", expr) : chunk("expr", expr + "\0")])])])];
function preset(kids, tail = "") {
    return write([{id: "RIFX", list: "FaFX", kids: [chunk("head", "\0\0\0\x03".repeat(4)), list("besc", [chunk("beso", "b".repeat(50))].concat(kids))]}]) + tail;
}

// ----- Reading presets -----
const cstr = (s) => s.split("\0")[0];
const getText = (c) => c.data.startsWith("Utf8")
    ? Buffer.from(c.data.substr(8, c.data.charCodeAt(7)), "latin1").toString("utf8") : cstr(c.data);
function effects(bytes) {
    const besc = parse(bytes, 0, 8 + parseInt(Buffer.from(bytes.substr(4, 4), "latin1").toString("hex"), 16))[0].kids[1];
    return besc.kids.filter((c) => c.list === "sspc").map((sspc) => {
        const get = (l) => sspc.kids.find((c) => c.list === l).kids, values = {}, defs = [];
        const v = get("tdgp");
        for (let i = 0; i < v.length; i++) if (v[i].id === "tdmn" && v[i + 1]) values[cstr(v[i].data)] = v[i + 1].kids;
        for (const c of get("parT")) if (c.id === "tdmn") defs.push(cstr(c.data));
        return {fnam: getText(sspc.kids[0]), name: v.find((c) => c.id === "tdsn"), values, defs, parn: get("parT")[0].data, parT: get("parT")};
    });
}
const number = (kids) => Buffer.from(kids.find((c) => c.id === "cdat").data.substr(0, 8), "latin1").readDoubleBE();
const expression = (kids) => { const c = kids.find((k) => k.id === "expr" || k.id === "Utf8"); return c && cstr(c.data); };

// ----- Tests -----
// The order and IDs of the plugin itself (Flinch.h).
const header = fs.readFileSync(path.join(root, "plugin", "Flinch.h"), "utf8");
const flinchIds = [...header.matchAll(/X\((P_\w+), (\d+)\)/g)].map((m) => ({name: m[1], id: Number(m[2])}));
// What Twitch does not have; After Effects gives these their default value.
const onlyFlinch = ["P_RENDER_USING", "P_LENS_LOOK", "P_CONVERT_PRESETS", "P_REPORT_BUG"];
const order = flinchIds.filter((p) => !onlyFlinch.includes(p.name)).map((p) => p.id);
check(flinchIds.length === 76, "Flinch.h has the expected number of parameters");
check(params.map((p) => p[1]).join() === order.join(), "the table follows the order of Flinch.h");
check(params.filter((p) => p[0] !== null).map((p) => p[0]).sort().join() === TWITCH.slice().sort().join(), "every Twitch parameter is in the table");

for (const modern of [false, true]) {
    const kind = modern ? " (new files)" : " (old files)";
    const src = twitchPreset({modern, values: {15: 2, 2: {keys: [100, 0]}}, tail: "<?xpacket?>"});
    const r = convert(src), [e] = effects(r.data);
    check(r.effects === 1 && r.warnings.length === 0, "one effect and no warnings" + kind);
    check(r.data.endsWith("<?xpacket?>"), "the metadata after the preset stays" + kind);
    check(e.fnam === "Flinch" && getText(e.name) === "Flinch", "the effect is called Flinch" + kind);
    check(e.defs.join() === order.map(F).join(), "definitions in Flinch's order" + kind);
    check(Object.keys(e.values).join() === order.map(F).join(), "values in Flinch's order" + kind);
    check(e.parn === u32(order.length), "the parameter count is right" + kind);
    check(number(e.values[F(18)]) === 2, "Style is OG Twitch" + kind);
    check(getText(e.values[F(18)].find((c) => c.id === "tdsn")) === "Style", "Style has its name" + kind);
    for (const [t, f] of params) {
        if (t === null || t === 15 || t === 2) continue;
        check(number(e.values[F(f)]) === 1000 + t, "value of parameter " + t + kind);
    }
    check(number(e.values[F(14)]) === 2, "Border keeps Tile" + kind);
    const before = effects(src)[0].values[T(2)], after = e.values[F(1)];
    check(JSON.stringify(before) === JSON.stringify(after), "keyframes stay as they are" + kind);

    // Expand is 4 in Twitch and 5 in Flinch, also in keyframes.
    check(number(effects(convert(twitchPreset({modern, values: {15: 4}})).data)[0].values[F(14)]) === 5, "Expand" + kind);
    const keys = effects(convert(twitchPreset({modern, values: {15: {keys: [1, 4, 3, 4]}}})).data)[0].values[F(14)];
    const ldat = Buffer.from(keys.find((c) => c.list === "list").kids[1].data, "latin1");
    check([0, 1, 2, 3].map((k) => ldat.readDoubleBE(k * 48 + 8)).join() === "1,5,3,5", "Expand in keyframes" + kind);
    const style = effects(convert(twitchPreset({modern, values: {15: {keys: [1, 4]}}})).data)[0].values[F(18)];
    check(number(style) === 2 && style.find((c) => c.id === "tdb4").data === STATIC,
          "Style is static when Border has keyframes" + kind);

    // Expressions keep pointing at the same parameters.
    const cases = [
        ['effect("Twitch")("speed") * 2', 'effect("Flinch")("Speed") * 2'],
        ["effect('Twitch')('Blur Amount')", "effect('Flinch')('Blur Amount')"],
        ['effect("Twitch")(2)', 'effect("Flinch")("' + F(2) + '")'],
        ['effect("Twitch")("' + T(34) + '")', 'effect("Flinch")("' + F(22) + '")'],
        ['effect("Speed ctrl")("Slider") + wiggle(2, 5)', 'effect("Speed ctrl")("Slider") + wiggle(2, 5)'],
        ['var t = "speed"; value', 'var t = "speed"; value'],
        ['a = effect ( "Twitch 2" ).param( "speed" ) + effect("Twitch").enabled', 'a = effect ( "Flinch 2" ).param( "Speed" ) + effect("Flinch").enabled'],
        ['thisLayer.effect("Twitch")("Seed") + effect("Twitch")(1)', 'thisLayer.effect("Flinch")("Seed") + effect("Flinch")("' + F(1) + '")'],
        ['effect("Twitch', 'effect("Twitch'],
    ];
    for (const [from, to] of cases)
        check(expression(effects(convert(twitchPreset({modern, values: {34: {value: 5, expr: from}}})).data)[0].values[F(22)]) === to,
              from + kind);

    // Names given by the user stay, also in expressions.
    const own = effects(convert(twitchPreset({modern, name: "Glitch \u00f1", values: {34: {value: 5, expr: 'effect("Other")(1)'}}})).data)[0];
    check(getText(own.name) === (modern ? "Glitch \u00f1" : Buffer.from("Glitch \u00f1").toString("latin1")), "the user's name stays" + kind);
    check(expression(own.values[F(22)]) === 'effect("Other")(1)', "other expressions stay" + kind);
    check(getText(effects(convert(twitchPreset({modern, name: "Twitch 2"})).data)[0].name) === "Flinch 2", "Twitch 2" + kind);

    // Some versions call themselves "Twitch MFR"; "-_0_/-" stands for the effect's own name.
    const mfr = effects(convert(twitchPreset({modern, title: "Twitch MFR", name: "-_0_/-",
                                              values: {34: {value: 5, expr: 'effect("Twitch MFR")("speed") + effect("Twitch MFR 2")(1)'}}})).data)[0];
    check(mfr.fnam === "Flinch" && getText(mfr.name) === "-_0_/-", "Twitch MFR" + kind);
    check(expression(mfr.values[F(22)]) === 'effect("Flinch")("Speed") + effect("Flinch 2")("' + F(1) + '")', "Twitch MFR in expressions" + kind);

    // Other effects of the preset are untouched, except for expressions that read Twitch.
    const one = parse(src, 0, src.length - 11)[0];
    one.kids[1].kids.push(...slider('effect("Twitch")("speed")', modern));
    const both = effects(convert(write([one])).data);
    check(both.length === 2 && both[1].fnam === "Slider Control", "the other effect stays" + kind);
    check(both[1].defs.join() === "ADBE Slider Control-0001" && number(both[1].values["ADBE Slider Control-0001"]) === 15, "its values stay" + kind);
    check(expression(both[1].values["ADBE Slider Control-0001"]) === 'effect("Flinch")("Speed")', "its expression follows" + kind);
}

const unknown = convert(twitchPreset({extra: [99]}));
check(unknown.warnings.length === 1 && /99/.test(unknown.warnings[0]), "warns about parameters it does not know");
check(convert(twitchPreset({values: {15: {value: 1, expr: "4"}}})).warnings.length === 1, "warns about an expression on Border");
check(convert(twitchPreset({values: {34: {value: 1, expr: "effect(1)(2)"}}})).warnings.length === 1, "warns about effects picked by number");
check(convert(preset(slider("time", false))) === null, "presets without Twitch are left out");
for (const bad of ["Videocopilot Twitch", twitchPreset().substr(0, 5000)]) {
    let threw = false;
    try { convert(bad); } catch (e) { threw = true; }
    check(threw, "refuses damaged files");
}

// ----- Reading and writing the files -----
// The File and Folder of After Effects, on a disk in memory. As in ExtendScript, `name` is URI-encoded
// and a path given as text has its %XX decoded. `shown` gives displayName, the name for people to
// read: macOS may leave out the extension, and some versions of Adobe's apps return "" there.
function runOnDisk(disk, shown, app) {
    const decode = (t) => t.replace(/(%[0-9A-F]{2})+/gi, (m) => { try { return decodeURIComponent(m); } catch (e) { return m; } });
    const folders = () => Object.keys(disk).filter((k) => disk[k] === null);
    class Item {
        constructor(at) { this.path = decode(at); }
        get base() { return this.path.split("/").pop(); }
        get name() { return encodeURIComponent(this.base); }
        get displayName() { return shown(this.base); }
        get fsName() { return this.path; }
        get absoluteURI() { return this.path.split("/").map(encodeURIComponent).join("/"); }
        get parent() { return this.path.lastIndexOf("/") > 0 ? new Folder(encodeURI(this.path.substr(0, this.path.lastIndexOf("/")))) : null; }
        get exists() { return this.path in disk; }
        static decode(t) { return decodeURIComponent(t); }
        static encode(t) { return encodeURIComponent(t); }
    }
    class File extends Item {
        open(mode) { if (mode === "w") disk[this.path] = ""; return this.exists && folders().includes(this.parent.path); }
        read() { return disk[this.path]; }
        write(data) { disk[this.path] += data; return true; }
        close() { return true; }
    }
    class Folder extends Item {
        create() { disk[this.path] = null; return true; }
        getFiles() {
            return Object.keys(disk).filter((k) => k.substr(0, k.lastIndexOf("/")) === this.path && k !== this.path)
                .map((k) => new (disk[k] === null ? Folder : File)(k.split("/").map(encodeURIComponent).join("/")));
        }
    }
    let tools = null;
    vm.runInNewContext(fs.readFileSync(path.join(root, "scripts", "Convert Twitch Presets.jsx"), "utf8"),
                       {escape, unescape, File, Folder, app: Object.assign({version: "26.5"}, app), $: {global: {FLINCH_PRESETS_TEST: (t) => { tools = t; }}}});
    return {tools, File, Folder};
}
for (const [kind, shown] of [["", (n) => n], [" (hidden extensions)", (n) => n.replace(/\.[^.]+$/, "")], [" (no visible names)", () => ""]]) {
    const src = twitchPreset(), names = ["My Twitch.ffx", "Glitch \u00f1 #1.FFX", "50% off.ffx", "a%20b.ffx"];
    const disk = {"/in": null, "/in/Sub \u00e9": null, "/in/notes.txt": "Videocopilot Twitch", "/out": null};
    for (const n of names) disk["/in/" + n] = disk["/in/Sub \u00e9/" + n] = src;
    const {tools, File, Folder} = runOnDisk(disk, shown), expected = convert(src).data;
    const found = tools.presetsIn(new Folder("/in"), [], []);
    check(found.length === names.length * 2, "finds the presets of a folder" + kind);
    const r = tools.run(found, new Folder("/out/Flinch"));
    check(r.converted === found.length && r.problems.length === 0, "converts the presets of a folder" + kind);
    for (const n of names) {
        const to = n.replace(/\.FFX$/, ".ffx");
        check(disk["/out/Flinch/" + to] === expected && disk["/out/Flinch/Sub \u00e9/" + to] === expected, n + " keeps its name" + kind);
        check(disk["/in/" + n] === src, "the original stays as it is" + kind);
    }
    check(tools.run(found, new Folder("/out/Flinch")).same === found.length, "a second time writes nothing" + kind);
    tools.run([{file: new File("/in/My Twitch.ffx"), path: []}], new Folder("/out/One"));
    check(disk["/out/One/My Twitch.ffx"] === expected, "a single file keeps its name" + kind);
}

// ----- Applying the converted preset where the button was pressed -----
// Just enough of After Effects: a preset goes to every selected layer, in place of the selected effect.
function fakeProject() {
    const log = [], comp = {id: 7, time: 0};
    const layer = (name, effects) => {
        const l = {name, locked: false, selected: false};
        const list = effects.map((e) => ({name: e, matchName: e.startsWith("Fill") ? "ADBE Fill" : "XJFX Flinch", selected: false, preset: null}));
        const parade = {get numProperties() { return list.length; }, property: (i) => list[i - 1]};
        l.list = list;
        l.property = () => parade;
        l.applyPreset = (file) => {
            for (const to of comp.all.filter((x) => x.selected)) {
                const at = to.list.findIndex((e) => e.selected), made = {name: "Flinch", matchName: "XJFX Flinch", selected: true, preset: file.path};
                if (at < 0) to.list.push(made);
                else to.list[at] = made;
            }
            log.push("apply");
        };
        // After Effects clears the selected effects of a layer that is no longer selected.
        let on = false;
        Object.defineProperty(l, "selected", {get: () => on, set: (v) => { on = v; if (!v) list.forEach((e) => { e.selected = false; }); }});
        return l;
    };
    comp.all = [layer("A", ["Flinch", "Fill", "Flinch 2"]), layer("B", ["Flinch"])];
    comp.layer = (i) => comp.all[i - 1];
    Object.defineProperty(comp, "numLayers", {get: () => comp.all.length});
    const items = [{id: 3}, comp];
    const app = {project: {get numItems() { return items.length; }, item: (i) => items[i - 1]},
                 beginUndoGroup: (n) => log.push("begin " + n), endUndoGroup: () => log.push("end")};
    return {app, comp, log};
}
{
    const src = twitchPreset(), linked = twitchPreset({values: {34: {value: 5, expr: 'effect("Twitch")("speed")'}}});
    const disk = {"/in": null, "/in/My Twitch.ffx": src, "/in/Linked.ffx": linked, "/in/Other.ffx": preset(slider("time", false)), "/out": null};
    const open = (project) => runOnDisk(disk, (n) => n, project.app);
    const made = (t, name) => t.tools.run([{file: new t.File("/in/" + name), path: []}], new t.Folder("/out"));

    let p = fakeProject(), t = open(p), r = made(t, "My Twitch.ffx");
    check(r.last && r.last.file.path === "/out/My Twitch.ffx", "says which file it wrote");
    check(made(t, "My Twitch.ffx").last.file.path === "/out/My Twitch.ffx", "also when it was converted before");
    check(made(t, "Other.ffx").last === null, "nothing to apply without Twitch");

    p.comp.all.forEach((l) => { l.selected = true; });
    p.comp.all[0].list[2].name = "Shake";
    t.tools.applyTo(t.tools.findCaller({comp: 7, layer: 1, effect: 3}), r.last);
    check(p.comp.all[0].list.map((e) => e.preset).join() === ",,/out/My Twitch.ffx", "replaces the effect of the button");
    check(p.comp.all[1].list.length === 1 && p.comp.all[1].list[0].preset === null, "other selected layers are left alone");
    check(p.comp.all[0].list[2].name === "Shake", "the effect keeps its name");
    check(p.log.join() === "begin Apply Flinch Preset,apply,end", "a single undo");

    p = fakeProject(); t = open(p);
    p.comp.all[0].list[0].name = "Shake";
    t.tools.applyTo(t.tools.findCaller({comp: 7, layer: 1, effect: 1}), made(t, "Linked.ffx").last);
    check(p.comp.all[0].list[0].name === "Flinch", "takes the preset's name when its expressions use it");

    p = fakeProject(); t = open(p); r = made(t, "My Twitch.ffx");
    p.comp.all[0].applyPreset = () => { throw new Error("no"); };
    let threw = false;
    try { t.tools.applyTo(t.tools.findCaller({comp: 7, layer: 1, effect: 1}), r.last); } catch (e) { threw = true; }
    check(threw && p.log.join() === "begin Apply Flinch Preset,end", "closes the undo group after an error");

    for (const [why, at] of [["no caller", undefined], ["another comp", {comp: 9, layer: 1, effect: 1}], ["no such layer", {comp: 7, layer: 5, effect: 1}],
                             ["not Flinch", {comp: 7, layer: 1, effect: 2}], ["no such effect", {comp: 7, layer: 1, effect: 9}]])
        check(t.tools.findCaller(at) === null, "does not offer to apply: " + why);
    p.comp.all[1].locked = true;
    check(t.tools.findCaller({comp: 7, layer: 2, effect: 1}) === null, "does not offer to apply: locked layer");
}

console.log(failures ? failures + " failures" : "all preset tests passed");
process.exit(failures ? 1 : 0);
