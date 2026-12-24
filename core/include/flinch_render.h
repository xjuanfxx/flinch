// flinch_render.h — applies a FrameState to a premultiplied float RGBA image.
//
// Independent of After Effects: the plugin converts its 8/16/32-bit buffers to
// `Image`, calls `render_frame` and converts back, so rendering can be tested
// without AE.
#pragma once

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <mutex>
#include <new>
#include <thread>
#include <vector>

#include "flinch_core.h"
#include "flinch_simd.h"

namespace flinch {

struct Pixel {
    float r = 0, g = 0, b = 0, a = 0;
};

// Memory for pixels. The operating system is slow to hand over blocks this big, so a few are kept
// from one pass, and one frame, to the next.
class PixelPool {
public:
    static PixelPool& get() {
        static PixelPool pool;
        return pool;
    }
    ~PixelPool() { trim(); }

    Pixel* take(size_t count) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            for (size_t i = 0; i < free_.size(); ++i)
                if (free_[i].count == count) {
                    Pixel* px = free_[i].px;
                    free_[i] = free_.back();
                    free_.pop_back();
                    kept_ -= count;
                    return px;
                }
        }
        return static_cast<Pixel*>(::operator new(count * sizeof(Pixel)));
    }
    void give(Pixel* px, size_t count) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            // Blocks of a size no longer in use make room for the new ones.
            while (!free_.empty() && kept_ + count > kKept) {
                ::operator delete(free_.front().px);
                kept_ -= free_.front().count;
                free_.erase(free_.begin());
            }
            if (kept_ + count <= kKept) {
                free_.push_back({px, count});
                kept_ += count;
                return;
            }
        }
        ::operator delete(px);
    }
    void trim() {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const Block& b : free_) ::operator delete(b.px);
        free_.clear();
        kept_ = 0;
    }

private:
    struct Block {
        Pixel* px;
        size_t count;
    };
    static constexpr size_t kKept = (size_t(256) << 20) / sizeof(Pixel);  // 256 MB
    std::mutex mutex_;
    std::vector<Block> free_;
    size_t kept_ = 0;
};

// The pixels of an image; like a vector that can skip clearing its memory.
class Pixels {
public:
    Pixels() = default;
    explicit Pixels(size_t count) : px_(count ? PixelPool::get().take(count) : nullptr), count_(count) {}
    Pixels(const Pixels& o) : Pixels(o.count_) { std::copy_n(o.px_, count_, px_); }
    Pixels(Pixels&& o) noexcept { swap(o); }
    Pixels& operator=(Pixels o) noexcept {
        swap(o);
        return *this;
    }
    ~Pixels() {
        if (px_) PixelPool::get().give(px_, count_);
    }
    void swap(Pixels& o) noexcept {
        std::swap(px_, o.px_);
        std::swap(count_, o.count_);
    }
    size_t size() const { return count_; }
    Pixel* data() { return px_; }
    const Pixel* data() const { return px_; }
    Pixel* begin() { return px_; }
    Pixel* end() { return px_ + count_; }
    const Pixel* begin() const { return px_; }
    const Pixel* end() const { return px_ + count_; }
    Pixel& operator[](size_t i) { return px_[i]; }
    const Pixel& operator[](size_t i) const { return px_[i]; }

private:
    Pixel* px_ = nullptr;
    size_t count_ = 0;
};

struct Image {
    int width = 0, height = 0;
    Pixels px;

    Image() = default;
    // Transparent.
    Image(int w, int h) : Image(blank(w, h)) { std::fill(px.begin(), px.end(), Pixel{}); }
    // For images about to be written whole: whatever was in memory.
    static Image blank(int w, int h) {
        Image img;
        img.width = w;
        img.height = h;
        img.px = Pixels(size_t(w) * size_t(h));
        return img;
    }
    Pixel& at(int x, int y) { return px[size_t(y) * size_t(width) + size_t(x)]; }
    const Pixel& at(int x, int y) const { return px[size_t(y) * size_t(width) + size_t(x)]; }
};

// Parallel passes running across the whole process (AE renders several frames at once).
inline std::atomic<int>& active_passes() {
    static std::atomic<int> count{0};
    return count;
}

// Splits rows [0, rows) across threads in contiguous blocks (each thread owns its range).
// Cores are shared among concurrent passes so the CPU is not oversubscribed.
// `grain` = fewest rows worth a thread.
template <class Fn>
void parallel_rows(int rows, Fn&& fn, int grain = 16) {
    struct Guard {
        int concurrent = ++active_passes();
        ~Guard() { --active_passes(); }
    } guard;
    const int cores = std::max(1, int(std::thread::hardware_concurrency()));
    const int share = std::max(1, cores / std::max(1, guard.concurrent));
    const int workers = std::max(1, std::min(rows / grain, share));
    if (workers <= 1) {
        for (int y = 0; y < rows; ++y) fn(y);
        return;
    }
    std::vector<std::thread> pool;
    pool.reserve(size_t(workers));
    for (int w = 0; w < workers; ++w) {
        pool.emplace_back([&, w] {
            const int begin = int(int64_t(rows) * w / workers);
            const int end = int(int64_t(rows) * (w + 1) / workers);
            for (int y = begin; y < end; ++y) fn(y);
        });
    }
    for (auto& t : pool) t.join();
}

// Calls fn(x, y, count) for stretches of up to `kWidth` pixels that cover the image, going down
// before going right. For passes that read all around each pixel: what one row brings into the
// cache is there for the next one.
template <int kWidth, class Fn>
void parallel_stretches(int width, int height, Fn&& fn) {
    constexpr int kRows = 32;
    parallel_rows((height + kRows - 1) / kRows, [&](int block) {
        for (int x = 0; x < width; x += kWidth)
            for (int y = block * kRows; y < std::min(height, (block + 1) * kRows); ++y)
                fn(x, y, std::min(kWidth, width - x));
    }, 1);
}

namespace detail {

inline int floor_int(double v) {
    const int i = int(v);
    return i - (v < i ? 1 : 0);
}

// Resolves an out-of-range index for the border mode; -1 = transparent.
inline int wrap(int i, int n, Border border) {
    if (i >= 0 && i < n) return i;
    switch (border) {
        case Border::Tile: return ((i % n) + n) % n;
        case Border::Mirror: {
            const int period = 2 * n;
            int m = ((i % period) + period) % period;
            return m < n ? m : period - 1 - m;
        }
        case Border::Clamp: return std::clamp(i, 0, n - 1);
        default: return -1;
    }
}

// Twitch order: what the Slide trail finds past the edges of the frame it blurs.
inline Border trail_border(Border border) { return border == Border::Transparent ? Border::Clamp : border; }

inline Pixel fetch(const Image& img, int x, int y, Border border) {
    const int xi = wrap(x, img.width, border);
    const int yi = wrap(y, img.height, border);
    if (xi < 0 || yi < 0) return {};
    return img.at(xi, yi);
}

}  // namespace detail

// Bilinear sampling in pixel coordinates (center of pixel 0 = 0.5).
inline Pixel sample(const Image& img, double x, double y, Border border) {
    const double fx = x - 0.5, fy = y - 0.5;
    const int x0 = detail::floor_int(fx), y0 = detail::floor_int(fy);
    const float tx = float(fx - x0), ty = float(fy - y0);
    auto mix = [&](const Pixel& p00, const Pixel& p10, const Pixel& p01, const Pixel& p11) {
        using namespace simd;
        const Vec4 top = add(mul(load(&p00.r), splat((1 - tx) * (1 - ty))), mul(load(&p10.r), splat(tx * (1 - ty))));
        const Vec4 bottom = add(mul(load(&p01.r), splat((1 - tx) * ty)), mul(load(&p11.r), splat(tx * ty)));
        Pixel out;
        store(&out.r, add(top, bottom));
        return out;
    };
    // Common case: all 4 neighbours inside the image, no border logic.
    if (x0 >= 0 && y0 >= 0 && x0 + 1 < img.width && y0 + 1 < img.height) {
        const Pixel* row0 = &img.at(x0, y0);
        const Pixel* row1 = row0 + img.width;
        return mix(row0[0], row0[1], row1[0], row1[1]);
    }
    return mix(detail::fetch(img, x0, y0, border), detail::fetch(img, x0 + 1, y0, border),
               detail::fetch(img, x0, y0 + 1, border), detail::fetch(img, x0 + 1, y0 + 1, border));
}

// How output buffer coordinates map onto the source.
struct Placement {
    double src_x = 0, src_y = 0;  // position of output (0,0) in source coords
    double pixel_scale = 1.0;     // downsample factor (1 = full resolution)
};

