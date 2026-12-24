/* flinch_kernels.inc — Flinch GPU kernels, written once for CUDA, OpenCL and Metal.
 *
 * Each backend includes a prelude that defines:
 *   DEVICE        qualifier for helper functions
 *   PRIV          address space of pointers to thread-local data
 *   GBUF_CONST    read-only global float4 buffer, GBUF writable one
 *   F4(x,y,z,w)   float4 constructor
 *   KERNEL1(name, P) / KERNEL2(name, P) ... KERNEL_END
 *       kernel entry with buffers (src, dst) or (src, src2, dst), a parameter
 *       block `p` of type P, and the pixel coordinates `x`, `y`.
 * flinch_gpu_types.h is prepended to this file.
 *
 * Mirrors core/include/flinch_render.h: geometry → light → color → blur, or
 * light → color → geometry → blur in OG Twitch.
 */

DEVICE float4 f4_add(float4 a, float4 b) { return F4(a.x + b.x, a.y + b.y, a.z + b.z, a.w + b.w); }
DEVICE float4 f4_scale(float4 a, float s) { return F4(a.x * s, a.y * s, a.z * s, a.w * s); }

DEVICE float4 premultiply(float4 o) { return F4(o.x * o.w, o.y * o.w, o.z * o.w, o.w); }
DEVICE float4 unpremultiply(float4 o) {
    if (o.w <= 0.0f) return F4(0.0f, 0.0f, 0.0f, 0.0f);
    return F4(o.x / o.w, o.y / o.w, o.z / o.w, o.w);
}

/* Resolves an index outside [0, n) for the border mode; -1 = transparent. */
DEVICE int wrap_index(int i, int n, int border) {
    if (i >= 0 && i < n) return i;
    if (border == 2) return ((i % n) + n) % n;
    if (border == 1) {
        int period = 2 * n;
        int m = ((i % period) + period) % period;
        return m < n ? m : period - 1 - m;
    }
    if (border == 4) return i < 0 ? 0 : n - 1;
    return -1;
}

/* Pixel of the whole-layer canvas: borders wrap inside the canvas, and areas
 * the input buffer does not cover are transparent. */
DEVICE float4 fetch(GBUF_CONST src, PRIV const FlinchGeoParams* p, int cx, int cy) {
    cx = wrap_index(cx, p->canvas_w, p->border);
    cy = wrap_index(cy, p->canvas_h, p->border);
    if (cx < 0 || cy < 0) return F4(0.0f, 0.0f, 0.0f, 0.0f);
    int lx = cx - p->in_ox;
    int ly = cy - p->in_oy;
    if (lx < 0 || ly < 0 || lx >= p->in_w || ly >= p->in_h) return F4(0.0f, 0.0f, 0.0f, 0.0f);
    float4 o = src[ly * p->in_pitch + lx];
    if (p->premultiply == 2) o = F4(o.x * fabs(o.x), o.y * fabs(o.y), o.z * fabs(o.z), o.w);
    return p->premultiply ? premultiply(o) : o;
}

/* Bilinear sample in canvas coords (center of pixel 0 = 0.5). */
DEVICE float4 sample_canvas(GBUF_CONST src, PRIV const FlinchGeoParams* p, float x, float y) {
    if (p->nearest) return fetch(src, p, (int)floor(x), (int)floor(y));
    float fx = x - 0.5f, fy = y - 0.5f;
    float x0f = floor(fx), y0f = floor(fy);
    int x0 = (int)x0f, y0 = (int)y0f;
    float tx = fx - x0f, ty = fy - y0f;
    float4 a = fetch(src, p, x0, y0), b = fetch(src, p, x0 + 1, y0);
    float4 c = fetch(src, p, x0, y0 + 1), d = fetch(src, p, x0 + 1, y0 + 1);
    float4 top = f4_add(f4_scale(a, 1.0f - tx), f4_scale(b, tx));
    float4 bottom = f4_add(f4_scale(c, 1.0f - tx), f4_scale(d, tx));
    return f4_add(f4_scale(top, 1.0f - ty), f4_scale(bottom, ty));
}

