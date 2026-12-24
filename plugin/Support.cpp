// Support.cpp — the About box, "Found a Bug?" and "Convert Twitch Presets...".
//
// Windows and dialogs are small scripts that After Effects runs for us (ScriptUI), so they look
// and behave the same on Windows and macOS.
#include "Support.h"

#include <cstring>

#include "convert_presets_script.h"  // generated from scripts/Convert Twitch Presets.jsx

namespace flinch::support {
namespace {

// Runs a script and returns the text of its last value.
bool run_script(PF_InData* in_data, const std::string& script, std::string& result) {
    static AEGP_PluginID plugin_id = 0;
    try {
        AEGP_SuiteHandler suites(in_data->pica_basicP);
        if (!plugin_id && suites.UtilitySuite6()->AEGP_RegisterWithAEGP(nullptr, FLINCH_NAME, &plugin_id)) return false;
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
    return run_script(in_data, kConvertPresetsScript, ignored);
}

}  // namespace flinch::support
