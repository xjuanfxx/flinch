// Render tests: geometry, borders, blur and tone on synthetic images.
#include <cmath>
#include <cstdio>

#include "flinch_render.h"

namespace {

int g_failures = 0;

#define CHECK(cond)                                                                \
    do {                                                                           \
        if (!(cond)) {                                                             \
            std::fprintf(stderr, "%s:%d: CHECK(%s)\n", __FILE__, __LINE__, #cond); \
            ++g_failures;                                                          \
        }                                                                          \
    } while (0)

bool near(float a, float b, float eps = 1e-4f) { return std::abs(a - b) <= eps; }

// Opaque image with a horizontal gradient in R and a vertical one in G.
flinch::Image gradient(int w, int h) {
    flinch::Image img(w, h);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) img.at(x, y) = {float(x) / w, float(y) / h, 0.25f, 1.0f};
    return img;
}

void test_identity_when_idle() {
    const flinch::Image src = gradient(32, 16);
    flinch::Image dst(32, 16);
    flinch::render_frame(src, dst, flinch::FrameState{}, {}, flinch::Border::Mirror);
    for (size_t i = 0; i < src.px.size(); ++i) {
        CHECK(near(dst.px[i].r, src.px[i].r) && near(dst.px[i].g, src.px[i].g));
        CHECK(near(dst.px[i].a, 1.0f));
    }
}

void test_slide_shifts_image() {
    const flinch::Image src = gradient(40, 10);
    flinch::Image dst(40, 10);
    flinch::FrameState st;
    st.slide.active = true;
    st.slide.main = {{5, 0}, {5, 0}};
    flinch::render_frame(src, dst, st, {}, flinch::Border::Transparent);
    CHECK(near(dst.at(20, 3).r, src.at(15, 3).r));  // content moved 5 px to the right
    CHECK(near(dst.at(2, 3).a, 0.0f));              // empty space comes in from the left
}

void test_borders() {
    const flinch::Image src = gradient(10, 4);
    flinch::FrameState st;
    st.slide.active = true;
    st.slide.main = {{3, 0}, {3, 0}};
    flinch::Image mirror(10, 4), tile(10, 4), clamp(10, 4);
    flinch::render_frame(src, mirror, st, {}, flinch::Border::Mirror);
    flinch::render_frame(src, tile, st, {}, flinch::Border::Tile);
    flinch::render_frame(src, clamp, st, {}, flinch::Border::Clamp);
    CHECK(near(mirror.at(0, 1).r, src.at(2, 1).r));  // x=-3 → mirror → 2
    CHECK(near(tile.at(0, 1).r, src.at(7, 1).r));    // x=-3 → tile → 7
    CHECK(near(clamp.at(0, 1).r, src.at(0, 1).r));   // x=-3 → edge → 0
}

void test_scale_zooms_about_origin() {
    const flinch::Image src = gradient(64, 64);
    flinch::Image dst(64, 64);
    flinch::FrameState st;
    st.scale.active = true;
    st.scale.factor = st.scale.factor_from = st.scale.factor_to = 0.5;  // zoom ×2
    st.scale.origin = {32, 32};
    flinch::render_frame(src, dst, st, {}, flinch::Border::Mirror);
    CHECK(near(dst.at(32, 32).r, src.at(32, 32).r, 0.02f));  // the origin does not move
    CHECK(near(dst.at(48, 32).r, src.at(40, 32).r, 0.02f));  // 16 px from the origin → 8 in the source
}

void test_rgb_split_separates_channels() {
    flinch::Image src(20, 4);
    src.at(10, 1) = src.at(10, 2) = {1, 1, 1, 1};
    flinch::Image dst(20, 4);
    flinch::FrameState st;
    st.slide.active = st.slide.rgb_split = true;
    st.slide.channel[0] = {{-3, 0}, {-3, 0}};
    st.slide.channel[1] = {{0, 0}, {0, 0}};
    st.slide.channel[2] = {{3, 0}, {3, 0}};
    flinch::render_frame(src, dst, st, {}, flinch::Border::Transparent);
    CHECK(near(dst.at(7, 1).r, 1) && near(dst.at(7, 1).g, 0));
    CHECK(near(dst.at(10, 1).g, 1) && near(dst.at(10, 1).r, 0));
    CHECK(near(dst.at(13, 1).b, 1) && near(dst.at(13, 1).g, 0));
}

// A white picture has as much of every color as it covers, and the split must keep it that way: more
// coverage than color would be a dark veil around the picture.
void test_split_trail_has_no_dark_veil() {
    for (int zoomed = 0; zoomed < 3; ++zoomed) {
        flinch::Image src(80, 40), dst(80, 40), faint(80, 40);
        for (int y = 12; y < 28; ++y)
            for (int x = 30; x < 50; ++x) src.at(x, y) = {1, 1, 1, 1};
        flinch::FrameState st;
        st.style = flinch::Style::Twitch;
        st.slide.active = st.slide.rgb_split = st.slide.motion_blur = true;
        st.slide.channel[0] = {{0, 0}, {-20, 2}};
        st.slide.channel[1] = {{0, 0}, {3, 0}};
        st.slide.channel[2] = {{0, 0}, {14, -6}};
        st.scale.active = zoomed;
        st.scale.origin = {40, 20};
        st.scale.factor = st.scale.factor_from = st.scale.factor_to = 0.8;
        st.scale.motion_blur = zoomed == 2;
        if (st.scale.motion_blur) st.scale.factor_from = 1.1;
        flinch::render_frame(src, dst, st, {}, flinch::Border::Transparent);
        float veil = 0.0f;
        for (const flinch::Pixel& p : dst.px) veil = std::max(veil, p.a - std::max({p.r, p.g, p.b}));
        CHECK(veil < 0.005f);

        // Color mixes the channels, but the veil must not come in with the first trace of it.
        st.color.active = true;
        st.color.strength = 0.001;
        st.color.color = {1, 0.5, 0};
        flinch::render_frame(src, faint, st, {}, flinch::Border::Transparent);
        float jump = 0.0f;
        for (size_t i = 0; i < dst.px.size(); ++i) jump = std::max(jump, std::abs(faint.px[i].a - dst.px[i].a));
        // (Without Color, the move and a still zoom are one resampling: edges are a little sharper.)
        CHECK(jump < (zoomed == 1 ? 0.05f : 0.02f));
    }
}

void test_motion_blur_spreads_energy() {
    flinch::Image src(40, 3);
    src.at(10, 1) = {1, 1, 1, 1};
    flinch::Image dst(40, 3);
    flinch::FrameState st;
    st.slide.active = st.slide.motion_blur = true;
    st.slide.main = {{0, 0}, {10, 0}};  // from t-1 (0 px) to t (10 px)
    flinch::render_frame(src, dst, st, {}, flinch::Border::Transparent);
    float total = 0;
    int lit = 0;
    for (int x = 0; x < 40; ++x) {
        total += dst.at(x, 1).r;
        lit += dst.at(x, 1).r > 0.01f;
    }
    CHECK(near(total, 1.0f, 0.05f));  // energy is preserved
    CHECK(lit >= 8);                  // and spread along the trail
}

void test_blur_and_tone() {
    flinch::Image img(21, 5);
    img.at(10, 2) = {1, 1, 1, 1};
    flinch::BlurState b;
    b.active = true;
    b.size_x = 10;  // reaches 10 px to each side in X
    b.opacity = 1;
    b.boost = 1;
    b.mode = flinch::BlendMode::None;  // the blur alone
    flinch::FrameState st;
    st.blur = b;
    flinch::Image dst(21, 5);
    flinch::render_frame(img, dst, st, {}, flinch::Border::Transparent);
    CHECK(near(dst.at(10, 2).r, 1.0f / 11));
    CHECK(near(dst.at(15, 2).r, 6.0f / 121));  // triangular falloff
    CHECK(near(dst.at(19, 2).r, 2.0f / 121));
    CHECK(near(dst.at(10, 1).r, 0.0f));  // no vertical blur

    // Normal puts the blur over the sharp image, which stays visible inside the halo.
    st.blur.mode = flinch::BlendMode::Normal;
    flinch::render_frame(img, dst, st, {}, flinch::Border::Transparent);
    CHECK(near(dst.at(10, 2).r, 1.0f) && near(dst.at(15, 2).r, 6.0f / 121));

    flinch::Image flat(4, 4);
    for (auto& p : flat.px) p = {0.2f, 0.2f, 0.2f, 1};
    flinch::FrameState light;
    light.light.active = true;
    light.light.gain = 2.0;
    flinch::Image out(4, 4);
    flinch::render_frame(flat, out, light, {}, flinch::Border::Mirror);
    CHECK(near(out.at(1, 1).r, 0.4f) && near(out.at(1, 1).a, 1.0f));
}

flinch::Pixel render_pixel(const flinch::Pixel& in, const flinch::FrameState& st) {
    flinch::Image src(4, 4), dst(4, 4);
    for (auto& p : src.px) p = in;
    flinch::render_frame(src, dst, st, {}, flinch::Border::Mirror);
    return dst.at(1, 1);
}

// Reference values measured in After Effects on gray levels (gain 0.3765).
void test_darker_adds_contrast() {
    flinch::FrameState st;
    st.light.active = true;
    st.light.gain = 0.3765;
    CHECK(near(render_pixel({1, 1, 1, 1}, st).r, 0.565f, 0.004f));
    CHECK(near(render_pixel({0.5f, 0.5f, 0.5f, 1}, st).r, 0.188f, 0.004f));
    CHECK(near(render_pixel({0.2f, 0.2f, 0.2f, 1}, st).r, 0.0f));
    CHECK(near(render_pixel({0, 0, 0, 0}, st).a, 0.0f));
}

void test_color_keeps_brightness() {
    flinch::FrameState st;
    st.color.active = true;
    st.color.strength = 0.69;
    st.color.color = {1.0, 162.0 / 255.0, 0.0};
    const flinch::Pixel mid = render_pixel({0.5f, 0.5f, 0.5f, 1}, st);
    CHECK(near(mid.r, 0.659f, 0.01f) && near(mid.g, 0.533f, 0.01f) && near(mid.b, 0.314f, 0.01f));
    CHECK(near(mid.r + mid.g + mid.b, 1.5f, 0.01f));
    const flinch::Pixel white = render_pixel({1, 1, 1, 1}, st);
    CHECK(near(white.r, 1) && near(white.g, 1) && near(white.b, 1));
    // Premultiplied: half the alpha gives half the values.
    const flinch::Pixel half = render_pixel({0.25f, 0.25f, 0.25f, 0.5f}, st);
    CHECK(near(half.r, mid.r * 0.5f) && near(half.g, mid.g * 0.5f) && near(half.b, mid.b * 0.5f));
}

void test_blur_transfer_modes() {
    flinch::FrameState st;
    st.blur.active = true;
    st.blur.opacity = 1;
    auto value = [&](flinch::BlendMode m, float v) {
        st.blur.mode = m;
        return render_pixel({v, v, v, 1}, st).r;  // flat image: the blurred copy equals the base
    };
    using flinch::BlendMode;
    CHECK(near(value(BlendMode::None, 0.4f), 0.4f));
    CHECK(near(value(BlendMode::Normal, 0.4f), 0.4f));
    CHECK(near(value(BlendMode::Screen, 0.4f), 0.64f));
    CHECK(near(value(BlendMode::Add, 0.4f), 0.8f));
    CHECK(near(value(BlendMode::Multiply, 0.4f), 0.16f));
    CHECK(near(value(BlendMode::Overlay, 0.4f), 0.32f));
    CHECK(near(value(BlendMode::Overlay, 0.8f), 0.92f));
    st.blur.opacity = 0.5;
    CHECK(near(value(BlendMode::Add, 0.4f), 0.6f));
}

// Aspect: 1 is horizontal, -1 vertical (verified against Twitch).
void test_blur_aspect() {
    flinch::Params p;
    p.speed = 20;
    p.blur_aspect = 1;
    for (int f = 0; f < 60; ++f) {
        const flinch::BlurState b = flinch::evaluate(p, f, 30, 100, 100).blur;
        if (b.active) CHECK(b.size_x > 0 && b.size_y < 1e-6 * b.size_x);
    }
}

void test_blur_holdout() {
    flinch::FrameState st;
    st.blur.active = true;
    st.blur.opacity = 1;
    st.blur.mode = flinch::BlendMode::None;
    st.blur.holdout = 0.5;
    st.blur.holdout_sharpness = 2;
    CHECK(near(render_pixel({0.6f, 0.6f, 0.6f, 1}, st).r, 0.6f));      // bright: untouched
    // Weight (0.25/0.5)² = 0.25 on both the color and the alpha.
    const flinch::Pixel dim = render_pixel({0.25f, 0.25f, 0.25f, 1}, st);
    CHECK(near(dim.a, 0.25f));
    CHECK(near(flinch::unpremultiply(dim).r, 0.0625f));
}

void test_straight_alpha() {
    const flinch::Pixel p = flinch::premultiply({0.8f, 0.4f, 0.2f, 0.25f});
    CHECK(near(p.r, 0.2f) && near(p.a, 0.25f));
    const flinch::Pixel q = flinch::unpremultiply(p);
    CHECK(near(q.r, 0.8f) && near(q.g, 0.4f) && near(q.b, 0.2f) && near(q.a, 0.25f));
    CHECK(flinch::unpremultiply({0, 0, 0, 0}).r == 0.0f);
}

void test_lens_blur() {
    flinch::FrameState st;
    st.blur.active = true;
    st.blur.opacity = 1;
    st.blur.mode = flinch::BlendMode::None;
    for (double radius : {5.0, 40.0}) {  // full resolution and reduced
        st.blur.lens_radius = radius;
        flinch::Image src(161, 161), dst(161, 161);
        const int hs = radius > 5.0 ? 2 : 0;  // a source much smaller than the disc
        for (int y = 80 - hs; y <= 80 + hs; ++y)
            for (int x = 80 - hs; x <= 80 + hs; ++x) src.at(x, y) = {1, 1, 1, 1};
        flinch::render_frame(src, dst, st, {}, flinch::Border::Transparent);
        float total = 0;
        for (const auto& p : dst.px) total += p.r * p.r;  // the disc averages squared colors
        CHECK(near(total, float((2 * hs + 1) * (2 * hs + 1)), 0.02f * total));  // energy is preserved
        CHECK(near(dst.at(80 + int(radius * 0.6), 80).r, dst.at(80, 80).r, 0.01f * dst.at(80, 80).r));  // flat disc
        CHECK(near(dst.at(80 + int(radius) + 10, 80).r, 0.0f));
    }
    // Half black, half white: averaging squared colors favors the highlight.
    st.blur.lens_radius = 5;
    flinch::Image src(60, 60), dst(60, 60);
    for (int y = 0; y < 60; ++y)
        for (int x = 0; x < 60; ++x) src.at(x, y) = x < 30 ? flinch::Pixel{0, 0, 0, 1} : flinch::Pixel{1, 1, 1, 1};
    flinch::render_frame(src, dst, st, {}, flinch::Border::Mirror);
    CHECK(near(dst.at(5, 30).r, 0.0f) && near(dst.at(55, 30).r, 1.0f));
    CHECK(dst.at(29, 30).r > 0.6f && dst.at(29, 30).r < 0.75f);  // about √0.5
}

}  // namespace