/* Brings a coordinate outside [0, n] back in for the border mode; -1 = transparent. */
DEVICE float wrap_into(float v, float n, int border) {
    if (v >= 0.0f && v <= n) return v;
    if (border == 2) return v - n * floor(v / n);
    if (border == 1) {
        float m = v - 2.0f * n * floor(v / (2.0f * n));
        return m <= n ? m : 2.0f * n - m;
    }
    if (border == 4) return fmin(fmax(v, 0.5f), n - 0.5f);
    return -1.0f;
}

/* Source pixel for segment `k` at trail position u (0 = time t, 1 = far end of the motion blur). */
DEVICE float4 sample_segment(GBUF_CONST src, PRIV const FlinchGeoParams* p, float px, float py,
                             int k, float u) {
    float from_x = p->seg[4 * k + 0], from_y = p->seg[4 * k + 1];
    float to_x = p->seg[4 * k + 2], to_y = p->seg[4 * k + 3];
    float f0 = p->scale_now, f1 = p->zoom_blur ? p->scale_to : p->scale_now;
    if (p->twitch_order) {
        /* Backwards: the trail reads the zoomed frame, which reads the moved one. */
        float cw = (float)p->canvas_w, ch = (float)p->canvas_h;
        float f = f0 + (f1 - f0) * u;
        if (p->slide_blur) {
            px -= (from_x - to_x) * (u - 0.5f);
            py -= (from_y - to_y) * (u - 0.5f);
            to_x = 0.5f * (from_x + to_x);
            to_y = 0.5f * (from_y + to_y);
            if (p->border != 5) {
                px = wrap_into(px, cw, p->trail_border);
                py = wrap_into(py, ch, p->trail_border);
            }
        }
        px = p->origin_x + (px - p->origin_x) * f;
        py = p->origin_y + (py - p->origin_y) * f;
        if (p->scaled && p->border != 5) {
            px = wrap_into(px, cw, p->border);
            py = wrap_into(py, ch, p->border);
            if (px < 0.0f || py < 0.0f) return F4(0.0f, 0.0f, 0.0f, 0.0f);
        }
        return sample_canvas(src, p, px - to_x, py - to_y);
    }
    if (!p->slide_blur) {
        from_x = to_x;
        from_y = to_y;
    }
    /* A straight line between what the pixel reads at both ends. */
    float x0 = p->origin_x + (px - to_x - p->origin_x) * f0, x1 = p->origin_x + (px - from_x - p->origin_x) * f1;
    float y0 = p->origin_y + (py - to_y - p->origin_y) * f0, y1 = p->origin_y + (py - from_y - p->origin_y) * f1;
    return sample_canvas(src, p, x0 + (x1 - x0) * u, y0 + (y1 - y0) * u);
}

/* Colors back from light; `a` = how much of the pixel the channel covers. */
DEVICE float light_to_color(float v, float a) { return v < 0.0f ? -sqrt(-v * a) : sqrt(v * a); }

/* Modern: the mean of the picture along its path. */
DEVICE float4 path_pixel(GBUF_CONST src, PRIV const FlinchGeoParams* p, float px, float py, int n) {
    float4 acc = F4(0.0f, 0.0f, 0.0f, 0.0f);
    for (int s = 0; s < n; ++s) {
        float at = ((float)s + 0.5f) / (float)n * (float)FLINCH_PATH_STEPS;
        int k = min((int)at, FLINCH_PATH_STEPS - 1);
        float u = at - (float)k;
        float ox = p->path[3 * k] + (p->path[3 * k + 3] - p->path[3 * k]) * u;
        float oy = p->path[3 * k + 1] + (p->path[3 * k + 4] - p->path[3 * k + 1]) * u;
        float f = p->path[3 * k + 2] + (p->path[3 * k + 5] - p->path[3 * k + 2]) * u;
        acc = f4_add(acc, sample_canvas(src, p, p->origin_x + (px - ox - p->origin_x) * f,
                                        p->origin_y + (py - oy - p->origin_y) * f));
    }
    return f4_scale(acc, 1.0f / (float)n);
}

