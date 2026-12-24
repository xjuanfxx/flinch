// flinch_core.h — timing and randomness core of Flinch.
//
// Behaviour reference: docs/behaviour.md.
// Independent of After Effects: takes parameters and a frame number and
// returns the state of every operator. Rendering (blur, displacement, etc.)
// lives elsewhere and only consumes FrameState.
//
// Header-only, C++17, no global state: safe to call from multiple threads.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace flinch {

constexpr double kPi = 3.14159265358979323846;

// ---------------------------------------------------------------------------
// Deterministic randomness
// ---------------------------------------------------------------------------

// The look, as numbered in the Style menu. Released numbers never change: projects store them.
enum class Style {
    Classic = 1,  // linear jolts, blurred before Light and Color
    Twitch = 2,   // "OG Twitch": Twitch's random pattern and render order
    Modern = 3,   // jolts that rebound, camera-like color and light
};

// Deterministic value in [0,1] for (slot, key). Twitch's pattern is the MSVC CRT LCG seeded with
// the key and advanced |slot|+5 steps, O(slot); the others use a stateless hash (splitmix64).
inline double random01(int64_t slot, uint32_t key, Style style) {
    if (style == Style::Twitch) {
        const int64_t s = std::max<int64_t>(slot, -4);
        const int64_t steps = (s < 0 ? -s : s) + 5;
        uint32_t state = key;
        for (int64_t k = 0; k < steps; ++k) state = state * 214013u + 2531011u;
        state = state * 214013u + 2531011u;
        return double((state >> 16) & 0x7FFFu) / 32767.0;
    }
    uint64_t z = uint64_t(slot) * 0x9E3779B97F4A7C15ull ^ (uint64_t(key) << 32 | key);
    z += 0x9E3779B97F4A7C15ull;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    z ^= z >> 31;
    return double(z >> 11) * (1.0 / 9007199254740991.0);  // 53 bits → [0,1]
}

// Offset of each random stream (docs/behaviour.md §3).
namespace stream {
constexpr uint32_t kEvents = 0;
constexpr uint32_t kSlideSign = 8000;
constexpr uint32_t kSlideAngle = 19000;      // +0 main, +1000·(1+channel)
constexpr uint32_t kSlideChannelAmp = 23000;  // +1000·channel
constexpr uint32_t kBlurAmp = 9000;
constexpr uint32_t kTimeAmp = 10000;
constexpr uint32_t kTimeDir = 10001;
constexpr uint32_t kLightAmp = 11000;
constexpr uint32_t kColorAmp = 12000;
constexpr uint32_t kColorJitter = 16000;  // +1000·channel
constexpr uint32_t kScaleAmp = 13000;
constexpr uint32_t kScaleOrigin = 26000;  // +0 X, +1000 Y
}  // namespace stream

// ---------------------------------------------------------------------------
// Event scheduling and envelope (docs/behaviour.md §3–§5)
// ---------------------------------------------------------------------------

// Frames per slot; 0 if the operator never fires.
inline int slot_length(double fps, double twitches_per_sec, double speed) {
    const double rate = twitches_per_sec * speed;
    if (rate <= 0.0 || fps <= 0.0) return 0;
    return std::max(1, int(fps / rate));
}

inline int64_t slot_of(double t, int n) { return int64_t(std::floor(t / n)); }

struct Events {
    double prev;  // last event <= t
    double next;  // first event > t
};

inline double event_time(int64_t slot, int n, uint32_t seed, Style style) {
    return (double(slot) + random01(slot, seed + stream::kEvents, style)) * n;
}

inline Events events_around(double t, int n, uint32_t seed, Style style) {
    const int64_t i = slot_of(t, n);
    const double here = event_time(i, n, seed, style);
    if (here <= t) return {here, event_time(i + 1, n, seed, style)};
    return {event_time(i - 1, n, seed, style), here};
}

// Decay (after the previous event) and attack (before the next one) contributions.
struct Ramps {
    double out;
    double in;
};

inline Ramps ramps(double t, const Events& e, double ease_in, double ease_out) {
    return {1.0 - (t - e.prev) / (ease_out + 1.0), 1.0 - (e.next - t) / (ease_in + 1.0)};
}

