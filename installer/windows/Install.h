// Install.h — what the Windows setup does to the disk, without any window.
//
// Everything takes the folders to work on, so tests can use made-up ones.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace flinch::setup {

namespace fs = std::filesystem;

constexpr int kOldestYear = 2022;  // the first After Effects with multi-frame rendering

struct Payload {
    const void* data = nullptr;
    size_t size = 0;
};

enum class State {
    Absent,
    Current,  // the same file this setup carries
    Other,    // another build of Flinch
};

// An After Effects on this computer.
struct Host {
    std::wstring label;  // "2026", "Beta"
    fs::path exe;        // …\Support Files\AfterFX.exe
    fs::path plugins;    // …\Support Files\Plug-ins
    State state = State::Absent;

    fs::path target() const { return plugins / L"Flinch" / L"Flinch.aex"; }
};

struct Places {
    fs::path adobe;                    // Program Files\Adobe
    std::vector<fs::path> support;     // more "Support Files" folders, from the registry
    std::vector<fs::path> common;      // plug-in folders that several Adobe programs read
};

struct Hosts {
    std::vector<Host> usable;          // oldest first
    std::vector<std::wstring> too_old;
};

// `error` is a Windows error code; 0 is success.
struct Result {
    uint32_t error = 0;
    fs::path path;
    bool ok() const { return error == 0; }
};

Places system_places();
Hosts find_hosts(const Places& places, const Payload& payload);

// Copies the plugin into a host. Other copies in its Plug-ins folder go away, because After
// Effects would load them too.
Result install(const Host& host, const Payload& payload);
Result uninstall(const Host& host);
// Copies in the folders that several programs read, once every host has its own.
Result remove_common(const Places& places);

bool same_folder(const fs::path& a, const fs::path& b);
// Programs that have the plugin loaded: full paths of the running After Effects.
std::vector<fs::path> running_hosts();
bool is_running(const Host& host, const std::vector<fs::path>& running);

// What went wrong and how to fix it.
std::wstring explain(const Result& result);

// The entry in Settings > Apps, and the copy of the setup it runs.
Result register_uninstaller(const std::wstring& version);
Result unregister_uninstaller();

}  // namespace flinch::setup
