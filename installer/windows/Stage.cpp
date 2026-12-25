#include "Stage.h"

#include <wrl/client.h>

#include "Wordmark.h"

namespace flinch::setup {

namespace {

using Microsoft::WRL::ComPtr;

constexpr double kFps = 60.0;
constexpr double kTwitchesPerSecond = 0.1;  // far apart, so each one plays alone
constexpr int kLead = 2;                    // frames shown before the peak

ComPtr<ID2D1PathGeometry> word_geometry(ID2D1Factory* d2d, float x, float y, float cap) {
    ComPtr<ID2D1PathGeometry> path;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(d2d->CreatePathGeometry(&path)) || FAILED(path->Open(&sink))) return nullptr;
    sink->SetFillMode(D2D1_FILL_MODE_WINDING);
    auto at = [&](float px, float py) { return D2D1::Point2F(x + px * cap, y + py * cap); };
    for (const Stroke& s : kWordmark) {
        switch (s.op) {
            case 'M': sink->BeginFigure(at(s.x1, s.y1), D2D1_FIGURE_BEGIN_FILLED); break;
            case 'L': sink->AddLine(at(s.x1, s.y1)); break;
            case 'Q': sink->AddQuadraticBezier({at(s.x1, s.y1), at(s.x2, s.y2)}); break;
            default: sink->EndFigure(D2D1_FIGURE_END_CLOSED); break;
        }
    }
    sink->Close();
    return path;
}

}  // namespace

// Four threads render as fast as more of them at this size, and leave room for the window.
Stage::Stage() { active_passes() = std::max(0, int(std::thread::hardware_concurrency()) / 4 - 1); }

void Stage::resize(ID2D1Factory* d2d, IWICImagingFactory* wic, int width, int height, float x, float y, float word_width) {
    finish();
    source_ = Image(width, height);
    const float cap = word_width / kWordmarkWidth;

    ComPtr<IWICBitmap> bitmap;
    ComPtr<ID2D1RenderTarget> rt;
    const auto props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
    const auto word = word_geometry(d2d, x, y, cap);
    if (word && SUCCEEDED(wic->CreateBitmap(width, height, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &bitmap)) &&
        SUCCEEDED(d2d->CreateWicBitmapRenderTarget(bitmap.Get(), props, &rt))) {
        // The word with one band out of place, as in the banner: lime behind it, violet ahead.
        // On whole pixels, or a seam would show between the bands.
        const float top = std::round(y + cap * kSliceTop), bottom = std::round(y + cap * kSliceBottom);
        auto draw = [&](float clip_top, float clip_bottom, float shift, UINT32 color) {
            ComPtr<ID2D1SolidColorBrush> brush;
            rt->CreateSolidColorBrush(D2D1::ColorF(color), &brush);
            rt->PushAxisAlignedClip(D2D1::RectF(0, clip_top, float(width), clip_bottom), D2D1_ANTIALIAS_MODE_ALIASED);
            rt->SetTransform(D2D1::Matrix3x2F::Translation(shift * cap, 0));
            rt->FillGeometry(word.Get(), brush.Get());
            rt->SetTransform(D2D1::Matrix3x2F::Identity());
            rt->PopAxisAlignedClip();
        };
        rt->BeginDraw();
        rt->Clear(D2D1::ColorF(0, 0));
        draw(0, top, 0, 0xF5F2EA);
        draw(bottom, float(height), 0, 0xF5F2EA);
        draw(top, bottom, kSliceShift - kSliceSplit, 0xB8FF2E);
        draw(top, bottom, kSliceShift + kSliceSplit, 0x7B5CFF);
        draw(top, bottom, kSliceShift, 0xF5F2EA);
        rt->EndDraw();

        std::vector<uint32_t> raw(size_t(width) * height);
        bitmap->CopyPixels(nullptr, UINT(width) * 4, UINT(raw.size() * 4), reinterpret_cast<BYTE*>(raw.data()));
        for (size_t i = 0; i < raw.size(); ++i) {
            const uint32_t c = raw[i];
            source_.px[i] = {float(c >> 16 & 255) / 255.0f, float(c >> 8 & 255) / 255.0f, float(c & 255) / 255.0f, float(c >> 24) / 255.0f};
        }
    }

    params_ = Params{};
    params_.speed = 1.0;
    params_.ease_in = 1.0;
    params_.ease_out = 3.0;
    params_.randomize_min = 60.0;
    params_.lens_look = 70.0;
    params_.scale_origin = {x + word_width * 0.5, y + cap * 0.5};
    params_.color.enabled = params_.time.enabled = params_.blur.enabled = false;
    // The same rate and seed: they all fire together.
    for (OperatorParams* op : {&params_.slide, &params_.scale, &params_.light}) op->twitches_per_sec = kTwitchesPerSecond;
    params_.slide.amount = 2.2;
    params_.slide_direction_deg = 90.0;
    params_.slide_spread = 0.12;
    params_.slide_rgb_split = 45.0;
    params_.slide_motion_blur = 80.0;
    params_.scale.amount = 5.0;
    params_.scale_motion_blur = 80.0;
    params_.light.amount = 30.0;

    start_ = -1.0;
    swing_ = 0.0;
    pixels_ = converted(source_);
}

void Stage::jolt(double now, double strength) {
    ++slot_;
    start_ = now;
    asked_ = -1;
    params_.amount = 100.0 * strength;
}

bool Stage::update(double now) {
    bool changed = false;
    auto take = [&] {
        Frame f = rendering_.get();
        pixels_ = std::move(f.pixels);
        swing_ = f.swing;
        changed = true;
    };
    if (rendering_.valid()) {
        if (rendering_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return false;
        take();
    }
    if (start_ < 0.0 || source_.width == 0) return changed;
    const int64_t played = int64_t((now - start_) * kFps);
    if (played == asked_) return changed;
    asked_ = played;
    const int n = slot_length(kFps, kTwitchesPerSecond, params_.speed);
    const int64_t first = int64_t(event_time(slot_, n, 0, Style::Modern)) - kLead;
    const FrameState st = evaluate(params_, first + played, kFps, source_.width, source_.height, Style::Modern);
    if (!st.any_active()) {
        if (played <= kLead) return changed;
        start_ = -1.0;
        swing_ = 0.0;
        pixels_ = converted(source_);
        return true;
    }
    rendering_ = std::async(std::launch::async, [this, st] {
        Image frame = Image::blank(source_.width, source_.height);
        render_frame(source_, frame, st, {}, Border::Transparent);
        return Frame{converted(frame), st.modern.path[0].offset.x / (0.05 * source_.width)};
    });
    if (patient_) take();
    return changed;
}

std::vector<uint32_t> Stage::converted(const Image& image) {
    std::vector<uint32_t> pixels(image.px.size());
    // The glow reaches further than the layer: it fades out before the lower edge.
    const float fade = 0.24f * float(image.height);
    parallel_rows(image.height, [&](int y) {
        const float u = std::min(1.0f, (float(image.height - y) - 0.5f) / fade), keep = u * u * (3.0f - 2.0f * u);
        for (int x = 0; x < image.width; ++x) {
            const Pixel& p = image.at(x, y);
            const float a = std::clamp(p.a, 0.0f, 1.0f) * keep;
            auto byte = [&](float v) { return uint32_t(std::clamp(v * keep, 0.0f, a) * 255.0f + 0.5f); };
            pixels[size_t(y) * image.width + x] = uint32_t(a * 255.0f + 0.5f) << 24 | byte(p.r) << 16 | byte(p.g) << 8 | byte(p.b);
        }
    }, 64);
    return pixels;
}

}  // namespace flinch::setup
