// FlinchGpuRender.h — turns a FrameState into GPU passes.
//
// Independent of After Effects: the plugin and tools/gpu_check both use it, so
// the GPU path can be compared against the CPU renderer outside AE.
// Mirrors flinch::render_frame (core/include/flinch_render.h).
#pragma once

#include <algorithm>
#include <cmath>

#include "FlinchGpu.h"
#include "flinch_core.h"
#include "flinch_render.h"

namespace flinch::gpu {

// A float4 GPU buffer; pitch in pixels.
struct Buffer {
    void* mem = nullptr;
    int width = 0, height = 0, pitch = 0;
};

// Provides temporary buffers for one render; frees them when destroyed.
class Scratch {
public:
    virtual ~Scratch() = default;
    virtual bool alloc(int width, int height, Buffer& out) = 0;
};

// Where the input and output buffers sit on the whole-layer canvas.
struct Layout {
    int canvas_w = 0, canvas_h = 0;
    int canvas_left = 0, canvas_top = 0;  // canvas corner, in layer coords
    int in_ox = 0, in_oy = 0;             // input buffer corner, in canvas coords
    double out_ox = 0, out_oy = 0;        // output pixel (0,0), in canvas coords
    double pixel_scale = 1.0;             // downsample factor
    int border = 1;                       // flinch::Border value
    bool show_twitch_only = false;
};

namespace detail {

inline void set_segment(FlinchGeoParams& p, int k, const Segment& s, double scale) {
    p.seg[4 * k + 0] = float(s.from.x * scale);
    p.seg[4 * k + 1] = float(s.from.y * scale);
    p.seg[4 * k + 2] = float(s.to.x * scale);
    p.seg[4 * k + 3] = float(s.to.y * scale);
}

// One geometry pass whose motion blur covers `travel` pixels at most. A long blur would take
// hundreds of samples per pixel: instead, a few far apart are taken first, and a second pass
// smears the result over the distance between them. Only the square root of the samples is left.
inline bool trace(Backend& gpu, Scratch& scratch, const Buffer& in, const Buffer& out, FlinchGeoParams p,
                  double travel) {
    p.out_w = out.width;
    p.out_h = p.apart_out ? out.height / 2 : out.height;
    p.out_pitch = out.pitch;
    p.samples = p.slide_blur || p.zoom_blur ? std::clamp(int(std::ceil(travel)), 2, 1024) : 1;
    p.u_step = 1.0f / float(std::max(1, p.samples - 1));
    if (p.samples <= 8) return gpu.geometry(in.mem, out.mem, p);

    const int far_apart = int(std::ceil(std::sqrt(double(p.samples))));
    const int close = (p.samples + far_apart - 1) / far_apart;
    const double step = 1.0 / (far_apart * close - 1);  // between samples, once both passes are done
    // An output pixel at v reads the source along v·a + b, from u = 0 to 1. The second pass covers
    // (close − 1) steps of that, divided by `a` because it works on the output.
    const double a0 = p.twitch_order && p.slide_blur ? 1.0 : p.scale_now;
    const double a1 = p.twitch_order && p.slide_blur ? 1.0 : p.zoom_blur ? p.scale_to : p.scale_now;
    const double share = (close - 1) * step * 2.0 / (a0 + a1), slope = (a1 - a0) * share;
    double gap[4][2], widest = 0.0;  // the constant part, for each segment and axis
    for (int s = 0; s < 4; ++s)
        for (int axis = 0; axis < 2; ++axis) {
            const double from = p.seg[4 * s + axis], to = p.seg[4 * s + 2 + axis];
            const double origin = axis ? p.origin_y : p.origin_x, start = axis ? p.out_oy : p.out_ox;
            double b = origin * (a0 - a1);
            if (p.slide_blur) b = p.twitch_order ? to - from : b + to * a0 - from * a1;
            else if (!p.twitch_order) b += to * (a0 - a1);
            gap[s][axis] = b * share;
            for (double v : {start, start + (axis ? p.out_h : p.out_w)})
                widest = std::max(widest, std::abs(slope * v + gap[s][axis]));
        }
    const int margin = int(std::ceil(0.5 * widest)) + 2;
    const int apart_w = out.width + 2 * margin, apart_h = p.out_h + 2 * margin;
    Buffer apart;
    if (!scratch.alloc(apart_w, p.split ? 2 * apart_h : apart_h, apart)) return false;
    FlinchGeoParams first = p;
    first.apart_out = p.split;
    first.out_w = apart_w;
    first.out_h = apart_h;
    first.out_pitch = apart.pitch;
    first.out_ox = p.out_ox - float(margin);
    first.out_oy = p.out_oy - float(margin);
    first.samples = far_apart;
    first.u_first = float(0.5 * (close - 1) * step);
    first.u_step = float(close * step);
    first.unpremultiply = 0;
    if (!gpu.geometry(in.mem, apart.mem, first)) return false;

    FlinchGeoParams smear{};
    smear.out_w = out.width;
    smear.out_h = p.out_h;
    smear.out_pitch = out.pitch;
    smear.in_w = smear.canvas_w = apart_w;
    smear.in_h = smear.canvas_h = apart_h;
    smear.in_pitch = apart.pitch;
    smear.border = int(Border::Clamp);
    smear.out_ox = smear.out_oy = float(margin);
    smear.split = smear.apart_in = p.split;
    smear.apart_out = p.apart_out;
    smear.slide_blur = smear.zoom_blur = 1;
    smear.samples = close;
    smear.u_step = 1.0f / float(close - 1);
    smear.unpremultiply = p.unpremultiply;
    // From v − d/2 to v + d/2, written as a zoom around 0 plus a displacement.
    const double f0 = 1.0 - 0.5 * slope, f1 = 1.0 + 0.5 * slope;
    smear.scale_now = float(f0);
    smear.scale_to = float(f1);
    for (int s = 0; s < 4; ++s)
        for (int axis = 0; axis < 2; ++axis) {
            const double corner = axis ? first.out_oy : first.out_ox, half = 0.5 * (gap[s][axis] + slope * corner);
            smear.seg[4 * s + axis] = float(-half / f1);
            smear.seg[4 * s + 2 + axis] = float(half / f0);
        }
    return gpu.geometry(apart.mem, out.mem, smear);
}

inline double segment_length(const Segment& s, double scale) {
    return std::hypot(s.from.x - s.to.x, s.from.y - s.to.y) * scale;
}

// Replaces `img` with the result of one blur pass, `w` × `h` in size.
inline bool blur_pass(Backend& gpu, Scratch& scratch, Buffer& img, FlinchBlurParams p, int mode, int w, int h) {
    Buffer dst;
    if (!scratch.alloc(w, h, dst)) return false;
    p.mode = mode;
    p.w = w;
    p.h = h;
    p.src_w = img.width;
    p.src_h = img.height;
    p.src_pitch = img.pitch;
    p.dst_pitch = dst.pitch;
    if (!gpu.blur(img.mem, dst.mem, p)) return false;
    img = dst;
    return true;
}

// Two boxes per axis: a triangular falloff.
inline bool soft_blur(Backend& gpu, Scratch& scratch, Buffer& img, double half_x, double half_y) {
    for (int pass = 0; pass < 4; ++pass) {
        const bool horizontal = pass < 2;
        const double half = horizontal ? half_x : half_y;
        if (half < kMinBlur) continue;
        FlinchBlurParams p{};
        p.half_width = float(half);
        if (!blur_pass(gpu, scratch, img, p, horizontal ? FLINCH_BLUR_BOX_X : FLINCH_BLUR_BOX_Y, img.width, img.height))
            return false;
    }
    return true;
}

// Scale and Slide in Modern, from `in` to `out`. `g` holds the layout and reads straight colors.
inline bool modern_geometry(Backend& gpu, Scratch& scratch, const FrameState& st, const Layout& l, FlinchGeoParams g,
                            const Buffer& in, const Buffer& out) {
    namespace cpu = flinch::detail;
    const ModernState& m = st.modern;
    const double k = l.pixel_scale;
    if (!m.moving && !m.split) return gpu.geometry(in.mem, out.mem, g);
    g.premultiply = 2;
    g.origin_x = float(st.scale.origin.x * k - l.canvas_left);
    g.origin_y = float(st.scale.origin.y * k - l.canvas_top);
    Buffer source = in;
    // Runs a pass whose result, the whole layer in light, is what the next one reads.
    auto pass_between = [&](FlinchGeoParams p) {
        Buffer to;
        if (!scratch.alloc(l.canvas_w, l.canvas_h, to)) return false;
        p.out_w = l.canvas_w;
        p.out_h = l.canvas_h;
        p.out_pitch = to.pitch;
        p.out_ox = p.out_oy = 0.0f;
        p.unpremultiply = 0;
        if (!gpu.geometry(source.mem, to.mem, p)) return false;
        source = to;
        g.in_w = l.canvas_w;
        g.in_h = l.canvas_h;
        g.in_pitch = to.pitch;
        g.in_ox = g.in_oy = 0;
        g.premultiply = 0;
        return true;
    };
    if (m.moving) {
        const cpu::PathPlan plan = cpu::plan_path(st, l.canvas_w, l.canvas_h, {g.origin_x, g.origin_y}, k);
        if (plan.smear.x != 0.0 || plan.smear.y != 0.0) {
            FlinchGeoParams smear = g;
            smear.slide_blur = 1;
            smear.seg[0] = float(-0.5 * plan.smear.x);
            smear.seg[1] = float(-0.5 * plan.smear.y);
            smear.seg[2] = -smear.seg[0];
            smear.seg[3] = -smear.seg[1];
            smear.border = int(cpu::trail_border(Border(l.border)));
            smear.samples = std::clamp(int(std::ceil(std::hypot(plan.smear.x, plan.smear.y))), 2, 32);
            smear.u_step = 1.0f / float(smear.samples - 1);
            if (!pass_between(smear)) return false;
        }
        FlinchGeoParams path = g;
        path.mode = FLINCH_GEO_PATH;
        path.samples = plan.samples;
        path.nearest = plan.samples > cpu::kFewSamples ? 1 : 0;
        for (int i = 0; i <= kPathSteps; ++i) {
            path.path[3 * i + 0] = float(m.path[i].offset.x * k);
            path.path[3 * i + 1] = float(m.path[i].offset.y * k);
            path.path[3 * i + 2] = float(m.path[i].factor);
        }
        if (!m.split) {
            path.from_light = 1;
            return gpu.geometry(source.mem, out.mem, path);
        }
        if (!pass_between(path)) return false;
    }
    g.center_x = float(m.center.x * k - l.canvas_left);
    g.center_y = float(m.center.y * k - l.canvas_top);
    g.half_width = float(m.half_width * k);
    if (m.fringe > 0.0) {
        FlinchGeoParams fringe = g;
        fringe.mode = FLINCH_GEO_FRINGE;
        fringe.fringe_push = float(cpu::fringe_push(m));
        if (!pass_between(fringe)) return false;
    }
    g.mode = FLINCH_GEO_SPECTRUM;
    for (int c = 0; c < 3; ++c) {
        g.shift[2 * c + 0] = float(m.shift[c].x * k);
        g.shift[2 * c + 1] = float(m.shift[c].y * k);
    }
    // About one ray per pixel, so nothing has to fill the gaps in between.
    const int steps = m.lens <= 0.0 ? 1 : std::clamp(int(std::ceil(cpu::plan_spectrum(m, k).longest)), 4, 48);
    g.samples = 2 * steps + 1;
    g.nearest = g.samples > cpu::kFewSamples ? 1 : 0;
    g.spectrum_width = float(cpu::spectrum_width(m.lens, steps));
    return gpu.geometry(source.mem, out.mem, g);
}

// Light in Modern: `img` with its halos, in `out`.
inline bool glow(Backend& gpu, Scratch& scratch, const FrameState& st, double pixel_scale, const Buffer& img,
                 const Buffer& out, bool unpremultiply) {
    namespace cpu = flinch::detail;
    cpu::HaloStep steps[3];
    cpu::plan_halos(st.modern.glow_size * pixel_scale, steps);
    FlinchGlowParams p{};
    auto run = [&](int mode, const Buffer& src, const Buffer& halo, const Buffer& to) {
        p.mode = mode;
        p.w = to.width;
        p.h = to.height;
        p.src_w = src.width;
        p.src_h = src.height;
        p.src_pitch = src.pitch;
        p.halo_w = halo.width;
        p.halo_h = halo.height;
        p.halo_pitch = halo.pitch;
        p.dst_pitch = to.pitch;
        return gpu.glow(src.mem, halo.mem, to.mem, p);
    };
    Buffer halo[3];
    for (int i = 0; i < 3; ++i) {
        const Buffer& from = i ? halo[i - 1] : img;
        const int f = steps[i].shrink, w = (from.width + f - 1) / f, h = (from.height + f - 1) / f;
        halo[i] = from;
        if (i == 0) {
            p.factor = f;
            if (!scratch.alloc(w, h, halo[0]) || !run(FLINCH_GLOW_BRIGHT, img, img, halo[0])) return false;
        } else if (f > 1) {
            FlinchBlurParams reduce{};
            reduce.factor = f;
            if (!blur_pass(gpu, scratch, halo[i], reduce, FLINCH_BLUR_REDUCE, w, h)) return false;
        }
        if (!soft_blur(gpu, scratch, halo[i], steps[i].half, steps[i].half)) return false;
    }
    // Add them up from the widest to the tightest.
    Buffer sum = halo[2];
    for (int i = 1; i >= 0; --i) {
        const cpu::Halo own = cpu::kHalos[i], wide = i == 1 ? cpu::kHalos[2] : cpu::Halo{0.0, 1.0f, 1.0f, 1.0f};
        p.factor = steps[i + 1].shrink;
        p.weight_r = own.r, p.weight_g = own.g, p.weight_b = own.b;
        p.wide_r = wide.r, p.wide_g = wide.g, p.wide_b = wide.b;
        Buffer to;
        if (!scratch.alloc(halo[i].width, halo[i].height, to) || !run(FLINCH_GLOW_SUM, halo[i], sum, to)) return false;
        sum = to;
    }
    const cpu::Glow g(st.light.gain, st.modern.lens);
    p.factor = steps[0].shrink;
    p.gain = g.gain;
    p.lens = g.lens;
    p.stops = g.stops;
    p.soft = g.soft;
    p.unpremultiply = unpremultiply ? 1 : 0;
    return run(FLINCH_GLOW_APPLY, img, sum, out);
}

}  // namespace detail

inline bool render(Backend& gpu, Scratch& scratch, const FrameState& st, const Layout& l, const Buffer& in,
                   const Buffer& out) {
    const double k = l.pixel_scale;
    const SlideState& sl = st.slide;
    const ScaleState& sc = st.scale;

    FlinchGeoParams g{};
    g.out_w = out.width;
    g.out_h = out.height;
    g.out_pitch = out.pitch;
    g.in_w = in.width;
    g.in_h = in.height;
    g.in_pitch = in.pitch;
    g.in_ox = l.in_ox;
    g.in_oy = l.in_oy;
    g.canvas_w = l.canvas_w;
    g.canvas_h = l.canvas_h;
    g.border = l.border;
    g.out_ox = float(l.out_ox);
    g.out_oy = float(l.out_oy);
    g.samples = 1;
    g.scale_now = g.scale_to = 1.0f;

    // The common case: no twitch on this frame. Exact copy (or clear for Show Twitch Only).
    if (!st.any_active()) {
        g.clear = l.show_twitch_only ? 1 : 0;
        return gpu.geometry(in.mem, out.mem, g);
    }

    // Light and Color. `finish` runs the per-pixel pass on `a`, optionally blending the blurred copy `c`.
    const bool modern = st.style == Style::Modern, glows = flinch::detail::light_glows(st);
    const bool light_on = st.light.active && !glows, tone_on = light_on || st.color.active;
    FlinchFinishParams tone{};
    tone.clip = st.clip ? 1 : 0;
    tone.light_gain = light_on ? float(st.light.gain) : 1.0f;
    tone.light_contrast = tone.light_gain < 1.0f ? 1.0f / (0.8f * tone.light_gain + 0.2f) : 1.0f;
    tone.color_strength = st.color.active ? float(std::clamp(st.color.strength, 0.0, 1.0)) : 0.0f;
    tone.color_r = float(st.color.color.r);
    tone.color_g = float(st.color.color.g);
    tone.color_b = float(st.color.color.b);
    tone.color_to_white = st.style == Style::Twitch ? 1 : 0;
    auto finish = [&](FlinchFinishParams f, const Buffer& a, const Buffer& c, const Buffer& to) {
        f.w = to.width;
        f.h = f.apart ? to.height / 2 : to.height;
        f.geo_pitch = a.pitch;
        f.blur_pitch = c.pitch;
        f.out_pitch = to.pitch;
        return gpu.finish(a.mem, c.mem, to.mem, f);
    };

    // After Effects' buffers hold straight colors; everything in between is premultiplied.
    g.premultiply = 1;
    Buffer source = in;
    const bool tone_first = tone_on && st.style == Style::Twitch;
    // With an RGB split, Color goes after the move.
    const bool color_after_move = tone_first && st.color.active && sl.active && sl.rgb_split;
    if (tone_first) {
        FlinchFinishParams first = tone;
        first.premultiply = 1;
        if (color_after_move) first.color_strength = 0.0f, first.clip = 0;
        if (!scratch.alloc(in.width, in.height, source) || !finish(first, in, in, source)) return false;
        g.in_pitch = source.pitch;
        g.premultiply = 0;
    }

    if (sl.active && !modern) {
        detail::set_segment(g, 0, sl.main, k);
        for (int c = 0; c < 3; ++c) detail::set_segment(g, c + 1, sl.rgb_split ? sl.channel[c] : sl.main, k);
        g.split = sl.rgb_split ? 1 : 0;
        g.slide_blur = sl.motion_blur ? 1 : 0;
        g.twitch_order = st.style == Style::Twitch ? 1 : 0;
        g.trail_border = int(flinch::detail::trail_border(Border(l.border)));
    }
    double travel = 0.0, zoom_travel = 0.0;
    if (g.slide_blur) {
        travel = detail::segment_length(sl.main, k);
        if (g.split)
            for (int c = 0; c < 3; ++c) travel = std::max(travel, detail::segment_length(sl.channel[c], k));
    }
    if (sc.active && !modern) {
        g.scaled = 1;
        g.origin_x = float(sc.origin.x * k - l.canvas_left);
        g.origin_y = float(sc.origin.y * k - l.canvas_top);
        g.scale_now = float(sc.factor);
        g.scale_to = float(sc.factor_trail());
        g.zoom_blur = sc.motion_blur ? 1 : 0;
        if (g.zoom_blur) {
            const double corner = std::hypot(std::max<double>(g.origin_x, l.canvas_w - g.origin_x),
                                             std::max<double>(g.origin_y, l.canvas_h - g.origin_y));
            zoom_travel = std::abs(sc.factor_to - sc.factor_from) * corner;
        }
    }
    // Twitch order in two passes: `first` moves the picture to the middle of its trail, and `g`
    // goes on from there. Used when something has to happen between both. The channels of a split
    // that will leave a trail stay apart.
    const int apart = g.split && g.slide_blur;
    auto move_first = [&](FlinchGeoParams& first, Buffer& moved) {
        if (!scratch.alloc(l.canvas_w, apart ? 2 * l.canvas_h : l.canvas_h, moved)) return false;
        first = g;
        first.apart_out = g.apart_in = apart;
        first.out_ox = first.out_oy = 0.0f;
        first.slide_blur = 0;
        for (int i = 0; i < 16; i += 4)
            for (int axis = i; axis < i + 2; ++axis) {
                const float middle = g.slide_blur ? 0.5f * (g.seg[axis] + g.seg[axis + 2]) : g.seg[axis + 2];
                first.seg[axis] = first.seg[axis + 2] = middle;
                g.seg[axis] -= middle;
                g.seg[axis + 2] -= middle;
            }
        g.in_w = l.canvas_w;
        g.in_h = l.canvas_h;
        g.in_pitch = moved.pitch;
        g.in_ox = g.in_oy = 0;
        g.premultiply = 0;
        return true;
    };
    if (color_after_move) {
        FlinchGeoParams first;
        Buffer moved, tinted;
        if (!move_first(first, moved)) return false;
        first.scaled = first.zoom_blur = 0;
        first.origin_x = first.origin_y = 0.0f;
        first.scale_now = 1.0f;
        FlinchFinishParams color = tone;
        color.light_gain = color.light_contrast = 1.0f;
        color.apart = apart;
        if (!detail::trace(gpu, scratch, source, moved, first, 0.0) ||
            !scratch.alloc(moved.width, moved.height, tinted) ||
            !finish(color, moved, moved, tinted))
            return false;
        source = tinted;
        g.in_pitch = tinted.pitch;
        if (!g.slide_blur) g.split = 0;
    }
    if (g.twitch_order && g.zoom_blur && g.slide_blur) {
        // One motion blur at a time: move and zoom first, then leave the trail.
        FlinchGeoParams first;
        Buffer zoomed;
        if (!move_first(first, zoomed)) return false;
        if (!detail::trace(gpu, scratch, source, zoomed, first, zoom_travel)) return false;

        source = zoomed;
        g.border = g.trail_border;
        g.scaled = g.zoom_blur = 0;
        g.origin_x = g.origin_y = 0.0f;
        g.scale_now = 1.0f;
        zoom_travel = 0.0;
    }

    auto move = [&](const Buffer& to) {
        g.out_pitch = to.pitch;
        return modern ? detail::modern_geometry(gpu, scratch, st, l, g, source, to)
                      : detail::trace(gpu, scratch, source, to, g, std::max(travel, zoom_travel));
    };
    const BlurState& b = st.blur;
    const bool tone_last = tone_on && !tone_first;
    if (!b.active && !glows && !tone_last) {
        g.unpremultiply = 1;
        return move(out);
    }

    Buffer image;
    if (!scratch.alloc(out.width, out.height, image) || !move(image)) return false;

    if (glows) {
        if (!b.active && !tone_last) return detail::glow(gpu, scratch, st, k, image, out, true);
        Buffer lit;
        if (!scratch.alloc(out.width, out.height, lit) || !detail::glow(gpu, scratch, st, k, image, lit, false))
            return false;
        image = lit;
    }
    if (!b.active) {
        tone.unpremultiply = 1;
        return finish(tone, image, image, out);
    }
    if (tone_last) {
        Buffer toned;
        if (!scratch.alloc(out.width, out.height, toned) || !finish(tone, image, image, toned)) return false;
        image = toned;
    }

    FlinchFinishParams f{};
    f.light_gain = f.light_contrast = 1.0f;

    Buffer blurred = image;
    const bool lens = b.lens_radius > 0.0;
    if (b.holdout > 0.0 || lens) {
        FlinchFinishParams hold = f;
        hold.holdout = float(b.holdout);
        hold.holdout_sharpness = float(b.holdout_sharpness);
        hold.square = lens ? 1 : 0;
        Buffer held;
        if (!scratch.alloc(out.width, out.height, held) || !finish(hold, image, image, held)) return false;
        blurred = held;
    }
    if (lens) {
        FlinchBlurParams bp{};
        const double radius = b.lens_radius * k;
        bp.factor = std::max(1, int(std::ceil(radius / kLensMaxRadius)));
        bp.disc_radius = float(radius / bp.factor);
        const int w = (out.width + bp.factor - 1) / bp.factor, h = (out.height + bp.factor - 1) / bp.factor;
        auto pass = [&](int mode, int pw, int ph) { return detail::blur_pass(gpu, scratch, blurred, bp, mode, pw, ph); };
        if (bp.factor > 1 && !pass(FLINCH_BLUR_REDUCE, w, h)) return false;
        if (!pass(FLINCH_BLUR_DISC, w, h)) return false;
        if (bp.factor > 1 && !pass(FLINCH_BLUR_ENLARGE, out.width, out.height)) return false;
    } else if (!detail::soft_blur(gpu, scratch, blurred, b.size_x * k * 0.5, b.size_y * k * 0.5)) {
        return false;
    }

    f.unsquare = lens ? 1 : 0;
    f.unpremultiply = 1;
    f.blend_mode = int(b.mode);
    f.blur_opacity = float(std::clamp(b.opacity, 0.0, 1.0));
    f.blur_tint_r = float(b.tint.r * b.boost);
    f.blur_tint_g = float(b.tint.g * b.boost);
    f.blur_tint_b = float(b.tint.b * b.boost);
    return finish(f, image, blurred, out);
}

}  // namespace flinch::gpu
