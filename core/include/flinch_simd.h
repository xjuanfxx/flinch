// flinch_simd.h — four floats at a time (one RGBA pixel), for the loops that touch every pixel.
// SSE2 on Intel, NEON on Apple Silicon: both are part of the base instruction set, so there is
// nothing to detect at run time.
#pragma once

#include <cmath>

#if defined(_M_X64) || defined(__x86_64__)
    #include <emmintrin.h>
#elif defined(__ARM_NEON) || defined(_M_ARM64)
    #include <arm_neon.h>
#endif

namespace flinch::simd {

#if defined(_M_X64) || defined(__x86_64__)
using Vec4 = __m128;
inline Vec4 load(const float* p) { return _mm_loadu_ps(p); }
inline void store(float* p, Vec4 v) { _mm_storeu_ps(p, v); }
inline Vec4 splat(float v) { return _mm_set1_ps(v); }
inline Vec4 add(Vec4 a, Vec4 b) { return _mm_add_ps(a, b); }
inline Vec4 mul(Vec4 a, Vec4 b) { return _mm_mul_ps(a, b); }
inline Vec4 div(Vec4 a, Vec4 b) { return _mm_div_ps(a, b); }
inline Vec4 min(Vec4 a, Vec4 b) { return _mm_min_ps(a, b); }
inline Vec4 max(Vec4 a, Vec4 b) { return _mm_max_ps(a, b); }
inline Vec4 sqrt(Vec4 a) { return _mm_sqrt_ps(a); }
inline Vec4 abs(Vec4 a) { return _mm_andnot_ps(_mm_set1_ps(-0.0f), a); }
inline Vec4 copysign(Vec4 a, Vec4 sign) { return _mm_or_ps(abs(a), _mm_and_ps(_mm_set1_ps(-0.0f), sign)); }
#elif defined(__ARM_NEON) || defined(_M_ARM64)
using Vec4 = float32x4_t;
inline Vec4 load(const float* p) { return vld1q_f32(p); }
inline void store(float* p, Vec4 v) { vst1q_f32(p, v); }
inline Vec4 splat(float v) { return vdupq_n_f32(v); }
inline Vec4 add(Vec4 a, Vec4 b) { return vaddq_f32(a, b); }
inline Vec4 mul(Vec4 a, Vec4 b) { return vmulq_f32(a, b); }
inline Vec4 div(Vec4 a, Vec4 b) { return vdivq_f32(a, b); }
inline Vec4 min(Vec4 a, Vec4 b) { return vminq_f32(a, b); }
inline Vec4 max(Vec4 a, Vec4 b) { return vmaxq_f32(a, b); }
inline Vec4 sqrt(Vec4 a) { return vsqrtq_f32(a); }
inline Vec4 abs(Vec4 a) { return vabsq_f32(a); }
inline Vec4 copysign(Vec4 a, Vec4 sign) { return vbslq_f32(vdupq_n_u32(0x80000000u), sign, a); }
#else
struct Vec4 {
    float v[4];
};
inline Vec4 load(const float* p) { return {{p[0], p[1], p[2], p[3]}}; }
inline void store(float* p, const Vec4& a) {
    for (int i = 0; i < 4; ++i) p[i] = a.v[i];
}
inline Vec4 splat(float v) { return {{v, v, v, v}}; }
template <class Fn>
Vec4 each(const Vec4& a, const Vec4& b, Fn&& fn) {
    return {{fn(a.v[0], b.v[0]), fn(a.v[1], b.v[1]), fn(a.v[2], b.v[2]), fn(a.v[3], b.v[3])}};
}
inline Vec4 add(const Vec4& a, const Vec4& b) { return each(a, b, [](float x, float y) { return x + y; }); }
inline Vec4 mul(const Vec4& a, const Vec4& b) { return each(a, b, [](float x, float y) { return x * y; }); }
inline Vec4 div(const Vec4& a, const Vec4& b) { return each(a, b, [](float x, float y) { return x / y; }); }
inline Vec4 min(const Vec4& a, const Vec4& b) { return each(a, b, [](float x, float y) { return x < y ? x : y; }); }
inline Vec4 max(const Vec4& a, const Vec4& b) { return each(a, b, [](float x, float y) { return x > y ? x : y; }); }
inline Vec4 sqrt(const Vec4& a) { return each(a, a, [](float x, float) { return std::sqrt(x); }); }
inline Vec4 abs(const Vec4& a) { return each(a, a, [](float x, float) { return std::abs(x); }); }
inline Vec4 copysign(const Vec4& a, const Vec4& s) { return each(a, s, [](float x, float y) { return std::copysign(x, y); }); }
#endif

}  // namespace flinch::simd