// Linear triangle; overlapping twitches combine with max.
inline double envelope(double t, int n, uint32_t seed, double ease_in, double ease_out,
                       Style style) {
    const Ramps r = ramps(t, events_around(t, n, seed, style), ease_in, ease_out);
    return std::max(0.0, std::max(r.out, r.in));
}

// Per-slot random value in [minimum, 1].
inline double random_range(double t, int n, uint32_t key, double minimum, Style style) {
    const double u = random01(slot_of(t, n), key, style);
    return minimum + (1.0 - minimum) * u;
}

// Random value in [0,1] pushed away from 0.5 by `minimum` (Slide sign).
inline double random_polar(double t, int n, uint32_t key, double minimum, Style style) {
    const double u = random01(slot_of(t, n), key, style);
    const double m = std::abs(u - 0.5) * 2.0;
    const double half = ((1.0 - minimum) * m + minimum) * 0.5;
    return std::clamp(0.5 + (u - 0.5 <= 0.0 ? -half : half), 0.0, 1.0);
}

// Envelopes at t-1 and t, adjusted so motion blur covers the whole travel:
// if a peak is crossed between both samples the high end becomes 1; if the
// valley between two twitches is crossed the low end becomes 0.
struct EnvelopePair {
    double now;
    double prev;
};

inline EnvelopePair envelope_pair(double t, int n, uint32_t seed, double ease_in,
                                  double ease_out, Style style) {
    const double t0 = t - 1.0;
    const Events e0 = events_around(t0, n, seed, style);
    const Events e1 = events_around(t, n, seed, style);
    const Ramps r0 = ramps(t0, e0, ease_in, ease_out);
    const Ramps r1 = ramps(t, e1, ease_in, ease_out);
    EnvelopePair p{std::max(0.0, std::max(r1.out, r1.in)), std::max(0.0, std::max(r0.out, r0.in))};

    const bool crossed_peak = e0.prev != e1.prev;
    bool crossed_valley = false;
    if (!crossed_peak) {
        // Same pair of events: did the dominant ramp change between t-1 and t?
        const Ramps s1 = ramps(t, e0, ease_in, ease_out);
        crossed_valley = (r0.in < r0.out && s1.out < s1.in) || (r0.out < r0.in && s1.in < s1.out);
    }
    double& low = p.now <= p.prev ? p.now : p.prev;
    double& high = p.now <= p.prev ? p.prev : p.now;
    if (crossed_valley) low = 0.0;
    if (crossed_peak) high = 1.0;
    return p;
}

// ---------------------------------------------------------------------------
// Modern: one pulse per twitch (docs/behaviour.md §7)
// ---------------------------------------------------------------------------

// Smooth climb to the twitch, 0…1; stays at 1 after it. `tau` = frames since the twitch.
inline double climb(double tau, double ease_in) {
    const double x = std::clamp(1.0 + tau / (ease_in + 1.0), 0.0, 1.0);
    return x * x * (3.0 - 2.0 * x);
}

// Exponential fall that reaches 0 instead of leaving a tail.
inline double fall(double x) {
    constexpr double kFloor = 0.005;
    return std::max(0.0, (std::exp(-x) - kFloor) / (1.0 - kFloor));
}

// After the twitch: the picture swings past its place and settles, like a spring…
inline double rebound(double tau, double ease_out) {
    const double x = tau / (6.0 * (ease_out + 1.0));
    return fall(4.2 * x) * std::cos(2.6 * kPi * x);
}

// …while light and blur only fade out.
inline double fade(double tau, double ease_out) { return fall(3.2 * tau / (3.0 * (ease_out + 1.0))); }

// Calls visit(slot_time, weight) for every twitch that counts at `t`. While a twitch climbs it
// takes over from the one before, so the weights never add up past 1 in size, however often it
// twitches. `slot_time` falls inside the slot of the twitch, whose random values it picks.
template <class Release, class Visit>
void visit_twitches(double t, int n, uint32_t seed, double ease_in, double ease_out, Style style,
                    Release&& release, Visit&& visit) {
    double rest = 1.0;
    for (int64_t slot = slot_of(t + ease_in + 1.0, n); rest > 0.0; --slot) {
        const double tau = t - event_time(slot, n, seed, style);
        const double up = climb(tau, ease_in);
        const double weight = rest * (tau < 0.0 ? up : release(tau, ease_out));
        if (weight != 0.0) visit((double(slot) + 0.5) * n, weight);
        rest *= 1.0 - up;
    }
}

