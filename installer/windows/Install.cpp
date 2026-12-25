#include "Install.h"

#include <windows.h>
#include <shlobj.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cstring>
#include <cwctype>
#include <fstream>

namespace flinch::setup {

namespace {

constexpr wchar_t kPlugin[] = L"Flinch.aex";
constexpr wchar_t kUninstallKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\Flinch";
constexpr wchar_t kSetupName[] = L"Flinch-Setup.exe";

bool same_text(const std::wstring& a, const std::wstring& b) {
    return CompareStringOrdinal(a.c_str(), int(a.size()), b.c_str(), int(b.size()), TRUE) == CSTR_EQUAL;
}

bool starts_with(const std::wstring& text, const std::wstring& prefix) {
    return text.size() >= prefix.size() && same_text(text.substr(0, prefix.size()), prefix);
}

// The program inside a "Support Files" folder; the beta has its own name.
fs::path program_in(const fs::path& support) {
    std::error_code ec;
    for (const wchar_t* name : {L"AfterFX.exe", L"AfterFX (Beta).exe"})
        if (fs::is_regular_file(support / name, ec)) return support / name;
    return {};
}

// "…\Adobe After Effects (Beta)\Support Files" → "Beta".
std::wstring label_of(const fs::path& support) {
    std::wstring name = support.parent_path().filename().wstring();
    const std::wstring prefix = L"Adobe After Effects ";
    if (starts_with(name, prefix)) name = name.substr(prefix.size());
    if (name.size() > 2 && name.front() == L'(' && name.back() == L')') name = name.substr(1, name.size() - 2);
    return name;
}

// The year a label ends with; 0 if it does not say.
int year_of(const std::wstring& label) {
    if (label.size() < 4) return 0;
    int year = 0;
    for (size_t i = label.size() - 4; i < label.size(); ++i) {
        if (label[i] < L'0' || label[i] > L'9') return 0;
        year = year * 10 + (label[i] - L'0');
    }
    return year >= 2000 ? year : 0;
}

bool holds(const fs::path& file, const Payload& payload) {
    std::error_code ec;
    if (fs::file_size(file, ec) != payload.size || ec) return false;
    std::ifstream in(file, std::ios::binary);
    std::string bytes(payload.size, '\0');
    in.read(bytes.data(), std::streamsize(bytes.size()));
    return in.good() && std::memcmp(bytes.data(), payload.data, payload.size) == 0;
}

// Copies of the plugin under `folder`, except `keep`.
std::vector<fs::path> copies_in(const fs::path& folder, const fs::path& keep = {}) {
    std::vector<fs::path> found;
    std::error_code ec;
    fs::recursive_directory_iterator it(folder, fs::directory_options::skip_permission_denied, ec), end;
    for (; !ec && it != end; it.increment(ec)) {
        if (it.depth() >= 4) it.disable_recursion_pending();
        if (same_text(it->path().filename().wstring(), kPlugin) && !same_folder(it->path(), keep))
            found.push_back(it->path());
    }
    return found;
}

// Deletes a copy and the folder it leaves empty, never `root` itself.
Result remove_copy(const fs::path& file, const fs::path& root) {
    if (!DeleteFileW(file.c_str())) {
        const DWORD error = GetLastError();
        if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND) return {error, file};
    }
    if (!same_folder(file.parent_path(), root)) RemoveDirectoryW(file.parent_path().c_str());  // only if empty
    return {};
}

Result write_file(const fs::path& to, const Payload& payload) {
    std::error_code ec;
    fs::create_directories(to.parent_path(), ec);
    if (ec) return {uint32_t(ec.value()), to.parent_path()};
    // Written whole next to it and then swapped in, so a failure never leaves half a plugin.
    const fs::path fresh = to.wstring() + L".new";
    HANDLE file = CreateFileW(fresh.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return {GetLastError(), fresh};
    DWORD written = 0, error = 0;
    if (!WriteFile(file, payload.data, DWORD(payload.size), &written, nullptr)) error = GetLastError();
    else if (written != payload.size) error = ERROR_WRITE_FAULT;
    CloseHandle(file);
    if (!error && !MoveFileExW(fresh.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        error = GetLastError();
    if (error) {
        DeleteFileW(fresh.c_str());
        return {error, to};
    }
    return {};
}

std::wstring registry_text(HKEY key, const wchar_t* name) {
    wchar_t text[1024];
    DWORD size = sizeof text;
    if (RegGetValueW(key, nullptr, name, RRF_RT_REG_SZ, nullptr, text, &size) != ERROR_SUCCESS) return {};
    return text;
}

fs::path known_folder(const KNOWNFOLDERID& id) {
    PWSTR text = nullptr;
    fs::path path;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &text))) path = text;
    CoTaskMemFree(text);
    return path;
}

fs::path own_path() {
    wchar_t text[MAX_PATH * 4];
    return GetModuleFileNameW(nullptr, text, DWORD(std::size(text))) ? fs::path(text) : fs::path();
}

fs::path setup_folder() { return known_folder(FOLDERID_ProgramFiles) / L"Flinch"; }

}  // namespace

