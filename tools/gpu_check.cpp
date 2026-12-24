// gpu_check — runs Flinch's GPU kernels on this machine and compares them with
// the CPU renderer, without After Effects.
//
// Creates its own CUDA (driver API) and OpenCL contexts, renders several
// scenarios frame by frame on both paths and reports the pixel difference.
// Static scenarios must match the CPU almost exactly; motion blur scenarios are
// allowed to differ slightly (the CPU uses a box filter along the trail, the GPU
// averages samples).
//
// Usage: gpu_check            (Windows, needs an NVIDIA and/or OpenCL GPU)
//        gpu_check --time     times 1920×1080 frames of every style instead
#include <windows.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <type_traits>
#include <vector>

#include "FlinchGpuRender.h"
#include "flinch_render.h"

namespace {

template <class Fn>
bool load_fn(HMODULE dll, Fn& fn, const char* name) {
    fn = reinterpret_cast<Fn>(GetProcAddress(dll, name));
    return fn != nullptr;
}

// Converts between the CPU image (RGBA) and the GPU layout (BGRA).
std::vector<float> to_bgra(const flinch::Image& img) {
    std::vector<float> v(img.px.size() * 4);
    for (size_t i = 0; i < img.px.size(); ++i) {
        const flinch::Pixel& p = img.px[i];
        v[4 * i] = p.b; v[4 * i + 1] = p.g; v[4 * i + 2] = p.r; v[4 * i + 3] = p.a;
    }
    return v;
}

flinch::Image from_bgra(const std::vector<float>& v, int w, int h) {
    flinch::Image img(w, h);
    for (size_t i = 0; i < img.px.size(); ++i) img.px[i] = {v[4 * i + 2], v[4 * i + 1], v[4 * i], v[4 * i + 3]};
    return img;
}

// A GPU API seen by the test: memory plus a Flinch backend.
class Device {
public:
    virtual ~Device() = default;
    virtual const char* name() const = 0;
    virtual flinch::gpu::Backend& backend() = 0;
    virtual void* alloc(size_t bytes) = 0;
    virtual void release(void* mem) = 0;
    virtual bool upload(void* mem, const std::vector<float>& data) = 0;
    virtual bool download(void* mem, std::vector<float>& data) = 0;
    virtual void wait() = 0;
};

class DeviceScratch final : public flinch::gpu::Scratch {
public:
    explicit DeviceScratch(Device& d) : device_(d) {}
    ~DeviceScratch() override {
        for (void* m : buffers_) device_.release(m);
    }
    bool alloc(int w, int h, flinch::gpu::Buffer& out) override {
        void* m = device_.alloc(size_t(w) * h * 16);
        if (!m) return false;
        buffers_.push_back(m);
        out = {m, w, h, w};
        return true;
    }

private:
    Device& device_;
    std::vector<void*> buffers_;
};

// Hands out the same buffers on every frame, as After Effects does.
class PooledScratch final : public flinch::gpu::Scratch {
public:
    explicit PooledScratch(Device& d) : device_(d) {}
    ~PooledScratch() override {
        for (auto& b : buffers_) device_.release(b.mem);
    }
    void next_frame() { used_.assign(buffers_.size(), false); }
    bool alloc(int w, int h, flinch::gpu::Buffer& out) override {
        for (size_t i = 0; i < buffers_.size(); ++i)
            if (!used_[i] && buffers_[i].width == w && buffers_[i].height == h) {
                used_[i] = true;
                out = buffers_[i];
                return true;
            }
        void* m = device_.alloc(size_t(w) * h * 16);
        if (!m) return false;
        out = {m, w, h, w};
        buffers_.push_back(out);
        used_.push_back(true);
        return true;
    }

private:
    Device& device_;
    std::vector<flinch::gpu::Buffer> buffers_;
    std::vector<bool> used_;
};

// ---------------------------------------------------------------------------
// CUDA (driver API)
// ---------------------------------------------------------------------------

class CudaDevice final : public Device {
public:
    static std::unique_ptr<CudaDevice> create() {
        auto d = std::unique_ptr<CudaDevice>(new CudaDevice());
        return d->init() ? std::move(d) : nullptr;
    }
    ~CudaDevice() override {
        backend_.reset();
        if (ctx_) destroy_(ctx_);
    }
    const char* name() const override { return "CUDA"; }
    flinch::gpu::Backend& backend() override { return *backend_; }
    void* alloc(size_t bytes) override {
        unsigned long long p = 0;
        return alloc_(&p, bytes) == 0 ? reinterpret_cast<void*>(p) : nullptr;
    }
    void release(void* mem) override { free_(reinterpret_cast<unsigned long long>(mem)); }
    bool upload(void* mem, const std::vector<float>& d) override {
        return htod_(reinterpret_cast<unsigned long long>(mem), d.data(), d.size() * 4) == 0;
    }
    bool download(void* mem, std::vector<float>& d) override {
        return sync_() == 0 && dtoh_(d.data(), reinterpret_cast<unsigned long long>(mem), d.size() * 4) == 0;
    }
    void wait() override { sync_(); }

private:
    bool init() {
        HMODULE dll = LoadLibraryA("nvcuda.dll");
        if (!dll) return false;
        int (*cu_init)(unsigned) = nullptr;
        int (*device_get)(int*, int) = nullptr;
        int (*ctx_create)(void**, unsigned, int) = nullptr;
        if (!load_fn(dll, cu_init, "cuInit") || !load_fn(dll, device_get, "cuDeviceGet") ||
            !load_fn(dll, ctx_create, "cuCtxCreate_v2") || !load_fn(dll, destroy_, "cuCtxDestroy_v2") ||
            !load_fn(dll, alloc_, "cuMemAlloc_v2") || !load_fn(dll, free_, "cuMemFree_v2") ||
            !load_fn(dll, htod_, "cuMemcpyHtoD_v2") || !load_fn(dll, dtoh_, "cuMemcpyDtoH_v2") ||
            !load_fn(dll, sync_, "cuCtxSynchronize"))
            return false;
        int dev = 0;
        if (cu_init(0) != 0 || device_get(&dev, 0) != 0 || ctx_create(&ctx_, 0, dev) != 0) return false;
        std::string error;
        backend_ = flinch::gpu::make_cuda(ctx_, nullptr, error);
        if (!backend_) std::printf("  CUDA: %s\n", error.c_str());
        return backend_ != nullptr;
    }