// ---------------------------------------------------------------------------
// Parameters
// ---------------------------------------------------------------------------

struct Vec2 {
    double x = 0.0, y = 0.0;
};
struct Rgb {
    double r = 1.0, g = 1.0, b = 1.0;
};

struct OperatorParams {
    bool enabled = true;
    double amount = 50.0;           // %
    double twitches_per_sec = 1.0;  // multiplied by Params::speed
    int unique_seed = 0;
};

// How the blurred copy is composited over the sharp image. None shows only the blur.
enum class BlendMode { None = 1, Normal = 2, Screen = 3, Add = 4, Multiply = 5, Overlay = 6 };
// What shows where the picture moved away. Expand is transparent too, and lets the picture
// leave the layer (the caller provides the room: see `expand_margins`).
enum class Border { Mirror = 1, Tile = 2, Transparent = 3, Clamp = 4, Expand = 5 };
enum class LightMode { Brighter = 1, Darker = 2, Both = 3 };
enum class TimeDirection { Both = 1, ForwardOnly = 2, BackwardOnly = 3 };

// Values as the user sees them (percentages in 0–100 unless noted).
struct Params {
    double amount = 100.0;
    double speed = 5.0;
    double ease_in = 1.0;   // frames
    double ease_out = 1.0;  // frames
    double randomize_min = 0.0;
    int seed = 0;
    double lens_look = 100.0;  // Modern only

    OperatorParams blur, color, light, scale, slide, time;

    double blur_aspect = 0.0;  // -1 (vertical) … 1 (horizontal)
    double blur_boost = 100.0;
    double blur_opacity = 100.0;
    Rgb blur_tint{1.0, 1.0, 1.0};
    double blur_holdout = 0.0;            // brightness below which pixels stay out of the blur
    double blur_holdout_sharpness = 1.0;  // exponent of the falloff below the holdout
    BlendMode blur_mode = BlendMode::Normal;
    bool blur_lens = false;  // disc instead of box

    Rgb colorize{1.0, 0.635, 0.0};
    double color_randomize = 0.0;

    LightMode light_mode = LightMode::Brighter;

    Vec2 scale_origin;  // layer pixels
    double scale_origin_randomize = 0.0;
    double scale_motion_blur = 0.0;

    double slide_direction_deg = 0.0;
    double slide_spread = 1.0;    // 0…1
    double slide_tendency = 0.0;  // -1…1
    double slide_rgb_split = 0.0;
    double slide_motion_blur = 100.0;

    TimeDirection time_direction = TimeDirection::Both;
};

// ---------------------------------------------------------------------------
// Per-frame state
// ---------------------------------------------------------------------------

// Shared by the CPU and GPU renderers, which must produce the same image.
inline constexpr double kMinBlur = 1e-3;         // box reach below which a pass is skipped
inline constexpr double kLensMaxRadius = 12.0;   // larger discs are computed on a reduced copy
inline constexpr int kPathSteps = 8;             // straight steps that make up the path of a motion blur

struct BlurState {
    bool active = false;
    double envelope = 0.0;
    double size_x = 0.0, size_y = 0.0;  // reach to each side, in pixels
    double mix = 0.0;                   // 0…1, drives tint/opacity/boost
    double boost = 1.0;
    double opacity = 0.0;
    Rgb tint;
    double holdout = 0.0;
    double holdout_sharpness = 1.0;
    BlendMode mode = BlendMode::Normal;
    double lens_radius = 0.0;  // pixels; > 0 replaces the box blur with a disc
};

struct ColorState {
    bool active = false;
    double envelope = 0.0;
    double strength = 0.0;  // 0…1+
    Rgb color;
};

struct LightState {
    bool active = false;
    double envelope = 0.0;
    double gain = 1.0;
};

struct ScaleState {
    bool active = false;
    double envelope = 0.0;
    double factor = 1.0;  // sampling factor at t (<1 = zoom in)
    double factor_from = 1.0, factor_to = 1.0;  // motion blur range
    bool motion_blur = false;
    Vec2 origin;