/* Modern: red reaches farther out than blue toward the sides of the layer. */
DEVICE float4 fringe_pixel(GBUF_CONST src, PRIV const FlinchGeoParams* p, float px, float py) {
    float dx = px - p->center_x, dy = py - p->center_y;
    float bend = p->fringe_push * (0.4f + 1.6f * (dx * dx + dy * dy) / (p->half_width * p->half_width));
    float4 r = sample_canvas(src, p, px - dx * bend, py - dy * bend);
    float4 g = sample_canvas(src, p, px, py);
    float4 b = sample_canvas(src, p, px + dx * bend, py + dy * bend);
    return F4(b.x, g.y, r.z, fmax(r.w, fmax(g.w, b.w)));
}

/* Weight of a color of the spectrum (0 = R, 0.5 = G, 1 = B) in the channel at `own`. */
DEVICE float spectrum_weight(float hue, float own, float width) {
    float d = (hue - own) / width;
    return exp(-d * d);
}

/* Modern: every channel gathers the colors around its own. Leaves light. */
DEVICE float4 spectrum_pixel(GBUF_CONST src, PRIV const FlinchGeoParams* p, float px, float py, int n) {
    float4 light = F4(0.0f, 0.0f, 0.0f, 0.0f), cover = light, total = light;
    for (int i = 0; i < n; ++i) {
        float hue = (float)i / (float)(n - 1);
        int k = 2 * i > n - 1 ? 2 : 0; /* on the G to B half? */
        float u = 2.0f * hue - (k ? 1.0f : 0.0f);
        float4 o = sample_canvas(src, p, px - (p->shift[k] + (p->shift[k + 2] - p->shift[k]) * u),
                                 py - (p->shift[k + 1] + (p->shift[k + 3] - p->shift[k + 1]) * u));
        float4 w = F4(spectrum_weight(hue, 1.0f, p->spectrum_width), spectrum_weight(hue, 0.5f, p->spectrum_width),
                      spectrum_weight(hue, 0.0f, p->spectrum_width), 0.0f);
        light = f4_add(light, F4(o.x * w.x, o.y * w.y, o.z * w.z, 0.0f));
        cover = f4_add(cover, f4_scale(w, o.w));
        total = f4_add(total, w);
    }
    cover = F4(cover.x / total.x, cover.y / total.y, cover.z / total.z, 0.0f);
    return F4(light_to_color(light.x / total.x, cover.x), light_to_color(light.y / total.y, cover.y),
              light_to_color(light.z / total.z, cover.z), fmax(cover.x, fmax(cover.y, cover.z)));
}

/* The trail of an RGB split. `cover` = how much each channel covers, in the order of the colors;
 * alpha is the highest. */
DEVICE float4 split_pixel(GBUF_CONST src, PRIV const FlinchGeoParams* p, float px, float py, int n,
                          PRIV float4* cover) {
    GBUF_CONST below = src + p->in_h * p->in_pitch;
    float4 acc = F4(0.0f, 0.0f, 0.0f, 0.0f), c = acc;
    for (int s = 0; s < n; ++s) {
        float u = p->u_first + (float)s * p->u_step;
        float4 r = sample_segment(src, p, px, py, 1, u);
        float4 g = sample_segment(src, p, px, py, 2, u);
        float4 b = sample_segment(p->apart_in ? below : src, p, px, py, 3, u);
        acc = f4_add(acc, p->apart_in ? F4(b.x, g.z, r.x, 0.0f) : F4(b.x, g.y, r.z, 0.0f));
        c = f4_add(c, p->apart_in ? F4(b.y, g.w, r.y, 0.0f) : F4(b.w, g.w, r.w, 0.0f));
    }
    acc = f4_scale(acc, 1.0f / (float)n);
    *cover = f4_scale(c, 1.0f / (float)n);
    return F4(acc.x, acc.y, acc.z, fmax(cover->x, fmax(cover->y, cover->z)));
}