    void* ctx_ = nullptr;
    std::unique_ptr<flinch::gpu::Backend> backend_;
    int (*destroy_)(void*) = nullptr;
    int (*alloc_)(unsigned long long*, size_t) = nullptr;
    int (*free_)(unsigned long long) = nullptr;
    int (*htod_)(unsigned long long, const void*, size_t) = nullptr;
    int (*dtoh_)(void*, unsigned long long, size_t) = nullptr;
    int (*sync_)() = nullptr;
};

// ---------------------------------------------------------------------------
// OpenCL
// ---------------------------------------------------------------------------

class OpenCLDevice final : public Device {
public:
    static std::unique_ptr<OpenCLDevice> create() {
        auto d = std::unique_ptr<OpenCLDevice>(new OpenCLDevice());
        return d->init() ? std::move(d) : nullptr;
    }
    ~OpenCLDevice() override {
        backend_.reset();
        if (queue_) release_queue_(queue_);
        if (ctx_) release_ctx_(ctx_);
    }
    const char* name() const override { return label_.c_str(); }
    flinch::gpu::Backend& backend() override { return *backend_; }
    void* alloc(size_t bytes) override {
        int err = 0;
        void* m = create_buffer_(ctx_, 1 /* CL_MEM_READ_WRITE */, bytes, nullptr, &err);
        return err == 0 ? m : nullptr;
    }
    void release(void* mem) override { release_mem_(mem); }
    bool upload(void* mem, const std::vector<float>& d) override {
        return write_(queue_, mem, 1, 0, d.size() * 4, d.data(), 0, nullptr, nullptr) == 0;
    }
    bool download(void* mem, std::vector<float>& d) override {
        return read_(queue_, mem, 1, 0, d.size() * 4, d.data(), 0, nullptr, nullptr) == 0;
    }
    void wait() override { finish_(queue_); }

private:
    bool init() {
        HMODULE dll = LoadLibraryA("OpenCL.dll");
        if (!dll) return false;
        int(__stdcall * get_platforms)(unsigned, void**, unsigned*) = nullptr;
        int(__stdcall * get_devices)(void*, unsigned long long, unsigned, void**, unsigned*) = nullptr;
        int(__stdcall * get_platform_info)(void*, unsigned, size_t, void*, size_t*) = nullptr;
        void*(__stdcall * create_ctx)(const void*, unsigned, void**, void*, void*, int*) = nullptr;
        void*(__stdcall * create_queue)(void*, void*, unsigned long long, int*) = nullptr;
        if (!load_fn(dll, get_platforms, "clGetPlatformIDs") || !load_fn(dll, get_devices, "clGetDeviceIDs") ||
            !load_fn(dll, get_platform_info, "clGetPlatformInfo") ||
            !load_fn(dll, create_ctx, "clCreateContext") || !load_fn(dll, create_queue, "clCreateCommandQueue") ||
            !load_fn(dll, create_buffer_, "clCreateBuffer") || !load_fn(dll, write_, "clEnqueueWriteBuffer") ||
            !load_fn(dll, read_, "clEnqueueReadBuffer") || !load_fn(dll, finish_, "clFinish") ||
             !load_fn(dll, release_mem_, "clReleaseMemObject") ||
            !load_fn(dll, release_queue_, "clReleaseCommandQueue") || !load_fn(dll, release_ctx_, "clReleaseContext"))
            return false;
        void* platforms[8] = {};
        unsigned count = 0;
        if (get_platforms(8, platforms, &count) != 0) return false;
        for (unsigned i = 0; i < count && !ctx_; ++i) {
            void* device = nullptr;
            unsigned n = 0;
            if (get_devices(platforms[i], 1ull << 2 /* CL_DEVICE_TYPE_GPU */, 1, &device, &n) != 0 || n == 0)
                continue;
            int err = 0;
            ctx_ = create_ctx(nullptr, 1, &device, nullptr, nullptr, &err);
            if (err != 0) { ctx_ = nullptr; continue; }
            queue_ = create_queue(ctx_, device, 0, &err);
            char vendor[128] = {};
            get_platform_info(platforms[i], 0x0903 /* CL_PLATFORM_NAME */, sizeof(vendor), vendor, nullptr);
            label_ = std::string("OpenCL (") + vendor + ")";
            std::string error;
            backend_ = flinch::gpu::make_opencl(ctx_, device, queue_, error);
            if (!backend_) std::printf("  %s: %s\n", label_.c_str(), error.c_str());
        }
        return backend_ != nullptr;
    }