// In Classic the zoomed picture slides; in OG Twitch the picture slides, then zooms.
void test_order_of_slide_and_scale() {
    flinch::Image src(64, 64);
    for (int y = 30; y < 34; ++y)
        for (int x = 30; x < 34; ++x) src.at(x, y) = {1, 1, 1, 1};
    flinch::FrameState st;
    st.slide.active = st.scale.active = true;
    st.slide.main = {{8, 0}, {8, 0}};
    st.scale.factor = st.scale.factor_from = st.scale.factor_to = 0.5;
    st.scale.origin = {32, 32};
    auto center = [&](bool twitch_order) {
        st.style = twitch_order ? flinch::Style::Twitch : flinch::Style::Classic;
        flinch::Image dst(64, 64);
        flinch::render_frame(src, dst, st, {}, flinch::Border::Transparent);
        double sum = 0, at = 0;
        for (int x = 0; x < 64; ++x) sum += dst.at(x, 32).a, at += dst.at(x, 32).a * (x + 0.5);
        return at / sum;
    };
    CHECK(std::abs(center(false) - 40.0) < 0.01);
    CHECK(std::abs(center(true) - 48.0) < 0.01);
}

// Both ends of the zoom blur must read the picture itself, not a mirrored edge.
void test_scale_motion_blur_edges() {
    flinch::Image src(120, 80);
    for (int y = 0; y < 80; ++y)
        for (int x = 0; x < 120; ++x) src.at(x, y) = {x / 120.0f, y / 80.0f, 0, 1};
    flinch::FrameState st;
    st.scale.active = st.scale.motion_blur = true;
    st.scale.factor = st.scale.factor_from = 0.5;
    st.scale.factor_to = 1.0;
    // On a ramp the result is the ramp seen at the mean zoom factor.
    const double mean = 0.75;
    for (double origin : {60.0, -100.0}) {
        st.scale.origin = {origin, 40};
        flinch::Image dst(120, 80);
        flinch::render_frame(src, dst, st, {}, flinch::Border::Clamp);
        for (int x : {30, 90, 117}) {
            const double lowest = origin + (x + 0.5 - origin) * 0.5;
            if (lowest < 0.5) continue;  // reads past the edge of the picture
            CHECK(std::abs(dst.at(x, 40).r - (origin + (x + 0.5 - origin) * mean - 0.5) / 120) < 0.01);
        }
    }
}