DEVICE float4 geometry_pixel(GBUF_CONST src, PRIV const FlinchGeoParams* p, int x, int y, PRIV float4* cover) {
    if (p->clear) return F4(0.0f, 0.0f, 0.0f, 0.0f);
    float px = (float)x + 0.5f + p->out_ox;
    float py = (float)y + 0.5f + p->out_oy;
    int n = p->samples < 1 ? 1 : p->samples;
    if (p->mode == FLINCH_GEO_PATH) return path_pixel(src, p, px, py, n);
    if (p->mode == FLINCH_GEO_FRINGE) return fringe_pixel(src, p, px, py);
    if (p->mode == FLINCH_GEO_SPECTRUM) return spectrum_pixel(src, p, px, py, n);
    if (p->split) return split_pixel(src, p, px, py, n, cover);
    float4 acc = F4(0.0f, 0.0f, 0.0f, 0.0f);
    for (int s = 0; s < n; ++s) acc = f4_add(acc, sample_segment(src, p, px, py, 0, p->u_first + (float)s * p->u_step));
    return f4_scale(acc, 1.0f / (float)n);
}

KERNEL1(flinch_geometry, FlinchGeoParams)
    if (x >= p.out_w || y >= p.out_h) return;
    float4 cover = F4(0.0f, 0.0f, 0.0f, 0.0f);
    float4 o = geometry_pixel(src, &p, x, y, &cover);
    if (p.apart_out) {
        dst[y * p.out_pitch + x] = F4(o.z, cover.z, o.y, cover.y);
        dst[(y + p.out_h) * p.out_pitch + x] = F4(o.x, cover.x, 0.0f, 0.0f);
        return;
    }
    if (p.from_light)
        o = F4(light_to_color(o.x, o.w), light_to_color(o.y, o.w), light_to_color(o.z, o.w), o.w);
    dst[y * p.out_pitch + x] = p.unpremultiply ? unpremultiply(o) : o;
KERNEL_END

/* Source pixel with clamped coordinates. */
DEVICE float4 fetch_clamped(GBUF_CONST src, int w, int h, int pitch, int x, int y) {
    x = min(max(x, 0), w - 1);
    y = min(max(y, 0), h - 1);
    return src[y * pitch + x];
}

/* Source pixel with mirrored coordinates. */
DEVICE float4 fetch_mirrored(GBUF_CONST src, int w, int h, int pitch, int x, int y) {
    return src[wrap_index(y, h, 1) * pitch + wrap_index(x, w, 1)];
}

