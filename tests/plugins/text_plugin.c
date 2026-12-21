/*
 * A test plugin for text layers through the helper. Any ".textlayers" file opens as the same document. It holds:
 * - a folder "Words";
 * - in it, a text layer "Title" with a mask, carrying three styled runs (several fonts, one not installed; a fractional size; a
 *   line break and an emoji) and an empty run, which should be skipped;
 * - at the top level, an unnamed, hidden, empty, vertical text layer;
 * - at the top level, "Limits": the most runs and the most text, in two styles taking turns, so no runs join;
 * - built with HEIGHT_SIZES, at the top level, "Height": two lines in the system's font whose size, HEIGHT_PX, is the font's whole
 *   height (size_is_height). Built without it, against the header as it was before that field (plugins/header-before-size), the
 *   runs are as that header made them, and shorter.
 * Before adding them it tries each bad text in turn and notes "refused: <what>" or "added: <what>", so a test sees that every one
 * is refused, whichever end refuses it. tests/unit/test_plugin_text_layers.cpp expects exactly this document.
 */
#include <doodlebold/format_plugin.h>

#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int takes_text(const doodlebold_read_host* host) {
    return host->struct_size >= offsetof(doodlebold_read_host, add_text_layer) + sizeof host->add_text_layer &&
           host->add_text_layer != NULL;
}

static doodlebold_layer layer_of(int32_t kind, int32_t parent, const char* name) {
    doodlebold_layer l;
    memset(&l, 0, sizeof l);
    l.struct_size = sizeof l;
    l.kind = kind;
    l.parent = parent;
    l.name = name;
    l.opacity = 100;
    l.visible = 1;
    return l;
}

static doodlebold_text_run run_of(const char* text, const char* font, double size_px, uint8_t red, uint8_t green, uint8_t blue) {
    doodlebold_text_run r;
    memset(&r, 0, sizeof r);
    r.struct_size = sizeof r;
    r.text = text;
    r.font = font;
    r.size_px = size_px;
    r.colour[0] = red, r.colour[1] = green, r.colour[2] = blue;
    return r;
}

static doodlebold_text text_of(const doodlebold_text_run* runs, uint32_t count) {
    doodlebold_text t;
    memset(&t, 0, sizeof t);
    t.struct_size = sizeof t;
    t.run_count = count;
    t.runs = runs;
    return t;
}

static void note_result(const doodlebold_read_host* host, int32_t added, const char* what) {
    char line[128];
    snprintf(line, sizeof line, "%s%s", added < 0 ? "refused: " : "added: ", what);
    host->note(host->context, line);
}

/* A text of one run of `text`, at size `size_px`, from (`x`, 0). */
static void try_one_run(const doodlebold_read_host* host, const char* what, const char* text, const char* font, double size_px, double x) {
    const doodlebold_layer l = layer_of(DOODLEBOLD_LAYER_TEXT, -1, what);
    const doodlebold_text_run r = run_of(text, font, size_px, 0, 0, 0);
    doodlebold_text t = text_of(&r, 1);
    t.origin_x = x;
    note_result(host, host->add_text_layer(host->context, &l, &t), what);
}

