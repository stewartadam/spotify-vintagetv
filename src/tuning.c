// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
#include "tuning.h"
#include <math.h>
#include <string.h>

enum { STRIDE = ART_SIDE / PIXELS_PER_WORD, SCREEN_STRIDE = PATTERN_WIDTH / PIXELS_PER_WORD };

void tuning_prepare(BlurMap *map, const uint32_t *art)
{
    for (unsigned y = 0; y < BLUR_SIDE; ++y) {
        for (unsigned x = 0; x < BLUR_SIDE; ++x) {
            unsigned sum = 0;
            for (unsigned k = 0; k < 4; ++k) {
                uint32_t v = art[(4 * y + k) * STRIDE + x / 2] >> (16 * (x & 1));
                sum += (v & 15) + ((v >> 4) & 15) + ((v >> 8) & 15) + ((v >> 12) & 15);
            }
            map->sum[y][x] = sum;
        }
    }
}

// xorshift32 has a nonzero state across every frame and cover change.
static inline uint32_t next_random(uint32_t value)
{
    value ^= value << 13;
    value ^= value >> 17;
    return value ^ (value << 5);
}

static unsigned range(Tuning *s, unsigned low, unsigned high)
{
    s->rng = next_random(s->rng);
    return low + s->rng % (high - low + 1);
}

const char *tuning_name(TvEffect effect)
{
    static const char *const names[TV_EFFECT_COUNT] = {
        [TV_SYNC_LOCK] = "Horizontal sync lock",
        [TV_VERTICAL_HOLD] = "Vertical hold",
        [TV_SURFING] = "Channel surfing",
        [TV_GHOST_RECEPTION] = "Ghost reception",
        [TV_FINE_TUNING] = "Fine tuning",
        [TV_WARM_UP] = "Tube warm-up",
        [TV_ANTENNA] = "Antenna adjustment",
        [TV_FLYBACK] = "Flyback distortion",
        [TV_SIGNAL_DRIFT] = "Signal drift",
        [TV_SYNC_LOSS] = "Loss of horizontal sync",
        [TV_COLLAPSE] = "Vertical collapse",
        [TV_GHOST_SEPARATION] = "Ghost separation",
        [TV_WEAK_BROADCAST] = "Weak broadcast",
        [TV_TRACKING_FAILURE] = "Tracking failure",
        [TV_CLEAR] = "Clear",
        [TV_STATIC] = "Static",
    };
    return (unsigned)effect < TV_EFFECT_COUNT ? names[effect] : "Unknown";
}

static TvEffect pick(Tuning *s, unsigned first, unsigned count, TvEffect previous)
{
    if ((unsigned)previous - first >= count)
        return range(s, first, first + count - 1);
    unsigned n = range(s, first, first + count - 2);
    return n >= (unsigned)previous ? n + 1 : n;
}

static void cycle(Tuning *s, uint32_t now, bool new_track)
{
    s->focus_start = now;
    s->intro = pick(s, 0, INTRO_COUNT, s->intro);
    // An interrupted intro never consumes its pending outro.
    s->outro = pick(s, TV_SIGNAL_DRIFT, OUTRO_COUNT, s->last_outro);
    s->fade_in = new_track ? (s->intro == TV_VERTICAL_HOLD ? 2080 : 2000) : range(s, 4000, 7000);
    s->clear = new_track ? 8000 : range(s, 3000, 6000);
    s->hold = range(s, 30000, 60000);
}

void tuning_track(Tuning *s, uint32_t now) { cycle(s, now, true); }

void tuning_init(Tuning *s, uint32_t seed, uint32_t now)
{
    memset(s, 0, sizeof *s);
    s->seed = s->rng = seed ? seed : 1;
    s->last_ms = now;
    s->intro = s->last_outro = TV_CLEAR;
    tuning_track(s, now);
}