    // The far end of the motion blur; the near one is `factor`.
    double factor_trail() const { return factor_from == factor ? factor_to : factor_from; }
};

// Displacement in pixels: `to` is the position at t; `from` is the start of the
// motion blur trail (equal to `to` when there is no blur).
struct Segment {
    Vec2 from, to;
};

struct SlideState {
    bool active = false;
    double envelope = 0.0;
    Segment main;
    Segment channel[3];  // R, G, B (with RGB split)
    bool rgb_split = false;
    double split_amount = 0.0;  // RGB Split 0…1
    bool motion_blur = false;
};

struct TimeState {
    bool active = false;
    double envelope = 0.0;
    int frame_offset = 0;
};

// Modern moves the picture along a curved path while the shutter is open, and then spreads its
// colors, as a lens does.
struct ModernState {
    struct Pose {
        Vec2 offset;          // pixels
        double factor = 1.0;  // sampling factor around the Scale origin
    };
    bool moving = false;
    bool blurred = false;          // the poses differ
    Pose path[kPathSteps + 1];     // from t backwards, evenly spaced in time
    bool split = false;
    Vec2 shift[3];                 // R, G and B, relative to the picture
    double lens = 0.0;             // Lens Look, 0…1
    double fringe = 0.0;           // extra split at the sides of the layer, in pixels
    Vec2 center;                   // of the layer, where the fringe is 0
    double half_width = 1.0;       // of the layer
    double glow_size = 0.0;        // reach of the widest halo (sigma), in pixels
};

struct FrameState {
    BlurState blur;
    ColorState color;
    LightState light;
    ScaleState scale;
    SlideState slide;
    TimeState time;
    ModernState modern;

    // OG Twitch follows the order of Twitch: Light and Color, Slide, Scale and then the motion
    // blurs. In the other styles Scale and Slide, blurred, come before Light and Color.
    Style style = Style::Classic;
    // Limit colors to white after Light, as Twitch does in 8 and 16-bit projects: what is
    // brighter than white does not feed the blur.
    bool clip = false;

    // Do pixels need processing? (Time only changes which frame is read.)
    bool any_active() const {
        return blur.active || color.active || light.active || scale.active || slide.active;
    }

    // For a canvas whose corner is not the corner of the layer: says where the layer starts in it.
    void place_layer(double x, double y) {
        scale.origin.x += x;
        scale.origin.y += y;
        modern.center.x += x;
        modern.center.y += y;
    }
};

// ---------------------------------------------------------------------------
// Evaluation
// ---------------------------------------------------------------------------

