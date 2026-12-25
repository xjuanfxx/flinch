// Preview.inl — the setup as a rehearsal: the same window over made-up versions of After
// Effects. It never touches the disk nor asks for administrator rights.
//
// FlinchSetupPreview                         the window
// FlinchSetupPreview --shot NAME FILE [SCALE]  one picture of it
// FlinchSetupPreview --film FOLDER [SCALE]     the whole installation, frame by frame
// FlinchSetupPreview --logo FOLDER [SCALE]     only its first seconds, for the Mac installer

namespace flinch::setup {
namespace {

struct Rehearsal {
    std::vector<Host> hosts;
    std::vector<std::wstring> too_old, open;
    std::wstring fails;
    DWORD delay = 0;

    void add(const wchar_t* label, State state) {
        Host h;
        h.label = label;
        h.exe = fs::path(L"C:\\Rehearsal") / label / L"AfterFX.exe";
        h.state = state;
        hosts.push_back(h);
    }
    Machine machine() const {
        const Rehearsal r = *this;
        return {[r] { return Hosts{r.hosts, r.too_old}; },
                [r] {
                    std::vector<fs::path> running;
                    for (const std::wstring& label : r.open) running.push_back(fs::path(L"C:\\Rehearsal") / label / L"AfterFX.exe");
                    return running;
                },
                [r](const Host& h, bool) {
                    Sleep(r.delay);
                    return h.label == r.fails ? Result{ERROR_SHARING_VIOLATION, h.exe} : Result{};
                },
                [r](bool, bool) { return Result{}; }, [](const std::wstring&) {}};
    }
};

// Draws frames of a scene with a clock of its own.
class Camera {
public:
    Camera(Gfx& g, const Rehearsal& r, bool uninstall, float scale) : g_(g), scene(g, r.machine(), uninstall, true) {
        const UINT w = UINT(std::lround(kW * scale)), h = UINT(std::lround(kH * scale));
        g.wic->CreateBitmap(w, h, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &bitmap_);
        const auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT,
                                                        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96 * scale, 96 * scale);
        g.d2d->CreateWicBitmapRenderTarget(bitmap_.Get(), props, &rt_);
        scene.wait_for_frames();
        scene.set_scale(scale);
    }
    void run(double time, const std::function<void()>& each = {}) {
        for (const double end = now + time; now < end; now += 1.0 / 60) {
            scene.tick(now);
            Sleep(0);  // lets the work of the scene finish: its clock does not wait
            draw();
            if (each) each();
        }
    }
    void draw() {
        rt_->BeginDraw();
        scene.paint(rt_.Get());
        rt_->EndDraw();
    }
    bool save(const std::wstring& file) {
        ComPtr<IWICStream> stream;
        ComPtr<IWICBitmapEncoder> encoder;
        ComPtr<IWICBitmapFrameEncode> frame;
        return SUCCEEDED(g_.wic->CreateStream(&stream)) && SUCCEEDED(stream->InitializeFromFilename(file.c_str(), GENERIC_WRITE)) &&
               SUCCEEDED(g_.wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) &&
               SUCCEEDED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)) && SUCCEEDED(encoder->CreateNewFrame(&frame, nullptr)) &&
               SUCCEEDED(frame->Initialize(nullptr)) && SUCCEEDED(frame->WriteSource(bitmap_.Get(), nullptr)) &&
               SUCCEEDED(frame->Commit()) && SUCCEEDED(encoder->Commit());
    }

private:
    Gfx& g_;
    ComPtr<IWICBitmap> bitmap_;
    ComPtr<ID2D1RenderTarget> rt_;

public:
    Scene scene;
    double now = 1;
};

int shot(Gfx& g, const std::wstring& name, const std::wstring& file, float scale) {
    Rehearsal r;
    if (name == L"none") r.too_old = {L"CC 2019", L"2020"};
    else if (name == L"single") r.add(L"2026", State::Absent);
    else {
        const State before = name == L"update" ? State::Other : name == L"again" || name == L"confirm" || name == L"uninstalled" ? State::Current : State::Absent;
        r.add(L"2024", State::Absent);
        r.add(L"2026", before);
        r.add(L"2027", before);
        if (name == L"many")
            for (const wchar_t* label : {L"2028", L"Beta"}) r.add(label, State::Other);
    }
    if (name == L"open") r.open = {L"2026"};
    if (name == L"failed") r.fails = L"2026";
    Camera cam(g, r, name == L"confirm" || name == L"uninstalled", scale);
    cam.run(name == L"jolt" ? 0.42 : 2.0);
    if (name == L"skip") cam.scene.press(Act::Toggle, 0, cam.now);
    if (name == L"author") cam.scene.hover(60, 442, cam.now);
    if (name == L"focus") cam.scene.key(VK_TAB, false, cam.now), cam.scene.key(VK_TAB, false, cam.now);
    if (name == L"working") cam.scene.press(Act::Install, -1, cam.now), cam.run(1.05);
    else if (name == L"done" || name == L"failed") cam.scene.press(Act::Install, -1, cam.now), cam.run(6);
    else if (name == L"uninstalled") cam.scene.press(Act::Uninstall, -1, cam.now), cam.run(6);
    else if (name != L"jolt") cam.run(1.0);
    return cam.save(file) ? 0 : 1;
}

int film(Gfx& g, const fs::path& folder, float scale, bool only_logo) {
    fs::create_directories(folder);
    Rehearsal r;
    r.add(L"2024", State::Absent);
    r.add(L"2026", State::Other);
    r.add(L"2027", State::Absent);
    Camera cam(g, r, false, scale);
    int frame = 0;
    auto each = [&] {
        wchar_t name[32];
        swprintf_s(name, L"%04d.png", frame++);
        cam.save(folder / name);
    };
    cam.run(2.2, each);
    if (only_logo) return 0;
    cam.scene.press(Act::Toggle, 0, cam.now);
    cam.run(1.2, each);
    cam.scene.press(Act::Toggle, 0, cam.now);
    cam.run(1.0, each);
    cam.scene.press(Act::Install, -1, cam.now);
    cam.run(5.5, each);
    return 0;
}

int preview(HINSTANCE instance, const std::vector<std::wstring>& args) {
    if (args.size() >= 3) {
        Gfx g;
        if (!g.start()) return 1;
        if (args[1] == L"--shot" && args.size() >= 4) return shot(g, args[2], args[3], args.size() > 4 ? float(_wtof(args[4].c_str())) : 2.0f);
        if (args[1] == L"--film" || args[1] == L"--logo")
            return film(g, args[2], args.size() > 3 ? float(_wtof(args[3].c_str())) : 1.5f, args[1] == L"--logo");
    }
    Rehearsal r;
    r.add(L"2024", State::Absent);
    r.add(L"2026", State::Other);
    r.add(L"2027", State::Absent);
    r.delay = 120;
    return run_window(instance, r.machine(), false);
}

}  // namespace
}  // namespace flinch::setup