// Map the variable-length cycle onto the time axis of the approved studies.
static float timeline(Tuning *s, uint32_t now)
{
    unsigned elapsed = now - s->focus_start;
    unsigned out = s->fade_in + s->clear;
    if (elapsed >= out + FADE_OUT_MS + s->hold) {
        cycle(s, now, false);
        elapsed = 0;
    }
    if (elapsed < s->fade_in) {
        s->active = s->intro;
        return (s->intro == TV_VERTICAL_HOLD ? 2.08f : 2.f) * elapsed / s->fade_in;
    }
    if (elapsed < out) {
        s->active = TV_CLEAR;
        return 0;
    }
    if (elapsed < out + FADE_OUT_MS) {
        s->active = s->last_outro = s->outro;
        return (elapsed - out) * .001f;
    }
    s->active = TV_STATIC;
    return 0;
}

static float clamp(float x) { return x < 0 ? 0 : x > 1 ? 1 : x; }

static float ramp(float a, float b, float t)
{
    float v = clamp((t - a) / (b - a));
    return v * v * (3 - 2 * v);
}

static float pulse(float a, float b, float c, float d, float t)
{
    return ramp(a, b, t) * (1 - ramp(c, d, t));
}

// Hash lattice points instead of storing the desktop noise table.
static uint32_t hash32(uint32_t x)
{
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    return x ^ (x >> 16);
}

static inline float noise(uint32_t x) { return (int32_t)hash32(x) * (1.f / 2147483648.f); }

static float drift(float t)
{
    int k = (int)floorf(t);
    float a = noise(k);
    return a + (noise(k + 1) - a) * ramp(0, 1, t - k);
}

typedef struct {
    float warp, roll, bars, tracking, heat, stretch, height, line, gain;
    float ghost_x, ghost_y, reflection, lead, loss, coarse, contrast, dissolve;
} Signal;