    void* ctx_ = nullptr;
    void* queue_ = nullptr;
    std::string label_ = "OpenCL";
    std::unique_ptr<flinch::gpu::Backend> backend_;
    void*(__stdcall* create_buffer_)(void*, unsigned long long, size_t, void*, int*) = nullptr;
    int(__stdcall* write_)(void*, void*, unsigned, size_t, size_t, const void*, unsigned, const void*, void*) = nullptr;
    int(__stdcall* read_)(void*, void*, unsigned, size_t, size_t, void*, unsigned, const void*, void*) = nullptr;
    int(__stdcall* finish_)(void*) = nullptr;
    int(__stdcall* release_mem_)(void*) = nullptr;
    int(__stdcall* release_queue_)(void*) = nullptr;
    int(__stdcall* release_ctx_)(void*) = nullptr;
};

// ---------------------------------------------------------------------------
// Scenarios
// ---------------------------------------------------------------------------

struct Scenario {
    const char* name;
    bool exact;  // must match the CPU almost exactly
    bool show_twitch_only;
    std::function<void(flinch::Params&)> setup;
    flinch::Style mode = flinch::Style::Classic;
    flinch::Border border = flinch::Border::Mirror;
    bool in_float = false;  // a 32-bit project: colors may be brighter than white
    bool cutout = false;    // white strokes on nothing: no trail may cover more than it colors
};

flinch::Image test_image(int w, int h) {
    flinch::Image img(w, h);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const bool check = ((x / 16) + (y / 16)) % 2 == 0;
            // Straight colors, as After Effects sends them; the sides fade to transparent.
            const float a = std::clamp(8.0f * float(std::min(x, w - 1 - x)) / w - 0.5f, 0.0f, 1.0f);
            img.at(x, y) = {float(x) / w, check ? 0.9f : 0.2f, float(y) / h, a};
        }
    return img;
}