// Expand keeps the whole picture: nothing is cut at the layer edges.
void test_expand_margins() {
    flinch::Params p;
    p.speed = 8;
    p.color.enabled = p.light.enabled = p.time.enabled = false;
    p.scale_origin = {20, 10};
    p.scale_motion_blur = 50;
    p.slide_rgb_split = 40;
    const int w = 64, h = 40;
    for (auto mode : {flinch::Style::Classic, flinch::Style::Twitch, flinch::Style::Modern})
        for (int f = 0; f < 40; ++f) {
            flinch::FrameState st = flinch::evaluate(p, f, 30, w, h, mode);
            if (!st.any_active()) continue;
            const flinch::Margins m = flinch::expand_margins(st, w, h, 1.0);
            flinch::Image canvas(w + m.left + m.right, h + m.top + m.bottom), dst(canvas.width, canvas.height);
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x) canvas.at(x + m.left, y + m.top) = {1, 1, 1, 1};
            st.place_layer(m.left, m.top);
            flinch::render_frame(canvas, dst, st, {}, flinch::Border::Expand);
            float edge = 0;
            for (int x = 0; x < dst.width; ++x) edge = std::max({edge, dst.at(x, 0).a, dst.at(x, dst.height - 1).a});
            for (int y = 0; y < dst.height; ++y) edge = std::max({edge, dst.at(0, y).a, dst.at(dst.width - 1, y).a});
            CHECK(edge < 0.02f);
        }
}