// Floating-point work is restricted to frame and scanline setup.
static Signal envelope(TvEffect effect, float s, float wind, float flutter)
{
    float t = clamp(s * .2f);
    float reception = 0, warp = 0, roll = 0, ghostX = 0, ghostY = 0, reflection = 0;
    float echo = 0;
    float heat = 0, stretch = 1, height = 1, line = 0, gain = 1, bars = 0, coarse = 0, tracking = 0;
    float lead = .26f;
    switch (effect) {
    case TV_SYNC_LOCK: // Oscillator catches in two uneven steps, then locks.
        reception = ramp(.015f, .36f, s) * .74f + .26f * ramp(.63f, .9f, s);
        warp = 68 * pulse(.02f, .16f, .58f, .82f, s) *
               (1 - .31f * ramp(.29f, .43f, s) + .19f * flutter);
        warp += 18 * pulse(.57f, .66f, .72f, .80f, s);
        break;
    case TV_VERTICAL_HOLD:
        // The bar stops first, then the last veil of snow clears.
        reception = .39f * ramp(.08f, .89f, s) + .61f * ramp(.92f, 2.08f, s);
        roll =
            252 * (1 - ramp(0, .24f, s)) * .035f + 252 * 1.965f * powf(1 - clamp(s / 1.63f), 1.87f);
        break;
    case TV_SURFING:
        reception = .63f * pulse(.03f, .19f, .29f, .46f, s) +
                    .84f * pulse(.53f, .67f, .86f, 1.06f, s) +
                    .35f * pulse(1.10f, 1.22f, 1.26f, 1.36f, s) + ramp(1.32f, 1.77f, s);
        warp = 3.1f * pulse(0, .15f, 1.34f, 1.72f, s);
        bars = .6f * pulse(.02f, .33f, 1.3f, 1.7f, s);
        break;
    case TV_GHOST_RECEPTION:
        reception = .85f * ramp(0, .32f, s) + .15f * ramp(.46f, .74f, s);
        reflection = .43f * pulse(.02f, .13f, .41f, .72f, s);
        ghostX = (43 + 3 * flutter) * (1 - ramp(.17f, .73f, s));
        ghostY = (3 + wind) * (1 - ramp(.2f, .6f, s));
        // A weaker reflection briefly returns on the other side of lock.
        echo = pulse(.98f, 1.055f, 1.10f, 1.36f, s);
        break;
    case TV_FINE_TUNING:
        reception = ramp(0, .91f, s) - .46f * pulse(.92f, 1.27f, 1.34f, 1.86f, s);
        bars = .94f * pulse(-.32f, .05f, 1.37f, 1.91f, s);
        coarse = .26f + .17f * wind;
        break;
    case TV_WARM_UP:
        // Overdrive the tube before any detail is visible.
        reception = ramp(0, .93f, s);
        heat = (1 + .035f * flutter) * (1 - ramp(.86f, 1.93f, s));
        break;
    case TV_ANTENNA:
        reception = .28f * ramp(.05f, .26f, s) + .43f * ramp(.41f, .57f, s) -
                    .54f * ramp(.73f, .89f, s) + .41f * ramp(1.02f, 1.24f, s) -
                    .18f * ramp(1.31f, 1.45f, s) + .60f * ramp(1.51f, 1.95f, s);
        coarse =
            .86f * pulse(.12f, .25f, .61f, .82f, s) + .93f * pulse(.95f, 1.08f, 1.34f, 1.52f, s);
        bars = .88f * pulse(.25f, .4f, 1.42f, 1.91f, s);
        break;
    case TV_FLYBACK:
        reception = .75f * ramp(0, .55f, s) + .25f * ramp(1.29f, 1.94f, s);
        warp = 37 * pulse(.03f, .24f, 1.11f, 1.85f, s) * (1 + .25f * wind + .14f * flutter);
        bars = .43f * pulse(.08f, .26f, 1.25f, 1.77f, s);
        break;
    case TV_SIGNAL_DRIFT:
        reception = 1 - .21f * ramp(.01f, .29f, t) - .36f * ramp(.21f, .46f, t) +
                    .17f * ramp(.45f, .55f, t) - .38f * ramp(.57f, .78f, t) -
                    .22f * ramp(.73f, 1, t);
        reception += .047f * pulse(.02f, .26f, .79f, 1, t) * (wind + .4f * flutter);
        break;
    case TV_SYNC_LOSS:
        warp = 72 * pulse(.01f, .47f, 1.08f, 1.6f, s) * (.84f + .17f * flutter + .26f * wind);
        reception = 1 - .25f * ramp(.04f, .41f, s) - .75f * ramp(.62f, 1.53f, s);
        break;
    case TV_COLLAPSE:
        height = 1 - ramp(.035f, .67f, s);
        stretch = 1 + .85f * ramp(.02f, .62f, s);
        line = pulse(.46f, .66f, .78f, 1.16f, s);
        reception = 1 - ramp(.73f, 1.22f, s);
        break;
    case TV_GHOST_SEPARATION: {
        lead = s >= 1.75f ? .36f : 0;
        // A weak echo kicks out and decays like ghost reception. Each
        // return briefly restores the clear image before the next kick.
        float slow = pulse(.04f, .26f, .34f, .86f, s);
        float fast = pulse(.94f, 1.015f, 1.06f, 1.28f, s);
        float last_kick = pulse(1.34f, 1.41f, 1.45f, 1.65f, s);
        float split = ramp(1.75f, 2.92f, s);
        ghostX = -13 * slow + 12 * fast - 6 * last_kick + 47 * split;
        ghostY = 2 * slow + 5 * fast - 10 * last_kick - 19 * split;
        reflection = .28f * slow + .31f * fast + .29f * last_kick + .46f * ramp(1.75f, 2.19f, s);
        // Drive the snow from the actual separation, including the returns.
        float distance = hypotf(ghostX, ghostY) / hypotf(47, 19);
        reception = 1 - powf(clamp(distance), .83f);
        break;
    }
    case TV_WEAK_BROADCAST:
        gain = 1 - .86f * pulse(.1f, 2.04f, 3.1f, 4.22f, s);
        reception = 1 - ramp(1.45f, 4.22f, s);
        break;
    case TV_TRACKING_FAILURE:
        tracking = pulse(.04f, .93f, 3.68f, 5, s);
        reception = 1 - .17f * ramp(.52f, 1.74f, s) - .83f * ramp(1.6f, 4.96f, s);
        break;
    case TV_CLEAR:
        reception = 1;
        break;
    case TV_STATIC:
        break;
    default:
        break;
    }

    if (echo > 0) {
        lead = 0;
        ghostX = -10 * echo;
        ghostY = 1.8f * echo;
        reflection = .23f * echo;
    }
    return (Signal){.warp = warp,
                    .roll = roll,
                    .bars = bars,
                    .tracking = tracking,
                    .heat = heat,
                    .stretch = stretch,
                    .height = height,
                    .line = line,
                    .gain = gain,
                    .ghost_x = ghostX,
                    .ghost_y = ghostY,
                    .reflection = reflection,
                    .lead = lead,
                    .dissolve = effect == TV_GHOST_SEPARATION ? ramp(2.92f, 3.4f, s) : 0,
                    .loss = 1 - clamp(reception),
                    .coarse = coarse,
                    .contrast = effect == TV_ANTENNA ? .9f + .38f * wind + .27f * flutter : 1.f};
}

