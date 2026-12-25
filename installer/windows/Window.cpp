// Window.cpp — the window of the Windows setup.
//
// One scene from start to end: the wordmark, moved by Flinch itself, over a timeline where every
// After Effects is a keyframe. Installing plays the timeline: at each keyframe the word flinches
// and leaves a beat on the trace.
//
// Flinch-Setup.exe [--uninstall] [--silent]
// --silent shows nothing and returns 0 if it worked, 1 if something failed, 2 if there is no
// After Effects to work on and 3 if After Effects is open.
#include <windows.h>
#include <windowsx.h>
#include <d2d1.h>
#include <dwmapi.h>
#include <dwrite_3.h>
#include <shellapi.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <array>
#include <functional>
#include <future>
#include <memory>
#include <string>

#include "Install.h"
#include "Stage.h"
#include "resource.h"

using Microsoft::WRL::ComPtr;

namespace flinch::setup {
namespace {

// ---------------------------------------------------------------------------
// Look
// ---------------------------------------------------------------------------

constexpr float kW = 640, kH = 476, kMargin = 40;
constexpr float kWordTop = 72, kWordWidth = 540;
constexpr float kStageHeight = 252;  // from the top of the window
constexpr float kTraceY = 258;
constexpr float kLean = 0.2f;  // of the wordmark; the buttons share it

constexpr UINT32 kInk = 0x0E0F15, kCream = 0xF5F2EA, kMuted = 0x9A9DB2, kLime = 0xB8FF2E, kViolet = 0x7B5CFF,
                 kAmber = 0xFFC04D, kRed = 0xFF6A5C;

D2D1_COLOR_F color(UINT32 rgb, float alpha = 1.0f) { return D2D1::ColorF(rgb, alpha); }
D2D1_COLOR_F mix(const D2D1_COLOR_F& a, const D2D1_COLOR_F& b, float k) {
    return {a.r + (b.r - a.r) * k, a.g + (b.g - a.g) * k, a.b + (b.b - a.b) * k, a.a + (b.a - a.a) * k};
}
bool inside(const D2D1_RECT_F& r, float x, float y) { return x >= r.left && x < r.right && y >= r.top && y < r.bottom; }

// The startle of the banner: a spike, a recoil and a small settle. -1…1 over d = -3…4.3.
float beat(float d) {
    auto bump = [](float v) { return std::exp(-v * v); };
    return bump(d * 1.5f) - 0.44f * bump((d - 1.3f) * 1.7f) + 0.12f * bump((d - 2.6f) * 1.6f);
}
constexpr float kBeatUnit = 9.5f, kBeatHeight = 32, kBeatFrom = -3.0f, kBeatTo = 4.3f, kBeatAt = 38;

// ---------------------------------------------------------------------------
// Drawing
// ---------------------------------------------------------------------------

std::pair<const void*, size_t> resource(int id) {
    HRSRC res = FindResourceW(nullptr, MAKEINTRESOURCEW(id), RT_RCDATA);
    if (!res) return {nullptr, 0};
    return {LockResource(LoadResource(nullptr, res)), SizeofResource(nullptr, res)};
}

struct Gfx {
    ComPtr<ID2D1Factory> d2d;
    ComPtr<IWICImagingFactory> wic;
    ComPtr<IDWriteFactory5> write;
    ComPtr<IDWriteFontCollection1> fonts;
    ComPtr<IDWriteInMemoryFontFileLoader> loader;
    ComPtr<IDWriteTextFormat> fine, body, strong, button, title;

    bool start() {
        if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2d.GetAddressOf())) ||
            FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) ||
            FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_ISOLATED, __uuidof(IDWriteFactory5),
                                       reinterpret_cast<IUnknown**>(write.GetAddressOf()))))
            return false;
        load_fonts();
        fine = format(12, DWRITE_FONT_WEIGHT_NORMAL);
        body = format(13.5f, DWRITE_FONT_WEIGHT_NORMAL);
        strong = format(14, DWRITE_FONT_WEIGHT_SEMI_BOLD);
        button = format(14, DWRITE_FONT_WEIGHT_SEMI_BOLD);
        title = format(22, DWRITE_FONT_WEIGHT_SEMI_BOLD);
        return fine && body && strong && button && title;
    }

    // Inter travels inside the setup; without it the text falls back to Segoe UI.
    void load_fonts() {
        ComPtr<IDWriteFontSetBuilder1> builder;
        ComPtr<IDWriteFontSet> set;
        if (FAILED(write->CreateInMemoryFontFileLoader(&loader)) || FAILED(write->RegisterFontFileLoader(loader.Get())) ||
            FAILED(write->CreateFontSetBuilder(&builder)))
            return;
        for (int id : {IDR_FONT_REGULAR, IDR_FONT_SEMIBOLD}) {
            const auto [data, size] = resource(id);
            ComPtr<IDWriteFontFile> file;
            if (!data || FAILED(loader->CreateInMemoryFontFileReference(write.Get(), data, UINT32(size), nullptr, &file)) ||
                FAILED(builder->AddFontFile(file.Get())))
                return;
        }
        if (SUCCEEDED(builder->CreateFontSet(&set))) write->CreateFontCollectionFromFontSet(set.Get(), &fonts);
    }

    ComPtr<IDWriteTextFormat> format(float size, DWRITE_FONT_WEIGHT weight) {
        ComPtr<IDWriteTextFormat> f;
        write->CreateTextFormat(fonts ? L"Inter" : L"Segoe UI", fonts.Get(), weight, DWRITE_FONT_STYLE_NORMAL,
                                DWRITE_FONT_STRETCH_NORMAL, size, L"en-us", &f);
        return f;
    }

    ComPtr<IDWriteTextLayout> layout(const std::wstring& text, IDWriteTextFormat* f, float width) {
        ComPtr<IDWriteTextLayout> l;
        write->CreateTextLayout(text.c_str(), UINT32(text.size()), f, width, 1000, &l);
        return l;
    }
    float width(const std::wstring& text, IDWriteTextFormat* f) {
        const auto l = layout(text, f, 2000);
        DWRITE_TEXT_METRICS m{};
        if (l) l->GetMetrics(&m);
        return m.widthIncludingTrailingWhitespace;
    }
};

