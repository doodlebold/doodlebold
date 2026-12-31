/*
 * A Doodlebold filter plugin: Warble Lines, in plain C. It bends the layer's lines in random waves, as a line drawn again by
 * hand never falls quite where it did.
 *
 * Each pixel takes its colour from a place a little way off, its bend. The bend is a smooth random field: a square grid laid over
 * the canvas has a random direction at each corner, and between the corners the directions blend (value noise, a textbook method).
 * A second, finer grid adds a smaller wave, so the first isn't regular. A place between pixels is mixed from those round it, which
 * softens lines, and Sharpness gives them their edges back. Everything follows from a pixel's place on the canvas and
 * the settings, so the rectangles the program asks for meet without seams.
 *
 * Only + - * / on doubles and whole-number arithmetic, which give the same bits on every machine; no maths library.
 */
#include <doodlebold/format_plugin.h>

#include <string.h>

#define CHANNEL_MAX 65535.0
#define PERCENT 100.0

/* Amount's range and start, in percent of the farthest bend (BEND_SHARE). It starts in the middle: clearly bent, still tidy. */
#define AMOUNT_MIN 0.0
#define AMOUNT_MAX 100.0
#define AMOUNT_START 50.0

/* Wave Length's range and start, in canvas pixels: from a rough edge on a thin line, through a wobble of the hand, to whole shapes
 * that lean. */
#define WAVE_LENGTH_MIN 10.0
#define WAVE_LENGTH_MAX 400.0
#define WAVE_LENGTH_START 60.0

/* Variation's range and start: which of the random shapes. A hundred are plenty for the frames of an animation. */
#define VARIATION_MIN 1.0
#define VARIATION_MAX 100.0
#define VARIATION_START 1.0

/* Sharpness's range and start, in percent. At the start a bent drawing is as crisp as it was drawn (SHARPEN_MOST). */
#define SHARPNESS_MIN 0.0
#define SHARPNESS_MAX 100.0
#define SHARPNESS_START 50.0

/* Grid cells in one wave: a wave goes one way and back, a cell for each. */
#define CELLS_PER_WAVE 2.0

/* The smaller wave: how many times finer its grid is, and its share of the bend (the larger wave has the rest). Judged by eye: with
 * none the waves look alike, and at a third the lines bend visibly less, as BEND_SHARE must then be smaller. */
#define SMALL_WAVE_FINER 2.0
#define SMALL_WAVE_SHARE 0.2

/* Where canvas corner (0, 0) lies in a cell of each grid, in cells. Along a grid's own lines the bend is slowest to change, so the
 * two grids' lines are kept apart, and off the canvas's edges. Any fractions that do so would serve. */
#define LARGE_WAVE_OFFSET 0.29
#define SMALL_WAVE_OFFSET 0.83

/*
 * The farthest bend, at Amount 100 %, as a share of the Wave Length: 2/15, so 8 px at 60 and 53 px at 400.
 *
 * It is as far as the waves can bend without the picture folding over itself, which would break lines and show parts twice. That
 * can't happen while the bend changes by less than one pixel from each pixel to the next, in any direction. Seen along any one
 * direction, a corner's part of the bend is between -1 and 1, and between two such corners it changes by at most
 * 2 * 1.5 = 3 a cell (1.5: blend()'s steepest). With both grids at their steepest in one place, that is, per pixel,
 *     3 * CELLS_PER_WAVE * (1 - SMALL_WAVE_SHARE + SMALL_WAVE_SHARE * SMALL_WAVE_FINER) * BEND_SHARE = 0.96.
 * 5/36 would make it 1; the rest keeps lines from being drawn out into smears where the waves are steepest.
 */
#define BEND_SHARE (2.0 / 15.0)

/* A place between pixels is mixed from a square of this many pixels a side round it: the two on each side, across and down. */
#define SAMPLED_SIDE 4

/* The farthest of them from the whole pixel at or before the place, in pixels. */
#define SAMPLING_REACH 2

/*
 * Sharpening takes away some of a soft mix of the pixels round a place, SHARPEN_MOST times the difference at Sharpness 100 %. It
 * grows with the square of Sharpness, so that it is 1 at 50 %. Measured on a line drawing as the share of its line pixels that are
 * neither full nor empty, against the drawing before: 1.5 times at 0 %, the same at 50 % (0.98 to 1.00, for Amounts 50 and 100 % and
 * Wave Lengths 20 and 60 px) and 0.45 to 0.49 at 100 %, where edges begin to look stepped; at twice as much they are hard pixels.
 * That is over a whole drawing: at 50 % one straight line comes out at 0.8 to 1.4, by its slant and thickness.
 */