// Pixel offsets are relative to the square cover, not the TV's black margins.
static inline const uint32_t *row_at(const uint32_t *art, int y)
{
    return (unsigned)y < ART_SIDE ? art + y * STRIDE : NULL;
}

static inline int sample(const uint32_t *row, int x)
{
    if (!row || (unsigned)x >= ART_SIDE)
        return 0;
    return (row[x / 8] >> (4 * (x & 7))) & 15;
}

static int nearest(float v) { return (int)(v + (v < 0 ? -.5f : .5f)); }

static inline int clip(int value, int maximum)
{
    return value < 0 ? 0 : value > maximum ? maximum : value;
}

// Produce one row with four fractional luma bits. Keep all reads from
// potentially word-only IRAM aligned, even for a displaced ghost.
static void picture_line(uint8_t *dst, const uint32_t *art, const BlurMap *map, TvEffect effect,
                         const Signal *p, int y, int sy)
{
    const uint32_t *row = row_at(art, sy);
    if (p->reflection > 0 && p->dissolve < 1) {
        int ax = nearest(p->lead * p->ghost_x);
        int ay = nearest(p->lead * p->ghost_y);
        int bx = ax - nearest(p->ghost_x);
        int by = ay - nearest(p->ghost_y);
        const uint32_t *primary = row_at(art, y + ay);
        const uint32_t *secondary = row_at(art, y + by);
        int blend = nearest(p->reflection * 256);
        for (int x = 0; x < ART_SIDE; ++x)
            dst[x] =
                (sample(primary, x + ax) * (256 - blend) + sample(secondary, x + bx) * blend + 8) >>
                4;
        // Crossfade to the faint residual cover under the snow without
        // bringing the two displaced copies back together.
        if (p->dissolve > 0) {
            int restore = nearest(256 * p->dissolve);
            for (int x = 0; x < ART_SIDE; ++x)
                dst[x] = (dst[x] * (256 - restore) + sample(row, x) * 16 * restore) >> 8;
        }
        return;
    }
    if (effect == TV_COLLAPSE && p->height < 1 && p->loss < 1) {
        float mid = (ART_SIDE - 1) * .5f;
        int source_y = p->height < .003f ? -1 : nearest(mid + (y - mid) / p->height);
        row = row_at(art, source_y);
        int glow = nearest(240 * p->line * expf(-fabsf(y - mid) / 1.7f));
        int gain = nearest(16 + 5.6f * (1 - p->height));
        int step = nearest(65536 / p->stretch);
        int pos = (ART_SIDE << 15) - (PATTERN_WIDTH / 2) * step + step / 2;
        const uint32_t *clean = row_at(art, y);
        int restore = nearest(p->loss * 256);
        for (int x = 0; x < PATTERN_WIDTH; ++x, pos += step) {
            int flat = clip(sample(row, pos >> 16) * gain + glow, 240);
            dst[x] = (flat * (256 - restore) + sample(clean, x - ART_LEFT) * 16 * restore) >> 8;
        }
        return;
    }
    if (!row) {
        memset(dst, 0, ART_SIDE);
        return;
    }
    int gain = nearest(p->gain * 256);
    for (int i = 0; i < STRIDE; ++i) {
        uint32_t word = row[i];
        for (int k = 0; k < 8; ++k, word >>= 4)
            dst[8 * i + k] = (uint8_t)((word & 15) * 16);
    }
    if (gain < 256) {
        for (int x = 0; x < ART_SIDE; ++x)
            dst[x] = (dst[x] * gain + 114 * (256 - gain)) >> 8;
    }
    if (p->heat > 0 || effect == TV_FINE_TUNING || effect == TV_SIGNAL_DRIFT) {
        // Interpolate 4x4 block averages instead of retaining a blurred image.
        int by = y < 2 ? 0 : y - 2, lo = by / 4, hi = lo < BLUR_SIDE - 1 ? lo + 1 : lo;
        int fy = by & 3;
        int soft = nearest(p->loss * 205);
        int sharp = 256 - soft, bias = 0;
        if (p->heat > 0) {
            sharp = 256 + nearest(166 * p->heat);
            soft = nearest(243 * p->heat);
            bias = nearest(18 * p->heat);
        }
        for (int x = 0; x < ART_SIDE; ++x) {
            int bx = x < 2 ? 0 : x - 2, l = bx / 4, r = l < BLUR_SIDE - 1 ? l + 1 : l, fx = bx & 3;
            int a = map->sum[lo][l] * (4 - fy) + map->sum[hi][l] * fy;
            int b = map->sum[lo][r] * (4 - fy) + map->sum[hi][r] * fy;
            int avg = (a * (4 - fx) + b * fx) >> 4;
            dst[x] = clip(((dst[x] * sharp + avg * soft) >> 8) + bias, 240);
        }
    }
}