// OG Twitch in 8 and 16 bits: light past white does not feed the blur.
bool near_pixel(const flinch::Pixel& p, float r, float g, float b) {
    return std::abs(p.r - r) < 1e-3f && std::abs(p.g - g) < 1e-3f && std::abs(p.b - b) < 1e-3f;
}

void test_clip_to_white() {
    flinch::Image src(41, 9);
    for (int y = 0; y < 9; ++y) src.at(20, y) = {1, 1, 1, 1};
    flinch::FrameState st;
    st.light.active = st.blur.active = true;
    st.light.gain = 4;
    st.blur.size_x = 4;
    st.blur.opacity = 1;
    st.blur.mode = flinch::BlendMode::None;
    flinch::Image open(41, 9), clipped(41, 9);
    flinch::render_frame(src, open, st, {}, flinch::Border::Mirror);
    st.clip = true;
    flinch::render_frame(src, clipped, st, {}, flinch::Border::Mirror);
    CHECK(clipped.at(20, 4).r < 0.4f && std::abs(open.at(20, 4).r - 4 * clipped.at(20, 4).r) < 1e-4f);
}

// Twitch order: in overexposed areas Color fills each channel up to white and hands the rest to
// the next one, and only then the colors are clipped.
void test_color_on_overexposed_light() {
    flinch::Image src(4, 4), dst(4, 4);
    for (auto& p : src.px) p = {0.0f, 0.1f, 0.25f, 1.0f};
    flinch::FrameState st;
    st.style = flinch::Style::Twitch;
    st.clip = true;
    st.light.active = st.color.active = true;
    st.light.gain = 7.4;  // 0, 0.74, 1.85
    st.color.strength = 1.0;
    st.color.color = {1.0, 0.635, 0.0};
    flinch::render_frame(src, dst, st, {}, flinch::Border::Mirror);
    const flinch::Pixel p = dst.at(1, 1);
    const float third = (0.74f * 0.365f + 1.85f) / 3.0f;  // what the tint removed, in three parts
    CHECK(std::abs(p.r - third) < 1e-3f);
    CHECK(std::abs(p.g - 1.0f) < 1e-3f);
    CHECK(std::abs(p.b - (3.0f * third - third - (1.0f - 0.74f * 0.635f))) < 1e-3f);
}