class Painter {
public:
    Painter(Gfx& g, ID2D1RenderTarget* rt) : g_(g), rt_(rt) { rt->CreateSolidColorBrush(color(kCream), &brush_); }

    void line(float x0, float y0, float x1, float y1, D2D1_COLOR_F c, float width) {
        rt_->DrawLine({x0, y0}, {x1, y1}, with(c), width);
    }
    void polygon(std::initializer_list<D2D1_POINT_2F> points, D2D1_COLOR_F c, float stroke = 0) {
        path(points.begin(), points.size(), true, c, stroke);
    }
    void path(const D2D1_POINT_2F* p, size_t n, bool closed, D2D1_COLOR_F c, float stroke) {
        ComPtr<ID2D1PathGeometry> geometry;
        ComPtr<ID2D1GeometrySink> sink;
        if (n < 2 || FAILED(g_.d2d->CreatePathGeometry(&geometry)) || FAILED(geometry->Open(&sink))) return;
        sink->BeginFigure(p[0], closed && !stroke ? D2D1_FIGURE_BEGIN_FILLED : D2D1_FIGURE_BEGIN_HOLLOW);
        sink->AddLines(p + 1, UINT32(n - 1));
        sink->EndFigure(closed ? D2D1_FIGURE_END_CLOSED : D2D1_FIGURE_END_OPEN);
        sink->Close();
        if (stroke) rt_->DrawGeometry(geometry.Get(), with(c), stroke);
        else rt_->FillGeometry(geometry.Get(), with(c));
    }
    void diamond(float x, float y, float r, D2D1_COLOR_F c, float stroke = 0) {
        polygon({{x, y - r}, {x + r, y}, {x, y + r}, {x - r, y}}, c, stroke);
    }
    // A box that leans like the wordmark.
    void slab(const D2D1_RECT_F& r, D2D1_COLOR_F c, float stroke = 0) {
        const float lean = (r.bottom - r.top) * kLean;
        polygon({{r.left + lean, r.top}, {r.right, r.top}, {r.right - lean, r.bottom}, {r.left, r.bottom}}, c, stroke);
    }
    // Returns the height used.
    float text(const std::wstring& t, IDWriteTextFormat* f, float x, float y, D2D1_COLOR_F c, float width = 1000) {
        const auto l = g_.layout(t, f, width);
        if (!l) return 0;
        rt_->DrawTextLayout({x, y}, l.Get(), with(c));
        DWRITE_TEXT_METRICS m{};
        l->GetMetrics(&m);
        return m.height;
    }
    void label(const std::wstring& t, IDWriteTextFormat* f, const D2D1_RECT_F& r, D2D1_COLOR_F c) {
        const auto l = g_.layout(t, f, r.right - r.left);
        if (!l) return;
        l->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        l->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        l->SetMaxHeight(r.bottom - r.top);
        rt_->DrawTextLayout({r.left, r.top}, l.Get(), with(c));
    }

private:
    ID2D1Brush* with(D2D1_COLOR_F c) {
        brush_->SetColor(c);
        return brush_.Get();
    }
    Gfx& g_;
    ID2D1RenderTarget* rt_;
    ComPtr<ID2D1SolidColorBrush> brush_;
};

// Ink with a violet glow behind the word, dithered: such a dark gradient shows bands otherwise.
std::vector<uint32_t> backdrop(int width, int height) {
    std::vector<uint32_t> px(size_t(width) * height);
    const float s = float(width) / kW;
    parallel_rows(height, [&](int y) {
        uint32_t noise = uint32_t(y) * 2654435761u + 1;
        for (int x = 0; x < width; ++x) {
            const float u = (float(x) / s - kW * 0.5f) / 250, v = (float(y) / s - 128) / 118;
            const float glow = std::exp(-(u * u + v * v));
            const float add[3] = {26 * glow, 17 * glow, 60 * glow};
            uint32_t c = 0xFF;
            for (int k = 0; k < 3; ++k) {
                noise = noise * 1664525u + 1013904223u;
                c = c << 8 | uint32_t(float(kInk >> (16 - 8 * k) & 255) + add[k] + float(noise >> 24) / 256.0f);
            }
            px[size_t(y) * width + x] = c;
        }
    });
    return px;
}

// ---------------------------------------------------------------------------
// The scene
// ---------------------------------------------------------------------------

enum class Phase { Home, Confirm, Working, Done, Failed };
enum class Act { None, Toggle, Install, Uninstall, AskUninstall, Back, OpenRepo, OpenAuthor, Close, Minimize };

// What the window asks the computer to do. The preview replaces it with a rehearsal.
struct Machine {
    std::function<Hosts()> find;
    std::function<std::vector<fs::path>()> running;
    std::function<Result(const Host&, bool install)> work;
    std::function<Result(bool install, bool clean)> finish;  // `clean`: it worked in every version
    std::function<void(const std::wstring&)> open;  // an address, in the browser
};

struct Item {
    Host host;
    bool chosen = true;
    bool open = false;
    bool done = false, failed = false;
    float beat = 0, speed = 0, goal = 0;  // height of its beat on the trace
    float hover = 0;
};

constexpr int kFrame = -2;  // `item` of the buttons of the window itself

struct Control {
    Act act = Act::None;
    int item = -1;  // which After Effects
    D2D1_RECT_F area{};
    bool operator==(const Control& o) const { return act == o.act && item == o.item; }
};