#define SHARPEN_MOST 4.0

/* The bend from which a pixel is sharpened in full, in pixels: half a pixel is as far between pixels as a place can be. Nearer to 0
 * less was softened, and nothing at 0, where the pixel stays as it was. */
#define SHARPEN_FULL_BEND 0.5

/* How far round each pixel the filter reads, in pixels: the farthest bend of the longest wave, and the sampling. */
#define WARBLE_REACH ((int32_t)(WAVE_LENGTH_MAX * BEND_SHARE) + SAMPLING_REACH)

/* The random numbers: the finishing steps of MurmurHash3 (Austin Appleby, public domain), which turn each bit of a number into a
 * change of about half the bits of the result. Its published shifts and multipliers. */
#define SCRAMBLE_SHIFT_1 16
#define SCRAMBLE_FACTOR_1 0x85ebca6bu
#define SCRAMBLE_SHIFT_2 13
#define SCRAMBLE_FACTOR_2 0xc2b2ae35u
#define SCRAMBLE_SHIFT_3 16

/* How a corner's random number is used: two bits turn and flip the direction, the 30 above them say where in the quarter it is. */
#define TURN_BIT 1u
#define FLIP_BIT 2u
#define QUARTER_SHIFT 2
#define QUARTER_MAX 1073741823.0 /* the greatest 30-bit number */

/* A direction and length, in pixels or as a share of the farthest bend. */
typedef struct offset {
    double across, down;
} offset;

/* One of the two waves: its grid, and how far it bends. */
typedef struct wave {
    double cell;   /* a grid cell's side, in pixels */
    double origin; /* where canvas corner (0, 0) lies in its cell, in cells */
    double bend;   /* its farthest bend, in pixels */
    uint32_t seed;
} wave;

/* How much of each of the SAMPLED_SIDE pixels in a row or column goes into the mix. */
typedef struct weights {
    double crisp[SAMPLED_SIDE]; /* through the pixels themselves (a Catmull-Rom spline) */
    double soft[SAMPLED_SIDE];  /* smoothed over them (a cubic B-spline) */
} weights;

static uint32_t scrambled(uint32_t n) {
    n ^= n >> SCRAMBLE_SHIFT_1;
    n *= SCRAMBLE_FACTOR_1;
    n ^= n >> SCRAMBLE_SHIFT_2;
    n *= SCRAMBLE_FACTOR_2;
    return n ^ (n >> SCRAMBLE_SHIFT_3);
}

/* The whole number at or below v. */
static int32_t whole_below(double v) {
    const int32_t n = (int32_t)v;
    return n > v ? n - 1 : n;
}

/* From 0 to 1 as t does, level at both ends, so the bend passes a corner without a kink; steepest in the middle, at 1.5. */
static double blend(double t) {
    return t * t * (3.0 - 2.0 * t);
}

static double mixed(double a, double b, double t) {
    return a + (b - a) * t;
}

/* The random direction at a grid corner, always of length 1, so that no place on the canvas is left nearly straight for long. As t
 * goes from 0 to 1, ((1 - t^2) / (1 + t^2), 2 t / (1 + t^2)) goes round a quarter of the circle; the two bits give the other three. */
static offset corner_direction(uint32_t row_seed, int32_t column) {
    const uint32_t random = scrambled(row_seed ^ (uint32_t)column);
    const double t = (random >> QUARTER_SHIFT) / QUARTER_MAX;
    const double a = (1.0 - t * t) / (1.0 + t * t), b = 2.0 * t / (1.0 + t * t);
    offset d;
    d.across = random & TURN_BIT ? -b : a;
    d.down = random & TURN_BIT ? a : b;
    if (random & FLIP_BIT) {
        d.across = -d.across;
        d.down = -d.down;
    }
    return d;
}

/* The direction on the grid's upright line `column`, `t` of the way from one corner to the next one down. */
static offset line_direction(uint32_t row_seed, uint32_t next_row_seed, int32_t column, double t) {
    const offset above = corner_direction(row_seed, column), below = corner_direction(next_row_seed, column);
    offset d;
    d.across = mixed(above.across, below.across, t);
    d.down = mixed(above.down, below.down, t);
    return d;
}