// White strokes on a transparent layer, like a line of text.
flinch::Image cutout_image(int w, int h) {
    flinch::Image img(w, h);
    for (int y = h / 3; y < h * 2 / 3; ++y)
        for (int x = w / 8; x < w * 7 / 8; ++x)
            if (x % 23 < 6) img.at(x, y) = {1.0f, 1.0f, 1.0f, 1.0f};
    return img;
}

bool run(Device& dev, const Scenario& sc) {
    const int w = 320, h = 180, frames = 45;
    const flinch::Image src = sc.cutout ? cutout_image(w, h) : test_image(w, h);
    const std::vector<float> src_bgra = to_bgra(src);
    flinch::Image src_premul = src;
    for (flinch::Pixel& px : src_premul.px) px = flinch::premultiply(px);

    flinch::Params p;
    p.speed = 8;
    p.blur.enabled = p.color.enabled = p.light.enabled = p.scale.enabled = p.slide.enabled = false;
    p.time.enabled = false;
    sc.setup(p);

    void* in_mem = dev.alloc(src_bgra.size() * 4);
    void* out_mem = dev.alloc(src_bgra.size() * 4);
    if (!in_mem || !out_mem || !dev.upload(in_mem, src_bgra)) {
        std::printf("  %-28s alloc/upload failed\n", sc.name);
        return false;
    }

    double max_diff = 0, sum_diff = 0, veil = 0;
    long long samples = 0;
    int active = 0;
    std::vector<float> out_bgra(src_bgra.size());
    for (int f = 0; f < frames; ++f) {
        flinch::FrameState st = flinch::evaluate(p, f, 30, w, h, sc.mode);
        st.clip = sc.mode == flinch::Style::Twitch && !sc.in_float;
        active += st.any_active();

        flinch::Image cpu(w, h);
        if (!st.any_active()) {
            if (!sc.show_twitch_only) cpu = src_premul;
        } else {
            flinch::render_frame(src_premul, cpu, st, {}, sc.border);
        }

        // As After Effects sees it: no color where there is no alpha.
        for (flinch::Pixel& px : cpu.px) px = flinch::premultiply(flinch::unpremultiply(px));

        flinch::gpu::Layout layout;
        layout.canvas_w = w;
        layout.canvas_h = h;
        layout.border = int(sc.border);
        layout.show_twitch_only = sc.show_twitch_only;
        DeviceScratch scratch(dev);
        if (!flinch::gpu::render(dev.backend(), scratch, st, layout, {in_mem, w, h, w}, {out_mem, w, h, w}) ||
            !dev.download(out_mem, out_bgra)) {
            std::printf("  %-28s GPU render failed at frame %d\n", sc.name, f);
            return false;
        }
        flinch::Image gpu = from_bgra(out_bgra, w, h);
        for (flinch::Pixel& px : gpu.px) px = flinch::premultiply(px);
        for (const flinch::Pixel& px : gpu.px) veil = std::max<double>(veil, px.a - std::max({px.r, px.g, px.b}));
        for (size_t i = 0; i < cpu.px.size(); ++i) {
            const float d[4] = {cpu.px[i].r - gpu.px[i].r, cpu.px[i].g - gpu.px[i].g,
                                cpu.px[i].b - gpu.px[i].b, cpu.px[i].a - gpu.px[i].a};
            for (float v : d) {
                max_diff = std::max<double>(max_diff, std::abs(v));
                sum_diff += std::abs(v);
                ++samples;
            }
        }
    }
    dev.release(in_mem);
    dev.release(out_mem);

    const double mean = sum_diff / double(samples);
    const bool ok = (sc.exact ? max_diff < 2e-3 : mean < 0.02) && !(sc.cutout && veil > 0.01);
    std::printf("  %-28s %s  max %.5f  mean %.5f  (%d/%d frames twitching)\n", sc.name, ok ? "PASS" : "FAIL",
                max_diff, mean, active, frames);
    if (sc.cutout) std::printf("  %-28s dark veil: %.5f\n", "", veil);
    return ok;
}