class Scene {
public:
    Scene(Gfx& g, Machine m, bool ask_uninstall, bool motion)
        : g_(g), machine_(std::move(m)), motion_(motion) {
        refresh();
        if (ask_uninstall && installed()) {
            phase_ = Phase::Confirm;
            only_uninstall_ = true;
        }
        for (Item& i : items_) i.beat = i.goal;
    }

    bool dirty = true;
    bool active = true;  // the window has the keyboard; the word keeps still otherwise
    HWND window = nullptr;

    bool busy() const { return phase_ == Phase::Working; }
    bool animating() const { return moving_ || busy() || !stage_.still(); }

    void tick(double now) {
        const float dt = last_ < 0 ? 0.0f : float(std::min(0.05, now - last_));
        last_ = now;
        if (opening_ < 0) opening_ = now + 0.35;
        if (now >= opening_) {
            opening_ = 1e18;
            jolt(now, 1.0);
        }
        if (motion_ && active && (phase_ == Phase::Home || phase_ == Phase::Done) && now >= next_idle_ && next_idle_ > 0) jolt(now, 0.6);
        if (now - polled_ > 0.5) {
            polled_ = now;
            poll();
        }
        if (busy()) advance(now, dt);

        moving_ = false;
        for (size_t i = 0; i < items_.size(); ++i) {
            Item& it = items_[i];
            // A spring, so the beats rise like the jolts do.
            const float before = it.beat;
            if (motion_) {
                for (int k = 0; k < 4; ++k) {
                    it.speed += ((it.goal - it.beat) * 420 - it.speed * 16) * dt / 4;
                    it.beat += it.speed * dt / 4;
                }
                if (std::abs(it.goal - it.beat) < 0.002f && std::abs(it.speed) < 0.02f) it.beat = it.goal, it.speed = 0;
            } else {
                it.beat = it.goal;
            }
            const float lit = hot_.act == Act::Toggle && hot_.item == int(i) ? 1.0f : 0.0f;
            const float hover = it.hover;
            it.hover += (lit - it.hover) * std::min(1.0f, dt * 18);
            if (std::abs(lit - it.hover) < 0.01f) it.hover = lit;
            if (it.beat != before || it.speed != 0 || it.hover != hover) moving_ = true;
        }
        const float split = split_, want = hot_.act != Act::None && hot_ == primary_ ? 1.0f : 0.0f;
        split_ += (want - split_) * std::min(1.0f, dt * 20);
        if (std::abs(want - split_) < 0.01f) split_ = want;
        moving_ = moving_ || split != split_;

        if (stage_.update(now)) stage_new_ = dirty = true;
        dirty = dirty || moving_ || busy();
    }

    // ---- input, in window units

    void hover(float x, float y, double now) {
        const Control c = at(x, y);
        const bool on_word = y > kWordTop - 6 && y < kWordTop + kWordWidth / 5.27f + 6 && x > kMargin && x < kMargin + kWordWidth;
        if (on_word && !on_word_ && !busy() && now - jolted_ > 0.45) jolt(now, 0.8);
        on_word_ = on_word;
        if (!(c == hot_)) {
            if (c.act == Act::Toggle && stage_.still()) jolt(now, 0.3);
            hot_ = c;
            dirty = true;
        }
    }
    void leave() {
        hot_ = {};
        on_word_ = false;
        dirty = true;
    }
    void click(float x, float y, double now) {
        focus_shown_ = false;
        do_it(at(x, y), now);
    }
    void key(WPARAM k, bool shift, double now) {
        if (k == VK_ESCAPE) {
            do_it({phase_ == Phase::Confirm && !only_uninstall_ ? Act::Back : Act::Close, -1, {}}, now);
        } else if (k == VK_TAB || k == VK_LEFT || k == VK_RIGHT) {
            if (controls_.empty()) return;
            const int n = int(controls_.size()), step = shift || k == VK_LEFT ? n - 1 : 1;
            int i = 0;
            for (; i < n; ++i)
                if (controls_[size_t(i)] == focus_) break;
            if (focus_shown_ && i < n) i = (i + step) % n;
            else i = step == 1 ? 0 : n - 1;
            focus_ = controls_[size_t(i)];
            focus_shown_ = dirty = true;
        } else if (k == VK_SPACE || k == VK_RETURN) {
            for (const Control& c : controls_)
                if (focus_shown_ && c == focus_) return do_it(c, now);
            if (k == VK_RETURN) do_it(primary_, now);
        }
    }
    void press(Act act, int item, double now) { do_it({act, item, {}}, now); }
    bool clickable(float x, float y) const { return at(x, y).act != Act::None; }

    // ---- drawing

    // For a new window size or screen scale: everything that belongs to the render target goes.
    void set_scale(float scale) {
        scale_ = scale;
        drop_target();
        stage_.resize(g_.d2d.Get(), g_.wic.Get(), int(std::lround(kW * scale)), int(std::lround(kStageHeight * scale)),
                      kMargin * scale, kWordTop * scale, kWordWidth * scale);
        dirty = true;
    }
    void wait_for_frames() { stage_.wait_for_frames(); }
    void drop_target() {
        backdrop_.Reset();
        word_.Reset();
    }

    void paint(ID2D1RenderTarget* rt) {
        dirty = false;
        controls_.clear();
        primary_ = {};
        Painter p(g_, rt);
        const auto props = D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
        if (!backdrop_) {
            const UINT w = UINT(std::lround(kW * scale_)), h = UINT(std::lround(kH * scale_));
            rt->CreateBitmap({w, h}, backdrop(int(w), int(h)).data(), w * 4, props, &backdrop_);
        }
        const D2D1_SIZE_U size = {UINT(stage_.width()), UINT(stage_.height())};
        if (!word_) rt->CreateBitmap(size, stage_.pixels().data(), size.width * 4, props, &word_);
        else if (stage_new_) word_->CopyFromMemory(nullptr, stage_.pixels().data(), size.width * 4);
        stage_new_ = false;
        rt->Clear(color(kInk));
        if (backdrop_) rt->DrawBitmap(backdrop_.Get(), D2D1::RectF(0, 0, kW, kH));
        if (word_) rt->DrawBitmap(word_.Get(), D2D1::RectF(0, 0, kW, kStageHeight));

        p.text(L"Flinch " FLINCH_VERSION_TEXT, g_.fine.Get(), kMargin, 18, color(kMuted));
        paint_timeline(p);
        paint_words(p);
        paint_window_buttons(p);
    }

private:
    // ---- facts

