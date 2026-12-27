// Convert Twitch Presets - turns After Effects presets (.ffx) that use Twitch into presets
// that use Flinch, with the same settings, keyframes and expressions.
//
// Flinch's panel has a button that runs it, "Convert...", and then a single preset can also be
// applied right away in place of that Flinch. It also works on its own, from After Effects'
// File > Scripts > Run Script File. The original presets are never changed: the converted ones
// are written as new files.
//
// A preset is a RIFX file: chunks of [4-byte type][4-byte size][data], nested in LISTs. Effects
// and parameters are identified by match names such as "Videocopilot Twitch-0002", where the
// number is the parameter's disk ID, so converting means renaming them, putting the parameters
// in Flinch's order and choosing the Style that behaves like Twitch.
//
// The conversion itself has no After Effects dependency; tests/test_presets.js runs it in Node.
// After Effects runs scripts in ExtendScript, an old JavaScript with bugs of its own, avoided here:
// a ? b : c ? d : e groups to the left, && and || have the same precedence, charAt() returns ""
// for a zero byte, and groups that match nothing are written as "undefined" by replace().

var FlinchPresets = (function () {
    var OLD = "Videocopilot Twitch", NEW = "XJFX Flinch";

    // [Twitch disk ID, Flinch disk ID] in the order of Flinch's panel (FLINCH_PARAMS in Flinch.h).
    var PARAMS = [
        [0, 0], [null, 18],                                                      // input, Style
        [2, 1], [1, 2],                                                          // Amount, Speed
        [66, 11], [10, 12], [11, 13], [15, 14], [13, 15], [16, 16], [63, 17], [67, 19],  // Behaviour
        [64, 3], [7, 4], [4, 5], [5, 6], [6, 7], [8, 8], [9, 9], [65, 10],       // Enable
        [12, 20],                                                                // Operator Controls
        [33, 21], [34, 22], [35, 23], [39, 24], [40, 1001], [59, 1002], [41, 25], [36, 26],
        [37, 1003], [38, 27], [60, 1004], [42, 28], [43, 29],                    // Blur
        [17, 30], [18, 31], [19, 32], [3, 33], [20, 34], [21, 35], [22, 36],     // Color
        [23, 37], [24, 38], [25, 39], [68, 40], [26, 41], [27, 42],              // Light
        [28, 43], [29, 44], [30, 45], [78, 46], [79, 47], [82, 48], [31, 49], [32, 50],  // Scale
        [44, 51], [45, 52], [46, 53], [49, 54], [61, 55], [62, 56], [77, 57], [14, 58],
        [50, 59], [51, 60],                                                      // Slide
        [52, 61], [56, 62], [54, 63], [55, 64], [53, 65], [57, 66],              // Time
        [58, 67]
    ];
    var BORDER = 15, STYLE = 18;
    var OG_TWITCH = "\x40\x00\x00\x00\x00\x00\x00\x00";                  // 2.0
    var TWITCH_EXPAND = "\x40\x10\x00\x00\x00\x00\x00\x00";                      // 4.0
    var FLINCH_EXPAND = "\x40\x14\x00\x00\x00\x00\x00\x00";                      // 5.0

    var toFlinch = {};
    for (var i = 0; i < PARAMS.length; i++)
        if (PARAMS[i][0] !== null) toFlinch[PARAMS[i][0]] = PARAMS[i][1];

    // ----- Bytes and chunks. Files are handled as strings with one character per byte. -----

    function repeat(s, n) {
        var r = "";
        while (n-- > 0) r += s;
        return r;
    }
    function u32(s, o) {
        return ((s.charCodeAt(o) << 24) | (s.charCodeAt(o + 1) << 16) | (s.charCodeAt(o + 2) << 8) |
                s.charCodeAt(o + 3)) >>> 0;
    }
    function bytes32(n) {
        return String.fromCharCode((n >>> 24) & 255, (n >>> 16) & 255, (n >>> 8) & 255, n & 255);
    }

    // A chunk is {id, data}, or {id, list, kids} for a LIST made of chunks.
    function parse(s, from, to) {
        var out = [];
        while (from < to) {
            if (from + 8 > to) throw new Error("damaged file");
            var id = s.substr(from, 4), size = u32(s, from + 4), body = from + 8;
            if (body + size > to) throw new Error("damaged file");
            var c = {id: id};
            if ((id === "LIST" || id === "RIFX") && size >= 4) {
                c.list = s.substr(body, 4);
                // Some lists hold raw data instead of chunks (text documents): keep them as they are.
                try {
                    if (c.list !== "btdk") c.kids = parse(s, body + 4, body + size);
                } catch (e) {
                    if (id === "RIFX") throw e;
                }
            }
            if (!c.kids) c.data = s.substr(body, size);
            out.push(c);
            from = body + size;
            if (size % 2) {
                c.pad = from < to ? s.substr(from, 1) : "";
                from++;
            }
        }
        return out;
    }
    function write(chunks) {
        var parts = [];
        for (var i = 0; i < chunks.length; i++) {
            var c = chunks[i], data = c.kids ? c.list + write(c.kids) : c.data;
            parts.push(c.id, bytes32(data.length), data);
            if (data.length % 2) parts.push(c.pad === undefined ? "\0" : c.pad);
        }
        return parts.join("");
    }
    function find(chunks, id, list) {
        for (var i = 0; i < chunks.length; i++)
            if (chunks[i].id === id && (list === undefined || chunks[i].list === list)) return chunks[i];
        return null;
    }

    // ----- Text -----

    function decodeUtf8(s) {
        try { return decodeURIComponent(escape(s)); } catch (e) { return s; }
    }
    function encodeUtf8(s) {
        try { return unescape(encodeURIComponent(s)); } catch (e) { return s; }
    }
    function untilZero(s) {
        var z = s.indexOf("\0");
        return z < 0 ? s : s.substr(0, z);
    }
    // Names are plain C strings, or a "Utf8" chunk inside the chunk since After Effects CC.
    function getText(c) {
        return c.data.substr(0, 4) === "Utf8" ? decodeUtf8(c.data.substr(8, u32(c.data, 4))) : untilZero(c.data);
    }
    function setText(c, text) {
        if (c.data.substr(0, 4) === "Utf8") {
            var t = encodeUtf8(text);
            c.data = "Utf8" + bytes32(t.length) + t + (t.length % 2 ? "\0" : "");
        } else {
            var fixed = c.id === "fnam" || c.id === "tdmn";
            c.data = fixed ? text + repeat("\0", c.data.length - text.length) : text + "\0";
        }
    }
    function matchName(id) {
        var n = String(id);
        return NEW + "-" + repeat("0", 4 - n.length) + n;
    }
    // Disk ID of a Twitch parameter, or -1.
    function twitchId(c) {
        var m = c.id === "tdmn" ? untilZero(c.data) : "";
        return m.substr(0, OLD.length + 1) === OLD + "-" ? parseInt(m.substr(OLD.length + 1), 10) : -1;
    }
    function isTwitch(c) {
        return c.id === "tdmn" && untilZero(c.data) === OLD;
    }
    // "Twitch" and "Twitch 2" become "Flinch" and "Flinch 2"; names given by the user stay.
    // Some versions of the plugin call themselves "Twitch MFR".
    function newName(name) {
        var number = name.replace(/^twitch( mfr)?/i, "");
        return number !== name && /^( [0-9]+)?$/.test(number) ? "Flinch" + number : name;
    }

    // ----- Effects -----

    // Splits the children of a parT or tdgp list into what comes before the first match name
    // and one entry per match name.
    function split(kids) {
        var r = {head: [], entries: []};
        for (var i = 0; i < kids.length; i++) {
            if (kids[i].id === "tdmn") r.entries.push([kids[i]]);
            else (r.entries.length ? r.entries[r.entries.length - 1] : r.head).push(kids[i]);
        }
        return r;
    }

    // Renames the entries, puts them in Flinch's order and adds the one for Style.
    function translate(list, style, report) {
        var s = split(list.kids), byId = {}, others = [], out = s.head, i, id;
        for (i = 0; i < s.entries.length; i++) {
            id = twitchId(s.entries[i][0]);
            if (id < 0) others.push(s.entries[i]);
            else if (toFlinch[id] === undefined) report.unknown[id] = true;
            else byId[id] = s.entries[i];
        }
        var count = 0;
        for (i = 0; i < PARAMS.length; i++) {
            var entry = PARAMS[i][0] === null ? style : byId[PARAMS[i][0]];
            if (!entry) continue;
            setText(entry[0], matchName(PARAMS[i][1]));
            out = out.concat(entry);
            count++;
        }
        for (i = 0; i < others.length; i++) out = out.concat(others[i]);
        list.kids = out;
        return {byId: byId, count: count};
    }

    function matchNameChunk() {
        return {id: "tdmn", data: repeat("\0", 40)};
    }
    // Definition of Style: a popup with 3 choices and OG Twitch (2) by default.
    function styleDefinition(utf8) {
        var name = "Style", choices = "Classic|OG Twitch|Modern";
        var def = repeat("\0", 15) + "\x07" + name + repeat("\0", 32 - name.length) +
                  "\0\0\0\x20\0\0\0\0\0\0\0\x02\0\x03\0\x02";
        return [matchNameChunk(), {id: "pard", data: def + repeat("\0", 148 - def.length)},
                {id: "pdnm", data: utf8 ? "Utf8" + bytes32(choices.length) + choices : choices + "\0"}];
    }
    // Value of Style: OG Twitch. `like` is the stream of another popup.
    function styleValue(like) {
        var name = {id: "tdsn", data: find(like.kids, "tdsn").data}, tdb4 = find(like.kids, "tdb4").data;
        setText(name, "Style");
        // `like` may have keyframes or an expression. After Effects rejects the whole file when
        // this chunk says so and there are none, so its flags are those of a popup at rest.
        tdb4 = tdb4.substr(0, 4) + "\0\x01\0\0\0\x01\0\x04" + tdb4.substr(12, 47) + "\x04\x04" +
               repeat("\0", tdb4.length - 61);
        return [matchNameChunk(), {id: "LIST", list: "tdbs", kids: [
            {id: "tdsb", data: "\0\0\0\x01"}, name, {id: "tdb4", data: tdb4},
            {id: "cdat", data: OG_TWITCH + repeat("\0", 32)}
        ]}];
    }

    // Flinch has one more Border option before Expand: 4 in Twitch is 5 in Flinch.
    function describeBorder(entry) {
        for (var i = 0; i < entry.length; i++) {
            if (entry[i].id === "pard") entry[i].data = entry[i].data.substr(0, 60) + "\0\x05" + entry[i].data.substr(62);
            if (entry[i].id === "pdnm") setText(entry[i], "Mirror|Tile|Transparent|Stretch Edges|Expand");
        }
    }
    function moveExpand(stream, report) {
        function fix(chunk, at) {
            if (chunk.data.substr(at, 8) === TWITCH_EXPAND)
                chunk.data = chunk.data.substr(0, at) + FLINCH_EXPAND + chunk.data.substr(at + 8);
        }
        for (var i = 0; i < stream.kids.length; i++) {
            var c = stream.kids[i];
            if (c.id === "cdat") fix(c, 0);
            if (c.id === "expr" || c.id === "Utf8")
                report.warnings.push("Border has an expression: if it returns 4 (Expand), change it to 5.");
            if (c.list === "list" && c.kids) {
                var head = find(c.kids, "lhd3"), keys = find(c.kids, "ldat");
                if (!head || !keys) continue;
                for (var k = 0, size = u32(head.data, 16); k < u32(head.data, 8); k++) fix(keys, k * size + 8);
            }
        }
    }

    function convertEffect(sspc, report) {
        var defs = find(sspc.kids, "LIST", "parT"), values = find(sspc.kids, "LIST", "tdgp");
        if (!defs || !values || !defs.kids || !values.kids) throw new Error("effect without parameters");

        var order = [], entries = split(defs.kids).entries, i;
        for (i = 0; i < entries.length; i++) {
            order.push(twitchId(entries[i][0]));
            if (order[i] === BORDER) describeBorder(entries[i]);
        }
        report.order = order;

        var fnam = find(sspc.kids, "fnam"), utf8 = !!fnam && fnam.data.substr(0, 4) === "Utf8";
        if (fnam) setText(fnam, "Flinch");

        var parn = find(defs.kids, "parn"), n = translate(defs, styleDefinition(utf8), report).count;
        if (parn) parn.data = bytes32(n);

        var border = null, all = split(values.kids).entries;
        for (i = 0; i < all.length; i++)
            if (twitchId(all[i][0]) === BORDER) border = all[i][1];
        if (!border || !border.kids) throw new Error("effect without a Border value");
        var style = styleValue(border);
        moveExpand(border, report);
        translate(values, style, report);

        var name = find(values.kids, "tdsn");
        if (name) {
            report.names[getText(name)] = newName(getText(name));
            setText(name, newName(getText(name)));
        }
        // Private data of the original plugin, if any, means nothing to Flinch.
        for (i = sspc.kids.length - 1; i >= 0; i--)
            if (sspc.kids[i].id === "sdat") sspc.kids.splice(i, 1);
        report.effects++;
    }

    function usesTwitch(sspc) {
        var defs = sspc.kids && find(sspc.kids, "LIST", "parT");
        if (!defs || !defs.kids) return false;
        for (var i = 0; i < defs.kids.length; i++)
            if (twitchId(defs.kids[i]) >= 0) return true;
        return false;
    }

    function convertEffects(kids, report) {
        var named = false;  // the last path or match name was that of a Twitch effect
        for (var i = 0; i < kids.length; i++) {
            var c = kids[i];
            if (c.list === "sspc" && usesTwitch(c)) {
                convertEffect(c, report);
            } else if (c.list === "tdsp" && c.kids) {
                named = renamePath(c.kids);
            } else if (isTwitch(c)) {
                setText(c, NEW);
            } else if (twitchId(c) >= 0 && toFlinch[twitchId(c)] !== undefined) {
                setText(c, matchName(toFlinch[twitchId(c)]));
            } else if (c.id === "tdsn" && named) {
                report.names[getText(c)] = newName(getText(c));
                setText(c, newName(getText(c)));
                named = false;
            } else if (c.kids) {
                convertEffects(c.kids, report);
            }
        }
    }
    // A path says where a saved property goes. Returns true when it ends in a Twitch effect.
    function renamePath(kids) {
        var last = false;
        for (var i = 0; i < kids.length; i++) {
            if (!kids[i].kids) continue;
            for (var j = 0; j < kids[i].kids.length; j++) {
                var c = kids[i].kids[j], id = twitchId(c);
                if (c.id !== "tdmn") continue;
                last = isTwitch(c);
                if (last) setText(c, NEW);
                else if (id >= 0 && toFlinch[id] !== undefined) setText(c, matchName(toFlinch[id]));
            }
        }
        return last;
    }

    // ----- Expressions -----

    function skipSpaces(s, i) {
        while (i < s.length && " \t\r\n".indexOf(s.substr(i, 1)) >= 0) i++;
        return i;
    }
    // Reads ("text"), ('text') or (12) at position i of an expression. Returns null when there
    // is something else, or {from, to: the argument inside the parentheses, end, quote, text}.
    function readArgument(s, i) {
        i = skipSpaces(s, i);
        if (s.substr(i, 1) !== "(") return null;
        var a = {from: skipSpaces(s, i + 1), quote: ""}, first = s.substr(a.from, 1), to = a.from;
        if (first === '"' || first === "'") {
            a.quote = first;
            to = s.indexOf(first, a.from + 1);
            if (to < 0) return null;
            a.text = s.substring(a.from + 1, to);
            to++;
        } else {
            while (to < s.length && "0123456789".indexOf(s.substr(to, 1)) >= 0) to++;
            if (to === a.from) return null;
            a.text = s.substring(a.from, to);
        }
        a.to = to;
        a.end = skipSpaces(s, to);
        if (s.substr(a.end, 1) !== ")") return null;
        a.end++;
        return a;
    }
    // New name of an effect in an expression, or null when it is not Twitch.
    function effectName(name, report) {
        if (name === OLD) return NEW;
        if (typeof report.names[name] === "string") return report.names[name];
        return newName(name) === name ? null : newName(name);
    }
    // New way to name a parameter in an expression, quoted, or null to leave it as it is.
    function parameterName(arg, report) {
        var q = arg.quote, id;
        if (!q) {
            id = toFlinch[report.order[Number(arg.text)]];
            return id === undefined ? null : '"' + matchName(id) + '"';
        }
        if (arg.text === "speed") return q + "Speed" + q;
        if (arg.text.substr(0, OLD.length + 1) !== OLD + "-") return null;
        id = toFlinch[parseInt(arg.text.substr(OLD.length + 1), 10)];
        return id === undefined ? null : q + matchName(id) + q;
    }
    // effect("Twitch")("speed") and effect("Twitch")(2) must keep pointing at the same parameter.
    function convertExpression(text, report) {
        var out = "", done = 0, at = 0, byNumber = false;
        while ((at = text.indexOf("effect", at)) >= 0) {
            at += 6;
            var effect = readArgument(text, at);
            if (!effect) continue;
            var next = skipSpaces(text, effect.end);
            if (text.substr(next, 6) === ".param") next += 6;
            var param = readArgument(text, next);
            if (!effect.quote) {
                if (param && !param.quote) byNumber = true;
                continue;
            }
            var name = effectName(effect.text, report);
            if (name === null) continue;
            out += text.substring(done, effect.from) + effect.quote + name + effect.quote;
            done = effect.to;
            var to = param ? parameterName(param, report) : null;
            if (to !== null) {
                out += text.substring(done, param.from) + to;
                done = param.to;
            }
            at = done;
        }
        if (byNumber)
            report.warnings.push("An expression picks effects by number, such as effect(1)(2): check that it still " +
                                 "points at the right parameter.");
        return out + text.substring(done);
    }
    function convertExpressions(kids, report) {
        for (var i = 0; i < kids.length; i++) {
            var c = kids[i];
            if (c.list === "tdbs" && c.kids) {
                for (var j = 0; j < c.kids.length; j++) {
                    var e = c.kids[j];
                    if (e.id === "Utf8") {
                        var before = decodeUtf8(e.data), after = convertExpression(before, report);
                        if (after !== before) e.data = encodeUtf8(after);
                    } else if (e.id === "expr") {
                        e.data = convertExpression(untilZero(e.data), report) + "\0";
                    }
                }
            } else if (c.kids) {
                convertExpressions(c.kids, report);
            }
        }
    }

    // Converts the bytes of a preset. Returns null when it does not use Twitch, or
    // {data, effects, warnings}. Throws when the file is not a preset it understands.
    function convert(bytes) {
        if (bytes.indexOf(OLD) < 0) return null;
        if (bytes.substr(0, 4) !== "RIFX" || bytes.substr(8, 4) !== "FaFX") throw new Error("not a preset");
        // What follows the RIFX chunk is metadata (XMP) and stays as it is.
        var end = 8 + u32(bytes, 4), tree = parse(bytes, 0, end), tail = bytes.substr(end);
        if (write(tree) !== bytes.substr(0, end)) throw new Error("unknown file layout");

        var report = {effects: 0, warnings: [], unknown: {}, names: {}, order: []};
        convertEffects(tree, report);
        convertExpressions(tree, report);
        for (var id in report.unknown)
            report.warnings.push("Parameter " + id + " of this version of Twitch is not in Flinch and was left out.");

        var data = write(tree);
        if (data.indexOf(OLD) >= 0) throw new Error("part of the preset could not be converted");
        var seen = {}, unique = [];
        for (var i = 0; i < report.warnings.length; i++) {
            if (!seen[report.warnings[i]]) unique.push(report.warnings[i]);
            seen[report.warnings[i]] = true;
        }
        return {data: data + tail, effects: report.effects, warnings: unique};
    }

    return {convert: convert, parse: parse, write: write, params: PARAMS};
})();