// The same without the clip (32-bit projects): the filtered color stops at white and the
// mix keeps the rest of what Light made brighter.
void test_color_on_overexposed_light_in_float() {
    flinch::Image src(4, 4), dst(4, 4);
    for (auto& p : src.px) p = {1.0f, 1.0f, 1.0f, 1.0f};
    flinch::FrameState st;
    st.style = flinch::Style::Twitch;
    st.light.active = st.color.active = true;
    st.light.gain = 1.5;
    st.color.strength = 0.8;
    st.color.color = {1.0, 0.635, 0.0};
    flinch::render_frame(src, dst, st, {}, flinch::Border::Mirror);
    CHECK(near_pixel(dst.at(1, 1), 1.1f, 1.1f, 1.1f));  // 1.5 mixed with white
}

// Twitch order: the RGB split comes before Color, so the fringes get the tint too.
void test_color_tints_the_split() {
    flinch::Image src(60, 8), dst(60, 8);
    for (auto& p : src.px) p = {0, 0, 0, 1};
    for (int y = 0; y < 8; ++y) src.at(30, y) = {1, 1, 1, 1};
    flinch::FrameState st;
    st.style = flinch::Style::Twitch;
    st.color.active = st.slide.active = st.slide.rgb_split = true;
    st.color.strength = 1.0;
    st.color.color = {1.0, 1.0, 0.0};
    st.slide.channel[0] = {{-10, 0}, {-10, 0}};
    st.slide.channel[1] = {{0, 0}, {0, 0}};
    st.slide.channel[2] = {{10, 0}, {10, 0}};
    st.slide.split_amount = 1.0;
    flinch::render_frame(src, dst, st, {}, flinch::Border::Mirror);
    CHECK(near_pixel(dst.at(20, 4), 1, 0, 0) && near_pixel(dst.at(30, 4), 0, 1, 0));
    // The yellow filter turns blue light into gray.
    const float third = 1.0f / 3.0f;
    CHECK(near_pixel(dst.at(40, 4), third, third, third));
}