KERNEL1(flinch_blur, FlinchBlurParams)
    if (x >= p.w || y >= p.h) return;
    float4 sum = F4(0.0f, 0.0f, 0.0f, 0.0f);
    float total = 0.0f;
    if (p.mode == FLINCH_BLUR_REDUCE) {
        for (int j = 0; j < p.factor; ++j)
            for (int i = 0; i < p.factor; ++i)
                sum = f4_add(sum, fetch_clamped(src, p.src_w, p.src_h, p.src_pitch, x * p.factor + i,
                                                y * p.factor + j));
        total = (float)(p.factor * p.factor);
    } else if (p.mode == FLINCH_BLUR_DISC) {
        int r = (int)ceil(p.disc_radius);
        for (int j = -r; j <= r; ++j)
            for (int i = -r; i <= r; ++i) {
                float w = p.disc_radius + 0.5f - sqrt((float)(i * i + j * j));
                w = fmin(fmax(w, 0.0f), 1.0f);
                if (w > 0.0f) {
                    sum = f4_add(sum, f4_scale(fetch_mirrored(src, p.src_w, p.src_h, p.src_pitch, x + i, y + j), w));
                    total += w;
                }
            }
    } else if (p.mode == FLINCH_BLUR_ENLARGE) {
        float fx = ((float)x + 0.5f) / (float)p.factor - 0.5f;
        float fy = ((float)y + 0.5f) / (float)p.factor - 0.5f;
        int x0 = (int)floor(fx), y0 = (int)floor(fy);
        float tx = fx - floor(fx), ty = fy - floor(fy);
        for (int j = 0; j < 2; ++j)
            for (int i = 0; i < 2; ++i)
                sum = f4_add(sum, f4_scale(fetch_clamped(src, p.src_w, p.src_h, p.src_pitch, x0 + i, y0 + j),
                                           (i ? tx : 1.0f - tx) * (j ? ty : 1.0f - ty)));
        total = 1.0f;
    } else {
        int r = (int)p.half_width;
        int dx = p.mode == FLINCH_BLUR_BOX_X ? 1 : 0, dy = 1 - dx;
        float rim = p.half_width - (float)r;
        sum = f4_add(fetch_mirrored(src, p.src_w, p.src_h, p.src_pitch, x - (r + 1) * dx, y - (r + 1) * dy),
                     fetch_mirrored(src, p.src_w, p.src_h, p.src_pitch, x + (r + 1) * dx, y + (r + 1) * dy));
        sum = f4_scale(sum, rim);
        for (int i = -r; i <= r; ++i)
            sum = f4_add(sum, fetch_mirrored(src, p.src_w, p.src_h, p.src_pitch, x + i * dx, y + i * dy));
        total = 2.0f * p.half_width + 1.0f;
    }
    dst[y * p.dst_pitch + x] = f4_scale(sum, 1.0f / total);
KERNEL_END

DEVICE float light_channel(float v, float a, float gain, float contrast) {
    float mid = 0.5f * a;
    return contrast == 1.0f ? v * gain : fmax(0.0f, (v - mid) * contrast + mid) * gain;
}

/* Tint, then share out the brightness it removed, up to a common ceiling or to white. */
DEVICE float4 apply_color(float4 o, float tr, float tg, float tb, float strength, int to_white) {
    float r = o.z * tr, g = o.y * tg, b = o.x * tb;
    float left = (o.x + o.y + o.z) - (r + g + b);
    float limit = fmax(o.w, fmax(o.x, fmax(o.y, o.z)));
    float ceiling = to_white ? o.w : fmin(limit, fmax(r, fmax(g, b)) + left / 3.0f);
    float add = fmin(left / 3.0f, fmax(0.0f, ceiling - r));
    r = fmin(r + add, ceiling);
    left -= add;
    add = fmin(left * 0.5f, fmax(0.0f, ceiling - g));
    g = fmin(g + add, ceiling);
    left -= add;
    b = fmin(b + fmin(left, fmax(0.0f, ceiling - b)), ceiling);
    return F4(o.x + (b - o.x) * strength, o.y + (g - o.y) * strength, o.z + (r - o.z) * strength, o.w);
}

/* One premultiplied channel: blur `s` (alpha `sa`) over base `b` (alpha `ba`). */
DEVICE float blend_channel(int mode, float b, float ba, float s, float sa) {
    float outside = s * (1.0f - ba) + b * (1.0f - sa);
    if (mode == 3) return b + s - b * s;     /* Screen */
    if (mode == 4) return b + s;             /* Add */
    if (mode == 5) return b * s + outside;   /* Multiply */
    if (mode == 6)                           /* Overlay */
        return outside + (2.0f * b < ba ? 2.0f * b * s : sa * ba - 2.0f * (ba - b) * (sa - s));
    return s + b * (1.0f - sa);              /* Normal */
}

