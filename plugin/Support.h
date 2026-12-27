// Support.h — what the panel's buttons and the About box do. None of it touches the render.
#pragma once

#include <string>

#include "Flinch.h"

namespace flinch::support {

// What a bug report and the About box say about this computer.
struct Report {
    std::string version;     // of Flinch
    std::string gpu;         // state of the GPU render
    std::string last_frame;  // where the last frame was rendered
};

// Shows the About box, with a button that opens the repository. False if it could not be shown.
bool show_about(PF_InData* in_data, const Report& report);

// Opens a new issue in the repository with the template filled in.
void report_bug(PF_InData* in_data, const Report& report);

// Runs "scripts/Convert Twitch Presets.jsx", which is built into the plugin, and tells it which
// effect has the button so that it can put a converted preset in its place.
bool convert_presets(PF_InData* in_data);

// Opens an address in the default browser.
void open_url(const std::string& url);

}  // namespace flinch::support
