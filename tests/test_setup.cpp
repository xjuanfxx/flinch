// Tests of the Windows setup on made-up After Effects folders.
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>

#include <windows.h>

#include "Install.h"

using namespace flinch::setup;

namespace {

int failures = 0;

#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            ++failures;                                                \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        }                                                              \
    } while (0)

void write(const fs::path& p, const std::string& text) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << text;
}

std::string read(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), {}};
}

const std::string kNew = "new plugin";
const Payload kPayload{kNew.data(), kNew.size()};

struct Disk {
    fs::path root = fs::temp_directory_path() / (L"flinch-setup-ñ-" + std::to_wstring(GetCurrentProcessId()));
    Places places;

    Disk() {
        fs::remove_all(root);
        places.adobe = root / L"Program Files" / L"Adobe";
        fs::create_directories(places.adobe);
    }
    ~Disk() {
        std::error_code ec;
        fs::remove_all(root, ec);
    }
    fs::path support(const wchar_t* name) const { return places.adobe / name / L"Support Files"; }
    void add(const wchar_t* name) const {
        write(support(name) / L"AfterFX.exe", "ae");
        fs::create_directories(support(name) / L"Plug-ins");
    }
    Hosts find() const { return find_hosts(places, kPayload); }
};

void finds_the_versions() {
    Disk d;
    CHECK(d.find().usable.empty());
    d.add(L"Adobe After Effects 2027");
    d.add(L"Adobe After Effects 2022");
    d.add(L"Adobe After Effects (Beta)");
    d.add(L"Adobe After Effects 2020");
    d.add(L"Adobe After Effects CC 2019");
    fs::create_directories(d.places.adobe / L"Adobe Premiere Pro 2026");
    // What an uninstalled After Effects leaves behind.
    fs::create_directories(d.support(L"Adobe After Effects 2024") / L"Plug-ins");

    const Hosts h = d.find();
    CHECK(h.usable.size() == 3);
    if (h.usable.size() == 3) {
        CHECK(h.usable[0].label == L"2022");
        CHECK(h.usable[1].label == L"2027");
        CHECK(h.usable[2].label == L"Beta");
        CHECK(h.usable[0].state == State::Absent);
        CHECK(h.usable[0].target() == d.support(L"Adobe After Effects 2022") / L"Plug-ins" / L"Flinch" / L"Flinch.aex");
    }
    CHECK((h.too_old == std::vector<std::wstring>{L"CC 2019", L"2020"}));
}

void finds_other_drives_once() {
    Disk d;
    d.add(L"Adobe After Effects 2026");
    const fs::path other = d.root / L"Other drive" / L"Adobe After Effects 2025" / L"Support Files";
    write(other / L"AfterFX.exe", "ae");
    fs::create_directories(other / L"Plug-ins");
    // The registry writes folders with a final slash, and lists programs that are gone.
    d.places.support = {fs::path(other.wstring() + L"\\"), d.support(L"ADOBE AFTER EFFECTS 2026"),
                        d.root / L"Gone" / L"Adobe After Effects 2023" / L"Support Files"};
    const Hosts h = d.find();
    CHECK(h.usable.size() == 2);
    if (h.usable.size() == 2) {
        CHECK(h.usable[0].label == L"2025");
        CHECK(h.usable[1].label == L"2026");
    }
}

void installs_updates_and_removes() {
    Disk d;
    d.add(L"Adobe After Effects 2026");
    const Host host = d.find().usable.at(0);
    const fs::path neighbour = host.plugins / L"Other" / L"Other.aex";
    write(neighbour, "someone else's");

    CHECK(install(host, kPayload).ok());
    CHECK(read(host.target()) == kNew);
    CHECK(d.find().usable.at(0).state == State::Current);

    write(host.target(), "old plugin");
    CHECK(d.find().usable.at(0).state == State::Other);
    CHECK(install(host, kPayload).ok());
    CHECK(read(host.target()) == kNew);
    // Nothing left over next to it: After Effects would list it as a broken plugin.
    CHECK(std::distance(fs::directory_iterator(host.target().parent_path()), {}) == 1);

    CHECK(uninstall(host).ok());
    CHECK(!fs::exists(host.target().parent_path()));
    CHECK(fs::exists(host.plugins));
    CHECK(read(neighbour) == "someone else's");
    CHECK(d.find().usable.at(0).state == State::Absent);
    CHECK(uninstall(host).ok());  // nothing to remove is fine
}