/* Adds the wave's bend to each of the `width` pixels of canvas row y from x on. */
static void add_wave(const wave* w, int32_t x, int32_t y, int32_t width, offset* bends) {
    const double down = y / w->cell + w->origin;
    const int32_t row = whole_below(down);
    const double t = blend(down - row);
    const uint32_t row_seed = scrambled(w->seed ^ (uint32_t)row), next_row_seed = scrambled(w->seed ^ (uint32_t)(row + 1));
    int32_t column = whole_below(x / w->cell + w->origin);
    offset left = line_direction(row_seed, next_row_seed, column, t);
    offset right = line_direction(row_seed, next_row_seed, column + 1, t);
    int32_t i;
    for (i = 0; i < width; ++i) {
        const double across = (x + i) / w->cell + w->origin;
        double s;
        /* A cell is wider than a pixel, so the next pixel is at most one cell on. */
        if (across >= column + 1) {
            ++column;
            left = right;
            right = line_direction(row_seed, next_row_seed, column + 1, t);
        }
        s = blend(across - column);
        bends[i].across += w->bend * mixed(left.across, right.across, s);
        bends[i].down += w->bend * mixed(left.down, right.down, s);
    }
}

/* The weights for a place t of the way from the second of the four pixels to the third: the two splines' textbook polynomials. */
static weights weights_at(double t) {
    const double t2 = t * t, t3 = t2 * t, u = 1.0 - t;
    weights w;
    w.crisp[0] = (-t3 + 2.0 * t2 - t) / 2.0;
    w.crisp[1] = (3.0 * t3 - 5.0 * t2 + 2.0) / 2.0;
    w.crisp[2] = (-3.0 * t3 + 4.0 * t2 + t) / 2.0;
    w.crisp[3] = (t3 - t2) / 2.0;
    w.soft[0] = u * u * u / 6.0;
    w.soft[1] = (3.0 * t3 - 6.0 * t2 + 4.0) / 6.0;
    w.soft[2] = (-3.0 * t3 + 3.0 * t2 + 3.0 * t + 1.0) / 6.0;
    w.soft[3] = t3 / 6.0;
    return w;
}

/* How strongly a pixel bent this far is sharpened: `most` from SHARPEN_FULL_BEND on. */
static double sharpening(offset bend, double most) {
    const double share = (bend.across * bend.across + bend.down * bend.down) / (SHARPEN_FULL_BEND * SHARPEN_FULL_BEND);
    return share < 1.0 ? most * share : most;
}

/* Whether the SAMPLED_SIDE rows of pixels from `first` on all hold one colour. */
static int all_alike(const uint16_t* first, size_t stride) {
    uint64_t colour, differences = 0;
    int row, column;
    memcpy(&colour, first, sizeof colour);
    for (row = 0; row < SAMPLED_SIDE; ++row) {
        uint64_t pixels[SAMPLED_SIDE];
        memcpy(pixels, (const char*)first + (size_t)row * stride, sizeof pixels);
        for (column = 0; column < SAMPLED_SIDE; ++column)
            differences |= pixels[column] ^ colour;
    }
    return differences == 0;
}

static double within(double v, double least, double most) {
    return v < least ? least : v > most ? most : v;
}

/* The picture's colour `bend` away from the pixel `at`, into `out`. The bend is split into whole pixels and a rest by itself, not added
 * to the pixel's place in the rectangle first: that would round differently from one rectangle to another. */
static void sample(const uint16_t* at, size_t stride, offset bend, double most_sharpening, uint16_t* out) {
    const int32_t left = whole_below(bend.across), top = whole_below(bend.down);
    const uint16_t* first = (const uint16_t*)((const char*)at + (ptrdiff_t)(top - 1) * (ptrdiff_t)stride) + (ptrdiff_t)(left - 1) * 4;
    const double sharpen = sharpening(bend, most_sharpening);
    weights across, down;
    double mix[4] = {0.0}, least[4], most[4];
    int row, column, k;
    /* Most of a line drawing is blank, and there is nothing to mix: skipping it takes over half the time off one. */
    if (all_alike(first, stride)) {
        memcpy(out, first, 4 * sizeof *out);
        return;
    }
    across = weights_at(bend.across - left);
    down = weights_at(bend.down - top);
    for (k = 0; k < 4; ++k) {
        least[k] = CHANNEL_MAX * CHANNEL_MAX;
        most[k] = 0.0;
    }
    for (row = 0; row < SAMPLED_SIDE; ++row) {
        const uint16_t* in = (const uint16_t*)((const char*)first + (size_t)row * stride);
        for (column = 0; column < SAMPLED_SIDE; ++column, in += 4) {
            const double crisp = across.crisp[column] * down.crisp[row], soft = across.soft[column] * down.soft[row];
            const double weight = crisp + (crisp - soft) * sharpen, alpha = in[3];
            /* Red, green and blue times their alpha, so a transparent pixel's colour never shows, and alpha. */
            const double pixel[4] = {in[0] * alpha, in[1] * alpha, in[2] * alpha, alpha};
            for (k = 0; k < 4; ++k) {
                mix[k] += weight * pixel[k];
                least[k] = pixel[k] < least[k] ? pixel[k] : least[k];
                most[k] = pixel[k] > most[k] ? pixel[k] : most[k];
            }
        }
    }
    /* Kept between the least and the most of the pixels it is mixed from, so no edge gets a halo. */
    for (k = 0; k < 4; ++k)
        mix[k] = within(mix[k], least[k], most[k]);
    out[3] = (uint16_t)(mix[3] + 0.5);
    for (k = 0; k < 3; ++k)
        out[k] = out[3] == 0 ? 0 : (uint16_t)(within(mix[k] / mix[3], 0.0, CHANNEL_MAX) + 0.5);
}

