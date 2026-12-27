// Support.cpp — the About box, "Found a Bug?" and "Convert Twitch Presets...".
//
// Windows and dialogs are small scripts that After Effects runs for us (ScriptUI), so they look
// and behave the same on Windows and macOS.
#include "Support.h"

#include <cstring>

#include "convert_presets_script.h"  // generated from scripts/Convert Twitch Presets.jsx

namespace flinch::support {
namespace {

// The ID After Effects asks for in these calls, or 0.
AEGP_PluginID plugin_id_for(AEGP_SuiteHandler& suites) {
    static AEGP_PluginID id = 0;
    if (!id && suites.UtilitySuite6()->AEGP_RegisterWithAEGP(nullptr, FLINCH_NAME, &id)) id = 0;
    return id;
}

// Runs a script and returns the text of its last value.
bool run_script(PF_InData* in_data, const std::string& script, std::string& result) {
    try {
        AEGP_SuiteHandler suites(in_data->pica_basicP);
        const AEGP_PluginID plugin_id = plugin_id_for(suites);
        if (!plugin_id) return false;
        AEGP_MemHandle value = nullptr, error = nullptr;
        const A_Err err = suites.UtilitySuite6()->AEGP_ExecuteScript(plugin_id, script.c_str(), FALSE, &value, &error);
        auto take = [&](AEGP_MemHandle h) {
            std::string text;
            void* data = nullptr;
            if (h && !suites.MemorySuite1()->AEGP_LockMemHandle(h, &data)) {
                if (data) text = static_cast<const char*>(data);
                suites.MemorySuite1()->AEGP_UnlockMemHandle(h);
            }
            if (h) suites.MemorySuite1()->AEGP_FreeMemHandle(h);
            return text;
        };
        result = take(value);
        return take(error).empty() && !err;
    } catch (...) {
        return false;
    }
}

// Where this effect is, as the converter wants it: "{comp: 1, layer: 2, effect: 3}", or "null".
// Scripts count layers and effects from 1.
std::string caller(PF_InData* in_data) {
    A_long comp_id = 0, layer_index = 0, effect_index = 0;
    bool found = false;
    AEGP_EffectRefH effect = nullptr;
    AEGP_StreamRefH param = nullptr, group = nullptr;
    try {
        AEGP_SuiteHandler suites(in_data->pica_basicP);
        const AEGP_PluginID id = plugin_id_for(suites);
        AEGP_LayerH layer = nullptr;
        AEGP_CompH comp = nullptr;
        AEGP_ItemH item = nullptr;
        // The group that holds the parameters is the effect.
        found = id && !suites.PFInterfaceSuite1()->AEGP_GetEffectLayer(in_data->effect_ref, &layer) && layer &&
                !suites.LayerSuite5()->AEGP_GetLayerIndex(layer, &layer_index) &&
                !suites.LayerSuite5()->AEGP_GetLayerParentComp(layer, &comp) && comp &&
                !suites.CompSuite4()->AEGP_GetItemFromComp(comp, &item) && item &&
                !suites.ItemSuite8()->AEGP_GetItemID(item, &comp_id) &&
                !suites.PFInterfaceSuite1()->AEGP_GetNewEffectForEffect(id, in_data->effect_ref, &effect) && effect &&
                !suites.StreamSuite4()->AEGP_GetNewEffectStreamByIndex(id, effect, 1, &param) && param &&
                !suites.DynamicStreamSuite4()->AEGP_GetNewParentStreamRef(id, param, &group) && group &&
                !suites.DynamicStreamSuite4()->AEGP_GetStreamIndexInParent(group, &effect_index);
        if (group) suites.StreamSuite4()->AEGP_DisposeStream(group);
        if (param) suites.StreamSuite4()->AEGP_DisposeStream(param);
        if (effect) suites.EffectSuite3()->AEGP_DisposeEffect(effect);
    } catch (...) {
        return "null";  // an After Effects without one of these suites: the converter works without it
    }
    if (!found) return "null";
    return "{comp: " + std::to_string(comp_id) + ", layer: " + std::to_string(layer_index + 1) +
           ", effect: " + std::to_string(effect_index + 1) + "}";
}

// `text` as a string literal of a script.
std::string quoted(const std::string& text) {
    std::string out = "\"";
    for (char c : text) {
        if (c == '"' || c == '\\') out += '\\';
        out += static_cast<unsigned char>(c) < 32 ? ' ' : c;
    }
    return out + "\"";
}

std::string url_encoded(const std::string& text) {
    static const char kHex[] = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : text) {
        if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || std::strchr("-_.~", c)) {
            out += char(c);
        } else {
            out += '%';
            out += kHex[c >> 4];
            out += kHex[c & 15];
        }
    }
    return out;
}

}  // namespace

bool show_about(PF_InData* in_data, const Report& report) {
    const std::string script =
        "(function () {\n"
        "    var w = new Window('dialog', 'About Flinch');\n"
        "    w.alignChildren = 'left';\n"
        "    var lines = [" + quoted("Flinch " + report.version + " by " FLINCH_AUTHOR) + ",\n"
        "                 'Random jolts for your layers.', ' ',\n"
        "                 " + quoted("GPU: " + report.gpu) + ", " + quoted("Last frame: " + report.last_frame) + ", ' ',\n"
        "                 " + quoted(FLINCH_REPO_URL) + "];\n"
        "    for (var i = 0; i < lines.length; i++) w.add('statictext', undefined, lines[i]);\n"
        "    var row = w.add('group');\n"
        "    row.alignment = 'right';\n"
        "    var open = row.add('button', undefined, 'Open on GitHub');\n"
        "    row.add('button', undefined, 'OK', {name: 'ok'});\n"
        "    open.onClick = function () { w.close(3); };\n"
        "    return w.show();\n"
        "})();";
    std::string choice;
    if (!run_script(in_data, script, choice)) return false;
    if (choice == "3") open_url(FLINCH_REPO_URL);
    return true;
}

void report_bug(PF_InData* in_data, const Report& report) {
    std::string app, os;
    run_script(in_data, "app.version", app);
    run_script(in_data, "$.os", os);
    // The names are the ids of the fields in .github/ISSUE_TEMPLATE/bug_report.yml.
    open_url(FLINCH_REPO_URL "/issues/new?template=bug_report.yml&version=" + url_encoded(report.version) +
             "&after-effects=" + url_encoded(app) + "&system=" + url_encoded(os) +
             "&gpu=" + url_encoded(report.gpu + " (last frame: " + report.last_frame + ")"));
}

bool convert_presets(PF_InData* in_data) {
    std::string ignored;
    return run_script(in_data, "$.global.FLINCH_CALLER = " + caller(in_data) + ";\n" + kConvertPresetsScript, ignored);
}

}  // namespace flinch::support