/* Alpha that goes with blend_channel. */
DEVICE float blend_alpha(int mode, float ba, float sa, float brightest) {
    if (mode == 3 || mode == 4) return fmax(fmax(ba, sa), fmin(1.0f, brightest)); /* Screen, Add */
    if (mode == 6) return ba;                                                       /* Overlay */
    return ba + sa - ba * sa;
}

/* Squared colors: the lens blur averages these. */
DEVICE float square_channel(float v) { return v > 0.0f ? v * v : 0.0f; }
DEVICE float4 square_light(float4 o) {
    return F4(square_channel(o.x), square_channel(o.y), square_channel(o.z), o.w);
}
DEVICE float4 unsquare_light(float4 o) {
    return F4(sqrt(fmax(0.0f, o.x)), sqrt(fmax(0.0f, o.y)), sqrt(fmax(0.0f, o.z)), o.w);
}

/* Limits a premultiplied color to white. */
DEVICE float4 clip_to_white(float4 o) {
    return F4(fmin(o.x, o.w), fmin(o.y, o.w), fmin(o.z, o.w), o.w);
}

/* The light that glows: what is brighter than the threshold, up to a limit. */
DEVICE float4 glowing(float4 o) {
    o = square_light(o);
    float brightest = fmax(o.x, fmax(o.y, o.z));
    float k = brightest <= 0.35f ? 0.0f : (fmin(brightest, 4.0f) - 0.35f) / brightest;
    return F4(o.x * k, o.y * k, o.z * k, 0.0f);
}

/* One channel under Light: brighter, with its halo, and rolled off instead of burnt. */
DEVICE float lit_channel(float v, float halo, float stops, float soft) {
    float base = fmax(0.0f, v);
    float x = base * base * (1.0f + 0.55f * stops) + halo * stops;
    float over = fmax(x - 0.6f, 0.0f) * 2.5f;
    float rolled = fmin(x, 0.6f) + 0.4f * (1.0f - 1.0f / (1.0f + over * (1.0f + 0.5f * over)));
    return fmax(base, sqrt(x + (rolled - x) * soft));
}

/* src = image or halo, src2 = the halo to enlarge. */
KERNEL2(flinch_glow, FlinchGlowParams)
    if (x >= p.w || y >= p.h) return;
    float4 o = F4(0.0f, 0.0f, 0.0f, 0.0f);
    if (p.mode == FLINCH_GLOW_BRIGHT) {
        for (int j = 0; j < p.factor; ++j)
            for (int i = 0; i < p.factor; ++i)
                o = f4_add(o, glowing(fetch_clamped(src, p.src_w, p.src_h, p.src_pitch, x * p.factor + i,
                                                    y * p.factor + j)));
        o = f4_scale(o, 1.0f / (float)(p.factor * p.factor));
    } else {
        float fx = ((float)x + 0.5f) / (float)p.factor - 0.5f;
        float fy = ((float)y + 0.5f) / (float)p.factor - 0.5f;
        int x0 = (int)floor(fx), y0 = (int)floor(fy);
        float tx = fx - floor(fx), ty = fy - floor(fy);
        float4 halo = F4(0.0f, 0.0f, 0.0f, 0.0f);
        for (int j = 0; j < 2; ++j)
            for (int i = 0; i < 2; ++i)
                halo = f4_add(halo, f4_scale(fetch_clamped(src2, p.halo_w, p.halo_h, p.halo_pitch, x0 + i, y0 + j),
                                             (i ? tx : 1.0f - tx) * (j ? ty : 1.0f - ty)));
        o = src[y * p.src_pitch + x];
        if (p.mode == FLINCH_GLOW_SUM) {
            o = F4(o.x * p.weight_b + halo.x * p.wide_b, o.y * p.weight_g + halo.y * p.wide_g,
                   o.z * p.weight_r + halo.z * p.wide_r, 0.0f);
        } else {
            float4 lit = F4(lit_channel(o.x, halo.x, p.stops, p.soft), lit_channel(o.y, halo.y, p.stops, p.soft),
                            lit_channel(o.z, halo.z, p.stops, p.soft), 0.0f);
            float a = fmax(o.w, fmin(1.0f, fmax(lit.x, fmax(lit.y, lit.z))));
            float plain = p.gain * (1.0f - p.lens);
            o = F4(o.x * plain + lit.x * p.lens, o.y * plain + lit.y * p.lens, o.z * plain + lit.z * p.lens,
                   o.w + (a - o.w) * p.lens);
            if (p.unpremultiply) o = unpremultiply(o);
        }
    }
    dst[y * p.dst_pitch + x] = o;