bool same_folder(const fs::path& a, const fs::path& b) {
    if (a.empty() || b.empty()) return a.empty() && b.empty();
    auto tidy = [](const fs::path& p) {
        std::error_code ec;
        fs::path full = fs::weakly_canonical(p, ec);
        std::wstring text = (ec ? p.lexically_normal() : full).make_preferred().wstring();
        while (text.size() > 3 && text.back() == L'\\') text.pop_back();
        return text;
    };
    return same_text(tidy(a), tidy(b));
}

Places system_places() {
    Places places;
    places.adobe = known_folder(FOLDERID_ProgramFiles) / L"Adobe";
    HKEY root = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Adobe\\After Effects", 0, KEY_READ | KEY_WOW64_64KEY, &root) == ERROR_SUCCESS) {
        wchar_t name[256];
        for (DWORD i = 0, size = 256; RegEnumKeyExW(root, i, name, &size, nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS; ++i, size = 256) {
            HKEY version = nullptr;
            if (RegOpenKeyExW(root, name, 0, KEY_READ | KEY_WOW64_64KEY, &version) != ERROR_SUCCESS) continue;
            const std::wstring support = registry_text(version, L"InstallPath"), common = registry_text(version, L"CommonPluginInstallPath");
            if (!support.empty()) places.support.push_back(support);
            if (!common.empty()) places.common.push_back(common);
            RegCloseKey(version);
        }
        RegCloseKey(root);
    }
    return places;
}

Hosts find_hosts(const Places& places, const Payload& payload) {
    std::vector<fs::path> folders;
    auto add = [&](fs::path support) {
        if (support.filename().empty()) support = support.parent_path();  // final slash
        if (program_in(support).empty()) return;
        for (const fs::path& f : folders)
            if (same_folder(f, support)) return;
        folders.push_back(support);
    };
    std::error_code ec;
    for (fs::directory_iterator it(places.adobe, ec), end; !ec && it != end; it.increment(ec))
        if (starts_with(it->path().filename().wstring(), L"Adobe After Effects ")) add(it->path() / L"Support Files");
    for (const fs::path& support : places.support) add(support);

    const bool shared = std::any_of(places.common.begin(), places.common.end(), [](const fs::path& f) { return !copies_in(f).empty(); });
    Hosts hosts;
    for (const fs::path& support : folders) {
        Host h;
        h.label = label_of(support);
        h.exe = program_in(support);
        h.plugins = support / L"Plug-ins";
        const int year = year_of(h.label);
        if (year && year < kOldestYear) {
            hosts.too_old.push_back(h.label);
            continue;
        }
        const bool strays = shared || !copies_in(h.plugins, h.target()).empty();
        if (fs::exists(h.target(), ec)) h.state = holds(h.target(), payload) && !strays ? State::Current : State::Other;
        else if (strays) h.state = State::Other;
        hosts.usable.push_back(std::move(h));
    }
    // By year; the ones that do not say it, last.
    auto older = [](const std::wstring& a, const std::wstring& b) {
        const int ya = year_of(a), yb = year_of(b);
        if (ya != yb) return ya && (!yb || ya < yb);
        return a < b;
    };
    std::sort(hosts.usable.begin(), hosts.usable.end(), [&](const Host& a, const Host& b) { return older(a.label, b.label); });
    std::sort(hosts.too_old.begin(), hosts.too_old.end(), older);
    return hosts;
}

Result install(const Host& host, const Payload& payload) {
    if (const Result r = write_file(host.target(), payload); !r.ok()) return r;
    for (const fs::path& copy : copies_in(host.plugins, host.target()))
        if (const Result r = remove_copy(copy, host.plugins); !r.ok()) return r;
    return {};
}

Result uninstall(const Host& host) {
    for (const fs::path& copy : copies_in(host.plugins))
        if (const Result r = remove_copy(copy, host.plugins); !r.ok()) return r;
    return {};
}

Result remove_common(const Places& places) {
    for (const fs::path& folder : places.common)
        for (const fs::path& copy : copies_in(folder))
            if (const Result r = remove_copy(copy, folder); !r.ok()) return r;
    return {};
}

