# How Flinch behaves

Reference for the timing and operator model implemented in
`core/include/flinch_core.h` and `core/include/flinch_render.h`. It describes
what the effect does, so the code and the tests can be checked against it.

## 1. Time

- Everything is computed **in frames**: `frame = current_time / time_step`,
  `fps = time_scale / time_step`.
- Each frame is evaluated at its **center**: `t = frame + 0.5`.

## 2. Global parameters

| Parameter | Default | Slider range | Purpose |
|---|---|---|---|
| Amount | 100 | 0–500 | global multiplier `A = Amount/100` for every intensity |
| Speed | 5 | 0–500 | multiplies the rate of every operator; ≤ 0 means no twitches |
| Ease In | 1 | 0–5 (max 100) | attack length, in frames (+1) |
| Ease Out | 1 | 0–5 (max 100) | decay length, in frames (+1) |
| Randomize Minimum | 0 | 0–100 | minimum random intensity `R = value/100` |
| Seed | 0 | 0–999 | global seed, **added** to each operator's unique seed |
| Border | Mirror | Mirror / Tile / Transparent / Stretch Edges / Expand | what shows where the picture moved away; Expand is transparent and lets the picture leave the layer |

Every operator has an `Enable` switch, `Amount` (default 50, slider 0–100),
`Twitches [sec]` (default 1, slider 0–50) and `Unique Seed` (0–999).

## 3. When a twitch happens

1. **Slot length** per operator, in whole frames:
   `N = max(1, floor(fps / (TwitchesSec × Speed)))`.
   Because `N` is an integer the real rate steps (24 fps at 5 tw/s → N = 4 →
   6 tw/s). Animating `TwitchesSec` or `Speed` changes `N` and reshuffles the
   pattern.
2. **One event per slot**: slot `i = floor(t / N)` holds one event at
   `(i + r_i) × N`, with `r_i ∈ [0,1]` a deterministic random value of
   (i, seed). It is a jittered grid, not a Poisson process.
3. The previous event (≤ t) and the next one (> t) are found among slots
   i-1, i and i+1.

### Style

Style chooses the random pattern, the render order and, in Modern, the shape of the jolts:

| Style | Random pattern | Render order | Shape of the jolts |
|---|---|---|---|
| OG Twitch (default) | Twitch's | Twitch's | ramps (section 4) |
| Modern | hash | Flinch's | rebound and fades (section 7) |
| Classic | hash | Flinch's | ramps (section 4) |

Projects saved with Flinch 0.2 or earlier keep their look: what those versions called
Random Pattern *Modern* is now Classic, and *Twitch Compatible* is OG Twitch.

`random01(slot, key)` returns a deterministic value in [0,1]:

- **Classic and Modern**: a stateless splitmix64 hash of (slot, key). Constant
  cost at any frame.
- **OG Twitch**: the MSVC `rand()` LCG
  (`x = x·214013 + 2531011; r = (x >> 16) & 0x7FFF`) seeded with the key and
  advanced `|slot| + 5` steps (slots below -4 are clamped). It follows the
  pattern of the original Twitch effect; its cost grows with the slot index.

Each operator uses several independent random streams: the base seed
`UniqueSeed + Seed` plus a fixed offset per stream (see `flinch::stream`).

## 4. Envelope

With `prev` and `next` the surrounding events:

```
a   = (t - prev) / (EaseOut + 1)      // decay after the event
b   = (next - t) / (EaseIn  + 1)      // attack before the event
env = max(0, 1 - a, 1 - b)
```

Linear ramps (a triangle) in frames. Nearby twitches combine with **max**.
Because `t` is the frame center and events fall at continuous times, the peak
rarely reaches exactly 1.

## 5. Random intensity

Per slot: `rnd = R + (1 - R) × u`, with `u = random01(i, seed + k)`.
Base intensity of an operator: `x = A × OpAmount × env × rnd`.

`rnd` comes from the slot of `t`, so a decay that crosses into the next slot
changes amplitude halfway through its tail.

## 6. Operators

Render order: geometry (Scale, then Slide, with their motion blurs) → Light → Color → Blur.

In OG Twitch the order is that of Twitch: Light → Slide's
move and RGB Split → Color → Scale → motion blurs → Blur. In practice:

- Slide moves the picture before Scale zooms it, so the zoom also enlarges the offset.
- Color comes after the RGB Split, so it tints the fringes too.
- Light and Color come before the motion blurs, and in 8 and 16-bit projects their result
  stops at white, so an overexposed area does not grow when it is blurred.
- The Slide trail blurs the frame that already moved, so it mirrors (or tiles) at the edges
  of that frame. With Transparent it extends the edge pixels.

After Effects hands over straight (unmultiplied) colors. Flinch multiplies them by
alpha on the way in and divides on the way out, so soft edges blend correctly.

In an RGB split, how much each channel covers stays apart until its trail is whole, and alpha is the
highest of the three. Merged earlier, the trail of each channel would also take what the other
two cover, and text would get a dark veil.

### Blur
- `x = A × BlurAmount × env × rnd`, in pixels.
- Mix `m = min(1, x × 0.1)` drives Tint (`lerp(white, BlurTint, m)`),
  Opacity (`m × BlurOpacity`) and Boost (`1 + (Boost/100 − 1) × m`).
- `Blur Aspect` ∈ [-1,1] → `θ = (Aspect+1)/2 × 90°`;
  `blurX = √2·sin θ·x`, `blurY = √2·cos θ·x` (1 is horizontal, −1 vertical).