static void try_bad_texts(const doodlebold_read_host* host) {
    const doodlebold_layer pixels = layer_of(DOODLEBOLD_LAYER_PIXELS, -1, "pixels kind");
    const doodlebold_layer text_kind = layer_of(DOODLEBOLD_LAYER_TEXT, -1, "text kind");
    const doodlebold_text_run a = run_of("a", NULL, 10.0, 0, 0, 0);
    doodlebold_text one = text_of(&a, 1);
    const size_t too_many = DOODLEBOLD_MOST_TEXT_RUNS + 1u;
    doodlebold_text_run* runs = (doodlebold_text_run*)malloc(too_many * sizeof *runs);
    char* long_text = (char*)malloc(DOODLEBOLD_MOST_TEXT_BYTES + 2u);
    char* long_font = (char*)malloc(DOODLEBOLD_MOST_FONT_BYTES + 2u);
    doodlebold_text_run short_run = a;
    size_t i;
    if (!runs || !long_text || !long_font) {
        free(runs), free(long_text), free(long_font);
        return;
    }
    note_result(host, host->add_layer(host->context, &text_kind), "text through add_layer");
    note_result(host, host->add_text_layer(host->context, &pixels, &one), "pixels through add_text_layer");
    for (i = 0; i < too_many; ++i)
        runs[i] = a;
    {
        const doodlebold_text many = text_of(runs, (uint32_t)too_many);
        note_result(host, host->add_text_layer(host->context, &text_kind, &many), "too many runs");
    }
    memset(long_text, 'a', DOODLEBOLD_MOST_TEXT_BYTES + 1u);
    long_text[DOODLEBOLD_MOST_TEXT_BYTES + 1u] = 0;
    try_one_run(host, "too much text", long_text, NULL, 10.0, 0.0);
    memset(long_font, 'f', DOODLEBOLD_MOST_FONT_BYTES + 1u);
    long_font[DOODLEBOLD_MOST_FONT_BYTES + 1u] = 0;
    try_one_run(host, "too long a font", "a", long_font, 10.0, 0.0);
    try_one_run(host, "a lone continuation byte", "a\x80z", NULL, 10.0, 0.0);
    try_one_run(host, "a cut-off character", "a\xE2\x82", NULL, 10.0, 0.0);
    try_one_run(host, "a font not UTF-8", "a", "\xFF", 10.0, 0.0);
    try_one_run(host, "a NaN size", "a", NULL, nan(""), 0.0);
    try_one_run(host, "a negative size", "a", NULL, -5.0, 0.0);
    try_one_run(host, "a zero size", "a", NULL, 0.0, 0.0);
    try_one_run(host, "too large a size", "a", NULL, DOODLEBOLD_MOST_TEXT_SIZE * 2.0, 0.0);
    try_one_run(host, "an infinite origin", "a", NULL, 10.0, HUGE_VAL);
    try_one_run(host, "too far an origin", "a", NULL, 10.0, DOODLEBOLD_MOST_TEXT_ORIGIN * 2.0);
    short_run.struct_size = (uint32_t)offsetof(doodlebold_text_run, colour);
    {
        const doodlebold_text short_runs = text_of(&short_run, 1);
        note_result(host, host->add_text_layer(host->context, &text_kind, &short_runs), "a short run");
    }
    one.struct_size = (uint32_t)offsetof(doodlebold_text, runs);
    note_result(host, host->add_text_layer(host->context, &text_kind, &one), "a short text");
    free(runs), free(long_text), free(long_font);
}

/* "Limits": DOODLEBOLD_MOST_TEXT_RUNS runs of the longest font, together DOODLEBOLD_MOST_TEXT_BYTES of 'x', bold every other run. */
static int32_t add_limits(const doodlebold_read_host* host) {
    const size_t run_bytes = DOODLEBOLD_MOST_TEXT_BYTES / DOODLEBOLD_MOST_TEXT_RUNS;
    doodlebold_text_run* runs = (doodlebold_text_run*)malloc(DOODLEBOLD_MOST_TEXT_RUNS * sizeof *runs);
    char* text = (char*)malloc(run_bytes + 1u);
    char* font = (char*)malloc(DOODLEBOLD_MOST_FONT_BYTES + 1u);
    const doodlebold_layer limits = layer_of(DOODLEBOLD_LAYER_TEXT, -1, "Limits");
    int32_t added = -1;
    size_t i;
    if (runs && text && font) {
        doodlebold_text t;
        memset(text, 'x', run_bytes);
        text[run_bytes] = 0;
        memset(font, 'f', DOODLEBOLD_MOST_FONT_BYTES);
        font[DOODLEBOLD_MOST_FONT_BYTES] = 0;
        for (i = 0; i < DOODLEBOLD_MOST_TEXT_RUNS; ++i) {
            runs[i] = run_of(text, font, 20.0, 0, 0, 0);
            runs[i].bold = (int32_t)(i % 2);
        }
        t = text_of(runs, DOODLEBOLD_MOST_TEXT_RUNS);
        added = host->add_text_layer(host->context, &limits, &t);
    }
    free(runs), free(text), free(font);
    return added;
}

#ifdef HEIGHT_SIZES
/* "Height"'s size: SAI2's Text tool's first size, its whole height in px. */
#define HEIGHT_PX 20.0
#endif