    bool installed() const {
        return std::any_of(items_.begin(), items_.end(), [](const Item& i) { return i.host.state != State::Absent; });
    }
    template <class Fn>
    int count(Fn&& fn) const { return int(std::count_if(items_.begin(), items_.end(), fn)); }

    // "2024, 2026 and 2027"
    static std::wstring listed(const std::vector<std::wstring>& v) {
        std::wstring out;
        for (size_t i = 0; i < v.size(); ++i) out += (i == 0 ? L"" : i + 1 == v.size() ? L" and " : L", ") + v[i];
        return out;
    }
    template <class Fn>
    std::wstring names(Fn&& fn) const {
        std::vector<std::wstring> v;
        for (const Item& i : items_)
            if (fn(i)) v.push_back(i.host.label);
        return listed(v);
    }

    void refresh() {
        const Hosts found = machine_.find();
        too_old_ = found.too_old;
        std::vector<Item> items;
        for (const Host& h : found.usable) {
            Item it;
            for (const Item& old : items_)
                if (same_folder(old.host.exe, h.exe)) it = old;
            it.host = h;
            it.done = it.failed = false;
            it.goal = h.state == State::Absent ? 0.0f : 1.0f;
            items.push_back(std::move(it));
        }
        items_ = std::move(items);
        poll();
    }

    void poll() {
        if (busy()) return;
        const auto running = machine_.running();
        for (Item& i : items_) {
            const bool open = is_running(i.host, running);
            dirty = dirty || open != i.open;
            i.open = open;
        }
    }

    // ---- actions

    void jolt(double now, double strength) {
        // Quiet for a while, but not at a fixed beat.
        next_idle_ = now + 5.0 + double(uint32_t(now * 1000) * 2654435761u >> 24) / 256.0 * 5.0;
        if (!motion_) return;
        jolted_ = now;
        stage_.jolt(now, strength);
    }

    void do_it(const Control& c, double now) {
        dirty = true;
        switch (c.act) {
            case Act::None: break;
            case Act::Toggle:
                items_[size_t(c.item)].chosen = !items_[size_t(c.item)].chosen;
                jolt(now, 0.35);
                break;
            case Act::Install: play(now, true); break;
            case Act::Uninstall: play(now, false); break;
            case Act::AskUninstall: phase_ = Phase::Confirm; break;
            case Act::Back: phase_ = Phase::Home; break;
            case Act::OpenRepo: machine_.open(FLINCH_REPO_TEXT); break;
            case Act::OpenAuthor: machine_.open(FLINCH_AUTHOR_URL_TEXT); break;
            case Act::Close:
                if (!busy()) DestroyWindow(window);
                break;
            case Act::Minimize: ShowWindow(window, SW_MINIMIZE); break;
        }
        hot_ = {};
    }

    void play(double now, bool install) {
        poll();
        queue_.clear();
        for (size_t i = 0; i < items_.size(); ++i) {
            Item& it = items_[i];
            it.done = it.failed = false;
            if (install ? it.chosen : it.host.state != State::Absent) {
                if (it.open) return;
                queue_.push_back(i);
            }
        }
        if (queue_.empty()) return;
        if (!install) std::reverse(queue_.begin(), queue_.end());
        installing_ = install;
        phase_ = Phase::Working;
        problem_.clear();
        note_.clear();
        step_ = 0;
        head_ = install ? 0.0f : kW;
        rest_until_ = now;
        jolt(now, 0.4);
    }