std::vector<fs::path> running_hosts() {
    std::vector<fs::path> running;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return running;
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof entry;
    for (BOOL more = Process32FirstW(snap, &entry); more; more = Process32NextW(snap, &entry)) {
        if (!same_text(entry.szExeFile, L"AfterFX.exe") && !same_text(entry.szExeFile, L"AfterFX (Beta).exe")) continue;
        fs::path path;
        if (HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ProcessID)) {
            wchar_t text[MAX_PATH * 4];
            DWORD size = DWORD(std::size(text));
            if (QueryFullProcessImageNameW(process, 0, text, &size)) path = text;
            CloseHandle(process);
        }
        running.push_back(path);
    }
    CloseHandle(snap);
    return running;
}

bool is_running(const Host& host, const std::vector<fs::path>& running) {
    return std::any_of(running.begin(), running.end(), [&](const fs::path& p) {
        return p.empty() || same_folder(p.parent_path(), host.exe.parent_path());
    });
}

std::wstring explain(const Result& result) {
    std::error_code ec;
    switch (result.error) {
        case 0: return {};
        case ERROR_ACCESS_DENIED:
            if (!fs::exists(result.path, ec))
                return L"Windows did not allow writing to " + result.path.parent_path().wstring() + L".";
            [[fallthrough]];
        case ERROR_SHARING_VIOLATION:
        case ERROR_LOCK_VIOLATION:
        case ERROR_USER_MAPPED_FILE:
            return L"Flinch is in use. Close After Effects and Media Encoder, then try again.";
        case ERROR_DISK_FULL:
        case ERROR_HANDLE_DISK_FULL:
            return L"The disk is full. Free some space, then try again.";
        default: break;
    }
    wchar_t text[512] = L"";
    FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, result.error, 0, text, DWORD(std::size(text)), nullptr);
    std::wstring message = text;
    while (!message.empty() && std::iswspace(message.back())) message.pop_back();
    return message.empty() ? L"Windows error " + std::to_wstring(result.error) + L"." : message;
}

Result register_uninstaller(const std::wstring& version) {
    const fs::path self = own_path(), folder = setup_folder(), copy = folder / kSetupName;
    if (!same_folder(self, copy)) {
        std::error_code ec;
        fs::create_directories(folder, ec);
        if (!CopyFileW(self.c_str(), copy.c_str(), FALSE)) return {GetLastError(), copy};
    }
    HKEY key = nullptr;
    LSTATUS status = RegCreateKeyExW(HKEY_LOCAL_MACHINE, kUninstallKey, 0, nullptr, 0, KEY_WRITE | KEY_WOW64_64KEY, nullptr, &key, nullptr);
    if (status != ERROR_SUCCESS) return {uint32_t(status), copy};
    auto text = [&](const wchar_t* name, const std::wstring& value) {
        const LSTATUS s = RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()), DWORD((value.size() + 1) * sizeof(wchar_t)));
        if (status == ERROR_SUCCESS) status = s;
    };
    const std::wstring quoted = L"\"" + copy.wstring() + L"\"";
    text(L"DisplayName", L"Flinch for After Effects");
    text(L"DisplayVersion", version);
    text(L"DisplayIcon", copy.wstring());
    text(L"Publisher", FLINCH_AUTHOR_TEXT);
    text(L"URLInfoAbout", FLINCH_REPO_TEXT);
    text(L"ModifyPath", quoted);
    text(L"UninstallString", quoted + L" --uninstall");
    text(L"QuietUninstallString", quoted + L" --uninstall --silent");
    std::error_code ec;
    const DWORD kilobytes = DWORD(fs::file_size(copy, ec) / 1024), one = 1;
    RegSetValueExW(key, L"EstimatedSize", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&kilobytes), sizeof kilobytes);
    RegSetValueExW(key, L"NoRepair", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&one), sizeof one);
    RegCloseKey(key);
    return {uint32_t(status), copy};
}

Result unregister_uninstaller() {
    HKEY parent = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall", 0,
                      KEY_ALL_ACCESS | KEY_WOW64_64KEY, &parent) == ERROR_SUCCESS) {
        const LSTATUS status = RegDeleteTreeW(parent, L"Flinch");
        RegCloseKey(parent);
        if (status != ERROR_SUCCESS && status != ERROR_FILE_NOT_FOUND) return {uint32_t(status), {}};
    }
    const fs::path folder = setup_folder(), copy = folder / kSetupName;
    if (!DeleteFileW(copy.c_str()) && GetLastError() != ERROR_FILE_NOT_FOUND && GetLastError() != ERROR_PATH_NOT_FOUND) {
        // A program that is running cannot be deleted, but it can be moved out of the way.
        std::error_code ec;
        const fs::path away = fs::temp_directory_path(ec) / (L"Flinch-Setup-" + std::to_wstring(GetCurrentProcessId()) + L".old");
        if (MoveFileExW(copy.c_str(), away.c_str(), 0)) MoveFileExW(away.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
        else MoveFileExW(copy.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
    }
    RemoveDirectoryW(folder.c_str());
    return {};
}

}  // namespace flinch::setup