// Modern: a picture on its path, still unless told otherwise.
flinch::FrameState modern_state(double lens) {
    flinch::FrameState st;
    st.style = flinch::Style::Modern;
    st.modern.lens = lens;
    st.modern.center = {60, 40};
    st.modern.half_width = 60;
    st.modern.glow_size = 6;
    return st;
}

flinch::Image flat(int w, int h, flinch::Pixel p) {
    flinch::Image img(w, h);
    for (auto& q : img.px) q = p;
    return img;
}

void test_modern_keeps_flat_colors() {
    const flinch::Image src = flat(120, 80, {0.3f, 0.2f, 0.1f, 0.5f});
    flinch::FrameState st = modern_state(1);
    st.modern.moving = st.modern.blurred = st.modern.split = st.slide.active = true;
    st.modern.shift[0] = {14, 3};
    st.modern.shift[2] = {-9, -8};
    st.modern.fringe = 5;
    for (int i = 0; i <= flinch::kPathSteps; ++i) st.modern.path[i] = {{i * 3.0, i * i * 1.0}, 1.0 - i * 0.02};
    flinch::Image dst(120, 80);
    flinch::render_frame(src, dst, st, {}, flinch::Border::Mirror);
    for (const auto& p : dst.px) CHECK(near_pixel(p, 0.3f, 0.2f, 0.1f) && near(p.a, 0.5f, 1e-3f));
}

// The motion blur goes around the corner of its path, not straight from end to end.
void test_modern_follows_the_path() {
    flinch::Image src = flat(120, 80, {0, 0, 0, 1}), dst(120, 80);
    for (int y = 38; y < 42; ++y)
        for (int x = 28; x < 32; ++x) src.at(x, y) = {1, 1, 1, 1};
    flinch::FrameState st = modern_state(1);
    st.modern.moving = st.modern.blurred = st.slide.active = true;
    for (int i = 0; i <= 8; ++i) st.modern.path[i].offset = {std::min(i, 4) * 10.0, std::max(0, i - 4) * -8.0};
    flinch::render_frame(src, dst, st, {}, flinch::Border::Mirror);
    CHECK(dst.at(50, 40).r > 0.1f && dst.at(70, 20).r > 0.1f);  // both legs
    CHECK(dst.at(50, 24).r < 0.01f);                            // the straight line
}

// RGB Split: three clean copies without Lens Look, a rainbow with it.
void test_modern_split() {
    flinch::Image src = flat(121, 81, {0, 0, 0, 1});
    for (int y = 0; y < 81; ++y) src.at(60, y) = {1, 1, 1, 1};
    flinch::Image copies(121, 81), rainbow(121, 81);
    flinch::FrameState st = modern_state(0);
    st.modern.split = st.slide.active = true;
    st.modern.shift[0] = {-20, 0};
    st.modern.shift[2] = {20, 0};
    flinch::render_frame(src, copies, st, {}, flinch::Border::Mirror);
    CHECK(near_pixel(copies.at(40, 40), 1, 0, 0) && near_pixel(copies.at(60, 40), 0, 1, 0) &&
          near_pixel(copies.at(80, 40), 0, 0, 1) && near_pixel(copies.at(50, 40), 0, 0, 0));
    st.modern.lens = 1;
    flinch::render_frame(src, rainbow, st, {}, flinch::Border::Mirror);
    const flinch::Pixel yellow = rainbow.at(50, 40);
    CHECK(yellow.r > 0.05f && yellow.g > 0.05f && yellow.b < 0.5f * yellow.r);

    // The lens parts the colors farther at the sides than in the middle.
    st.modern.shift[0] = st.modern.shift[2] = {};
    st.modern.center = {60.5, 40.5};
    st.modern.fringe = 8;
    flinch::render_frame(src, rainbow, st, {}, flinch::Border::Mirror);
    CHECK(std::min({rainbow.at(60, 40).r, rainbow.at(60, 40).g, rainbow.at(60, 40).b}) > 0.97f);
    flinch::Image side = flat(121, 81, {0, 0, 0, 1});
    for (int y = 0; y < 81; ++y) side.at(110, y) = {1, 1, 1, 1};
    flinch::render_frame(side, rainbow, st, {}, flinch::Border::Mirror);
    CHECK(rainbow.at(113, 40).r > 2 * rainbow.at(113, 40).b && rainbow.at(107, 40).b > 2 * rainbow.at(107, 40).r);
}