namespace detail {

inline void add_scaled(Pixel& acc, const Pixel& p, float w) {
    using namespace simd;
    store(&acc.r, add(load(&acc.r), mul(load(&p.r), splat(w))));
}

// sum[i] += weight · src, bilinear, for i in [0, n): what `sample` reads along a row, at
// (from + i·step, across), or down a column, at (across, from + i·step). Much faster than one by one.
template <bool Down>
void add_run(Pixel* sum, int n, const Image& src, double from, double step, double across, float weight,
             Border border) {
    using namespace simd;
    const int length = Down ? src.height : src.width, breadth = Down ? src.width : src.height;
    const ptrdiff_t next = Down ? src.width : 1, side = Down ? 1 : src.width;  // to the neighbours, in memory
    const double fa = from - 0.5, fc = across - 0.5;
    const int c0 = floor_int(fc), last = length - 2;
    const float tc = float(fc - c0);
    const int line_a = wrap(c0, breadth, border), line_b = wrap(c0 + 1, breadth, border);
    if (line_a < 0 && line_b < 0) return;
    const float wa = line_a < 0 ? 0.0f : (1.0f - tc) * weight, wb = line_b < 0 ? 0.0f : tc * weight;
    const Pixel* a = src.px.data() + (line_a < 0 ? line_b : line_a) * side;
    const Pixel* b = src.px.data() + (line_b < 0 ? line_a : line_b) * side;

    // [first, stop): both neighbours along the run are inside the picture.
    auto inside = [&](int i) {
        const int at = floor_int(fa + i * step);
        return at >= 0 && at <= last;
    };
    int first = int(std::clamp(std::ceil(-fa / step), 0.0, double(n)));
    int stop = int(std::clamp(std::ceil((last + 1 - fa) / step), double(first), double(n)));
    while (first < stop && !inside(first)) ++first;
    while (stop > first && !inside(stop - 1)) --stop;
    auto one = [&](int i) {
        const double at = from + i * step;
        add_scaled(sum[i], Down ? sample(src, across, at, border) : sample(src, at, across, border), weight);
    };
    for (int i = 0; i < first; ++i) one(i);
    for (int i = stop; i < n; ++i) one(i);

    if (step == 1.0) {
        const int shift = floor_int(fa);
        const float t = float(fa - shift);
        const Vec4 w00 = splat((1 - t) * wa), w10 = splat(t * wa), w01 = splat((1 - t) * wb), w11 = splat(t * wb);
        const Pixel *p = a + (shift + first) * next, *q = b + (shift + first) * next;
        for (int i = first; i < stop; ++i, p += next, q += next) {
            const Vec4 v = add(add(mul(load(&p[0].r), w00), mul(load(&p[next].r), w10)),
                               add(mul(load(&q[0].r), w01), mul(load(&q[next].r), w11)));
            store(&sum[i].r, add(load(&sum[i].r), v));
        }
        return;
    }
    const Vec4 va = splat(wa), vb = splat(wb);
    for (int i = first; i < stop; ++i) {
        const double at = fa + i * step;
        const int i0 = int(at);
        const float t = float(at - i0);
        const Pixel *p = a + i0 * next, *q = b + i0 * next;
        const Vec4 upper = add(mul(load(&p[0].r), va), mul(load(&q[0].r), vb));
        const Vec4 lower = add(mul(load(&p[next].r), va), mul(load(&q[next].r), vb));
        store(&sum[i].r, add(load(&sum[i].r), add(mul(upper, splat(1.0f - t)), mul(lower, splat(t)))));
    }
}

// sum[i] += weight · src at (x + i·step, y).
inline void add_row(Pixel* sum, int n, const Image& src, double x, double step, double y, float weight, Border border) {
    add_run<false>(sum, n, src, x, step, y, weight, border);
}

// sum[i] += the pixel of src nearest to (x + i·step, y), for i in [0, n). For motion blurs with so
// many samples that where each one falls within a pixel does not show.
inline void add_nearest_row(Pixel* sum, int n, const Image& src, double x, double step, double y, Border border) {
    using namespace simd;
    const int row = wrap(floor_int(y), src.height, border);
    if (row < 0) return;
    const Pixel* line = &src.at(0, row);
    const int64_t one = int64_t(1) << 32, w = src.width;  // positions in 32.32 fixed point
    const int64_t start = int64_t(std::floor(x * double(one))), inc = int64_t(step * double(one) + 0.5);
    for (int i = 0; i < n;) {
        // The picture repeats every `w` pixels: go to the end of the copy this pixel falls in.
        int64_t pos = start + i * inc;
        const int64_t index = pos >> 32, copy = index >= 0 ? index / w : -((w - 1 - index) / w);
        const int64_t left = ((copy + 1) * w * one - pos + inc - 1) / inc;
        const int stop = int(std::min<int64_t>(n, i + left));
        const bool backwards = border == Border::Mirror && (copy & 1);
        if (copy != 0 && border != Border::Mirror && border != Border::Tile) {
            if (border == Border::Clamp)
                for (const Vec4 v = load(&line[copy < 0 ? 0 : w - 1].r); i < stop; ++i)
                    store(&sum[i].r, add(load(&sum[i].r), v));
        } else if (inc == one) {
            const int64_t at = index - copy * w, dir = backwards ? -1 : 1;
            const Pixel* p = line + (backwards ? w - 1 - at : at);
            for (; i < stop; ++i, p += dir) store(&sum[i].r, add(load(&sum[i].r), load(&p->r)));
        } else {
            pos -= copy * w * one;
            for (; i < stop; ++i, pos += inc) {
                const int64_t at = pos >> 32;
                store(&sum[i].r, add(load(&sum[i].r), load(&line[backwards ? w - 1 - at : at].r)));
            }
        }
        i = stop;
    }
}

// With an RGB split, how much each channel covers has to stay apart until its trail is whole. Put
// together first, every trail would also take what the other two cover: a dark veil around the picture.
struct Apart {
    Image rg, b;  // R, its cover, G and its cover; B and its cover
    Apart(int width, int height) : rg(Image::blank(width, height)), b(Image::blank(width, height)) {}
};
constexpr int kApart = 4;  // `channel | kApart` = the channel comes from an image of Apart

// Writes one channel of a pixel (0 = R, which starts it over) and keeps the highest alpha.
inline void put_channel(Pixel& to, simd::Vec4 v, int channel) {
    float in[4];
    simd::store(in, v);
    const int c = channel & 3, at = channel & kApart ? (c == 1 ? 2 : 0) : c;
    const float value = in[at], cover = in[channel & kApart ? at + 1 : 3];
    if (c == 0) {
        to = {value, 0.0f, 0.0f, cover};
        return;
    }
    (c == 1 ? to.g : to.b) = value;
    to.a = std::max(to.a, cover);
}

// Where output pixels read the source: pixel (x, y) at (x0 + x·step, y0 + y·step).
struct Grid {
    double x0, y0, step;
};

inline void resample(const Image& src, Image& out, const Grid& g, Border border) {
    parallel_rows(out.height, [&](int y) {
        std::fill_n(&out.at(0, y), size_t(out.width), Pixel{});
        add_row(&out.at(0, y), out.width, src, g.x0, g.step, g.y0 + y * g.step, 1.0f, border);
    });
}

// R, G and B, each from its own place. With `below`, both images are the ones of Apart.
inline void resample_split(const Image& src, Image& out, const Grid (&grid)[3], Border border, Image* below = nullptr) {
    parallel_rows(out.height, [&](int y) {
        static constexpr int kRun = 256;
        Pixel part[3][kRun];
        for (int x = 0; x < out.width; x += kRun) {
            const int n = std::min(kRun, out.width - x);
            for (int c = 0; c < 3; ++c) {
                std::fill_n(part[c], size_t(n), Pixel{});
                add_row(part[c], n, src, grid[c].x0 + x * grid[c].step, grid[c].step, grid[c].y0 + y * grid[c].step,
                        1.0f, border);
            }
            for (int i = 0; i < n; ++i) {
                const Pixel &r = part[0][i], &g = part[1][i], &b = part[2][i];
                if (below) out.at(x + i, y) = {r.r, r.a, g.g, g.a}, below->at(x + i, y) = {b.b, b.a, 0.0f, 0.0f};
                else out.at(x + i, y) = {r.r, g.g, b.b, std::max({r.a, g.a, b.a})};
            }
        }
    });
}

// out(x,y) = mean of A(x − s·dx, y − s·dy) for s ∈ [−½, ½], where A is `src` read through `grid`:
// a box blur along a segment, with constant cost per pixel regardless of its length.
//
// Works on lines parallel to the segment, each with a sliding window, and mixes the two lines on
// both sides of every output pixel. Down = the segment is closer to the vertical: line j crosses
// row m at x = j + k·m (otherwise column m at y = j + k·m). A strip of neighbouring lines advances
// together, so memory is always read and written close by.
//
// `channel` = 0, 1 or 2 writes only R, G or B, in that order: 0 starts the pixel over, and alpha
// ends up as the highest of the three.
constexpr int kAllChannels = -1;
template <bool Down>
void line_box_strips(const Image& src, const Grid& grid, Image& out, double dx, double dy, Border border, int channel) {
    using namespace simd;
    const double k = Down ? dx / dy : dy / dx;  // |k| <= 1
    const double r = std::abs(Down ? dy : dx) * 0.5;
    const int ri = int(r);
    const float fr = float(r - ri);  // weight of the end samples (fractional radius)
    const float norm = 1.0f / (2.0f * ri + 1.0f + 2.0f * fr);
    const int length = Down ? out.height : out.width, breadth = Down ? out.width : out.height;
    const ptrdiff_t next = Down ? 1 : out.width, forward = Down ? out.width : 1;

    static constexpr int kStrip = Down ? 128 : 48, n = kStrip + 1;  // one more line, for the mix
    const double reach = k * (length - 1);
    const int j0 = floor_int(-std::max(0.0, reach)) - 1, j1 = floor_int(breadth - 1 - std::min(0.0, reach)) + 1;
    parallel_rows((j1 - j0) / kStrip + 1, [&](int strip) {
        const int from = j0 + strip * kStrip;
        Pixel sum[n], enter[n], leave[n], left[n], blurred[n];
        auto add_lines = [&](Pixel* to, int m) {
            const double along = Down ? grid.y0 : grid.x0, start = Down ? grid.x0 : grid.y0;
            add_run<Down ? false : true>(to, n, src, start + (from + k * m) * grid.step, grid.step, along + m * grid.step,
                                         1.0f, border);
        };
        // Where the strip is inside the output; before and after there is nothing to do.
        int m0 = 0, m1 = length;
        while (m0 < m1 && (from + kStrip + k * m0 < 0.0 || from + k * m0 > breadth)) ++m0;
        while (m1 > m0 && (from + kStrip + k * (m1 - 1) < 0.0 || from + k * (m1 - 1) > breadth)) --m1;
        for (int m = m0 - ri; m <= m0 + ri && m0 < m1; ++m) add_lines(sum, m);
        add_lines(leave, m0 - ri - 1);
        const Vec4 rim = splat(fr), minus = splat(-1.0f);
        for (int m = m0; m < m1; ++m) {
            std::copy_n(leave, n, left);
            std::fill_n(enter, n, Pixel{});
            std::fill_n(leave, n, Pixel{});
            add_lines(enter, m + ri + 1);
            add_lines(leave, m - ri);
            for (int i = 0; i < n; ++i) {
                const Vec4 s = load(&sum[i].r), e = load(&enter[i].r);
                store(&blurred[i].r, add(s, mul(add(load(&left[i].r), e), rim)));
                store(&sum[i].r, add(s, add(e, mul(load(&leave[i].r), minus))));
            }
            // Pixels between line `from` and the last one of the strip.
            const double shift = from + k * m;
            const int first = -floor_int(-shift);
            const float t = float(first - shift);
            const Vec4 wa = splat((1.0f - t) * norm), wb = splat(t * norm);
            const int begin = std::max(0, -first), end = std::min(kStrip, breadth - first);
            Pixel* to = out.px.data() + m * forward + (first + begin) * next;
            for (int i = begin; i < end; ++i, to += next) {
                const Vec4 v = add(mul(load(&blurred[i].r), wa), mul(load(&blurred[i + 1].r), wb));
                if (channel == kAllChannels) store(&to->r, v);
                else put_channel(*to, v, channel);
            }
        }
    }, 1);
}

inline void line_box(const Image& src, const Grid& grid, Image& out, double dx, double dy, Border border,
                     int channel = kAllChannels) {
    if (std::abs(dy) > std::abs(dx)) line_box_strips<true>(src, grid, out, dx, dy, border, channel);
    else line_box_strips<false>(src, grid, out, dx, dy, border, channel);
}

// out(x,y) = mean of src at scale factors {f·a, f/a} around origin, evaluated at (x+ox, y+oy).
// With a = 1 it is a plain zoom.
inline void zoom_pass(const Image& src, Image& out, double ox, double oy, const Vec2& origin,
                      double f, double a, Border border) {
    parallel_rows(out.height, [&](int y) {
        Pixel* row = &out.at(0, y);
        std::fill_n(row, size_t(out.width), Pixel{});
        const double dx = 0.5 + ox - origin.x, dy = y + 0.5 + oy - origin.y;
        auto add = [&](double k, float weight) {
            add_row(row, out.width, src, origin.x + dx * k, k, origin.y + dy * k, weight, border);
        };
        if (a == 1.0) {
            add(f, 1.0f);
        } else {
            add(f * a, 0.5f);
            add(f / a, 0.5f);
        }
    });
}

// Mean of the zooms around `origin` with factors from fa to fb (fa < fb, geometric spacing),
// by chaining 2-sample passes: n passes = 2^n factors.
inline void zoom_range(const Image& src, Image& out, double ox, double oy, double fa, double fb,
                       const Vec2& origin, Border border) {
    const double corner = std::hypot(std::max(origin.x, src.width - origin.x),
                                     std::max(origin.y, src.height - origin.y));
    const int taps = std::clamp(int(std::ceil((fb - fa) * corner / 1.5)), 2, 256);
    const int passes = int(std::ceil(std::log2(double(taps))));
    const double log_q = std::log(fb / fa);

    // The passes look past the output frame, up to `spread` times farther from the origin or
    // closer to it, so the intermediate images are that much larger.
    const double spread = std::sqrt(fb / fa);
    auto low = [&](double edge, double o) {
        return std::floor(o + std::min((edge - o) * spread, (edge - o) / spread));
    };
    auto high = [&](double edge, double o) {
        return std::ceil(o + std::max((edge - o) * spread, (edge - o) / spread));
    };
    const double x0 = low(ox, origin.x), y0 = low(oy, origin.y);
    const int w = int(high(ox + out.width, origin.x) - x0), h = int(high(oy + out.height, origin.y) - y0);
    const Vec2 center{origin.x - x0, origin.y - y0};

    Image a = Image::blank(w, h), b = Image::blank(w, h);
    zoom_pass(src, a, x0, y0, origin, std::sqrt(fa * fb), 1.0, border);
    for (int i = 0; i < passes; ++i) {
        const double step = std::exp(log_q / double(int64_t(4) << i));  // q^(1/2^(i+2))
        if (i + 1 == passes) {
            zoom_pass(a, out, ox - x0, oy - y0, center, 1.0, step, border);
        } else {
            zoom_pass(a, b, 0, 0, center, 1.0, step, border);
            std::swap(a, b);
        }
    }
}

// Mean of the zooms around `origin` with factors from fa to fb (fa < fb), evenly spaced.
inline void zoom_blur(const Image& src, Image& out, double ox, double oy, double fa, double fb,
                      const Vec2& origin, Border border) {
    // Every factor weighs the same, so a wide range is split where geometric spacing would drift.
    const int parts = int(std::ceil(std::log(fb / fa) / std::log(1.3)));
    if (parts <= 1) {
        zoom_range(src, out, ox, oy, fa, fb, origin, border);
        return;
    }
    Image part = Image::blank(out.width, out.height);
    std::fill(out.px.begin(), out.px.end(), Pixel{});
    for (int i = 0; i < parts; ++i) {
        const double lo = fa * std::pow(fb / fa, double(i) / parts), hi = fa * std::pow(fb / fa, double(i + 1) / parts);
        zoom_range(src, part, ox, oy, lo, hi, origin, border);
        const float weight = float((hi - lo) / (fb - fa));
        parallel_rows(out.height, [&](int y) {
            for (int x = 0; x < out.width; ++x) add_scaled(out.at(x, y), part.at(x, y), weight);
        });
    }
}

// Is the Scale motion blur wide enough to show?
inline bool zoom_is_blurred(const ScaleState& sc) {
    return sc.active && sc.motion_blur &&
           std::max(sc.factor_from, sc.factor_to) >= 1.0005 * std::min(sc.factor_from, sc.factor_to);
}

// Zoom around `origin`, with its motion blur.
inline void zoom(const Image& src, Image& out, double ox, double oy, const ScaleState& sc,
                 const Vec2& origin, Border border) {
    if (zoom_is_blurred(sc)) {
        zoom_blur(src, out, ox, oy, std::min(sc.factor_from, sc.factor_to),
                  std::max(sc.factor_from, sc.factor_to), origin, border);
    } else {
        zoom_pass(src, out, ox, oy, origin, sc.factor, 1.0, border);
    }
}

// Zoom with motion blur plus a displacement from `to` (at t) to `from` (far end of the blur).
// Every pixel travels in a straight line, which is a zoom blur around some other center.
inline void zoom_and_slide(const Image& src, Image& out, const ScaleState& sc, const Vec2& to, const Vec2& from,
                           const Placement& pl, const Vec2& origin, Border border) {
    const double f0 = sc.factor, f1 = sc.factor_trail();
    // At factor f, output x reads the source at s + (x - c)·f; both ends of the travel give c and s.
    auto solve = [&](double o, double d0, double d1, double& c, double& s) {
        const double at0 = o - (o + d0) * f0, at1 = o - (o + d1) * f1;
        c = (at0 - at1) / (f1 - f0);
        s = at0 + c * f0;
    };
    Vec2 c, s;
    solve(origin.x, to.x, from.x, c.x, s.x);
    solve(origin.y, to.y, from.y, c.y, s.y);
    zoom_blur(src, out, pl.src_x - c.x + s.x, pl.src_y - c.y + s.y, std::min(f0, f1), std::max(f0, f1), s, border);
}

// Twitch order: the Slide that takes the picture to the middle of its trail, and what is left
// for the moved picture (Scale and the trail).
struct SlideSteps {
    FrameState move, rest;
};
inline SlideSteps slide_steps(const FrameState& st) {
    SlideSteps s{st, st};
    s.move.scale.active = false;
    s.move.slide.motion_blur = false;
    s.rest.slide.active = st.slide.active && st.slide.motion_blur;
    auto split = [&](const Segment& g, Segment& move, Segment& rest) {
        const Vec2 middle = st.slide.motion_blur ? lerp(g.to, g.from, 0.5) : g.to;
        move = {middle, middle};
        rest = {{g.from.x - middle.x, g.from.y - middle.y}, {g.to.x - middle.x, g.to.y - middle.y}};
    };
    split(st.slide.main, s.move.slide.main, s.rest.slide.main);
    for (int c = 0; c < 3; ++c) split(st.slide.channel[c], s.move.slide.channel[c], s.rest.slide.channel[c]);
    return s;
}

// Scale (zoom) then Slide (displacement + RGB split + trail), as Classic does.
inline void zoom_then_slide(const Image& src, Image& dst, const FrameState& st, const Placement& pl, Border border) {
    const double k = pl.pixel_scale;
    const ScaleState& sc = st.scale;
    const SlideState& sl = st.slide;
    const Vec2 origin{sc.origin.x * k, sc.origin.y * k};

    if (sc.active && !sl.active) {
        zoom(src, dst, pl.src_x, pl.src_y, sc, origin, border);
        return;
    }
    const bool zoom_blurred = zoom_is_blurred(sc);
    // Without its own motion blur, the zoom is folded into Slide sampling.
    const double f = sc.active ? sc.factor : 1.0;
    auto grid = [&](const Vec2& off) {
        return Grid{origin.x + (0.5 + pl.src_x - off.x - origin.x) * f, origin.y + (0.5 + pl.src_y - off.y - origin.y) * f, f};
    };

    // Fills `out` with `src` displaced by segment g (with a trail when motion blur is on).
    // With `channel`, only that one.
    auto slide_into = [&](const Segment& g, Image& out, int channel) {
        const Vec2 to{g.to.x * k, g.to.y * k}, from{g.from.x * k, g.from.y * k};
        const double dx = from.x - to.x, dy = from.y - to.y;
        if (!zoom_blurred && sl.motion_blur && std::hypot(dx, dy) >= 0.5) {
            line_box(src, grid({(to.x + from.x) * 0.5, (to.y + from.y) * 0.5}), out, dx, dy, border, channel);
            return;
        }
        Image whole;
        if (channel != kAllChannels) whole = Image::blank(out.width, out.height);
        Image& dest = channel != kAllChannels ? whole : out;
        if (zoom_blurred) zoom_and_slide(src, dest, sc, to, sl.motion_blur ? from : to, pl, origin, border);
        else resample(src, dest, grid(to), border);
        if (channel != kAllChannels)
            parallel_rows(out.height, [&](int y) {
                for (int x = 0; x < out.width; ++x) put_channel(out.at(x, y), simd::load(&whole.at(x, y).r), channel);
            });
    };

    if (!sl.rgb_split) {
        slide_into(sl.active ? sl.main : Segment{}, dst, kAllChannels);
        return;
    }
    // Moderate RGB split: the channel trails nearly match the main one.
    // Compute the trail once and only shift each channel into place (≈3× faster).
    if (st.style != Style::Twitch && sl.split_amount <= 0.5) {
        Image trail = Image::blank(dst.width, dst.height);
        slide_into(sl.main, trail, kAllChannels);
        auto mid = [&](const Segment& g) {
            const Vec2 m = lerp(g.to, g.from, sl.motion_blur ? 0.5 : 0.0);
            return Vec2{m.x * k, m.y * k};
        };
        const Vec2 m = mid(sl.main);
        Grid grids[3];
        for (int c = 0; c < 3; ++c) {
            const Vec2 mc = mid(sl.channel[c]);
            grids[c] = {0.5 - (mc.x - m.x), 0.5 - (mc.y - m.y), 1.0};
        }
        resample_split(trail, dst, grids, Border::Clamp);
        return;
    }

    if (!sl.motion_blur && !zoom_blurred) {
        Grid grids[3];
        for (int c = 0; c < 3; ++c) grids[c] = grid({sl.channel[c].to.x * k, sl.channel[c].to.y * k});
        resample_split(src, dst, grids, border);
        return;
    }
    for (int c = 0; c < 3; ++c) slide_into(sl.channel[c], dst, c);
}

// Brings a coordinate outside [0, n] back in for the border mode; -1 = transparent.
inline double wrap_into(double v, double n, Border border) {
    if ((v >= 0.0 && v <= n) || border == Border::Expand) return v;
    switch (border) {
        case Border::Tile: return v - n * std::floor(v / n);
        case Border::Mirror: {
            const double m = v - 2.0 * n * std::floor(v / (2.0 * n));
            return m <= n ? m : 2.0 * n - m;
        }
        case Border::Clamp: return std::clamp(v, 0.5, n - 0.5);
        default: return -1.0;
    }
}

// Twitch order without motion blur: the zoom reads the moved picture, in a single resampling.
inline void slide_then_zoom(const Image& src, Image& dst, const SlideState& sl, double f, const Vec2& origin,
                            const Placement& pl, Border border) {
    const double w = src.width, x0 = origin.x + (0.5 + pl.src_x - origin.x) * f;
    // The pixels that the zoom finds inside the canvas.
    int first = 0, last = dst.width;
    if (border != Border::Expand) {
        first = std::clamp(int(std::ceil(-x0 / f)), 0, dst.width);
        last = std::clamp(int(std::floor((w - x0) / f)) + 1, first, dst.width);
    }
    const int channels = sl.rgb_split ? 3 : 1;
    parallel_rows(dst.height, [&](int y) {
        thread_local std::vector<Pixel> part[3];
        const double sy = wrap_into(origin.y + (y + 0.5 + pl.src_y - origin.y) * f, src.height, border);
        for (int c = 0; c < channels; ++c) {
            part[c].assign(size_t(dst.width), Pixel{});
            if (sy < 0.0 && border != Border::Expand) continue;
            const Segment& g = sl.rgb_split ? sl.channel[c] : sl.main;
            const Vec2 to{g.to.x * pl.pixel_scale, g.to.y * pl.pixel_scale};
            add_row(part[c].data() + first, last - first, src, x0 + first * f - to.x, f, sy - to.y, 1.0f, border);
            for (int x = 0; x < dst.width; ++x) {
                if (x == first) x = last;
                if (x >= dst.width) break;
                const double sx = wrap_into(x0 + x * f, w, border);
                if (sx >= 0.0) part[c][size_t(x)] = sample(src, sx - to.x, sy - to.y, border);
            }
        }
        for (int x = 0; x < dst.width; ++x) {
            const Pixel& r = part[0][size_t(x)];
            if (channels == 1) {
                dst.at(x, y) = r;
                continue;
            }
            const Pixel &g = part[1][size_t(x)], &b = part[2][size_t(x)];
            dst.at(x, y) = {r.r, g.g, b.b, std::max({r.a, g.a, b.a})};
        }
    });
}

// One channel of the picture blurred along `g`.
inline void trail_channel(const Image& src, Image& out, const Segment& g, const Placement& pl, Border border, int channel) {
    const double k = pl.pixel_scale;
    const Vec2 to{g.to.x * k, g.to.y * k}, from{g.from.x * k, g.from.y * k};
    const double dx = from.x - to.x, dy = from.y - to.y;
    auto grid = [&](const Vec2& off) { return Grid{0.5 + pl.src_x - off.x, 0.5 + pl.src_y - off.y, 1.0}; };
    if (std::hypot(dx, dy) >= 0.5) {
        line_box(src, grid(lerp(to, from, 0.5)), out, dx, dy, border, channel);
        return;
    }
    Image still = Image::blank(out.width, out.height);
    resample(src, still, grid(to), border);
    parallel_rows(out.height, [&](int y) {
        for (int x = 0; x < out.width; ++x) put_channel(out.at(x, y), simd::load(&still.at(x, y).r), channel);
    });
}

// Geometry pass. In Twitch order the picture moves to the middle of its trail, zooms with its
// own blur, and that frame leaves the trail.
inline void geometry(const Image& src, Image& dst, const FrameState& st, const Placement& pl, Border border) {
    const ScaleState& sc = st.scale;
    const SlideState& sl = st.slide;
    if (st.style != Style::Twitch || !sl.active || !(sc.active || sl.motion_blur)) {
        zoom_then_slide(src, dst, st, pl, border);
        return;
    }
    const double k = pl.pixel_scale;
    const Vec2 origin{sc.origin.x * k, sc.origin.y * k};
    if (!sl.motion_blur && !zoom_is_blurred(sc)) {
        slide_then_zoom(src, dst, sl, sc.factor, origin, pl, border);
        return;
    }
    const SlideSteps steps = slide_steps(st);
    auto moves = [](const Segment& g) { return std::abs(g.to.x) > 1e-6 || std::abs(g.to.y) > 1e-6; };
    const SlideState& move = steps.move.slide;
    const Image* picture = &src;
    Image moved, zoomed;
    const bool channels_move = sl.rgb_split && (moves(move.channel[0]) || moves(move.channel[1]) || moves(move.channel[2]));
    if (moves(move.main) || channels_move) {
        moved = Image::blank(src.width, src.height);
        zoom_then_slide(src, moved, steps.move, {0, 0, k}, border);
        picture = &moved;
    }
    if (!sl.motion_blur) {
        zoom(*picture, dst, pl.src_x, pl.src_y, sc, origin, border);
        return;
    }
    if (sc.active) {
        zoomed = Image::blank(src.width, src.height);
        zoom(*picture, zoomed, 0, 0, sc, origin, border);
        picture = &zoomed;
    }
    FrameState trail = steps.rest;
    trail.scale.active = false;
    zoom_then_slide(*picture, dst, trail, pl, trail_border(border));
}

// Two box blurs along one axis, in place. Each reaches `half` pixels to each side (fractional: the
// end pixels get partial weight, so an animated blur grows smoothly). Edges mirror.
// Neighbouring lines go together: columns share cache lines, and rows give the processor several
// sums to add at once.
template <bool Down, int kLanes = Down ? 16 : 4>
void double_box(Image& img, double half) {
    using namespace simd;
    const int ri = int(half), length = Down ? img.height : img.width, across = Down ? img.width : img.height;
    const float fr = float(half - ri), norm = 1.0f / (2.0f * ri + 1.0f + 2.0f * fr);
    const int blocks = (across + kLanes - 1) / kLanes;
    parallel_rows(blocks, [&](int block) {
        const int first = block * kLanes, n = std::min(kLanes, across - first);
        thread_local std::vector<Pixel> line, once;
        line.resize(size_t(length) * kLanes);
        once.resize(size_t(length) * kLanes);
        auto pixel = [&](int i, int lane) -> Pixel& { return Down ? img.at(first + lane, i) : img.at(i, first + lane); };
        for (int i = 0; i < length; ++i)
            for (int lane = 0; lane < n; ++lane) line[size_t(i * kLanes + lane)] = pixel(i, lane);
        const Vec4 rim = splat(fr), scale = splat(norm), minus = splat(-1.0f);
        auto box = [&](const Pixel* from, bool last) {
            auto get = [&](int i) { return from + ptrdiff_t(wrap(i, length, Border::Mirror)) * kLanes; };
            Vec4 sum[kLanes];
            for (int lane = 0; lane < n; ++lane) sum[lane] = splat(0.0f);
            for (int i = -ri; i <= ri; ++i) {
                const Pixel* p = get(i);
                for (int lane = 0; lane < n; ++lane) sum[lane] = add(sum[lane], load(&p[lane].r));
            }
            for (int i = 0; i < length; ++i) {
                const Pixel *before = get(i - ri - 1), *after = get(i + ri + 1), *oldest = get(i - ri);
                for (int lane = 0; lane < n; ++lane) {
                    const Vec4 enter = load(&after[lane].r);
                    Pixel& to = last ? pixel(i, lane) : once[size_t(i * kLanes + lane)];
                    store(&to.r, mul(add(sum[lane], mul(add(load(&before[lane].r), enter), rim)), scale));
                    sum[lane] = add(sum[lane], add(enter, mul(load(&oldest[lane].r), minus)));
                }
            }
        };
        box(line.data(), false);
        box(once.data(), true);
    }, 4);
}

// Soft blur reaching `size_x` / `size_y` pixels to each side: two boxes per axis make a
// triangular falloff, without the hard edges of a single box.
inline void soft_blur(Image& img, double size_x, double size_y) {
    if (size_x * 0.5 >= kMinBlur) double_box<false>(img, size_x * 0.5);
    if (size_y * 0.5 >= kMinBlur) double_box<true>(img, size_y * 0.5);
}

// Disc blur ("lens blur"). Radii above kLensMaxRadius work on a reduced copy, so
// the cost per pixel stays bounded.
inline Image lens_blur(const Image& src, double radius) {
    const int f = std::max(1, int(std::ceil(radius / kLensMaxRadius)));
    const int w = (src.width + f - 1) / f, h = (src.height + f - 1) / f;

    // Disc weights: 1 inside, fading over one pixel at the rim. Each row of the disc is a
    // solid chord [-half, half], read from running sums, plus a few rim pixels.
    const float r = float(radius / f);
    const int ri = int(std::ceil(r));
    struct Tap {
        int dx;
        float w;
    };
    struct Row {
        int half = -1;
        std::vector<Tap> rim;
    };
    std::vector<Row> rows(size_t(2 * ri + 1));
    float total = 0.0f;
    for (int dy = -ri; dy <= ri; ++dy)
        for (int dx = -ri; dx <= ri; ++dx) {
            const float weight = std::clamp(r + 0.5f - std::sqrt(float(dx * dx + dy * dy)), 0.0f, 1.0f);
            total += weight;
            Row& row = rows[size_t(dy + ri)];
            if (weight >= 1.0f) row.half = std::max(row.half, dx);
            else if (weight > 0.0f) row.rim.push_back({dx, weight});
        }

    // Reduced image with `ri` mirrored pixels on the left and right, and its running sums:
    // sums(i, y) = padded pixels [0, i) of row y.
    Image padded(w + 2 * ri, h), sums(w + 2 * ri + 1, h);
    const float block = 1.0f / float(f * f);
    parallel_rows(h, [&](int y) {
        for (int x = 0; x < w; ++x)
            for (int j = 0; j < f; ++j)
                for (int i = 0; i < f; ++i)
                    add_scaled(padded.at(x + ri, y),
                               src.at(std::min(x * f + i, src.width - 1), std::min(y * f + j, src.height - 1)),
                               block);
        for (int i = 1; i <= ri; ++i) {
            padded.at(ri - i, y) = padded.at(ri + wrap(-i, w, Border::Mirror), y);
            padded.at(ri + w - 1 + i, y) = padded.at(ri + wrap(w - 1 + i, w, Border::Mirror), y);
        }
        Pixel acc;
        for (int i = 0; i < padded.width; ++i) {
            add_scaled(acc, padded.at(i, y), 1.0f);
            sums.at(i + 1, y) = acc;
        }
    });

    // Flat float arrays, so the compiler can vectorize, and short enough to stay in the fastest cache.
    Image disc(w, h);
    static constexpr int kRun = 256;
    parallel_rows(h * ((w + kRun - 1) / kRun), [&](int run) {
        const int y = run / ((w + kRun - 1) / kRun), x0 = run % ((w + kRun - 1) / kRun) * kRun;
        float* out = &disc.at(x0, y).r;
        const int n = 4 * std::min(kRun, w - x0);
        for (int dy = -ri; dy <= ri; ++dy) {
            const Row& row = rows[size_t(dy + ri)];
            const int sy = wrap(y + dy, h, Border::Mirror);
            if (row.half >= 0) {
                const float* hi = &sums.at(x0 + ri + row.half + 1, sy).r;
                const float* lo = &sums.at(x0 + ri - row.half, sy).r;
                for (int k = 0; k < n; ++k) out[k] += hi[k] - lo[k];
            }
            for (const Tap& t : row.rim) {
                const float* s = &padded.at(x0 + ri + t.dx, sy).r;
                for (int k = 0; k < n; ++k) out[k] += s[k] * t.w;
            }
        }
        for (int k = 0; k < n; ++k) out[k] /= total;
    });
    if (f == 1) return disc;

    Image out = Image::blank(src.width, src.height);
    parallel_rows(out.height, [&](int y) {
        for (int x = 0; x < out.width; ++x)
            out.at(x, y) = sample(disc, (x + 0.5) / f, (y + 0.5) / f, Border::Clamp);
    });
    return out;
}

// Weight of a pixel in the blur: 1 at or above the holdout brightness, falling to 0 at black.
// It scales both the color and the alpha, so what it holds out also turns transparent.
inline float holdout_weight(const Pixel& p, float holdout, float sharpness) {
    const float level = (p.r + p.g + p.b) / 3.0f;
    if (level >= holdout || sharpness <= 0.0f) return 1.0f;
    return level <= 0.0f ? 0.0f : std::pow(level / holdout, sharpness);
}

// One premultiplied channel: blur `s` (alpha `sa`) over base `b` (alpha `ba`).
inline float blend_channel(BlendMode mode, float b, float ba, float s, float sa) {
    const float outside = s * (1.0f - ba) + b * (1.0f - sa);  // where only one of them covers
    switch (mode) {
        case BlendMode::Screen: return b + s - b * s;
        case BlendMode::Add: return b + s;
        case BlendMode::Multiply: return b * s + outside;
        case BlendMode::Overlay:
            return outside + (2.0f * b < ba ? 2.0f * b * s : sa * ba - 2.0f * (ba - b) * (sa - s));
        default: return s + b * (1.0f - sa);
    }
}

// Alpha that goes with blend_channel. Glows (Screen, Add) are only as opaque as they are
// bright, and Overlay recolors the image without spilling around it.
inline float blend_alpha(BlendMode mode, float ba, float sa, float brightest) {
    switch (mode) {
        case BlendMode::Screen:
        case BlendMode::Add: return std::max({ba, sa, std::min(1.0f, brightest)});
        case BlendMode::Overlay: return ba;
        default: return ba + sa - ba * sa;
    }
}

// The lens blur averages squared colors: highlights dominate, as light does through a lens.
inline Pixel square_light(const Pixel& p) {
    auto sq = [](float v) { return v > 0.0f ? v * v : 0.0f; };
    return {sq(p.r), sq(p.g), sq(p.b), p.a};
}
inline Pixel unsquare_light(const Pixel& p) {
    auto root = [](float v) { return std::sqrt(std::max(0.0f, v)); };
    return {root(p.r), root(p.g), root(p.b), p.a};
}

// Limits a premultiplied color to white.
inline void clip_to_white(Pixel& p) {
    p.r = std::min(p.r, p.a);
    p.g = std::min(p.g, p.a);
    p.b = std::min(p.b, p.a);
}

inline void blur(Image& img, const BlurState& b, double pixel_scale) {
    const float holdout = float(b.holdout), sharpness = float(b.holdout_sharpness);
    const bool lens = b.lens_radius > 0.0;
    Image blurred = img;
    if (holdout > 0.0f || lens) {
        parallel_rows(img.height, [&](int y) {
            for (int x = 0; x < img.width; ++x) {
                Pixel& p = blurred.at(x, y);
                const float w = holdout_weight(p, holdout, sharpness);
                p = {p.r * w * w, p.g * w * w, p.b * w * w, p.a * w};
                if (lens) p = square_light(p);
            }
        });
    }
    if (lens) {
        blurred = lens_blur(blurred, b.lens_radius * pixel_scale);
    } else {
        soft_blur(blurred, b.size_x * pixel_scale, b.size_y * pixel_scale);
    }

    const float op = float(std::clamp(b.opacity, 0.0, 1.0));
    const float tr = float(b.tint.r * b.boost), tg = float(b.tint.g * b.boost),
                tb = float(b.tint.b * b.boost);
    parallel_rows(img.height, [&](int y) {
        for (int x = 0; x < img.width; ++x) {
            Pixel& o = img.at(x, y);
            Pixel q = blurred.at(x, y);
            if (lens) q = unsquare_light(q);
            q.r *= tr; q.g *= tg; q.b *= tb;
            // A boosted or lens-blurred glow needs enough alpha to carry its color.
            q.a = std::max(q.a, std::min(1.0f, std::max({q.r, q.g, q.b})));
            if (b.mode == BlendMode::None) {
                o = q;
                continue;
            }
            Pixel m{blend_channel(b.mode, o.r, o.a, q.r, q.a), blend_channel(b.mode, o.g, o.a, q.g, q.a),
                    blend_channel(b.mode, o.b, o.a, q.b, q.a), 0.0f};
            m.a = blend_alpha(b.mode, o.a, q.a, std::max({m.r, m.g, m.b}));
            o.r += (m.r - o.r) * op;
            o.g += (m.g - o.g) * op;
            o.b += (m.b - o.b) * op;
            o.a += (m.a - o.a) * op;
        }
    });
}

// Light. Brighter is a plain gain; Darker also raises contrast around mid gray, so
// shadows sink to black while highlights only dim.
inline Pixel apply_light(const Pixel& p, float gain, float contrast) {
    const float mid = 0.5f * p.a;
    auto channel = [&](float v) {
        return contrast == 1.0f ? v * gain : std::max(0.0f, (v - mid) * contrast + mid) * gain;
    };
    return {channel(p.r), channel(p.g), channel(p.b), p.a};
}

// Contrast that goes with a Light gain: 1 when brightening, up to 5 as the gain nears 0.
inline float light_contrast(float gain) { return gain < 1.0f ? 1.0f / (0.8f * gain + 0.2f) : 1.0f; }

// Color. Filters the pixel through the tint, then hands the brightness the filter removed
// back to the channels, up to a common ceiling: midtones take the tint, highlights stay bright.
// With `to_white` (Twitch order) each channel takes light until it is white, even if others
// are already brighter than that, and the filtered color never goes past white.
inline Pixel apply_color(const Pixel& p, const float tint[3], float strength, bool to_white) {
    float c[3] = {p.r * tint[0], p.g * tint[1], p.b * tint[2]};
    float left = (p.r + p.g + p.b) - (c[0] + c[1] + c[2]);
    const float limit = std::max({p.a, p.r, p.g, p.b});
    const float ceiling = to_white ? p.a : std::min(limit, std::max({c[0], c[1], c[2]}) + left / 3.0f);
    for (int i = 0; i < 3; ++i) {
        const float add = std::min(left / float(3 - i), std::max(0.0f, ceiling - c[i]));
        c[i] = std::min(c[i] + add, ceiling);
        left -= add;
    }
    return {p.r + (c[0] - p.r) * strength, p.g + (c[1] - p.g) * strength, p.b + (c[2] - p.b) * strength, p.a};
}

// Light, then Color. In Twitch order, 8 and 16-bit projects then lose what is brighter than white.
inline void tone(Image& img, const LightState& light, const ColorState& color, bool twitch_order, bool clip) {
    const float gain = light.active ? float(light.gain) : 1.0f;
    const float contrast = light_contrast(gain);
    const float s = color.active ? float(std::clamp(color.strength, 0.0, 1.0)) : 0.0f;
    const float tint[3] = {float(color.color.r), float(color.color.g), float(color.color.b)};
    parallel_rows(img.height, [&](int y) {
        for (int x = 0; x < img.width; ++x) {
            Pixel& p = img.at(x, y);
            p = apply_light(p, gain, contrast);
            if (s > 0.0f) p = apply_color(p, tint, s, twitch_order);
            if (clip) clip_to_white(p);
        }
    });
}

// Color, between the move and the trails of an RGB split.
inline void tone(Apart& img, const ColorState& color, bool clip) {
    const float s = float(std::clamp(color.strength, 0.0, 1.0));
    const float tint[3] = {float(color.color.r), float(color.color.g), float(color.color.b)};
    parallel_rows(img.rg.height, [&](int y) {
        for (int x = 0; x < img.rg.width; ++x) {
            Pixel &rg = img.rg.at(x, y), &b = img.b.at(x, y);
            Pixel p = apply_color({rg.r, rg.b, b.r, std::max({rg.g, rg.a, b.g})}, tint, s, true);
            if (clip) clip_to_white(p);
            // Color takes every channel to wherever there was one.
            rg = {p.r, rg.g + (p.a - rg.g) * s, p.g, rg.a + (p.a - rg.a) * s};
            b = {p.b, b.g + (p.a - b.g) * s, 0.0f, 0.0f};
        }
    });
}

// Whether the picture stays opaque everywhere, however it moves.
inline bool covers_all(const Image& src, Border border) {
    if (border != Border::Mirror && border != Border::Tile && border != Border::Clamp) return false;
    std::atomic<bool> all{true};
    parallel_rows(src.height, [&](int y) {
        if (!all.load(std::memory_order_relaxed)) return;
        const Pixel* row = &src.at(0, y);
        if (std::any_of(row, row + src.width, [](const Pixel& p) { return p.a < 1.0f; })) all = false;
    });
    return all;
}

// Twitch order, for an RGB split with motion blur: move, Color, zoom and, channel by channel, the trail.
inline void split_trails(const Image& src, Image& dst, const FrameState& st, const Placement& pl, Border border) {
    const double k = pl.pixel_scale;
    const ScaleState& sc = st.scale;
    const Vec2 origin{sc.origin.x * k, sc.origin.y * k};
    const SlideSteps steps = slide_steps(st);
    const SlideState& move = steps.move.slide;
    const Segment(&trail)[3] = steps.rest.slide.channel;
    if (!st.color.active && !zoom_is_blurred(sc)) {
        Image moved = Image::blank(src.width, src.height);
        for (int c = 0; c < 3; ++c) {
            SlideState one = move;
            one.rgb_split = false;
            one.main = move.channel[c];
            slide_then_zoom(src, moved, one, sc.active ? sc.factor : 1.0, origin, {0, 0, k}, border);
            trail_channel(moved, dst, trail[c], pl, trail_border(border), c);
        }
        return;
    }
    Apart picture(src.width, src.height);
    Grid grids[3];
    for (int c = 0; c < 3; ++c) grids[c] = {0.5 - move.channel[c].to.x * k, 0.5 - move.channel[c].to.y * k, 1.0};
    resample_split(src, picture.rg, grids, border, &picture.b);
    if (st.color.active) tone(picture, st.color, st.clip);
    if (sc.active) {
        Apart zoomed(src.width, src.height);
        zoom(picture.rg, zoomed.rg, 0, 0, sc, origin, border);
        zoom(picture.b, zoomed.b, 0, 0, sc, origin, border);
        std::swap(picture, zoomed);
    }
    for (int c = 0; c < 3; ++c)
        trail_channel(c == 2 ? picture.b : picture.rg, dst, trail[c], pl, trail_border(border), c | kApart);
}

// Modern -----------------------------------------------------------------------
// The motion blur and the lens add up light, not color values: in between, colors are squared
// (gamma 2, sign kept) and weighed by how much of the pixel they cover.
inline Pixel to_light(const Pixel& p) {
    using namespace simd;
    if (p.a <= 0.0f) return {};
    const Vec4 v = load(&p.r);
    Pixel out;
    store(&out.r, mul(mul(v, abs(v)), splat(1.0f / p.a)));
    out.a = p.a;
    return out;
}
// `alpha` = how much of the pixel each channel covers.
inline Pixel from_light(simd::Vec4 v, simd::Vec4 alpha) {
    Pixel out;
    simd::store(&out.r, simd::copysign(simd::sqrt(simd::mul(simd::abs(v), simd::max(alpha, simd::splat(0.0f)))), v));
    return out;
}

// Up to here the samples of a blur are bilinear; past it they are so many that the nearest pixel does.
inline constexpr int kFewSamples = 32;

// The motion blur as a list of samples along the path. A fast one would need hundreds: instead the
// picture is first smeared a little along `smear`, the way it moves the fastest, which fills the
// gaps between samples.
struct PathPlan {
    int samples = 1;
    double travel = 0.0;  // pixels covered at the top speed
    Vec2 smear;  // pixels; 0 = not needed
};
inline PathPlan plan_path(const FrameState& st, double width, double height, const Vec2& origin, double pixel_scale) {
    const ModernState& m = st.modern;
    PathPlan plan;
    if (!m.blurred) return plan;
    const double corner = std::hypot(std::max(origin.x, width - origin.x), std::max(origin.y, height - origin.y));
    double slide = 0.0, zoom = 0.0;
    Vec2 fastest;
    for (int i = 0; i < kPathSteps; ++i) {
        const auto &a = m.path[i], &b = m.path[i + 1];
        const Vec2 d{(b.offset.x - a.offset.x) * pixel_scale, (b.offset.y - a.offset.y) * pixel_scale};
        if (std::hypot(d.x, d.y) > slide) {
            slide = std::hypot(d.x, d.y);
            fastest = d;
        }
        zoom = std::max(zoom, std::abs(a.factor - b.factor) * corner);
    }
    // About one sample per pixel where it moves the fastest. The smear cannot help the zoom.
    const double travel = slide * kPathSteps, zoom_travel = zoom * kPathSteps;
    plan.travel = std::max(travel, zoom_travel);
    const int most = zoom_travel > 64.0 ? 128 : 64;
    plan.samples = std::clamp(int(std::ceil(plan.travel)), 2, most);
    if (travel > most) plan.smear = {fastest.x * kPathSteps / most, fastest.y * kPathSteps / most};
    return plan;
}

// Position and zoom of sample `i` of `n`, in output pixels.
inline ModernState::Pose pose_at(const ModernState& m, int i, int n, double pixel_scale) {
    const double at = (i + 0.5) / n * kPathSteps;
    const int step = std::min(int(at), kPathSteps - 1);
    const auto &a = m.path[step], &b = m.path[step + 1];
    const Vec2 off = lerp(a.offset, b.offset, at - step);
    return {{off.x * pixel_scale, off.y * pixel_scale}, a.factor + (b.factor - a.factor) * (at - step)};
}

inline Image smeared(const Image& img, const Vec2& d, Border border) {
    Image out = Image::blank(img.width, img.height);
    line_box(img, {0.5, 0.5, 1.0}, out, d.x, d.y, trail_border(border));
    return out;
}

// The picture along its path while the shutter is open. `src` (which it may change) and `out` hold light.
inline void follow_path(Image& src, Image& out, const FrameState& st, const Placement& pl, Border border) {
    const double k = pl.pixel_scale;
    const Vec2 origin{st.scale.origin.x * k, st.scale.origin.y * k};
    const PathPlan plan = plan_path(st, src.width, src.height, origin, k);
    if (plan.smear.x != 0.0 || plan.smear.y != 0.0) src = smeared(src, plan.smear, border);
    const int n = plan.samples;
    std::vector<ModernState::Pose> poses;
    for (int i = 0; i < n; ++i) poses.push_back(pose_at(st.modern, i, n, k));
    const float weight = 1.0f / float(n);
    parallel_stretches<128>(out.width, out.height, [&](int x, int y, int count) {
        Pixel* sum = &out.at(x, y);
        std::fill_n(sum, size_t(count), Pixel{});
        for (const auto& p : poses) {
            const double sx = origin.x + (x + 0.5 + pl.src_x - origin.x - p.offset.x) * p.factor;
            const double sy = origin.y + (y + 0.5 + pl.src_y - origin.y - p.offset.y) * p.factor;
            if (n > kFewSamples) add_nearest_row(sum, count, src, sx, p.factor, sy, border);
            else add_row(sum, count, src, sx, p.factor, sy, weight, border);
        }
        if (n > kFewSamples)
            for (int i = 0; i < count; ++i) simd::store(&sum[i].r, simd::mul(simd::load(&sum[i].r), simd::splat(weight)));
    });
}

// RGB split as a lens does it: the colors part along R → G → B. Seen as a spectrum, 0 is R, 0.5 is
// G and 1 is B; each channel gathers the colors around its own, the wider the more Lens Look there
// is. Without it there is nothing in between: three clean copies.
struct Ray {
    Vec2 shift;     // output pixels
    bool blue;      // on the G → B half
    float w[4];     // of R, G and B
};
// How far the color of a channel spreads over the spectrum, with `steps` rays on each half.
inline double spectrum_width(double lens, int steps) { return std::max(0.26 * lens, 0.075 / steps); }
struct SpectrumPlan {
    double longest = 0.0;  // of both halves, in pixels
    std::vector<Ray> rays;
    Vec2 smear[2];  // fills the gaps between rays, on the R → G and G → B halves; 0 = not needed
};
inline SpectrumPlan plan_spectrum(const ModernState& m, double pixel_scale) {
    SpectrumPlan plan;
    const Vec2* s = m.shift;
    double& longest = plan.longest;
    Vec2 half[2];
    for (int i = 0; i < 2; ++i) {
        half[i] = {(s[i + 1].x - s[i].x) * pixel_scale, (s[i + 1].y - s[i].y) * pixel_scale};
        longest = std::max(longest, std::hypot(half[i].x, half[i].y));
    }
    const int steps = m.lens <= 0.0 ? 1 : std::clamp(int(std::ceil(longest)), 4, 16);  // of each half
    if (m.lens > 0.0 && longest > steps)
        for (int i = 0; i < 2; ++i) plan.smear[i] = {half[i].x / steps, half[i].y / steps};
    const double width = spectrum_width(m.lens, steps);
    float total[3] = {0, 0, 0};
    for (int i = 0; i <= 2 * steps; ++i) {
        const double hue = 0.5 * i / steps;
        Ray ray;
        ray.blue = i > steps;
        const Vec2 v = ray.blue ? lerp(s[1], s[2], 2 * hue - 1) : lerp(s[0], s[1], 2 * hue);
        ray.shift = {v.x * pixel_scale, v.y * pixel_scale};
        for (int c = 0; c < 3; ++c) {
            const double d = (hue - 0.5 * c) / width;
            total[c] += ray.w[c] = float(std::exp(-d * d));
        }
        ray.w[3] = 0.0f;
        plan.rays.push_back(ray);
    }
    for (Ray& ray : plan.rays)
        for (int c = 0; c < 3; ++c) ray.w[c] /= total[c];
    return plan;
}

// `src` is the whole layer, in light; `out` gets colors. `opaque`: there is no transparency to split.
inline void split_colors(const Image& src, Image& out, const ModernState& m, const Placement& pl, Border border,
                         bool opaque) {
    SpectrumPlan plan = plan_spectrum(m, pl.pixel_scale);
    Image half[2];
    const Image* from[2] = {&src, &src};
    for (int i = 0; i < 2; ++i)
        if (std::hypot(plan.smear[i].x, plan.smear[i].y) >= 0.5) {
            half[i] = smeared(src, plan.smear[i], border);
            from[i] = &half[i];
        }
    const bool few = int(plan.rays.size()) <= kFewSamples && from[0] == &src && from[1] == &src;
    static constexpr int kRun = 128;
    parallel_stretches<kRun>(out.width, out.height, [&](int x, int y, int count) {
        using namespace simd;
        Vec4 light[kRun], alpha[kRun];
        for (int i = 0; i < count; ++i) light[i] = splat(0.0f), alpha[i] = splat(opaque ? 1.0f : 0.0f);
        for (const Ray& ray : plan.rays) {
            const Image& img = *from[ray.blue ? 1 : 0];
            const double sx = x + 0.5 + pl.src_x - ray.shift.x, sy = y + 0.5 + pl.src_y - ray.shift.y;
            Pixel run[kRun];
            const Pixel* p = run;
            const int col = floor_int(sx), row = wrap(floor_int(sy), img.height, border);
            if (!few && row >= 0 && col >= 0 && col + count <= img.width) {
                p = &img.at(col, row);
            } else {
                std::fill_n(run, count, Pixel{});
                if (few) add_row(run, count, img, sx, 1.0, sy, 1.0f, border);
                else add_nearest_row(run, count, img, sx, 1.0, sy, border);
            }
            const Vec4 w = load(ray.w);
            for (int i = 0; i < count; ++i) light[i] = add(light[i], mul(load(&p[i].r), w));
            if (!opaque)
                for (int i = 0; i < count; ++i) alpha[i] = add(alpha[i], mul(splat(p[i].a), w));
        }
        for (int i = 0; i < count; ++i) {
            Pixel cover;
            store(&cover.r, alpha[i]);
            out.at(x + i, y) = from_light(light[i], alpha[i]);
            out.at(x + i, y).a = std::max({cover.r, cover.g, cover.b});
        }
    });
}

// The rest of what a lens does to a split: toward the sides of the layer red reaches farther out
// than blue. The picture stays as it is at the center. Colors keep the coverage of green.
inline double fringe_push(const ModernState& m) { return 0.35 * m.fringe / m.half_width; }
inline void fringe_sides(Image& img, const ModernState& m, double pixel_scale, Border border) {
    const Vec2 center{m.center.x * pixel_scale, m.center.y * pixel_scale};
    const double half_width = m.half_width * pixel_scale, push = fringe_push(m);
    Image out = Image::blank(img.width, img.height);
    // The bend changes so slowly that a few pixels in a row can share it: a quarter of a pixel off
    // at most, where it changes the fastest.
    static constexpr int kRun = 16;
    const int step = std::clamp(int(0.1 / push), 1, kRun);
    parallel_rows(img.height, [&](int y) {
        const double dy = y + 0.5 - center.y;
        for (int x = 0; x < img.width; x += step) {
            const int count = std::min(step, img.width - x);
            const double dx = x + 0.5 * count - center.x;
            const double bend = push * (0.4 + 1.6 * (dx * dx + dy * dy) / (half_width * half_width));
            Pixel red[kRun] = {}, blue[kRun] = {};
            add_row(red, count, img, x + 0.5 - dx * bend, 1.0, y + 0.5 - dy * bend, 1.0f, border);
            add_row(blue, count, img, x + 0.5 + dx * bend, 1.0, y + 0.5 + dy * bend, 1.0f, border);
            for (int i = 0; i < count; ++i) {
                const Pixel& p = img.at(x + i, y);
                out.at(x + i, y) = {red[i].r, p.g, blue[i].b, std::max({red[i].a, p.a, blue[i].a})};
            }
        }
    });
    std::swap(img, out);
}

// Scale and Slide in Modern: follow the path, then split the colors.
inline void modern_geometry(const Image& src, Image& dst, const FrameState& st, const Placement& pl, Border border) {
    const ModernState& m = st.modern;
    if (!m.moving && !m.split) {
        zoom_then_slide(src, dst, FrameState{}, pl, border);
        return;
    }
    Image light = Image::blank(src.width, src.height);
    std::atomic<bool> opaque{border == Border::Mirror || border == Border::Tile || border == Border::Clamp};
    parallel_rows(src.height, [&](int y) {
        float least = 1.0f;
        for (int x = 0; x < src.width; ++x) {
            least = std::min(least, src.at(x, y).a);
            light.at(x, y) = to_light(src.at(x, y));
        }
        if (least < 1.0f) opaque = false;
    });
    if (m.split) {
        if (m.moving) {
            Image moved = Image::blank(src.width, src.height);
            follow_path(light, moved, st, {0, 0, pl.pixel_scale}, border);
            std::swap(light, moved);
        }
        if (m.fringe > 0.0) fringe_sides(light, m, pl.pixel_scale, border);
        split_colors(light, dst, m, pl, border, opaque);
        return;
    }
    follow_path(light, dst, st, pl, border);
    parallel_rows(dst.height, [&](int y) {
        for (int x = 0; x < dst.width; ++x) {
            Pixel& p = dst.at(x, y);
            p = from_light(simd::load(&p.r), simd::splat(p.a));
        }
    });
}

// Halos of the lens, from the tightest to the widest: sigma relative to the widest one, and how
// much of each color they carry (the wide ones are warmer).
struct Halo {
    double size;
    float r, g, b;
};
inline constexpr Halo kHalos[3] = {{0.09, 0.45f, 0.45f, 0.45f}, {0.33, 0.75f, 0.55f, 0.50f}, {1.0, 1.0f, 0.62f, 0.60f}};

// Each halo is blurred from the one before it, on a copy `shrink` times smaller.
struct HaloStep {
    int shrink = 1;
    double half = 0.0;  // reach of each box blur, in pixels of that copy
};
inline void plan_halos(double size, HaloStep steps[3]) {
    double done = 0.0, grid = 1.0;
    for (int i = 0; i < 3; ++i) {
        const double sigma = size * kHalos[i].size, missing = std::sqrt(sigma * sigma - done * done);
        steps[i].shrink = std::max(1, int(missing / (2.0 * grid)));
        grid *= steps[i].shrink;
        // Two boxes per axis: the variance of a box of width w is (w² − 1) / 12.
        steps[i].half = std::max(0.0, (std::sqrt(6.0 * (missing / grid) * (missing / grid) + 1.0) - 1.0) * 0.5);
        done = sigma;
    }
}

// The light that glows: what is brighter than the threshold, up to a limit.
inline Pixel glowing(const Pixel& p) {
    const Pixel light = square_light(p);
    const float brightest = std::max({light.r, light.g, light.b});
    if (brightest <= 0.35f) return {};
    const float k = (std::min(brightest, 4.0f) - 0.35f) / brightest;
    return {light.r * k, light.g * k, light.b * k, 0.0f};
}

// Light as exposure: bright areas bloom and the highlights roll off instead of burning out.
// Nothing gets darker. `lens` mixes it with the plain gain.
struct Glow {
    float gain, lens, stops, soft;
    Glow(double g, double l)
        : gain(float(g)), lens(float(l)), stops(std::log2(float(g))), soft(std::min(1.0f, 2.0f * stops)) {}
};
inline Pixel apply_glow(const Pixel& p, const Pixel& halo, const Glow& g) {
    using namespace simd;
    const Vec4 one = splat(1.0f), knee = splat(0.6f), v = load(&p.r), base = max(v, splat(0.0f));
    // A sliding window may leave a black halo a hair below 0.
    const Vec4 bloom = max(load(&halo.r), splat(0.0f));
    const Vec4 x = add(mul(mul(base, base), splat(1.0f + 0.55f * g.stops)), mul(bloom, splat(g.stops)));
    // Past the knee: 1 − 0.4 / (1 + o + o²/2).
    const Vec4 over = mul(max(add(x, splat(-0.6f)), splat(0.0f)), splat(2.5f));
    const Vec4 fold = add(one, mul(over, add(one, mul(over, splat(0.5f)))));
    const Vec4 rolled = add(min(x, knee), mul(splat(0.4f), add(one, mul(div(one, fold), splat(-1.0f)))));
    const Vec4 lit = max(base, sqrt(add(mul(x, splat(1.0f - g.soft)), mul(rolled, splat(g.soft)))));
    Pixel l, out;
    store(&l.r, lit);
    store(&out.r, add(mul(v, splat(g.gain * (1.0f - g.lens))), mul(lit, splat(g.lens))));
    const float a = std::max(p.a, std::min(1.0f, std::max({l.r, l.g, l.b})));
    out.a = p.a + (a - p.a) * g.lens;
    return out;
}

// Calls fn(x, y, value) with `reduced` enlarged `f` times.
template <class Fn>
void enlarge(const Image& reduced, int f, int width, int height, Fn&& fn) {
    static constexpr int kRun = 256;
    parallel_rows(height, [&](int y) {
        Pixel run[kRun];
        for (int x = 0; x < width; x += kRun) {
            const int n = std::min(kRun, width - x);
            std::fill_n(run, n, Pixel{});
            add_row(run, n, reduced, (x + 0.5) / f, 1.0 / f, (y + 0.5) / f, 1.0f, Border::Clamp);
            for (int i = 0; i < n; ++i) fn(x + i, y, run[i]);
        }
    });
}

// `size` = sigma of the widest halo, in pixels.
inline void glow(Image& img, double gain, double lens, double size) {
    HaloStep steps[3];
    plan_halos(size, steps);
    Image halo[3];
    for (int i = 0; i < 3; ++i) {
        const Image& from = i ? halo[i - 1] : img;
        const int f = steps[i].shrink;
        Image reduced((from.width + f - 1) / f, (from.height + f - 1) / f);
        const float share = 1.0f / float(f * f);
        parallel_rows(reduced.height, [&](int y) {
            for (int x = 0; x < reduced.width; ++x)
                for (int j = 0; j < f; ++j)
                    for (int k = 0; k < f; ++k) {
                        const Pixel& p = from.at(std::min(x * f + k, from.width - 1), std::min(y * f + j, from.height - 1));
                        add_scaled(reduced.at(x, y), i ? p : glowing(p), share);
                    }
        });
        soft_blur(reduced, 2.0 * steps[i].half, 2.0 * steps[i].half);
        halo[i] = std::move(reduced);
    }
    auto weigh = [](const Pixel& p, const Halo& h) { return Pixel{p.r * h.r, p.g * h.g, p.b * h.b, 0.0f}; };
    // Add them up from the widest to the tightest.
    for (Pixel& p : halo[2].px) p = weigh(p, kHalos[2]);
    for (int i = 1; i >= 0; --i)
        enlarge(halo[i + 1], steps[i + 1].shrink, halo[i].width, halo[i].height, [&](int x, int y, const Pixel& wide) {
            Pixel& p = halo[i].at(x, y);
            p = weigh(p, kHalos[i]);
            add_scaled(p, wide, 1.0f);
        });
    const Glow g(gain, lens);
    enlarge(halo[0], steps[0].shrink, img.width, img.height,
            [&](int x, int y, const Pixel& h) { img.at(x, y) = apply_glow(img.at(x, y), h, g); });
}

// Does Light glow? Darkening, and Lens Look at 0, leave it as a plain gain.
inline bool light_glows(const FrameState& st) {
    return st.style == Style::Modern && st.modern.lens > 0.0 && st.light.active && st.light.gain > 1.0;
}

}  // namespace detail

