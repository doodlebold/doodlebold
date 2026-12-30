/*
 * A Doodlebold filter plugin: Warble Lines, in plain C. It bends the layer's lines in random waves, as a line drawn again by
 * hand never falls quite where it did.
 *
 * Each pixel takes its colour from a place a little way off, its bend. The bend is a smooth random field: a square grid laid over
 * the canvas has a random direction at each corner, and between the corners the directions blend (value noise, a textbook method).
 * A second, finer grid adds a smaller wave, so the first isn't regular. Everything follows from a pixel's place on the canvas and
 * the settings, so the rectangles the program asks for meet without seams.
 *
 * Only + - * / on doubles and whole-number arithmetic, which give the same bits on every machine; no maths library.
 */
#include <doodlebold/format_plugin.h>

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

/* A place between pixels mixes the pixel before it and the one after, one pixel farther on. */
#define SAMPLING_REACH 1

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

/* The picture's colour `bend` away from the pixel `at`, into `out`: the four pixels round the place, by how near each is and by its
 * alpha, so a transparent pixel's colour never shows. The bend is split into whole pixels and a rest by itself, not added to the
 * pixel's place in the rectangle first: that would round differently from one rectangle to another. */
static void sample(const uint16_t* at, size_t stride, offset bend, uint16_t* out) {
    const int32_t left = whole_below(bend.across), top = whole_below(bend.down);
    const double s = bend.across - left, t = bend.down - top;
    const uint16_t* above = (const uint16_t*)((const char*)at + (ptrdiff_t)top * (ptrdiff_t)stride) + (ptrdiff_t)left * 4;
    const uint16_t* below = (const uint16_t*)((const char*)above + stride);
    /* Each pixel's share of the alpha there. */
    const double a = (1.0 - s) * (1.0 - t) * above[3], b = s * (1.0 - t) * above[7];
    const double c = (1.0 - s) * t * below[3], d = s * t * below[7];
    const double alpha = a + b + c + d;
    int k;
    out[3] = (uint16_t)(alpha + 0.5);
    for (k = 0; k < 3; ++k)
        out[k] = out[3] == 0 ? 0 : (uint16_t)((a * above[k] + b * above[k + 4] + c * below[k] + d * below[k + 4]) / alpha + 0.5);
}

static int warble_apply(const doodlebold_filter_host* host) {
    const double wave_length = host->settings[1];
    const double farthest = host->settings[0] / PERCENT * BEND_SHARE * wave_length;
    /* Variation alone picks the random shape, not host->seed, which is new each time the dialog opens: the same three values bend
     * the same way every time, so a frame can be matched later. */
    const uint32_t variation = scrambled((uint32_t)host->settings[2]);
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
            sample(in, host->stride, bends[x], out);
    }
    return DOODLEBOLD_OK;
}

static const doodlebold_setting settings[] = {
    {sizeof(doodlebold_setting), DOODLEBOLD_SETTING_SLIDER, "Amount", AMOUNT_MIN, AMOUNT_MAX, AMOUNT_START, 0, "%", NULL},
    {sizeof(doodlebold_setting), DOODLEBOLD_SETTING_SLIDER, "Wave Length", WAVE_LENGTH_MIN, WAVE_LENGTH_MAX, WAVE_LENGTH_START, 0, " px",
     NULL},
    {sizeof(doodlebold_setting), DOODLEBOLD_SETTING_SLIDER, "Variation", VARIATION_MIN, VARIATION_MAX, VARIATION_START, 0, NULL, NULL},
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