/* The mask of "Title": 4 x 3 at (10, 20), each value its index times 4000. */
#define MASK_WIDTH 4
#define MASK_HEIGHT 3
#define MASK_STEP 4000u

static int read_text_layers(const doodlebold_read_host* host) {
    static const uint8_t white[4] = {255, 255, 255, 255};
    uint16_t mask[MASK_WIDTH * MASK_HEIGHT];
    unsigned i;
    int32_t folder;
    if (!takes_text(host)) {
        host->set_error(host->context, "no text layers");
        return DOODLEBOLD_ERROR_UNSUPPORTED;
    }
    if (!host->set_canvas(host->context, 200, 100, 0.0, white))
        return DOODLEBOLD_ERROR_TOO_LARGE;
    try_bad_texts(host);
    {
        const doodlebold_layer words = layer_of(DOODLEBOLD_LAYER_FOLDER, -1, "Words");
        folder = host->add_layer(host->context, &words);
    }
    for (i = 0; i < MASK_WIDTH * MASK_HEIGHT; ++i)
        mask[i] = (uint16_t)(i * MASK_STEP);
    {
        doodlebold_layer title = layer_of(DOODLEBOLD_LAYER_TEXT, folder, "Title");
        doodlebold_text_run runs[4];
        doodlebold_text t;
        runs[0] = run_of("H\xC3\xA9llo ", "", 24.0, 255, 0, 0);
        runs[0].bold = 1;
        runs[1] = run_of("w\xC3\xB6rld\n", "DejaVu Sans", 37.5, 0, 128, 0);
        runs[1].italic = 1;
        runs[2] = run_of("", NULL, 99.0, 1, 2, 3);
        runs[3] = run_of("\xE4\xB8\xAD\xE6\x96\x87 \xF0\x9F\x98\x80", "Cascadia Code", 12.0, 0, 0, 255);
        t = text_of(runs, 4);
        t.origin_x = 12.5, t.origin_y = 40.25;
        t.fit_to_pixel_grid = 1;
        title.blend_mode = "multiply";
        title.opacity = 80;
        title.clipping = 1;
        title.has_mask = 1;
        title.mask_enabled = 1;
        title.mask_x = 10, title.mask_y = 20, title.mask_width = MASK_WIDTH, title.mask_height = MASK_HEIGHT;
        title.mask_outside = 65535;
        title.mask = mask;
        title.mask_stride = MASK_WIDTH * sizeof(uint16_t);
        if (host->add_text_layer(host->context, &title, &t) < 0)
            return DOODLEBOLD_ERROR_CORRUPT;
    }
    {
        doodlebold_layer empty = layer_of(DOODLEBOLD_LAYER_TEXT, -1, NULL);
        doodlebold_text t = text_of(NULL, 0);
        empty.visible = 0;
        t.vertical = 1;
        t.origin_x = 150.0;
        if (host->add_text_layer(host->context, &empty, &t) < 0)
            return DOODLEBOLD_ERROR_CORRUPT;
    }
    if (add_limits(host) < 0)
        return DOODLEBOLD_ERROR_CORRUPT;
#ifdef HEIGHT_SIZES
    {
        const doodlebold_layer height = layer_of(DOODLEBOLD_LAYER_TEXT, -1, "Height");
        doodlebold_text_run run = run_of("one\ntwo", NULL, HEIGHT_PX, 0, 0, 0);
        doodlebold_text t;
        run.size_is_height = 1;
        t = text_of(&run, 1);
        if (host->add_text_layer(host->context, &height, &t) < 0)
            return DOODLEBOLD_ERROR_CORRUPT;
    }
#endif
    return DOODLEBOLD_OK;
}

static const doodlebold_format formats[] = {
    {sizeof(doodlebold_format), "textlayers", "Text layers (test)", "textlayers", DOODLEBOLD_FORMAT_LAYERS, NULL, read_text_layers, NULL},
};

static const doodlebold_plugin plugin = {
    sizeof(doodlebold_plugin), DOODLEBOLD_PLUGIN_API_VERSION, "Text layers", 1, formats, NULL, NULL, 0, NULL};

DOODLEBOLD_PLUGIN_EXPORT const doodlebold_plugin* doodlebold_plugin_entry(uint32_t program_api_version) {
    (void)program_api_version;
    return &plugin;
}
