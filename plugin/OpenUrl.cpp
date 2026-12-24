// OpenUrl.cpp — kept apart from the After Effects headers, which clash with the system's.
#include <string>

#ifdef _WIN32
    #include <windows.h>
    #include <shellapi.h>
#else
    #include <CoreServices/CoreServices.h>
#endif

namespace flinch::support {

void open_url(const std::string& url) {
#ifdef _WIN32
    ShellExecuteA(nullptr, "open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
#else
    CFURLRef address = CFURLCreateWithBytes(nullptr, reinterpret_cast<const UInt8*>(url.data()), CFIndex(url.size()),
                                            kCFStringEncodingUTF8, nullptr);
    if (!address) return;
    LSOpenCFURLRef(address, nullptr);
    CFRelease(address);
#endif
}

}  // namespace flinch::support