// Mean time of the frames that twitch, at 1920×1080.
void time_styles(Device& dev) {
    const int w = 1920, h = 1080, frames = 40;
    struct Setup {
        const char* name;
        std::function<void(flinch::Params&)> setup;
    };
    const Setup setups[] = {
        {"slide + scale", [](flinch::Params&) {}},
        {"with RGB split 40", [](flinch::Params& p) { p.slide_rgb_split = 40; }},
        {"split + scale motion blur",
         [](flinch::Params& p) {
             p.slide_rgb_split = 40;
             p.scale_motion_blur = 100;
         }},
        {"all operators",
         [](flinch::Params& p) {
             p.slide_rgb_split = 40;
             p.light.enabled = p.color.enabled = p.blur.enabled = true;
         }},
    };
    const std::vector<float> src = to_bgra(test_image(w, h));
    void* in_mem = dev.alloc(src.size() * 4);
    void* out_mem = dev.alloc(src.size() * 4);
    if (!in_mem || !out_mem || !dev.upload(in_mem, src)) return;
    PooledScratch scratch(dev);
    for (const Setup& s : setups) {
        std::printf("  %-28s", s.name);
        for (flinch::Style style : {flinch::Style::Classic, flinch::Style::Twitch, flinch::Style::Modern}) {
            flinch::Params p;
            p.speed = 5;
            p.amount = 35;
            p.blur.enabled = p.color.enabled = p.light.enabled = p.time.enabled = false;
            p.scale.enabled = p.slide.enabled = true;
            s.setup(p);
            double total = 0;
            int active = 0;
            for (int f = -1; f < frames; ++f) {  // the first one only warms up
                const flinch::FrameState st = flinch::evaluate(p, std::max(f, 0), 30, w, h, style);
                if (!st.any_active()) continue;
                flinch::gpu::Layout layout;
                layout.canvas_w = w;
                layout.canvas_h = h;
                scratch.next_frame();
                dev.wait();
                const auto start = std::chrono::steady_clock::now();
                flinch::gpu::render(dev.backend(), scratch, st, layout, {in_mem, w, h, w}, {out_mem, w, h, w});
                dev.wait();
                if (f < 0) continue;
                total += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
                ++active;
            }
            std::printf("  style %d: %6.1f ms", int(style), active ? total / active : 0.0);
        }
        std::printf("\n");
    }
    dev.release(in_mem);
    dev.release(out_mem);
}

}  // namespace