void test_modern_glow() {
    flinch::Image src = flat(120, 80, {0, 0, 0, 1});
    for (int y = 30; y < 50; ++y)
        for (int x = 50; x < 70; ++x) src.at(x, y) = {0.95f, 0.95f, 0.95f, 1};
    src.at(5, 5) = {0.3f, 0.3f, 0.3f, 1};
    flinch::FrameState st = modern_state(1);
    st.light.active = true;
    st.light.gain = 2;
    flinch::Image dst(120, 80);
    flinch::render_frame(src, dst, st, {}, flinch::Border::Mirror);
    CHECK(dst.at(46, 40).r > 0.2f && dst.at(46, 40).r >= dst.at(46, 40).b);  // a halo, on the warm side
    CHECK(dst.at(46, 40).r > dst.at(38, 40).r);
    CHECK(dst.at(60, 40).r <= 1.0f && dst.at(5, 5).r < 0.45f);  // no burnt highlights; shadows only lift
    for (size_t i = 0; i < src.px.size(); ++i) CHECK(dst.px[i].r >= src.px[i].r - 1e-5f);

    // Lens Look at 0, and Light when it darkens, are a plain gain.
    st.modern.lens = 0;
    flinch::render_frame(src, dst, st, {}, flinch::Border::Mirror);
    CHECK(near(dst.at(5, 5).r, 0.6f) && near(dst.at(46, 40).r, 0.0f));
    flinch::FrameState classic = st;
    classic.style = flinch::Style::Classic;
    st.modern.lens = 1;
    st.light.gain = classic.light.gain = 0.5;
    flinch::Image plain(120, 80);
    flinch::render_frame(src, dst, st, {}, flinch::Border::Mirror);
    flinch::render_frame(src, plain, classic, {}, flinch::Border::Mirror);
    CHECK(near(dst.at(60, 40).r, plain.at(60, 40).r) && near(dst.at(5, 5).r, plain.at(5, 5).r));
}

// On a transparent layer the glow never darkens what is behind it, nor in 32 bits what is
// already brighter than white.
void test_modern_glow_on_transparency() {
    flinch::Image src(120, 80);
    for (int y = 30; y < 50; ++y)
        for (int x = 50; x < 70; ++x) src.at(x, y) = {3, 1, 1, 1};
    flinch::FrameState st = modern_state(1);
    st.light.active = true;
    st.light.gain = 1.8;
    flinch::Image dst(120, 80);
    flinch::render_frame(src, dst, st, {}, flinch::Border::Mirror);
    CHECK(dst.at(46, 40).a > 0.1f && dst.at(60, 40).r >= 3.0f);
    for (const auto& p : dst.px) CHECK(std::max({p.r, p.g, p.b}) + (1 - p.a) >= 1.0f - 1e-4f);
}