- The blur is separable with a triangular falloff reaching blurX / blurY pixels to
  each side, and mirrors the layer edges.
- `Holdout` (slider 0–1): pixels whose brightness (mean of R, G, B, premultiplied) is
  below it enter the blur with both color and alpha scaled by
  `(brightness / Holdout)^Sharpness`, so only the bright areas glow. The sharp image is not affected.
- `Transfer Mode` composites the tinted blur over the sharp image, then fades it
  in with Opacity. None outputs the blur alone and ignores Opacity. Screen and Add are
  only as opaque as they are bright; Overlay keeps the alpha of the sharp image.
- `Use Lens Blur` replaces the box with a disc of radius `0.4 × (blurX + blurY)`.
  It averages squared colors, so highlights keep their punch.

### Color
- Strength `s = A × ColorAmount × env × rnd / 100`.
- Target color = `Colorize` + per-channel jitter
  `ColorRandomize/100 × (2u − 1)`, clamped to [0,1].
- The pixel is multiplied by the target color, then the brightness that removed is
  shared among R, G and B up to a common ceiling. Midtones take the tint and
  highlights stay near white. The result is mixed in by `min(1, s)`.
- In OG Twitch the ceiling is white for every channel, even where Light made one
  brighter than that: R takes a third of the brightness, G half of what is left and B the
  rest, each up to white. In 32-bit projects only the mix with the original pixel can be
  brighter than white.

### Light
- `x = A × LightAmount × env × rnd × 0.03`.
- Brighter: gain `1 + x`; Darker: `1 / (1 + x)`; Both: picks one per slot.
- Darker also raises contrast around mid gray, by `1 / (0.8 × gain + 0.2)`, before
  the gain: shadows go to black first.

### Scale
- `x = A × ScaleAmount × env × rnd / 100`; zoom in by `1 + x` (at most ×4).
- Origin = `Scale Origin` + `(u − 0.5) × OriginRandomize% × width/height`.
- Motion blur: the state is also computed at `t − 1`; `Scale Motion Blur`
  blends both ends. Crossing a peak forces the end to 1, crossing a valley to 0,
  so the blur covers the whole travel.

### Slide
- `Tendency` ∈ [-1,1] → `base = −0.5 − Tendency/2`; `v` is a random value
  pushed away from 0.5 by `R`; `d = v + base`.
- Displacement = `2 × d × A × SlideAmount% × env`, in % of the layer size.
- Direction: `angle = Direction + (u − 0.5) × Spread × 360°`, After Effects
  compass convention (0° vertical, 90° horizontal):
  `(sin angle · width, −cos angle · height)`. Spread defaults to 1, so the
  direction is fully random unless Spread is lowered. In OG Twitch, the displacement
  and the random part of the angle change sign, as in Twitch.
- RGB Split blends the common offset with a per-channel one (own magnitude and
  angle): `(1 − split) × common + split × channel`.
- Motion blur as in Scale, rendered as a constant-cost trail.

### Time
- `x = A × TimeAmount × env × rnd`; frame offset `trunc(x × fps / 100)`
  (Amount 100 → up to one second).
- Time Direction: Both (random sign per slot), Forward Only, Backward Only.
- Past the first or last frame of the clip, that frame holds. In OG Twitch the
  time bounces back into the clip instead.

### Show Twitch Only
Frames with no active twitch are transparent; the others render normally.

## 7. Modern

The events, their random intensity and the size of every operator are the ones above. What
changes is how each jolt plays out and what it does to the picture.

### Shape of a jolt

- Ease In is a smooth climb of `EaseIn + 1` frames up to the event.
- Slide and Scale then rebound: with `x = (t - event) / (6 × (EaseOut + 1))`, the picture
  follows a cosine of 1.3 turns that dies out by `x = 1`. It overshoots to the other side and
  settles, in about half a second with the default Ease Out at 30 fps.
- Blur, Color and Light fade out without a rebound, over `3 × (EaseOut + 1)` frames.
- When a twitch comes before the previous one settles, it takes over from it while it climbs,
  so jolts never pile up past their Amount.
- Time works as in the other styles.

### Motion blur

The shutter is open for one frame, scaled by Slide and Scale Motion Blur. The picture is
averaged along the path it really follows during that time, move and zoom together, in light
(squared colors) instead of in display values.

### Lens Look

0–100, 100 by default. Only Modern uses it. It mixes in what a lens does:

- **RGB Split** (only when it is above 0). The colors part along a line from red to green to
  blue. At 0 there are three clean copies; as Lens Look grows, each channel gathers the colors
  around its own, and the copies melt into a rainbow. Toward the sides of the layer red
  reaches farther out than blue, and the center stays put.
- **Light**, when it brightens. What is brighter than a threshold casts three halos, from a
  tight one to one as wide as 7% of the layer, and highlights roll off instead of burning out.
  The picture never gets darker than it was, and halos over transparent areas are as opaque as
  they are bright. At 0 Light is the plain gain of the other styles. Darker is always a plain
  gain with contrast.

## 8. Known differences with Twitch

In OG Twitch the picture matches renders of Twitch except where matching would
bring back a flaw:

- Twitch darkens semi-transparent areas when Blur fades in over them. Flinch does not.
- With RGB Split, Twitch shows the fringes that fall on transparent areas at a third of
  their opacity. Flinch keeps them solid.
- Scale Motion Blur in Twitch may leave stray pixels in the corners of the layer.