// After Effects hands over straight (unmultiplied) colors; the renderer works premultiplied.
inline Pixel premultiply(const Pixel& p) { return {p.r * p.a, p.g * p.a, p.b * p.a, p.a}; }
inline Pixel unpremultiply(const Pixel& p) {
    if (p.a <= 0.0f) return {};
    return {p.r / p.a, p.g / p.a, p.b / p.a, p.a};
}

// Border::Expand: pixels the picture can spread past each side of the layer.
struct Margins {
    int left = 0, top = 0, right = 0, bottom = 0;
};

inline Margins expand_margins(const FrameState& st, double width, double height, double pixel_scale) {
    double dx = 0.0, dy = 0.0;
    auto reach = [&](const Segment& g) {
        dx = std::max({dx, std::abs(g.to.x), std::abs(g.from.x)});
        dy = std::max({dy, std::abs(g.to.y), std::abs(g.from.y)});
    };
    if (st.style == Style::Modern) {
        for (const auto& pose : st.modern.path) reach({pose.offset, pose.offset});
        double split_x = 0.0, split_y = 0.0;
        for (const Vec2& v : st.modern.shift) {
            split_x = std::max(split_x, std::abs(v.x));
            split_y = std::max(split_y, std::abs(v.y));
        }
        dx += split_x + 2.0 * st.modern.fringe;
        dy += split_y + 2.0 * st.modern.fringe;
    } else if (st.slide.active) {
        reach(st.slide.main);
        if (st.slide.rgb_split)
            for (const Segment& g : st.slide.channel) reach(g);
    }
    // A picture that shrinks needs no less room: it may still move.
    const double grow = st.scale.active ? std::max(1.0, 1.0 / std::min(st.scale.factor_from, st.scale.factor_to)) : 1.0;
    const Vec2 o = st.scale.active ? st.scale.origin : Vec2{};
    const double k = pixel_scale;
    double bx = 2.0, by = 2.0;  // interpolation spreads the edges a little
    if (st.blur.active) {
        bx += std::max(st.blur.size_x, 2.0 * st.blur.lens_radius) * k;
        by += std::max(st.blur.size_y, 2.0 * st.blur.lens_radius) * k;
    }
    if (detail::light_glows(st)) {
        bx += 2.5 * st.modern.glow_size * k;
        by += 2.5 * st.modern.glow_size * k;
    }
    // Distance from `edge`, at `from_origin` to the origin, to where the zoom takes it.
    auto side = [&](double from_origin, double move, double blur) {
        return std::max(0, int(std::ceil(((from_origin + move) * grow - from_origin) * k + blur)));
    };
    return {side(o.x, dx, bx), side(o.y, dy, by), side(width - o.x, dx, bx), side(height - o.y, dy, by)};
}