    // Moves the playhead; at each keyframe it waits there until the work is done.
    void advance(double now, float dt) {
        const float speed = motion_ ? 380.0f : 4000.0f;
        const bool last = step_ == queue_.size();
        const float goal = last ? (installing_ ? kW : 0.0f) : key_x(queue_[step_]);
        if (now < rest_until_) return;
        head_ = installing_ ? std::min(goal, head_ + speed * dt) : std::max(goal, head_ - speed * dt);

        if (last && !job_.valid()) {
            const bool clean = count([&](const Item& i) { return i.failed || (!installing_ && i.host.state != State::Absent); }) == 0;
            job_ = std::async(std::launch::async, machine_.finish, installing_, clean);
        }
        if (head_ != goal) return;
        if (!job_.valid()) job_ = std::async(std::launch::async, machine_.work, items_[queue_[step_]].host, installing_);
        if (job_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
        const Result r = job_.get();
        if (last) return finish(now, r);

        Item& it = items_[queue_[step_++]];
        if (r.ok()) {
            it.done = true;
            it.host.state = installing_ ? State::Current : State::Absent;
            it.goal = installing_ ? 1.0f : 0.0f;
            it.speed += installing_ ? 14.0f : 0.0f;  // also shows when there already was a beat
            jolt(now, installing_ ? 1.0 : 0.5);
        } else {
            it.failed = true;
            problem_ = explain(r);
            jolt(now, 0.3);
        }
        rest_until_ = now + (motion_ ? 0.3 : 0.0);
    }

    void finish(double now, const Result& r) {
        phase_ = problem_.empty() ? Phase::Done : Phase::Failed;
        if (!r.ok() && installing_) note_ = L"It could not be added to Settings > Apps. To remove it, run this setup again.";
        poll();
        jolt(now, 0.5);
    }

    // ---- places

    float key_step() const {
        const float n = float(std::max<size_t>(1, items_.size()));
        return std::min(187.0f, (kW - 2 * kMargin) / n);
    }
    float key_x(size_t i) const { return kMargin + 6 + float(i) * key_step(); }

    Control at(float x, float y) const {
        for (const Control& c : controls_)
            if (inside(c.area, x, y)) return c;
        return {};
    }
    bool focused(const Control& c) const { return focus_shown_ && c == focus_; }

    // ---- parts

    void paint_timeline(Painter& p) {
        const bool played = phase_ == Phase::Working || phase_ == Phase::Done || phase_ == Phase::Failed;
        const float head = phase_ == Phase::Working ? head_ : installing_ ? kW : 0.0f;
        const auto dim = color(kCream, 0.28f);
        // The part the playhead has gone over is lit when installing and goes dark when removing.
        auto trace = [&](float x) { return played && x < head ? color(phase_ == Phase::Failed ? kCream : kLime, 0.75f) : dim; };
        auto stretch = [&](float from, float to) {
            const float cut = std::clamp(head, from, to);
            if (cut > from) p.line(from, kTraceY, cut, kTraceY, trace(from), 1.5f);
            if (to > cut) p.line(cut, kTraceY, to, kTraceY, trace(to), 1.5f);
        };

        float x = 0;
        for (size_t i = 0; i < items_.size(); ++i) {
            const Item& it = items_[i];
            const float key = key_x(i), center = key + kBeatAt;
            const float from = center + kBeatFrom * kBeatUnit, to = center + kBeatTo * kBeatUnit;
            stretch(x, from);
            std::array<D2D1_POINT_2F, 71> points;
            const float height = it.beat * kBeatHeight * float(1.0 + 0.3 * std::clamp(stage_.swing(), -1.0, 1.0));
            for (size_t k = 0; k < points.size(); ++k) {
                const float px = from + (to - from) * float(k) / float(points.size() - 1);
                points[k] = {px, kTraceY - beat((px - center) / kBeatUnit) * height};
            }
            const float up = std::clamp(it.beat, 0.0f, 1.0f);
            const auto lit = it.done && installing_ ? color(kLime) : color(kCream, 0.75f);
            p.path(points.data(), points.size(), false, mix(trace(center), lit, up), 1.5f + up);
            x = to;
        }
        stretch(x, kW);

        const bool picking = phase_ == Phase::Home;
        for (size_t i = 0; i < items_.size(); ++i) {
            const Item& it = items_[i];
            const float key = key_x(i);
            const Control c{Act::Toggle, int(i), D2D1::RectF(key - 14, kTraceY - 40, key + std::min(130.0f, key_step() - 18), kTraceY + 52)};
            if (picking) controls_.push_back(c);
            const bool on = picking ? it.chosen : phase_ == Phase::Confirm ? it.host.state != State::Absent : it.done || it.failed || queued(i);
            const float r = 6.5f + 1.5f * it.hover;
            const auto mark = it.failed ? color(kRed) : it.done && installing_ ? color(kLime) : color(kCream);
            p.diamond(key, kTraceY, r + 3, color(kInk));
            if (on) p.diamond(key, kTraceY, r, mark);
            else p.diamond(key, kTraceY, r - 0.5f, color(kMuted), 1.5f);
            if (picking && focused(c)) p.diamond(key, kTraceY, r + 5, color(kLime), 2);

            p.text(it.host.label, g_.strong.Get(), key - 6, kTraceY + 15, on ? color(kCream) : color(kMuted));
            const auto [words, tone] = status(it, i);
            p.text(words, g_.fine.Get(), key - 6, kTraceY + 34, tone);
        }
        if (phase_ == Phase::Working) {
            const float top = kTraceY - 50;
            p.line(head_, top + 8, head_, kTraceY + 10, color(kCream), 1.5f);
            p.polygon({{head_ - 5, top}, {head_ + 5, top}, {head_ + 5, top + 6}, {head_, top + 12}, {head_ - 5, top + 6}}, color(kCream));
        }
    }

    bool queued(size_t i) const { return std::find(queue_.begin(), queue_.end(), i) != queue_.end(); }

    std::pair<std::wstring, D2D1_COLOR_F> status(const Item& it, size_t i) const {
        const auto quiet = color(kMuted);
        const bool here = it.host.state != State::Absent;
        if (it.failed) return {L"Not changed", color(kRed)};
        if (it.done) return installing_ ? std::pair(std::wstring(L"Installed"), color(kLime)) : std::pair(std::wstring(L"Removed"), quiet);
        if (phase_ == Phase::Working && queued(i)) return {installing_ ? L"Waiting" : L"Installed", quiet};
        const bool matters = phase_ == Phase::Confirm ? here : it.chosen;
        if (it.open && matters && (phase_ == Phase::Home || phase_ == Phase::Confirm)) return {L"Open now", color(kAmber)};
        if (phase_ == Phase::Home && !it.chosen) return {here ? L"Left as it is" : L"Skipped", quiet};
        if (phase_ == Phase::Home && it.host.state == State::Other) return {L"Will be updated", quiet};
        return {here ? L"Installed" : L"Not installed", quiet};
    }

    struct Copy {
        std::wstring title, text;
        std::wstring main;
        Act act = Act::None;
        bool ready = true;
        std::wstring second;
        Act second_act = Act::None;
    };

    Copy words() const {
        auto chosen = [](const Item& i) { return i.chosen; };
        auto here = [](const Item& i) { return i.host.state != State::Absent; };
        switch (phase_) {
            case Phase::Home: {
                if (items_.empty()) {
                    if (!too_old_.empty())
                        return {L"Flinch needs After Effects 2022 or later", L"This computer has After Effects " + listed(too_old_) + L".", L"Close", Act::Close};
                    return {L"After Effects was not found", L"Install After Effects 2022 or later, then run this setup again.", L"Close", Act::Close};
                }
                const std::wstring second = installed() ? L"Uninstall" : L"";
                const std::wstring open = names([&](const Item& i) { return i.chosen && i.open; });
                const int n = count(chosen), have = count([&](const Item& i) { return i.chosen && here(i); }),
                          current = count([&](const Item& i) { return i.chosen && i.host.state == State::Current; });
                const std::wstring verb = !n || have < n ? L"Install" : current == n ? L"Reinstall" : L"Update";
                Copy c{L"", L"", verb, Act::Install, n > 0 && open.empty(), second, Act::AskUninstall};
                if (!open.empty()) {
                    c.title = L"Close After Effects " + open + L" to continue";
                    c.text = L"Save your work first. This window notices when it is closed.";
                } else if (!n) {
                    c.title = L"Pick a version of After Effects";
                    c.text = L"Click one on the timeline.";
                } else if (current == n) {
                    c.title = L"Flinch " FLINCH_VERSION_TEXT L" is already installed";
                    c.text = L"Reinstall it if something is wrong with it.";
                } else {
                    const std::wstring where = n > 3 ? std::to_wstring(n) + L" versions of After Effects" : L"After Effects " + names(chosen);
                    c.title = (have == n ? L"Update Flinch in " : L"Install Flinch in ") + where;
                    c.text = items_.size() > 1 ? L"Click a version to leave it out." : L"Random jolts for your layers, on the GPU or the CPU.";
                }
                return c;
            }
            case Phase::Confirm: {
                const Act back = only_uninstall_ ? Act::Close : Act::Back;
                const std::wstring open = names([&](const Item& i) { return here(i) && i.open; });
                if (!open.empty())
                    return {L"Close After Effects " + open + L" to continue", L"Save your work first. This window notices when it is closed.",
                            L"Uninstall", Act::Uninstall, false, L"Cancel", back};
                return {L"Uninstall Flinch from After Effects " + names(here) + L"?",
                        L"Projects that use it keep its settings, and work again if you install it later.", L"Uninstall", Act::Uninstall, true, L"Cancel", back};
            }
            case Phase::Working: {
                const bool last = step_ == queue_.size();
                return {installing_ ? L"Installing Flinch" : L"Uninstalling Flinch",
                        last ? L"Finishing" : L"After Effects " + items_[queue_[step_]].host.label, L"", Act::None};
            }
            case Phase::Done:
                if (!installing_) return {L"Flinch is uninstalled", L"Your presets are still in their folders.", L"Close", Act::Close};
                return {L"Flinch is installed",
                        note_.empty() ? L"It is in Effect > Flinch > Flinch. To bring your old Twitch presets, use Convert at the end of its panel." : note_,
                        L"Close", Act::Close};
            case Phase::Failed:
                return {(installing_ ? L"Flinch was not installed in After Effects " : L"Flinch is still in After Effects ") + names([](const Item& i) { return i.failed; }),
                        problem_, L"Try again", installing_ ? Act::Install : Act::Uninstall, true, L"Close", Act::Close};
        }
        return {};
    }

    void paint_words(Painter& p) {
        const Copy c = words();
        float y = kTraceY + 72;
        y += p.text(c.title, g_.title.Get(), kMargin, y, color(kCream), kW - 2 * kMargin) + 5;
        p.text(c.text, g_.body.Get(), kMargin, y, color(kMuted), 470);

        const float top = kH - 24 - 40, bottom = kH - 24;
        float right = kW - kMargin;
        if (!c.main.empty()) {
            const float w = std::max(136.0f, g_.width(c.main, g_.button.Get()) + 52);
            const D2D1_RECT_F r{right - w, top, right, bottom};
            const Control me{c.act, -1, r};
            if (c.ready) {
                primary_ = me;
                // The colors part when the pointer is over it, like the band of the wordmark.
                const float s = split_ * 4;
                if (s > 0) p.slab({r.left + s, r.top, r.right + s, r.bottom}, color(kViolet));
                p.slab({r.left - s, r.top, r.right - s, r.bottom}, color(kLime));
                p.label(c.main, g_.button.Get(), {r.left - s, r.top, r.right - s, r.bottom}, color(kInk));
            } else {
                p.slab(r, color(kCream, 0.1f));
                p.label(c.main, g_.button.Get(), r, color(kMuted));
            }
            if (focused(me)) p.slab({r.left - 6, r.top - 4, r.right + 6, r.bottom + 4}, color(kLime), 2);
            right = r.left - 10;
        }
        if (!c.second.empty()) {
            const float w = g_.width(c.second, g_.button.Get()) + 40;
            const D2D1_RECT_F r{right - w, top, right, bottom};
            const Control me{c.second_act, -1, r};
            const bool hot = hot_ == me;
            if (hot) p.slab(r, color(kCream, 0.1f));
            p.label(c.second, g_.button.Get(), r, hot ? color(kCream) : color(kCream, 0.8f));
            if (focused(me)) p.slab({r.left - 1, r.top - 1, r.right + 1, r.bottom + 1}, color(kLime), 2);
            controls_.push_back(me);
        }
        if (primary_.act != Act::None) controls_.push_back(primary_);
    }

    void paint_window_buttons(Painter& p) {
        const Control repo{Act::OpenRepo, kFrame, {kW - 160, 14, kW - 88, 38}};
        const bool hot = hot_ == repo;
        p.slab(repo.area, color(kCream, hot ? 0.14f : 0.07f));
        p.label(L"GitHub", g_.fine.Get(), repo.area, color(kCream, hot ? 1.0f : 0.8f));
        if (focused(repo)) p.slab({repo.area.left - 4, repo.area.top - 3, repo.area.right + 4, repo.area.bottom + 3}, color(kLime), 2);
        controls_.push_back(repo);

        const float left = kMargin, right = left + g_.width(FLINCH_AUTHOR_TEXT, g_.fine.Get()), top = kH - 42;
        const Control author{Act::OpenAuthor, kFrame, {left - 8, top - 7, right + 8, top + 22}};
        const auto tone = color(kCream, hot_ == author ? 1.0f : 0.42f);
        p.text(FLINCH_AUTHOR_TEXT, g_.fine.Get(), left, top, tone);
        if (hot_ == author) p.line(left, top + 16.5f, right, top + 16.5f, tone, 1);
        if (focused(author)) p.slab({author.area.left - 4, author.area.top, author.area.right + 4, author.area.bottom}, color(kLime), 2);
        controls_.push_back(author);
        const D2D1_RECT_F close{kW - 46, 10, kW - 14, 42}, least{kW - 80, 10, kW - 48, 42};
        for (const auto& [act, r] : {std::pair(Act::Minimize, least), std::pair(Act::Close, close)}) {
            if (act == Act::Close && busy()) continue;
            const Control c{act, kFrame, r};
            const float x = (r.left + r.right) / 2, y = (r.top + r.bottom) / 2, d = 4.5f;
            const auto ink = hot_ == c ? color(kCream) : color(kMuted);
            if (act == Act::Close) {
                p.line(x - d, y - d, x + d, y + d, ink, 1.4f);
                p.line(x - d, y + d, x + d, y - d, ink, 1.4f);
            } else {
                p.line(x - d, y, x + d, y, ink, 1.4f);
            }
            if (focused(c)) p.slab({r.left, r.top + 3, r.right, r.bottom - 3}, color(kLime), 2);
            controls_.push_back(c);
        }
    }

    Gfx& g_;
    Machine machine_;
    bool motion_;
    Stage stage_;
    bool stage_new_ = false;
    float scale_ = 1;
    ComPtr<ID2D1Bitmap> backdrop_, word_;

    Phase phase_ = Phase::Home;
    bool only_uninstall_ = false;  // opened from Settings > Apps
    std::vector<Item> items_;
    std::vector<std::wstring> too_old_;
    std::vector<Control> controls_;
    Control hot_, focus_, primary_;
    bool focus_shown_ = false, on_word_ = false, moving_ = false;
    float split_ = 0;

    bool installing_ = true;
    std::vector<size_t> queue_;
    size_t step_ = 0;
    float head_ = 0;
    double rest_until_ = 0;
    std::future<Result> job_;
    std::wstring problem_, note_;

    double last_ = -1, opening_ = -1, next_idle_ = 0, jolted_ = -1, polled_ = -1;
};

// ---------------------------------------------------------------------------
// The window
// ---------------------------------------------------------------------------

Payload payload() {
    const auto [data, size] = resource(IDR_PLUGIN);
    return {data, size};
}

Machine real_machine() {
    const Places places = system_places();
    return {[=] { return find_hosts(places, payload()); }, running_hosts,
            [](const Host& h, bool in) { return in ? install(h, payload()) : uninstall(h); },
            [=](bool in, bool clean) {
                if (clean) remove_common(places);
                return in ? register_uninstaller(FLINCH_VERSION_TEXT) : clean ? unregister_uninstaller() : Result{};
            },
            // Through the desktop, so nothing inherits the administrator rights.
            [](const std::wstring& what) {
                wchar_t windows[MAX_PATH];
                if (!GetWindowsDirectoryW(windows, MAX_PATH)) return;
                ShellExecuteW(nullptr, L"open", (std::wstring(windows) + L"\\explorer.exe").c_str(), (L"\"" + what + L"\"").c_str(), nullptr, SW_SHOWNORMAL);
            }};
}

int run_silent(bool in) {
    const Machine m = real_machine();
    std::vector<Host> todo;
    for (const Host& h : m.find().usable)
        if (in || h.state != State::Absent) todo.push_back(h);
    if (todo.empty() && in) return 2;
    const auto running = m.running();
    for (const Host& h : todo)
        if (is_running(h, running)) return 3;
    bool ok = true;
    for (const Host& h : todo) ok = m.work(h, in).ok() && ok;
    return m.finish(in, ok).ok() && ok ? 0 : 1;
}

double seconds() {
    LARGE_INTEGER t, f;
    QueryPerformanceCounter(&t);
    QueryPerformanceFrequency(&f);
    return double(t.QuadPart) / double(f.QuadPart);
}

struct App {
    Gfx gfx;
    std::unique_ptr<Scene> scene;
    ComPtr<ID2D1HwndRenderTarget> rt;
    float scale = 1;
    bool tracking = false;