// Recreate adjacent fields from two row seeds. Interpolation changes the
// speed of the snow without changing the speed of the transition itself.
static void composite_line(Tuning *s, uint32_t *out, int y, int start, int width, int snow,
                           int brightness, int contrast, int coarse, int edge)
{
    uint32_t phase = s->phase[y], key = s->seed + 256u * y;
    uint32_t a = hash32(key + (phase >> 8)), b = hash32(key + (((phase >> 8) + 1) & 255));
    int w = phase & 255;
    int norm = nearest(256.f / sqrtf((float)(w * w + (256 - w) * (256 - w))) * 256);
    int left = 0;
    for (int i = 0; i < SCREEN_STRIDE; i++) {
        int offset = 8 * i - start;
        if (offset <= -8 || offset >= width) {
            out[i] = 0;
            continue;
        }
        a = next_random(a);
        b = next_random(b);
        uint32_t n0 = a, n1 = b, word = 0;
        for (int k = 0; k < 8; k++, n0 >>= 4, n1 >>= 4) {
            int x = offset + k;
            if ((unsigned)x >= (unsigned)width)
                continue;
            int fresh = ((int)(n0 & 15) * (256 - w) + (int)(n1 & 15) * w - 1920);
            fresh = (fresh * norm) >> 12;
            left = fresh + (((left - fresh) * coarse) >> 8);
            int j = i * 8 + k;
            int grain = left + (s->grain[j] * 5 >> 4);
            s->grain[j] = clip(grain + 128, 255) - 128;
            int noise_level = brightness + ((grain * contrast) >> 8);
            int level = s->picture[x] * (256 - snow) + noise_level * snow;
            word |= (uint32_t)clip((level + 2048) >> 12, 15) << (4 * k);
        }
        if (edge < 256 && (i < ART_LEFT / 8 || i >= (ART_LEFT + ART_SIDE) / 8)) {
            uint32_t faded = 0;
            for (int k = 0; k < 8; ++k, word >>= 4)
                faded |= (((word & 15) * edge + 128) >> 8) << (4 * k);
            word = faded;
        }
        out[i] = word;
    }
}

static float phase_error(float y, float time, float jitter)
{
    float k = (y + 37 * time) / 26;
    int packet = (int)floorf(k);
    return .87f * drift(y * .021f + 17 + 1.73f * time) + .33f * drift(y * .079f + 107 - time * 4) +
           .39f * noise(190 + packet) * (1.4f - 1.2f * (k - packet)) +
           .17f * drift(y * .19f + 513 + 2 * time) + .045f * jitter;
}