// Full render. `src` is the layer (already at the time Time asks for); `dst` must be pre-sized.
// Order: geometry → light → color → blur. OG Twitch: light → move, with the RGB split →
// color → zoom → motion blurs → blur, so that Color tints the fringes and the motion blurs
// smear the lit picture.
inline void render_frame(const Image& src, Image& dst, const FrameState& st, const Placement& pl,
                         Border border) {
    const bool tone_on = st.light.active || st.color.active;
    bool own_trails = st.style == Style::Twitch && st.slide.active && st.slide.rgb_split && st.slide.motion_blur;
    // An opaque picture has no veil to avoid: Color and a blurred zoom are faster with the channels together.
    if (own_trails && (st.color.active || detail::zoom_is_blurred(st.scale))) own_trails = !detail::covers_all(src, border);
    if (st.style == Style::Modern) {
        const bool glows = detail::light_glows(st);
        detail::modern_geometry(src, dst, st, pl, border);
        if (glows) detail::glow(dst, st.light.gain, st.modern.lens, st.modern.glow_size * pl.pixel_scale);
        if (tone_on && !(glows && !st.color.active))
            detail::tone(dst, glows ? LightState{} : st.light, st.color, false, st.clip);
    } else if (own_trails) {
        Image toned;
        if (tone_on) {
            toned = src;
            detail::tone(toned, st.light, {}, true, st.clip && !st.color.active);
        }
        detail::split_trails(tone_on ? toned : src, dst, st, pl, border);
    } else if (tone_on && st.style == Style::Twitch) {
        Image toned = src;
        if (st.color.active && st.slide.active && st.slide.rgb_split) {
            const detail::SlideSteps steps = detail::slide_steps(st);
            detail::tone(toned, st.light, {}, true, false);
            Image moved = Image::blank(src.width, src.height);
            detail::geometry(toned, moved, steps.move, {0, 0, pl.pixel_scale}, border);
            detail::tone(moved, {}, st.color, true, st.clip);
            detail::geometry(moved, dst, steps.rest, pl, border);
        } else {
            // Without a split, moving before or after Color gives the same picture.
            detail::tone(toned, st.light, st.color, true, st.clip);
            detail::geometry(toned, dst, st, pl, border);
        }
    } else {
        detail::geometry(src, dst, st, pl, border);
        if (tone_on) detail::tone(dst, st.light, st.color, false, st.clip);
    }
    if (st.blur.active) detail::blur(dst, st.blur, pl.pixel_scale);
}

}  // namespace flinch
