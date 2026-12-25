// Stage.h — the wordmark of the setup, twitched live by Flinch's own renderer.
#pragma once

#include <d2d1.h>
#include <wincodec.h>

#include <cstdint>
#include <future>
#include <vector>

#include "flinch_render.h"

namespace flinch::setup {

// Frames are rendered in the background, and the ones there is no time for are left out: the
// window never waits for them.
class Stage {
public:
    Stage();
    ~Stage() { finish(); }

    // The layer is `width` x `height` pixels; the wordmark is `word_width` wide with its
    // corner at (x, y).
    void resize(ID2D1Factory* d2d, IWICImagingFactory* wic, int width, int height, float x, float y, float word_width);

    // One twitch, now. `strength` 1 is a full one.
    void jolt(double now, double strength);
    // Moves to `now`; says whether the picture changed.
    bool update(double now);

    // For a clock that is not the real one: every frame is rendered, however long it takes.
    void wait_for_frames() { patient_ = true; }

    bool still() const { return start_ < 0.0 && !rendering_.valid(); }
    // How far the word is from its place, about -1…1.
    double swing() const { return swing_; }

    int width() const { return source_.width; }
    int height() const { return source_.height; }
    const std::vector<uint32_t>& pixels() const { return pixels_; }  // premultiplied BGRA

private:
    struct Frame {
        std::vector<uint32_t> pixels;
        double swing = 0.0;
    };
    void finish() {
        if (rendering_.valid()) rendering_.get();
    }
    static std::vector<uint32_t> converted(const Image& image);

    Params params_;
    Image source_;
    std::vector<uint32_t> pixels_;
    std::future<Frame> rendering_;
    bool patient_ = false;
    int64_t slot_ = 0;      // the twitch being played
    double start_ = -1.0;   // when it started; negative if the word is still
    int64_t asked_ = -1;    // the last frame sent to render
    double swing_ = 0.0;
};

}  // namespace flinch::setup