int main(int argc, char** argv) {
    const bool timing = argc > 1 && std::strcmp(argv[1], "--time") == 0;
    auto split_trails = [](flinch::Params& p) {
        p.slide.enabled = true;
        p.slide_rgb_split = 80;
        p.slide_motion_blur = 100;
    };
    auto split_and_zoom = [&](flinch::Params& p) {
        split_trails(p);
        p.scale.enabled = true;
        p.scale_motion_blur = 100;
    };
    auto both_motion_blurs = [](flinch::Params& p) {
        p.slide.enabled = p.scale.enabled = true;
        p.scale.amount = 80;
        p.scale_motion_blur = 100;
        p.scale_origin = {100, 60};
    };
    const Scenario scenarios[] = {
        {"idle copy", true, false, [](flinch::Params& p) { p.speed = 0; }},
        {"show twitch only (idle)", true, true, [](flinch::Params& p) { p.speed = 0; }},
        {"slide + scale, no blur", true, false,
         [](flinch::Params& p) {
             p.slide.enabled = p.scale.enabled = true;
             p.slide_motion_blur = 0;
         }},
        {"blur + light + color", true, false,
         [](flinch::Params& p) {
             p.blur.enabled = p.light.enabled = p.color.enabled = true;
             p.blur.amount = 40;
             p.light_mode = flinch::LightMode::Both;
         }},
        {"darker + strong color", true, false,
         [](flinch::Params& p) {
             p.light.enabled = p.color.enabled = true;
             p.light_mode = flinch::LightMode::Darker;
             p.amount = 250;
         }},
        {"holdout + screen", true, false,
         [](flinch::Params& p) {
             p.blur.enabled = true;
             p.blur_holdout = 0.6;
             p.blur_holdout_sharpness = 2;
             p.blur_boost = 200;
             p.blur_mode = flinch::BlendMode::Screen;
         }},
        {"blur none", true, false,
         [](flinch::Params& p) { p.blur.enabled = true; p.blur_mode = flinch::BlendMode::None; }},
        {"blur add", true, false,
         [](flinch::Params& p) { p.blur.enabled = true; p.blur_mode = flinch::BlendMode::Add; }},
        {"blur multiply", true, false,
         [](flinch::Params& p) { p.blur.enabled = true; p.blur_mode = flinch::BlendMode::Multiply; }},
        {"lens blur + overlay", true, false,
         [](flinch::Params& p) {
             p.blur.enabled = p.blur_lens = true;
             p.blur_mode = flinch::BlendMode::Overlay;
         }},
        {"lens blur small", true, false,
         [](flinch::Params& p) { p.blur.enabled = p.blur_lens = true; p.blur.amount = 8; }},
        {"all operators, no motion", true, false,
         [](flinch::Params& p) {
             p.blur.enabled = p.light.enabled = p.color.enabled = p.scale.enabled = p.slide.enabled = true;
             p.slide_motion_blur = 0;
             p.slide_spread = 0.3;
             p.slide_direction_deg = 30;
         }},
        {"slide motion blur", false, false, [](flinch::Params& p) { p.slide.enabled = true; }},
        {"slide RGB split + motion", false, false,
         [](flinch::Params& p) {
             p.slide.enabled = true;
             p.slide_rgb_split = 80;
         }},
        {"scale motion blur", false, false,
         [](flinch::Params& p) {
             p.scale.enabled = true;
             p.scale.amount = 80;
             p.scale_motion_blur = 100;
         }},
        {"slide + scale motion blur", false, false, both_motion_blurs},
        // OG Twitch: Slide before Scale, and colors limited to white.
        {"twitch: slide + scale", true, false,
         [](flinch::Params& p) {
             p.slide.enabled = p.scale.enabled = true;
             p.slide_motion_blur = 0;
         }, flinch::Style::Twitch},
        {"twitch: light + boosted blur", true, false,
         [](flinch::Params& p) {
             p.blur.enabled = p.light.enabled = p.color.enabled = true;
             p.light.amount = 150;
             p.blur_boost = 300;
             p.blur_opacity = 60;
         }, flinch::Style::Twitch},
        {"twitch: slide trail", false, false, [](flinch::Params& p) { p.slide.enabled = true; },
         flinch::Style::Twitch},
        {"twitch: trail + zoom", false, false, [](flinch::Params& p) { p.slide.enabled = p.scale.enabled = true; },
         flinch::Style::Twitch},
        {"twitch: split, transparent", false, false,
         [](flinch::Params& p) {
             p.slide.enabled = true;
             p.slide_rgb_split = 80;
         }, flinch::Style::Twitch, flinch::Border::Transparent},
        {"twitch: tinted light, float", true, false,
         [](flinch::Params& p) {
             p.light.enabled = p.color.enabled = true;
             p.light.amount = 400;
             p.color.amount = 80;
         },
         flinch::Style::Twitch, flinch::Border::Mirror, true},
        {"twitch: tinted split", true, false,
         [](flinch::Params& p) {
             p.light.enabled = p.color.enabled = p.slide.enabled = p.scale.enabled = true;
             p.light.amount = 150;
             p.color.amount = 120;
             p.slide_rgb_split = 100;
             p.slide_motion_blur = 0;
         },
         flinch::Style::Twitch},
        {"twitch: tinted split, trail", false, false,
         [](flinch::Params& p) {
             p.light.enabled = p.color.enabled = p.slide.enabled = true;
             p.color.amount = 120;
             p.slide_rgb_split = 100;
         },
         flinch::Style::Twitch},
        {"twitch: tinted split, both", false, false,
         [](flinch::Params& p) {
             p.color.enabled = p.slide.enabled = p.scale.enabled = true;
             p.scale_motion_blur = 100;
             p.slide_rgb_split = 60;
         },
         flinch::Style::Twitch},
        {"twitch: split trails, no border", false, false, split_trails, flinch::Style::Twitch, flinch::Border::Transparent},
        {"twitch: split trails of text", false, false, split_trails, flinch::Style::Twitch, flinch::Border::Mirror, false,
         true},
        {"twitch: split, zoom blur, text", false, false, split_and_zoom, flinch::Style::Twitch, flinch::Border::Mirror,
         false, true},
        {"twitch: split, color, zoom blur", false, false,
         [&](flinch::Params& p) {
             split_and_zoom(p);
             p.color.enabled = true;
         },
         flinch::Style::Twitch, flinch::Border::Transparent},
        {"classic: split trails of text", false, false, split_trails, flinch::Style::Classic, flinch::Border::Mirror,
         false, true},
        {"twitch: both motion blurs", false, false, both_motion_blurs, flinch::Style::Twitch},
        {"twitch: expand", false, false, both_motion_blurs, flinch::Style::Twitch, flinch::Border::Expand},
        {"twitch: origin outside", true, false,
         [](flinch::Params& p) {
             p.slide.enabled = p.scale.enabled = true;
             p.slide_motion_blur = 0;
             p.scale_origin = {-60, 200};
         }, flinch::Style::Twitch},
        {"modern: slide", false, false, [](flinch::Params& p) { p.slide.enabled = true; }, flinch::Style::Modern},
        {"modern: slide, no blur", true, false,
         [](flinch::Params& p) { p.slide.enabled = true, p.slide_motion_blur = 0; }, flinch::Style::Modern},
        {"modern: both motion blurs", false, false, both_motion_blurs, flinch::Style::Modern},
        {"modern: expand", false, false, both_motion_blurs, flinch::Style::Modern, flinch::Border::Expand},
        {"modern: plain split", true, false,
         [](flinch::Params& p) {
             p.slide.enabled = true;
             p.slide_motion_blur = 0;
             p.slide_rgb_split = 60;
             p.lens_look = 0;
         },
         flinch::Style::Modern},
        {"modern: lens split", false, false,
         [](flinch::Params& p) {
             p.slide.enabled = true;
             p.slide_motion_blur = 0;
             p.slide_rgb_split = 60;
         },
         flinch::Style::Modern},
        {"modern: split, transparent", false, false,
         [](flinch::Params& p) {
             p.slide.enabled = p.scale.enabled = true;
             p.slide_rgb_split = 80;
         },
         flinch::Style::Modern, flinch::Border::Transparent},
        {"modern: glow", true, false, [](flinch::Params& p) { p.light.enabled = true; }, flinch::Style::Modern},
        {"modern: glow, half lens", true, false,
         [](flinch::Params& p) {
             p.light.enabled = p.color.enabled = true;
             p.light_mode = flinch::LightMode::Both;
             p.lens_look = 50;
         },
         flinch::Style::Modern, flinch::Border::Mirror, true},
        {"modern: all operators", false, false,
         [](flinch::Params& p) {
             p.blur.enabled = p.light.enabled = p.color.enabled = p.scale.enabled = p.slide.enabled = true;
             p.slide_rgb_split = 40;
         },
         flinch::Style::Modern},
    };

    bool all_ok = true, any_device = false;
    std::unique_ptr<Device> devices[] = {CudaDevice::create(), OpenCLDevice::create()};
    for (auto& dev : devices) {
        if (!dev) continue;
        any_device = true;
        std::printf("%s\n", dev->name());
        if (timing) {
            time_styles(*dev);
            continue;
        }
        for (const Scenario& sc : scenarios) all_ok &= run(*dev, sc);
    }
    if (!any_device) {
        std::printf("No CUDA or OpenCL GPU available.\n");
        return 2;
    }
    if (timing) return 0;
    std::printf(all_ok ? "All GPU checks passed\n" : "Some GPU checks failed\n");
    return all_ok ? 0 : 1;
}