// A preview at half resolution shows the same picture.
void test_modern_at_half_resolution() {
    flinch::Image full(240, 160), half(120, 80);
    auto paint = [](flinch::Image& img, double k) {
        for (int y = 0; y < img.height; ++y)
            for (int x = 0; x < img.width; ++x) {
                const double u = (x + 0.5) / k, v = (y + 0.5) / k;
                const float light = float(0.5 + 0.45 * std::sin(u / 17) * std::cos(v / 13));
                img.at(x, y) = {light, light * 0.8f, 0.4f, 1};
            }
    };
    paint(full, 1);
    paint(half, 0.5);
    flinch::Params p;
    p.speed = 5;
    p.scale_motion_blur = 100;
    p.scale_origin = {120, 80};
    p.slide.amount = 15;
    p.slide_rgb_split = 40;
    p.blur.enabled = p.time.enabled = false;
    for (int f = 0; f < 30; ++f) {
        const flinch::FrameState st = flinch::evaluate(p, f, 30, 240, 160, flinch::Style::Modern);
        flinch::Image a(240, 160), b(120, 80);
        flinch::render_frame(full, a, st, {}, flinch::Border::Mirror);
        flinch::render_frame(half, b, st, {0, 0, 0.5}, flinch::Border::Mirror);
        double sum = 0;
        for (int y = 0; y < 80; ++y)
            for (int x = 0; x < 120; ++x) {
                const float mean = (a.at(2 * x, 2 * y).r + a.at(2 * x + 1, 2 * y).r + a.at(2 * x, 2 * y + 1).r +
                                    a.at(2 * x + 1, 2 * y + 1).r) / 4;
                sum += std::abs(mean - b.at(x, y).r);
            }
        CHECK(sum / (120 * 80) < 0.02);
    }
}

// Images start with whatever was in memory: the render must write every pixel before reading it.
void test_ignores_old_memory() {
    const int w = 96, h = 54;
    flinch::Image src(w, h);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const float a = x < 20 ? 0.0f : 1.0f;
            src.at(x, y) = {a * float(x) / w, a * float(y) / h, a * float((x / 8 + y / 8) % 2), a};
        }
    auto poison = [&](float v) {
        std::vector<flinch::Image> images;
        for (int i = 0; i < 8; ++i)
            for (int shrink = 1; shrink <= 2; ++shrink) {
                images.push_back(flinch::Image::blank(w / shrink, h / shrink));
                for (flinch::Pixel& p : images.back().px) p = {v, v, v, v};
            }
    };
    for (auto style : {flinch::Style::Classic, flinch::Style::Twitch, flinch::Style::Modern})
        for (int border = 1; border <= 5; ++border)
            for (int kind = 0; kind < 16; ++kind) {
                flinch::Params p;
                p.speed = 12;
                p.time.enabled = false;
                p.slide.enabled = kind & 1;
                p.scale.enabled = kind & 2;
                p.light.enabled = p.color.enabled = kind & 4;
                p.blur.enabled = kind & 8;
                p.blur_lens = border % 2;
                p.slide_rgb_split = border > 2 ? 50 : 0;
                p.slide_motion_blur = border == 4 ? 0 : 100;
                p.scale_motion_blur = border > 1 ? 60 : 0;
                p.scale_origin = {border == 3 ? -20.0 : 40.0, 30};
                for (int f = 3; f < 12; f += 4) {
                    const flinch::FrameState st = flinch::evaluate(p, f, 30, w, h, style);
                    if (!st.any_active()) continue;
                    // The output is only a part of the layer.
                    const flinch::Placement pl{7, 5, 1.0};
                    flinch::Image clean(70, 40), dirty = flinch::Image::blank(70, 40);
                    for (flinch::Pixel& px : dirty.px) px = {NAN, NAN, NAN, NAN};
                    poison(0.0f);
                    flinch::render_frame(src, clean, st, pl, flinch::Border(border));
                    poison(NAN);
                    flinch::render_frame(src, dirty, st, pl, flinch::Border(border));
                    bool same = true;
                    for (size_t i = 0; i < clean.px.size(); ++i) {
                        const flinch::Pixel &a = clean.px[i], &b = dirty.px[i];
                        same = same && a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
                    }
                    CHECK(same);
                }
            }
}

int main() {
    test_ignores_old_memory();
    test_modern_keeps_flat_colors();
    test_modern_follows_the_path();
    test_modern_split();
    test_modern_glow();
    test_modern_glow_on_transparency();
    test_modern_at_half_resolution();
    test_identity_when_idle();
    test_slide_shifts_image();
    test_borders();
    test_scale_zooms_about_origin();
    test_rgb_split_separates_channels();
    test_split_trail_has_no_dark_veil();
    test_motion_blur_spreads_energy();
    test_blur_and_tone();
    test_darker_adds_contrast();
    test_color_keeps_brightness();
    test_blur_transfer_modes();
    test_blur_aspect();
    test_blur_holdout();
    test_straight_alpha();
    test_lens_blur();
    test_order_of_slide_and_scale();
    test_scale_motion_blur_edges();
    test_expand_margins();
    test_clip_to_white();
    test_color_on_overexposed_light();
    test_color_on_overexposed_light_in_float();
    test_color_tints_the_split();
    if (g_failures) {
        std::fprintf(stderr, "%d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("All render tests passed\n");
    return 0;
}