KERNEL_END

/* src = image, src2 = blurred copy (unused when blend_mode is 0). */
KERNEL2(flinch_finish, FlinchFinishParams)
    if (x >= p.w || y >= p.h) return;
    float4 o = src[y * p.geo_pitch + x];
    if (p.apart) {
        float4 b = src[(y + p.h) * p.geo_pitch + x];
        float4 c = apply_color(F4(b.x, o.z, o.x, fmax(o.y, fmax(o.w, b.y))), p.color_r, p.color_g, p.color_b,
                               p.color_strength, p.color_to_white);
        if (p.clip) c = clip_to_white(c);
        /* Color takes every channel to wherever there was one. */
        dst[y * p.out_pitch + x] = F4(c.z, o.y + (c.w - o.y) * p.color_strength,
                                      c.y, o.w + (c.w - o.w) * p.color_strength);
        dst[(y + p.h) * p.out_pitch + x] = F4(c.x, b.y + (c.w - b.y) * p.color_strength, 0.0f, 0.0f);
        return;
    }
    if (p.premultiply) o = premultiply(o);
    if (p.light_gain != 1.0f)
        o = F4(light_channel(o.x, o.w, p.light_gain, p.light_contrast),
               light_channel(o.y, o.w, p.light_gain, p.light_contrast),
               light_channel(o.z, o.w, p.light_gain, p.light_contrast), o.w);
    if (p.color_strength > 0.0f)
        o = apply_color(o, p.color_r, p.color_g, p.color_b, p.color_strength, p.color_to_white);
    if (p.clip) o = clip_to_white(o);
    if (p.holdout > 0.0f && p.holdout_sharpness > 0.0f) {
        float level = (o.x + o.y + o.z) / 3.0f;
        if (level <= 0.0f) o = F4(0.0f, 0.0f, 0.0f, 0.0f);
        else if (level < p.holdout) {
            float w = pow(level / p.holdout, p.holdout_sharpness);
            o = F4(o.x * w * w, o.y * w * w, o.z * w * w, o.w * w);
        }
    }
    if (p.square) o = square_light(o);
    if (p.blend_mode > 0) {
        float4 q = src2[y * p.blur_pitch + x];
        if (p.unsquare) q = unsquare_light(q);
        q = F4(q.x * p.blur_tint_b, q.y * p.blur_tint_g, q.z * p.blur_tint_r, q.w);
        q = F4(q.x, q.y, q.z, fmax(q.w, fmin(1.0f, fmax(q.x, fmax(q.y, q.z)))));
        if (p.blend_mode == 1) {  /* None: the blur alone */
            o = q;
        } else {
            float4 m = F4(blend_channel(p.blend_mode, o.x, o.w, q.x, q.w),
                          blend_channel(p.blend_mode, o.y, o.w, q.y, q.w),
                          blend_channel(p.blend_mode, o.z, o.w, q.z, q.w), 0.0f);
            m = F4(m.x, m.y, m.z, blend_alpha(p.blend_mode, o.w, q.w, fmax(m.x, fmax(m.y, m.z))));
            o = f4_add(f4_scale(o, 1.0f - p.blur_opacity), f4_scale(m, p.blur_opacity));
        }
    }
    dst[y * p.out_pitch + x] = p.unpremultiply ? unpremultiply(o) : o;
KERNEL_END