void leaves_a_single_copy() {
    Disk d;
    d.add(L"Adobe After Effects 2026");
    const Host host = d.find().usable.at(0);
    write(host.plugins / L"Flinch.aex", "copied by hand");
    write(host.plugins / L"My plugins" / L"flinch.AEX", "copied by hand");
    write(host.plugins / L"My plugins" / L"Another.aex", "keep");
    CHECK(d.find().usable.at(0).state == State::Other);

    CHECK(install(host, kPayload).ok());
    CHECK(read(host.target()) == kNew);
    CHECK(!fs::exists(host.plugins / L"Flinch.aex"));
    CHECK(!fs::exists(host.plugins / L"My plugins" / L"flinch.AEX"));
    CHECK(read(host.plugins / L"My plugins" / L"Another.aex") == "keep");

    // Files of the user in the folder of Flinch stay.
    write(host.plugins / L"Flinch" / L"notes.txt", "mine");
    write(host.plugins / L"Flinch.aex", "copied by hand");
    CHECK(uninstall(host).ok());
    CHECK(!fs::exists(host.target()));
    CHECK(!fs::exists(host.plugins / L"Flinch.aex"));
    CHECK(read(host.plugins / L"Flinch" / L"notes.txt") == "mine");
}

void cleans_the_common_folder() {
    Disk d;
    const fs::path common = d.root / L"Common" / L"MediaCore";
    d.places.common = {common, common, d.root / L"Not there"};
    write(common / L"Flinch" / L"Flinch.aex", "copied by hand");
    write(common / L"Other.aex", "keep");
    // After Effects loads it from there, so Flinch is installed.
    d.add(L"Adobe After Effects 2026");
    CHECK(d.find().usable.at(0).state == State::Other);
    CHECK(remove_common(d.places).ok());
    CHECK(!fs::exists(common / L"Flinch"));
    CHECK(d.find().usable.at(0).state == State::Absent);
    CHECK(read(common / L"Other.aex") == "keep");
    CHECK(remove_common(d.places).ok());
}

void a_file_in_use_is_kept() {
    Disk d;
    d.add(L"Adobe After Effects 2026");
    const Host host = d.find().usable.at(0);
    write(host.target(), "old plugin");
    HANDLE lock = CreateFileW(host.target().c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(lock != INVALID_HANDLE_VALUE);
    const Result r = install(host, kPayload);
    CHECK(!r.ok());
    CHECK(explain(r).find(L"Close After Effects") != std::wstring::npos);
    CHECK(!uninstall(host).ok());
    CloseHandle(lock);
    CHECK(read(host.target()) == "old plugin");
    CHECK(std::distance(fs::directory_iterator(host.target().parent_path()), {}) == 1);
    CHECK(install(host, kPayload).ok());
}

void knows_which_one_is_open() {
    Disk d;
    d.add(L"Adobe After Effects 2026");
    d.add(L"Adobe After Effects 2027");
    const Hosts h = d.find();
    const std::vector<fs::path> running = {d.support(L"adobe after effects 2027") / L"AFTERFX.EXE"};
    CHECK(!is_running(h.usable.at(0), running));
    CHECK(is_running(h.usable.at(1), running));
    // A program whose path Windows does not tell could be any of them.
    CHECK(is_running(h.usable.at(0), {fs::path()}));
}

}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    finds_the_versions();
    finds_other_drives_once();
    installs_updates_and_removes();
    leaves_a_single_copy();
    cleans_the_common_folder();
    a_file_in_use_is_kept();
    knows_which_one_is_open();
    std::printf(failures ? "%d failures\n" : "setup: all tests passed\n", failures);
    return failures != 0;
}