// ----- After Effects window -----

if (typeof module !== "undefined" && module.exports) {
    module.exports = FlinchPresets;
} else {
    (function () {
        var TITLE = "Convert Twitch Presets";

        function readBytes(file) {
            file.encoding = "BINARY";
            if (!file.open("r")) throw new Error("could not open the file");
            var s = file.read();
            file.close();
            return s;
        }
        function writeBytes(file, data) {
            file.encoding = "BINARY";
            if (!file.open("w") || !file.write(data) || !file.close()) throw new Error("could not write the file");
            if (readBytes(file) !== data) throw new Error("the file was not written correctly");
        }
        // The real name of a file or folder. Not displayName: that one is for people to read, so
        // macOS may leave out the extension, and some versions of Adobe's apps return "" there.
        function nameOf(item) {
            return File.decode(item.name);
        }
        // Address of something inside a folder. Encoded, because File and Folder decode any %XX.
        function inside(folder, name) {
            return folder.absoluteURI + "/" + File.encode(name);
        }
        function presetsIn(folder, path, out) {
            var items = folder.getFiles();
            for (var i = 0; i < items.length; i++) {
                if (items[i] instanceof Folder) presetsIn(items[i], path.concat([nameOf(items[i])]), out);
                else if (/\.ffx$/i.test(nameOf(items[i]))) out.push({file: items[i], path: path});
            }
            return out;
        }
        // The folder After Effects shows as "User Presets" in the Effects & Presets panel.
        function userPresets() {
            var major = parseInt(app.version, 10), year = major >= 22 ? 2000 + major : 2003 + major;
            var name = "After Effects " + (year < 2020 ? "CC " : "") + year;
            return new Folder(Folder.myDocuments.fsName + "/Adobe/" + name + "/User Presets");
        }
        function makeFolder(folder) {
            if (folder.exists) return;
            if (folder.parent && !folder.parent.exists) makeFolder(folder.parent);
            if (!folder.create()) throw new Error("could not create the folder " + folder.fsName);
        }
        // Never overwrites: an identical file is left alone and a different one gets another name.
        // Returns {file, written}.
        function save(folder, name, data) {
            makeFolder(folder);
            var base = name.replace(/\.ffx$/i, "");
            for (var n = 1; ; n++) {
                var file = new File(inside(folder, base + (n > 1 ? " " + n : "") + ".ffx"));
                if (!file.exists) {
                    writeBytes(file, data);
                    return {file: file, written: true};
                }
                if (readBytes(file) === data) return {file: file, written: false};
            }
        }

        function run(presets, target) {
            var r = {converted: 0, same: 0, skipped: 0, problems: [], last: null};
            for (var i = 0; i < presets.length; i++) {
                var p = presets[i], name = nameOf(p.file), folder = target;
                try {
                    var c = FlinchPresets.convert(readBytes(p.file));
                    if (!c) {
                        r.skipped++;
                        continue;
                    }
                    for (var d = 0; d < p.path.length; d++) folder = new Folder(inside(folder, p.path[d]));
                    var saved = save(folder, name, c.data);
                    if (saved.written) r.converted++;
                    else r.same++;
                    r.last = {file: saved.file, linked: c.data.indexOf("effect(") >= 0};
                    for (var w = 0; w < c.warnings.length; w++) r.problems.push(name + ": " + c.warnings[w]);
                } catch (e) {
                    r.problems.push(name + ": not converted (" + e.message + ").");
                }
            }
            return r;
        }

        function describe(r, target) {
            var t = [r.converted + (r.converted === 1 ? " preset converted." : " presets converted.")];
            if (r.same) t.push(r.same + " already converted before.");
            if (r.skipped) t.push(r.skipped + " without Twitch, left out.");
            if (r.converted || r.same)
                t.push("", "Saved in " + target.fsName, "",
                       "To see them, choose Refresh List in the menu of the Effects & Presets panel.");
            if (r.problems.length) t.push("", "Check these:", r.problems.join("\n"));
            return t.join("\n");
        }

        // ----- Applying the preset where the button was pressed -----

        // The plugin says which Flinch has the button: {comp: item ID, layer: index, effect: index}.
        // Returns {comp, layer, effect: index}, or null when there is nothing to replace.
        function findCaller(at) {
            if (!at) return null;
            var comp = null;
            for (var i = 1; i <= app.project.numItems && !comp; i++)
                if (app.project.item(i).id === at.comp) comp = app.project.item(i);
            if (!comp || !(at.layer >= 1 && at.layer <= comp.numLayers)) return null;
            var layer = comp.layer(at.layer), effects = layer.property("ADBE Effect Parade");
            if (layer.locked || !effects || !(at.effect >= 1 && at.effect <= effects.numProperties)) return null;
            if (effects.property(at.effect).matchName !== "XJFX Flinch") return null;
            return {comp: comp, layer: layer, effect: at.effect};
        }
        // After Effects puts a preset on every selected layer, in place of the selected effect.
        function applyTo(caller, preset) {
            app.beginUndoGroup("Apply Flinch Preset");
            try {
                var effects = caller.layer.property("ADBE Effect Parade"), name = effects.property(caller.effect).name;
                for (var i = 1; i <= caller.comp.numLayers; i++) caller.comp.layer(i).selected = false;
                caller.layer.selected = true;
                effects.property(caller.effect).selected = true;
                caller.layer.applyPreset(preset.file);
                // Expressions elsewhere may use the effect's name, so it stays, unless it is the
                // preset that has expressions using its own.
                if (!preset.linked) caller.layer.property("ADBE Effect Parade").property(caller.effect).name = name;
            } finally {
                app.endUndoGroup();
            }
        }
        // Not while the button is still being handled: that belongs to the effect being replaced.
        function applySoon(caller, preset) {
            $.global.FLINCH_APPLY = function () {
                $.global.FLINCH_APPLY = null;
                try {
                    applyTo(caller, preset);
                } catch (e) {
                    alert("The preset was converted but could not be applied (" + e.message + ").\n\nIt is in " +
                          preset.file.fsName, TITLE);
                }
            };
            app.scheduleTask("if ($.global.FLINCH_APPLY) $.global.FLINCH_APPLY();", 50, false);
        }

        function canWrite() {
            var sections = ["Main Pref Section v2", "Main Pref Section"];
            for (var i = 0; i < sections.length; i++) {
                try {
                    if (app.preferences.getPrefAsLong(sections[i], "Pref_SCRIPTING_FILE_NETWORK_SECURITY") === 1) return true;
                } catch (e) {}
            }
            return false;
        }

        function show(caller) {
            var presets = [], target = null, toApply = null;
            var w = new Window("dialog", TITLE);
            w.alignChildren = "fill";
            w.add("statictext", undefined, "Makes a Flinch copy of your Twitch presets. The originals are not changed.");

            var from = w.add("panel", undefined, "Presets");
            from.alignChildren = "fill";
            var pick = from.add("group");
            var folderButton = pick.add("button", undefined, "Choose Folder...");
            var filesButton = pick.add("button", undefined, "Choose Files...");
            var fromText = from.add("statictext", undefined, "Nothing chosen yet", {truncate: "middle"});
            fromText.preferredSize.width = 480;

            var to = w.add("panel", undefined, "Save in");
            to.alignChildren = "fill";
            var toText = to.add("statictext", undefined, "", {truncate: "middle"});
            toText.preferredSize.width = 480;
            var change = to.add("group").add("button", undefined, "Change...");

            var apply = null;
            if (caller) {
                apply = w.add("checkbox", undefined, "Apply it now, in place of this Flinch (one preset only)");
                apply.value = true;
                apply.enabled = false;
            }

            var buttons = w.add("group");
            buttons.alignment = "right";
            buttons.add("button", undefined, "Close", {name: "cancel"});
            var go = buttons.add("button", undefined, "Convert", {name: "ok"});
            go.enabled = false;

            function setTarget(folder) {
                target = folder;
                toText.text = folder.fsName;
            }
            function setPresets(list, label) {
                presets = list;
                fromText.text = label + " (" + list.length + (list.length === 1 ? " preset)" : " presets)");
                go.enabled = list.length > 0;
                if (apply) apply.enabled = list.length === 1;
            }
            setTarget(new Folder(userPresets().fsName + "/Flinch"));

            folderButton.onClick = function () {
                var f = Folder.selectDialog("Folder with Twitch presets");
                if (f) setPresets(presetsIn(f, [], []), f.fsName);
            };
            filesButton.onClick = function () {
                var windows = $.os.indexOf("Windows") >= 0;
                var filter = windows ? "After Effects presets:*.ffx" : function (f) {
                    return f instanceof Folder || /\.ffx$/i.test(f.name);
                };
                var files = File.openDialog("Twitch presets", filter, true), list = [];
                if (!files) return;
                for (var i = 0; i < files.length; i++) list.push({file: files[i], path: []});
                setPresets(list, list.length === 1 ? files[0].fsName : files[0].parent.fsName);
            };
            change.onClick = function () {
                var f = Folder.selectDialog("Where to save the Flinch presets");
                if (f) setTarget(f);
            };
            go.onClick = function () {
                var r = run(presets, target);
                if (apply && apply.enabled && apply.value && r.last) toApply = r.last;
                if (!toApply || r.problems.length) alert(describe(r, target), TITLE);
                if (toApply) w.close();
            };
            w.show();
            if (toApply) applySoon(caller, toApply);
        }

        var at = $.global.FLINCH_CALLER;
        $.global.FLINCH_CALLER = undefined;

        // Lets a test drive the conversion without the window.
        if ($.global.FLINCH_PRESETS_TEST) {
            $.global.FLINCH_PRESETS_TEST({presetsIn: presetsIn, run: run, describe: describe, userPresets: userPresets,
                                          findCaller: findCaller, applyTo: applyTo});
        } else if (!canWrite()) {
            alert("After Effects does not let scripts write files yet.\n\nTurn on \"Allow Scripts to Write Files and " +
                  "Access Network\" in Preferences > Scripting & Expressions and run this script again.", TITLE);
        } else {
            show(findCaller(at));
        }
    })();
}