namespace detail {

struct Ctx {
    double t;  // frame center
    double fps;
    double width, height;
    double gain, gain_prev;  // global Amount / 100, at t and t-1
    double rmin, rmin_prev;  // Randomize Minimum / 100, at t and t-1
    double ease_in, ease_out;
    Style style;
};

inline uint32_t op_seed(const Params& p, const OperatorParams& op) {
    return uint32_t(op.unique_seed + p.seed);
}

inline int op_slot(const Params& p, const OperatorParams& op, double fps) {
    if (!op.enabled || p.speed <= 0.0) return 0;
    return slot_length(fps, op.twitches_per_sec, p.speed);
}

// Angle in AE compass convention (0 = up, clockwise; Y points down).
// A positive magnitude moves toward the angle, in % of the layer size.
inline Vec2 polar_offset(double magnitude, double angle, double w, double h) {
    return {std::sin(angle) * magnitude * w * 0.01, -std::cos(angle) * magnitude * h * 0.01};
}

inline Vec2 lerp(const Vec2& a, const Vec2& b, double k) {
    return {a.x + (b.x - a.x) * k, a.y + (b.y - a.y) * k};
}

// Blur, Color and Light: calls visit(slot_time, weight) for the twitches that count at c.t.
template <class Visit>
void visit_flashes(const Ctx& c, int n, uint32_t seed, Visit&& visit) {
    if (c.style == Style::Modern) {
        visit_twitches(c.t, n, seed, c.ease_in, c.ease_out, c.style, fade, visit);
    } else {
        visit(c.t, envelope(c.t, n, seed, c.ease_in, c.ease_out, c.style));
    }
}

inline BlurState blur(const Params& p, const Ctx& c) {
    BlurState s;
    const int n = op_slot(p, p.blur, c.fps);
    if (!n) return s;
    const uint32_t seed = op_seed(p, p.blur);
    double amt = 0.0;
    visit_flashes(c, n, seed, [&](double at, double weight) {
        s.envelope += weight;
        amt += c.gain * p.blur.amount * weight * random_range(at, n, seed + stream::kBlurAmp, c.rmin, c.style);
    });
    s.mix = std::min(1.0, amt * 0.1);
    s.boost = 1.0 + (p.blur_boost * 0.01 - 1.0) * s.mix;
    s.opacity = s.mix * p.blur_opacity * 0.01;
    s.tint = {1.0 + (p.blur_tint.r - 1.0) * s.mix, 1.0 + (p.blur_tint.g - 1.0) * s.mix,
              1.0 + (p.blur_tint.b - 1.0) * s.mix};
    const double angle = (p.blur_aspect + 1.0) * 0.5 * (kPi / 2.0);
    s.size_x = std::sin(angle) * std::sqrt(2.0) * amt;
    s.size_y = std::cos(angle) * std::sqrt(2.0) * amt;
    s.holdout = p.blur_holdout;
    s.holdout_sharpness = p.blur_holdout_sharpness;
    s.mode = p.blur_mode;
    if (p.blur_lens) s.lens_radius = (s.size_x + s.size_y) * 0.4;
    s.active = s.size_x != 0.0 || s.size_y != 0.0;
    return s;
}

inline ColorState color(const Params& p, const Ctx& c) {
    ColorState s;
    const int n = op_slot(p, p.color, c.fps);
    if (!n) return s;
    const uint32_t seed = op_seed(p, p.color);
    const double spread = p.color_randomize * 0.01;
    Rgb sum{0.0, 0.0, 0.0};
    visit_flashes(c, n, seed, [&](double at, double weight) {
        const double strength = c.gain * p.color.amount * weight *
                                random_range(at, n, seed + stream::kColorAmp, c.rmin, c.style) * 0.01;
        auto tint = [&](double base, uint32_t ch) {
            const uint32_t key = seed + stream::kColorJitter + 1000u * ch;
            return std::clamp(base + spread * (random_range(at, n, key, 0.0, c.style) * 2.0 - 1.0), 0.0, 1.0);
        };
        s.envelope += weight;
        s.strength += strength;
        sum.r += strength * tint(p.colorize.r, 0);
        sum.g += strength * tint(p.colorize.g, 1);
        sum.b += strength * tint(p.colorize.b, 2);
    });
    s.active = s.strength != 0.0;
    if (s.active) s.color = {sum.r / s.strength, sum.g / s.strength, sum.b / s.strength};
    return s;
}

inline LightState light(const Params& p, const Ctx& c) {
    LightState s;
    const int n = op_slot(p, p.light, c.fps);
    if (!n) return s;
    const uint32_t seed = op_seed(p, p.light);
    double amt = 0.0;  // below 0 darkens
    visit_flashes(c, n, seed, [&](double at, double weight) {
        const double rnd = random_range(at, n, seed + stream::kLightAmp, c.rmin, c.style);
        bool darker = p.light_mode == LightMode::Darker;
        if (p.light_mode == LightMode::Both) darker = (int(rnd * 100000.0) & 1) != 0;
        s.envelope += weight;
        amt += c.gain * p.light.amount * weight * rnd * (darker ? -0.03 : 0.03);
    });
    s.gain = amt < 0.0 ? 1.0 / (1.0 - amt) : 1.0 + amt;
    s.active = s.gain != 1.0;
    return s;
}

inline ScaleState scale(const Params& now, const Params& prev, const Ctx& c) {
    ScaleState s;
    const int n = op_slot(now, now.scale, c.fps);
    if (!n) return s;
    const uint32_t seed = op_seed(now, now.scale);
    const EnvelopePair env = envelope_pair(c.t, n, seed, c.ease_in, c.ease_out, c.style);
    s.envelope = env.now;

    const uint32_t amp_key = seed + stream::kScaleAmp;
    const double amt = c.gain * now.scale.amount * random_range(c.t, n, amp_key, c.rmin, c.style);
    const double amt_prev = c.gain_prev * prev.scale.amount *
                            random_range(c.t - 1.0, n, amp_key, c.rmin_prev, c.style);
    const double f_now = std::max(0.25, 1.0 / (env.now * amt * 0.01 + 1.0));
    const double f_prev = std::max(0.25, 1.0 / (env.prev * amt_prev * 0.01 + 1.0));

    const double jitter = now.scale_origin_randomize * 0.01;
    const double jx = (random_range(c.t, n, seed + stream::kScaleOrigin, 0.0, c.style) - 0.5) * jitter;
    const double jy =
        (random_range(c.t, n, seed + stream::kScaleOrigin + 1000u, 0.0, c.style) - 0.5) * jitter;
    s.origin = {now.scale_origin.x + jx * c.width, now.scale_origin.y + jy * c.height};

    const double mb = now.scale_motion_blur * 0.01;
    const double f_trail = (1.0 - mb) * f_now + mb * f_prev;
    s.factor = s.factor_from = s.factor_to = f_now;
    if (mb > 0.0 && f_trail != f_now) {
        s.motion_blur = true;
        s.factor_from = std::min(f_now, f_trail);
        s.factor_to = std::max(f_now, f_trail);
    }
    s.active = s.factor != 1.0 || s.motion_blur;
    return s;
}

// Where the twitch of the slot at `t` sends the picture (k = 0) or the channels R, G and B
// (k = 1…3), for a magnitude of 1% of the layer size.
inline Vec2 slide_vector(const Params& p, const Ctx& c, int n, uint32_t seed, double t, double rmin, int k) {
    // Twitch moves against the angle and spreads it the other way around. Matched only in OG
    // Twitch, so projects made with Classic keep their look.
    const double sense = c.style == Style::Twitch ? -1.0 : 1.0;
    const double base = -1.0 - (p.slide_tendency - 1.0) * 0.5;
    const double turn = random_range(t, n, seed + stream::kSlideAngle + 1000u * uint32_t(k), 0.0, c.style) - 0.5;
    const double angle = p.slide_direction_deg * kPi / 180.0 + sense * turn * p.slide_spread * 2.0 * kPi;
    const double d = k == 0 ? random_polar(t, n, seed + stream::kSlideSign, rmin, c.style)
                            : random_range(t, n, seed + stream::kSlideChannelAmp + 1000u * uint32_t(k - 1), rmin, c.style);
    return polar_offset(sense * (d + base), angle, c.width, c.height);
}

inline SlideState slide(const Params& now, const Params& prev, const Ctx& c) {
    SlideState s;
    const int n = op_slot(now, now.slide, c.fps);
    if (!n) return s;
    const uint32_t seed = op_seed(now, now.slide);
    const EnvelopePair env = envelope_pair(c.t, n, seed, c.ease_in, c.ease_out, c.style);
    s.envelope = env.now;

    // Magnitude in % of the layer size.
    const double gain_now = c.gain * now.slide.amount * 2.0 * env.now;
    const double gain_prev = c.gain_prev * prev.slide.amount * 2.0 * env.prev;
    auto position = [&](double t, double gain, double rmin, int k) {
        const Vec2 v = slide_vector(now, c, n, seed, t, rmin, k);
        return Vec2{v.x * gain, v.y * gain};
    };

    const double split = now.slide_rgb_split * 0.01;
    const double mb = now.slide_motion_blur * 0.01;
    const Vec2 main_now = position(c.t, gain_now, c.rmin, 0);
    const Vec2 main_prev = position(c.t - 1.0, gain_prev, c.rmin_prev, 0);
    s.main = {lerp(main_now, main_prev, mb), main_now};
    for (int ch = 0; ch < 3; ++ch) {
        const Vec2 cn = lerp(main_now, position(c.t, gain_now, c.rmin, ch + 1), split);
        const Vec2 cp = lerp(main_prev, position(c.t - 1.0, gain_prev, c.rmin_prev, ch + 1), split);
        s.channel[ch] = {lerp(cn, cp, mb), cn};
    }

    auto moved = [](const Segment& g) {
        return g.to.x != 0.0 || g.to.y != 0.0 || g.from.x != g.to.x || g.from.y != g.to.y;
    };
    s.split_amount = split;
    s.rgb_split = split != 0.0 && (moved(s.channel[0]) || moved(s.channel[1]) || moved(s.channel[2]));
    s.motion_blur = mb > 0.0 && (s.main.from.x != s.main.to.x || s.main.from.y != s.main.to.y);
    s.active = s.rgb_split || moved(s.main);
    return s;
}

// Modern: Slide and Scale rebound, and every twitch keeps its own direction, size and origin.
inline void modern_motion(const Params& now, const Params& prev, const Ctx& c, FrameState& f) {
    ModernState& m = f.modern;
    m.lens = std::clamp(now.lens_look * 0.01, 0.0, 1.0);
    m.center = {c.width * 0.5, c.height * 0.5};
    m.half_width = std::max(1.0, c.width * 0.5);
    m.glow_size = 0.07 * std::sqrt(c.width * c.height);
    f.scale.origin = now.scale_origin;

    // Adds up the twitches of an operator `ago` frames before c.t: visit(slot_time, amount, rmin),
    // with the keyframed values of that moment.
    auto swing = [&](const OperatorParams& op, const OperatorParams& op_prev, int n, double ago, auto&& visit) {
        const double amount = c.gain * op.amount + (c.gain_prev * op_prev.amount - c.gain * op.amount) * ago;
        const double rmin = c.rmin + (c.rmin_prev - c.rmin) * ago;
        visit_twitches(c.t - ago, n, op_seed(now, op), c.ease_in, c.ease_out, c.style, rebound,
                       [&](double at, double weight) { visit(at, weight * amount, rmin); });
    };

    const int slide_n = op_slot(now, now.slide, c.fps), scale_n = op_slot(now, now.scale, c.fps);
    auto slide_at = [&](double ago, int k) {
        Vec2 sum;
        if (!slide_n) return sum;
        swing(now.slide, prev.slide, slide_n, ago, [&](double at, double amount, double rmin) {
            const Vec2 v = slide_vector(now, c, slide_n, op_seed(now, now.slide), at, rmin, k);
            sum.x += v.x * amount * 2.0;
            sum.y += v.y * amount * 2.0;
        });
        return sum;
    };
    // The growth of the picture, and in `shift` how far a random origin moves it.
    auto scale_at = [&](double ago, Vec2& shift) {
        double sum = 0.0;
        if (!scale_n) return sum;
        const uint32_t seed = op_seed(now, now.scale);
        swing(now.scale, prev.scale, scale_n, ago, [&](double at, double amount, double rmin) {
            const double growth = amount * 0.01 * random_range(at, scale_n, seed + stream::kScaleAmp, rmin, c.style);
            auto jitter = [&](uint32_t axis) {
                return (random_range(at, scale_n, seed + stream::kScaleOrigin + 1000u * axis, 0.0, c.style) - 0.5) *
                       now.scale_origin_randomize * 0.01;
            };
            sum += growth;
            shift.x -= growth * jitter(0) * c.width;
            shift.y -= growth * jitter(1) * c.height;
        });
        return sum;
    };

    const double slide_shutter = now.slide_motion_blur * 0.01, scale_shutter = now.scale_motion_blur * 0.01;
    double nearest = 1e9, farthest = 0.0;
    for (int i = 0; i <= kPathSteps; ++i) {
        const double u = double(i) / kPathSteps;
        const Vec2 slid = slide_at(u * slide_shutter, 0);
        Vec2 shift;
        const double growth = scale_at(u * scale_shutter, shift);
        ModernState::Pose& pose = m.path[i];
        pose.offset = {slid.x + shift.x, slid.y + shift.y};
        // The rebound shrinks the picture; it never turns inside out.
        pose.factor = growth >= 0.0 ? std::max(0.25, 1.0 / (1.0 + growth)) : std::min(4.0, 1.0 - growth);
        nearest = std::min(nearest, pose.factor);
        farthest = std::max(farthest, pose.factor);
        const Vec2 d{pose.offset.x - m.path[0].offset.x, pose.offset.y - m.path[0].offset.y};
        m.blurred = m.blurred || d.x != 0.0 || d.y != 0.0 || pose.factor != m.path[0].factor;
        f.slide.active = f.slide.active || slid.x != 0.0 || slid.y != 0.0;
        f.scale.active = f.scale.active || growth != 0.0;
        (i == 0 ? f.slide.main.to : f.slide.main.from) = slid;
    }
    f.slide.motion_blur = f.slide.main.from.x != f.slide.main.to.x || f.slide.main.from.y != f.slide.main.to.y;
    f.scale.factor = m.path[0].factor;
    f.scale.factor_from = nearest;
    f.scale.factor_to = farthest;
    f.scale.motion_blur = nearest != farthest;
    m.moving = f.slide.active || f.scale.active;

    f.slide.split_amount = now.slide_rgb_split * 0.01;
    if (slide_n && f.slide.split_amount != 0.0) {
        // The channels part from the picture as they are halfway through the shutter.
        const double ago = slide_shutter * 0.5;
        const Vec2 main = slide_at(ago, 0);
        double widest = 0.0;
        for (int ch = 0; ch < 3; ++ch) {
            const Vec2 v = slide_at(ago, ch + 1);
            m.shift[ch] = {(v.x - main.x) * f.slide.split_amount, (v.y - main.y) * f.slide.split_amount};
            f.slide.channel[ch] = {m.shift[ch], m.shift[ch]};
            widest = std::max(widest, std::hypot(m.shift[ch].x, m.shift[ch].y));
        }
        m.fringe = m.lens * std::min(widest, 0.01 * c.width);
        m.split = f.slide.rgb_split = widest > 0.0;
        f.slide.active = f.slide.active || m.split;
    }
}

inline TimeState time(const Params& p, const Ctx& c) {
    TimeState s;
    const int n = op_slot(p, p.time, c.fps);
    if (!n) return s;
    const uint32_t seed = op_seed(p, p.time);
    s.envelope = envelope(c.t, n, seed, c.ease_in, c.ease_out, c.style);
    double amt = c.gain * p.time.amount * s.envelope *
                 random_range(c.t, n, seed + stream::kTimeAmp, c.rmin, c.style);
    const double u = random_range(c.t, n, seed + stream::kTimeDir, 0.0, c.style);
    if (p.time_direction == TimeDirection::BackwardOnly ||
        (p.time_direction == TimeDirection::Both && u - 0.5 < 0.0)) {
        amt = -amt;
    }
    s.frame_offset = int(amt * c.fps * 0.01);
    s.active = s.frame_offset != 0;
    return s;
}

}  // namespace detail