static int warble_apply(const doodlebold_filter_host* host) {
    const double wave_length = host->settings[1];
    const double farthest = host->settings[0] / PERCENT * BEND_SHARE * wave_length;
    /* Variation alone picks the random shape, not host->seed, which is new each time the dialog opens: the same values bend
     * the same way every time, so a frame can be matched later. */
    const uint32_t variation = scrambled((uint32_t)host->settings[2]);
    const double sharpness = host->settings[3] / PERCENT;
    const double most_sharpening = SHARPEN_MOST * sharpness * sharpness;
    wave large, small;
    int32_t x, y;
    large.cell = wave_length / CELLS_PER_WAVE;
    large.origin = LARGE_WAVE_OFFSET;
    large.bend = farthest * (1.0 - SMALL_WAVE_SHARE);
    large.seed = variation;
    small.cell = large.cell / SMALL_WAVE_FINER;
    small.origin = SMALL_WAVE_OFFSET;
    small.bend = farthest * SMALL_WAVE_SHARE;
    small.seed = scrambled(~variation); /* any other number of its own */
    for (y = 0; y < host->height; ++y) {
        /* The rectangle's first pixel is `reach` pixels in from the corner of `pixels`. */
        const uint16_t* row = (const uint16_t*)((const char*)host->pixels + (size_t)(y + host->reach) * host->stride);
        const uint16_t* in = row + (size_t)host->reach * 4;
        uint16_t* out = (uint16_t*)((char*)host->out + (size_t)y * host->out_stride);
        offset bends[DOODLEBOLD_MOST_FILTER_SIDE] = {{0.0, 0.0}};
        add_wave(&large, host->x, host->y + y, host->width, bends);
        add_wave(&small, host->x, host->y + y, host->width, bends);
        for (x = 0; x < host->width; ++x, in += 4, out += 4)
            sample(in, host->stride, bends[x], most_sharpening, out);
    }
    return DOODLEBOLD_OK;
}

static const doodlebold_setting settings[] = {
    {sizeof(doodlebold_setting), DOODLEBOLD_SETTING_SLIDER, "Amount", AMOUNT_MIN, AMOUNT_MAX, AMOUNT_START, 0, "%", NULL},
    {sizeof(doodlebold_setting), DOODLEBOLD_SETTING_SLIDER, "Wave Length", WAVE_LENGTH_MIN, WAVE_LENGTH_MAX, WAVE_LENGTH_START, 0, " px",
     NULL},
    {sizeof(doodlebold_setting), DOODLEBOLD_SETTING_SLIDER, "Variation", VARIATION_MIN, VARIATION_MAX, VARIATION_START, 0, NULL, NULL},
    {sizeof(doodlebold_setting), DOODLEBOLD_SETTING_SLIDER, "Sharpness", SHARPNESS_MIN, SHARPNESS_MAX, SHARPNESS_START, 0, "%", NULL},
};

static const doodlebold_filter filters[] = {
    {sizeof(doodlebold_filter), "warble-lines", "Warble Lines", "Bends the layer's lines in random waves.", WARBLE_REACH,
     sizeof settings / sizeof settings[0], settings, warble_apply},
};

static const doodlebold_plugin plugin = {
    sizeof(doodlebold_plugin),
    DOODLEBOLD_PLUGIN_API_VERSION,
    "Warble",
    0,
    NULL,
    "Adds Warble Lines to Effects: a layer's lines bent in random waves.",
    "https://github.com/doodlebold/doodlebold/tree/main/plugins/examples/warble",
    sizeof filters / sizeof filters[0],
    filters,
};

DOODLEBOLD_PLUGIN_EXPORT const doodlebold_plugin* doodlebold_plugin_entry(uint32_t program_api_version) {
    (void)program_api_version;
    return &plugin;
}