    void paint(HWND hwnd) {
        if (!rt) {
            RECT r;
            GetClientRect(hwnd, &r);
            const auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT,
                                                            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE), 96 * scale, 96 * scale);
            const auto target = D2D1::HwndRenderTargetProperties(hwnd, D2D1::SizeU(UINT(r.right), UINT(r.bottom)), D2D1_PRESENT_OPTIONS_IMMEDIATELY);
            if (FAILED(gfx.d2d->CreateHwndRenderTarget(props, target, &rt))) return;
            scene->drop_target();
        }
        rt->BeginDraw();
        scene->paint(rt.Get());
        if (rt->EndDraw() == D2DERR_RECREATE_TARGET) {
            rt.Reset();
            scene->dirty = true;
        }
    }
    void step(HWND hwnd) {
        scene->tick(seconds());
        if (scene->dirty) paint(hwnd);
    }
};

App* g_app = nullptr;

LRESULT CALLBACK proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    App* app = g_app;
    if (!app || !app->scene) return DefWindowProcW(hwnd, msg, wp, lp);
    Scene& scene = *app->scene;
    const float s = app->scale;
    auto local = [&] {
        POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        if (msg == WM_NCHITTEST || msg == WM_NCMOUSEMOVE) ScreenToClient(hwnd, &p);
        return D2D1::Point2F(float(p.x) / s, float(p.y) / s);
    };
    switch (msg) {
        case WM_ERASEBKGND: return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            BeginPaint(hwnd, &ps);
            app->paint(hwnd);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_NCHITTEST: {
            const auto p = local();
            return scene.clickable(p.x, p.y) || p.y > kTraceY - 44 ? HTCLIENT : HTCAPTION;
        }
        case WM_NCMOUSEMOVE:
        case WM_MOUSEMOVE: {
            const auto p = local();
            scene.hover(p.x, p.y, seconds());
            TRACKMOUSEEVENT t{sizeof t, DWORD(TME_LEAVE | (msg == WM_NCMOUSEMOVE ? TME_NONCLIENT : 0)), hwnd, 0};
            TrackMouseEvent(&t);
            break;
        }
        case WM_MOUSELEAVE:
        case WM_NCMOUSELEAVE: {
            POINT p;
            GetCursorPos(&p);
            if (WindowFromPoint(p) != hwnd) scene.leave();
            break;
        }
        case WM_LBUTTONDOWN: SetCapture(hwnd); return 0;
        case WM_LBUTTONUP: {
            ReleaseCapture();
            const auto p = local();
            scene.click(p.x, p.y, seconds());
            return 0;
        }
        case WM_SETCURSOR:
            if (LOWORD(lp) == HTCLIENT) {
                POINT p;
                GetCursorPos(&p);
                ScreenToClient(hwnd, &p);
                SetCursor(LoadCursorW(nullptr, scene.clickable(float(p.x) / s, float(p.y) / s) ? IDC_HAND : IDC_ARROW));
                return TRUE;
            }
            break;
        case WM_ACTIVATE: scene.active = LOWORD(wp) != WA_INACTIVE; return 0;
        case WM_KEYDOWN: scene.key(wp, GetKeyState(VK_SHIFT) < 0, seconds()); return 0;
        // Dragging the window runs a loop of Windows' own: a timer keeps the scene alive.
        case WM_ENTERSIZEMOVE: SetTimer(hwnd, 1, 15, nullptr); return 0;
        case WM_EXITSIZEMOVE: KillTimer(hwnd, 1); return 0;
        case WM_TIMER: app->step(hwnd); return 0;
        case WM_DPICHANGED: {
            const RECT& r = *reinterpret_cast<const RECT*>(lp);
            app->scale = float(LOWORD(wp)) / 96;
            app->rt.Reset();
            SetWindowPos(hwnd, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);
            scene.set_scale(app->scale);
            return 0;
        }
        case WM_CLOSE:
            if (!scene.busy()) DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY: PostQuitMessage(0); return 0;
        default: break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int run_window(HINSTANCE instance, Machine machine, bool uninstall_first) {
    App app;
    if (!app.gfx.start()) {
        MessageBoxW(nullptr, L"This setup needs Windows 10 or later.", L"Flinch Setup", MB_ICONERROR);
        return 1;
    }
    BOOL motion = TRUE;
    SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &motion, 0);
    app.scene = std::make_unique<Scene>(app.gfx, std::move(machine), uninstall_first, motion != FALSE);

    WNDCLASSEXW wc{sizeof wc};
    wc.style = CS_DROPSHADOW;
    wc.lpfnWndProc = proc;
    wc.hInstance = instance;
    wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(IDI_FLINCH));
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"FlinchSetup";
    RegisterClassExW(&wc);

    // In the middle of the screen the pointer is on.
    POINT pointer;
    GetCursorPos(&pointer);
    MONITORINFO mi{sizeof mi};
    GetMonitorInfoW(MonitorFromPoint(pointer, MONITOR_DEFAULTTONEAREST), &mi);
    HWND hwnd = CreateWindowExW(WS_EX_APPWINDOW, wc.lpszClassName, L"Flinch Setup", WS_POPUP | WS_MINIMIZEBOX | WS_SYSMENU, mi.rcWork.left, mi.rcWork.top, 10, 10,
                                nullptr, nullptr, instance, nullptr);
    if (!hwnd) return 1;
    app.scale = float(GetDpiForWindow(hwnd)) / 96;
    const int w = int(std::lround(kW * app.scale)), h = int(std::lround(kH * app.scale));
    SetWindowPos(hwnd, nullptr, (mi.rcWork.left + mi.rcWork.right - w) / 2, (mi.rcWork.top + mi.rcWork.bottom - h) / 2, w, h, SWP_NOZORDER);
    const DWM_WINDOW_CORNER_PREFERENCE round = DWMWCP_ROUND;
    DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &round, sizeof round);
    const COLORREF border = RGB(0x2A, 0x28, 0x3D);
    DwmSetWindowAttribute(hwnd, DWMWA_BORDER_COLOR, &border, sizeof border);
    app.scene->window = hwnd;
    app.scene->set_scale(app.scale);
    g_app = &app;
    app.scene->tick(seconds());
    ShowWindow(hwnd, SW_SHOW);
    SetForegroundWindow(hwnd);

    for (MSG msg{};;) {
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) {
                g_app = nullptr;
                return 0;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (IsIconic(hwnd) && !app.scene->busy()) {
            WaitMessage();
            continue;
        }
        app.step(hwnd);
        if (app.scene->animating()) DwmFlush();
        else MsgWaitForMultipleObjects(0, nullptr, FALSE, 60, QS_ALLINPUT);
    }
}

}  // namespace
}  // namespace flinch::setup

#ifdef FLINCH_SETUP_PREVIEW
#include "Preview.inl"
#endif

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    using namespace flinch::setup;
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);  // see DEPENDENTLOADFLAG in CMakeLists.txt
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return 1;
    int argc = 0;
    PWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    const std::vector<std::wstring> args(argv, argv + argc);
    LocalFree(argv);
#ifdef FLINCH_SETUP_PREVIEW
    return preview(instance, args);
#else
    auto has = [&](const wchar_t* name) { return std::find(args.begin(), args.end(), name) != args.end(); };
    return has(L"--silent") ? run_silent(!has(L"--uninstall")) : run_window(instance, real_machine(), has(L"--uninstall"));
#endif
}
