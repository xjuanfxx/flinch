/* flinch_gpu_types.h — parameter blocks shared by the host and the GPU kernels.
 *
 * Compiled as C++ on the host and embedded verbatim in the CUDA, OpenCL and
 * Metal kernel sources, so it must stay plain C: only `int`/`float` fields
 * (4 bytes each, no padding), no includes, no host-only types.
 *
 * Pixels are float4 in After Effects' GPU layout: x = B, y = G, z = R, w = A,
 * straight in the buffers After Effects owns and premultiplied in between.
 * Pitches are in pixels.
 */
#ifndef FLINCH_GPU_TYPES_H
#define FLINCH_GPU_TYPES_H

/* Geometry pass: Scale (zoom) + Slide (offset, RGB split, motion trail).
 * Modern takes up to three of them: PATH, then FRINGE and SPECTRUM if there is an RGB split. */
#define FLINCH_GEO_SEGMENTS 0  /* Classic and OG Twitch: straight trails */
#define FLINCH_GEO_PATH 1      /* the picture along a path of FLINCH_PATH_STEPS straight steps */
#define FLINCH_GEO_FRINGE 2    /* red and blue drift apart toward the sides */
#define FLINCH_GEO_SPECTRUM 3  /* colors spread from R to G to B */
#define FLINCH_PATH_STEPS 8
typedef struct FlinchGeoParams {
    int mode;
    int out_w, out_h, out_pitch;
    int in_w, in_h, in_pitch;
    int in_ox, in_oy;          /* input buffer corner, in canvas coords */
    int canvas_w, canvas_h;    /* whole layer; borders wrap inside it */
    int border;                /* flinch::Border value */
    int premultiply;           /* the input holds straight colors; 2 = and light is wanted (squared) */
    int from_light;            /* the output leaves the squared colors of Modern */
    int unpremultiply;         /* write straight colors */
    int clear;                 /* write transparent pixels (Show Twitch Only) */
    int samples;               /* motion blur samples along the trail, or rays of the spectrum (>= 1) */
    int nearest;               /* so many samples that the nearest pixel does */
    int split;                 /* sample R, G and B with their own segments */
    /* With a split, how much each channel covers stays apart until the trail is whole. A buffer
     * between passes holds R, its cover, G and its cover, and one more picture below it, B and its cover. */
    int apart_in, apart_out;
    int scaled;                /* Scale is active */
    int zoom_blur;             /* blend zoom factors from scale_now to scale_to */
    int slide_blur;            /* blend offsets from segment `to` to `from` */
    int twitch_order;          /* move, zoom, then trail; in the other styles the zoomed picture slides */
    int trail_border;          /* twitch_order: border the trail finds at the canvas edges */
    float out_ox, out_oy;      /* canvas position of output pixel (0,0) */
    float origin_x, origin_y;  /* Scale origin, canvas coords */
    float scale_now, scale_to;
    float u_first, u_step;     /* samples along the trail: 0 = time t, 1 = far end */
    /* Segments as {from.x, from.y, to.x, to.y}: [0] main, [1..3] R, G, B. */
    float seg[16];
    float path[3 * (FLINCH_PATH_STEPS + 1)];  /* x, y and sampling factor, from t backwards */
    float shift[6];            /* x and y of R, G and B in the spectrum */
    float spectrum_width;      /* how far each channel spreads over it */
    float center_x, center_y;  /* of the layer, canvas coords */
    float half_width;          /* of the layer */
    float fringe_push;
} FlinchGeoParams;

/* Blur passes; `w` × `h` is the output size. */
#define FLINCH_BLUR_BOX_X 0   /* box reaching `half_width` pixels to each side, edges mirrored */
#define FLINCH_BLUR_BOX_Y 1
#define FLINCH_BLUR_REDUCE 2  /* average blocks of `factor` × `factor` pixels */
#define FLINCH_BLUR_DISC 3    /* disc of `disc_radius`, edges mirrored */
#define FLINCH_BLUR_ENLARGE 4 /* undo the reduction, bilinear */
typedef struct FlinchBlurParams {
    int w, h, src_w, src_h, src_pitch, dst_pitch;
    int mode;
    float half_width;
    int factor;
    float disc_radius;
} FlinchBlurParams;

/* Glow of Light in Modern. The halos are blurred with FlinchBlurParams passes in between. */
#define FLINCH_GLOW_BRIGHT 0  /* what glows, averaged over blocks of `factor` × `factor` pixels */
#define FLINCH_GLOW_SUM 1     /* halo × weight + the wider halo × wide, enlarged `factor` times */
#define FLINCH_GLOW_APPLY 2   /* the image, lit, plus the halos enlarged `factor` times */
typedef struct FlinchGlowParams {
    int w, h, src_w, src_h, src_pitch, halo_w, halo_h, halo_pitch, dst_pitch;
    int mode;
    int factor;
    float weight_r, weight_g, weight_b;
    float wide_r, wide_g, wide_b;
    float gain, lens, stops, soft;
    int unpremultiply;        /* write straight colors */
} FlinchGlowParams;

/* Per-pixel pass, in this order: Light, Color, holdout, squaring, blend with the blurred copy.
 * Each step is skipped when its parameter is neutral. */
typedef struct FlinchFinishParams {
    int w, h, geo_pitch, blur_pitch, out_pitch;
    float light_gain;                             /* 1 = off */
    float light_contrast;
    float color_strength;                         /* 0 = off */
    float color_r, color_g, color_b;
    int color_to_white;                           /* each channel takes light until it is white */
    int apart;                                    /* only Color, on a buffer that holds the channels apart */
    float holdout;                                /* 0 = off */
    float holdout_sharpness;
    int square;                                   /* square colors, ahead of the lens blur */
    int unsquare;                                 /* undo it on the blurred copy */
    int premultiply;                              /* the image holds straight colors */
    int unpremultiply;                            /* write straight colors */
    int clip;                                     /* limit colors to white after Color */
    int blend_mode;                               /* flinch::BlendMode, 0 = no blur to blend */
    float blur_opacity;
    float blur_tint_r, blur_tint_g, blur_tint_b;  /* tint × boost */
} FlinchFinishParams;

#endif