// State of every operator at `frame`.
// `prev` holds the parameters evaluated one frame earlier (for Slide/Scale motion
// blur with keyframes); if nothing is animated, pass the same as `now`.
inline FrameState evaluate(const Params& now, const Params& prev, int64_t frame, double fps,
                           double width, double height, Style style = Style::Classic) {
    const detail::Ctx c{double(frame) + 0.5, fps,
                        width,               height,
                        now.amount * 0.01,   prev.amount * 0.01,
                        now.randomize_min * 0.01, prev.randomize_min * 0.01,
                        now.ease_in,         now.ease_out,
                        style};
    FrameState f;
    f.blur = detail::blur(now, c);
    f.color = detail::color(now, c);
    f.light = detail::light(now, c);
    if (style == Style::Modern) {
        detail::modern_motion(now, prev, c, f);
    } else {
        f.scale = detail::scale(now, prev, c);
        f.slide = detail::slide(now, prev, c);
    }
    f.time = detail::time(now, c);
    f.style = style;
    return f;
}

// Frame to read when Time asks for `frame` in a clip that ends at frame `last`. Twitch
// bounces off both ends of the clip; by default the end frames hold.
inline int64_t frame_in_clip(int64_t frame, int64_t last, Style style) {
    if (frame >= 0 && frame <= last) return frame;
    if (style != Style::Twitch || last <= 0) return frame < 0 ? 0 : std::max<int64_t>(0, last);
    const int64_t period = 2 * last;
    const int64_t m = ((frame % period) + period) % period;
    return m <= last ? m : period - m;
}

inline FrameState evaluate(const Params& p, int64_t frame, double fps, double width,
                           double height, Style style = Style::Classic) {
    return evaluate(p, p, frame, fps, width, height, style);
}

}  // namespace flinch