void tuning_draw(uint32_t *screen, const uint32_t *art, const BlurMap *map, Tuning *s, uint32_t now,
                 bool enabled)
{
    if (!enabled && art) {
        for (int y = 0; y < ART_SIDE; y++) {
            for (int i = 0; i < SCREEN_STRIDE; i++) {
                int x = i - ART_LEFT / 8;
                screen[y * SCREEN_STRIDE + i] = (unsigned)x < STRIDE ? art[y * STRIDE + x] : 0;
            }
        }
        return;
    }
    float seconds = 0;
    if (art)
        seconds = timeline(s, now);
    else
        s->active = TV_STATIC;
    float clock = (now % 1000000) * .001f + (s->seed & 1023);
    float wind = drift(881 + clock * 2.7f), flutter = drift(175 + clock * 8.8f);
    Signal p = envelope(s->active, seconds, wind, flutter);
    float pace =
        ramp(-.65f, .65f, .74f * drift(238 + clock * 1.57f) + .46f * drift(714 + clock * 3.7f));
    uint32_t elapsed = now - s->last_ms;
    s->last_ms = now;
    float dt = (elapsed > 100 ? 100 : elapsed) * .001f;
    s->travel += dt * (12 + 46 * pace);
    if (s->travel > 65536)
        s->travel -= 65536;
    float motion = s->travel + 3 * wind;
    float phase_offset = 17 * drift(clock * 3.2f + 930) + 9 * drift(clock * 6.1f + 52);
    float t = seconds * .2f;
    int coarse = nearest(59 + 100 * p.coarse);
    int contrast = nearest((384 + 110 * p.coarse) * p.contrast);
    memset(s->grain, 0, sizeof s->grain);
    s->rng = next_random(s->rng);
    for (int y = 0; y < ART_SIDE; y++) {
        float v = y / (float)ART_SIDE;
        float jitter = noise(s->rng + y);
        float pos = y + motion + 1.1f * jitter;
        float band = drift(275 + pos / 37) + .5f * drift(173 + pos / 8);
        float porch = noise(901 + (int)floorf((pos + 8 * drift(pos / 42)) / 21));
        float bar = p.bars * (.55f * band + .92f * porch + .26f * drift(721 + pos / 3));
        float err = (p.warp || p.tracking) ? phase_error(y + phase_offset, clock, jitter) : 0;
        float dx = p.warp * err, dy = 0, tear = 0;
        if (s->active == TV_FLYBACK) {
            float saw = (y + 28 * clock + 4 * drift(y * .036f + clock * 4)) / 43;
            dx = p.warp * (.52f * err + 1.12f * (saw - floorf(saw) - .5f) +
                           .74f * drift(9 * v + clock * 3) + .82f * expf(-5 * v) + .061f * jitter);
            dy = p.warp * .045f * drift(y * .07f + clock);
        }
        if (p.tracking > 0) {
            float pos_y = v + 2 * t + .006f * jitter + .018f * wind;
            float z = (pos_y - floorf(pos_y) - .5f) / (.043f + .18f * t);
            tear = p.tracking * expf(-z * z);
            float slip = noise(1300 + (int)floorf((y + motion) / 8));
            dx = tear * (17 * drift(601 + clock * 4) + 11 * slip + 7 * err + 4 * jitter);
            dy = tear * (2.1f * slip + .8f * jitter);
        }
        int sy = y + nearest(dy);
        if (s->active == TV_VERTICAL_HOLD)
            sy = (y + nearest(p.roll)) % 252;
        int width = ART_SIDE, start = ART_LEFT + nearest(dx);
        if (s->active == TV_COLLAPSE && p.height < 1 && p.loss < 1) {
            start = 0;
            width = PATTERN_WIDTH;
        }
        if (art)
            picture_line(s->picture, art, map, s->active, &p, y, sy);
        float lum = p.loss * (1.04f * band + .85f * porch + .48f * jitter) + bar * 2.42f;
        float loss = .047f + .866f * p.loss + .72f * tear + bar * .084f +
                     p.loss * (.04f * band + .036f * jitter);
        int snow = art ? nearest(256 * clamp(loss)) : 256;
        int brightness = nearest(119 + 16 * lum);
        int line_contrast = contrast;
        if (s->active == TV_VERTICAL_HOLD && sy >= ART_SIDE) {
            brightness /= 4;
            line_contrast /= 4;
        }
        float rate = 5 + 25 * clamp(pace + .13f * band);
        // Keep grain moving through the lulls without speeding up the bursts.
        rate += 2 * (1 - ramp(5, 13, rate));
        s->phase[y] += nearest(dt * rate * 256);
        composite_line(s, screen + y * SCREEN_STRIDE, y, start, width, snow, brightness,
                       line_contrast, coarse,
                       width == PATTERN_WIDTH ? nearest(256 * (1 - p.loss)) : 256);
    }
}
