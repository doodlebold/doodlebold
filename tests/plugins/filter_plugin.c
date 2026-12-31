/*
 * Test filter plugins, filters only, each built with one of these defined, for the filter tests:
 *   FILTERS      "copy" gives back what it gets; "settings" puts its settings' values in red, green and blue and the seed's low
 *                16 bits in alpha; "shift" (reach 1) gives each pixel its left neighbour; "fails" returns an error with a reason;
 *                "far" gives back what it gets at the farthest reach a filter may have
 *   HANG         "hang" never returns
 *   BAD_FILTERS  one good filter ("good", a copy) among filters the program must skip: a reach past the limit, too many settings,
 *                a slider with no range, a choice with no entries, a setting of no known kind, no apply(), and the id "good" again
 *   SUFFIXES     "suffixes" is a copy with a slider for each kind of text a plugin may give after a value
 *   LATER_SIZE   "copy" and "shift" in structs larger than this header's, as a later version's plugin would build them
 */
#include <doodlebold/format_plugin.h>

#include <string.h>

#define CHANNEL_MAX 65535.0

#if !defined(HANG)
static const uint16_t* in_row(const doodlebold_filter_host* host, int32_t y) {
    return (const uint16_t*)((const char*)host->pixels + (size_t)(y + host->reach) * host->stride) + (size_t)host->reach * 4;
}

static uint16_t* out_row(const doodlebold_filter_host* host, int32_t y) {
    return (uint16_t*)((char*)host->out + (size_t)y * host->out_stride);
}

static int copy_apply(const doodlebold_filter_host* host) {
    int32_t y;
    for (y = 0; y < host->height; ++y)
        memcpy(out_row(host, y), in_row(host, y), (size_t)host->width * 4 * sizeof(uint16_t));
    return DOODLEBOLD_OK;
}

#endif

#if defined(FILTERS) || defined(LATER_SIZE)
static int shift_apply(const doodlebold_filter_host* host) {
    int32_t y;
    for (y = 0; y < host->height; ++y)
        memcpy(out_row(host, y), in_row(host, y) - 4, (size_t)host->width * 4 * sizeof(uint16_t));
    return DOODLEBOLD_OK;
}
#endif

#if defined(FILTERS)
/* A value of 0 to 100 as a channel. */
static uint16_t channel_of(double percent) {
    return (uint16_t)(percent / 100.0 * CHANNEL_MAX + 0.5);
}

static int settings_apply(const doodlebold_filter_host* host) {
    int32_t x, y;
    if (host->setting_count != 3)
        return DOODLEBOLD_ERROR_UNSUPPORTED;
    for (y = 0; y < host->height; ++y) {
        uint16_t* out = out_row(host, y);
        for (x = 0; x < host->width; ++x, out += 4) {
            out[0] = channel_of(host->settings[0]);
            out[1] = (uint16_t)(host->settings[1] * CHANNEL_MAX);
            out[2] = (uint16_t)(host->settings[2] * 1000.0);
            out[3] = (uint16_t)(host->seed & 0xFFFFu);
        }
    }
    return DOODLEBOLD_OK;
}

static int fails_apply(const doodlebold_filter_host* host) {
    host->set_error(host->context, "broken on purpose");
    return DOODLEBOLD_ERROR_CORRUPT;
}

static const doodlebold_setting settings[] = {
    {sizeof(doodlebold_setting), DOODLEBOLD_SETTING_SLIDER, "Amount", 0, 100, 40, 0, "%", NULL},
    {sizeof(doodlebold_setting), DOODLEBOLD_SETTING_CHECK, "Both & more", 0, 0, 1, 0, NULL, NULL},
    {sizeof(doodlebold_setting), DOODLEBOLD_SETTING_CHOICE, "Kind", 0, 0, 1, 0, NULL, "One;Two;Three"},
};

static const doodlebold_filter filters[] = {
    {sizeof(doodlebold_filter), "copy", "Copy", NULL, 0, 0, NULL, copy_apply},
    {sizeof(doodlebold_filter), "settings", "Settings <b>shown</b>", "Shows its settings.", 0, 3, settings, settings_apply},
    {sizeof(doodlebold_filter), "shift", "Shift", NULL, 1, 0, NULL, shift_apply},
    {sizeof(doodlebold_filter), "fails", "Fails", NULL, 0, 0, NULL, fails_apply},
    {sizeof(doodlebold_filter), "far", "Far copy", NULL, DOODLEBOLD_MOST_FILTER_REACH, 0, NULL, copy_apply},
};
#define NAME "Filter test"

#elif defined(HANG)
/* Never set, and read each time round as it is volatile: the loop goes on until the helper is stopped. */
static volatile int never_set = 0;

static int hang_apply(const doodlebold_filter_host* host) {
    (void)host;
    while (!never_set) {
    }
    return DOODLEBOLD_ERROR_CORRUPT;
}

static const doodlebold_filter filters[] = {
    {sizeof(doodlebold_filter), "hang", "Hang", NULL, 0, 0, NULL, hang_apply},
};
#define NAME "Filter hang"

#elif defined(BAD_FILTERS)
static const doodlebold_setting nine[9] = {
    {sizeof(doodlebold_setting), DOODLEBOLD_SETTING_CHECK, "1", 0, 0, 0, 0, NULL, NULL},
    {sizeof(doodlebold_setting), DOODLEBOLD_SETTING_CHECK, "2", 0, 0, 0, 0, NULL, NULL},
    {sizeof(doodlebold_setting), DOODLEBOLD_SETTING_CHECK, "3", 0, 0, 0, 0, NULL, NULL},
    {sizeof(doodlebold_setting), DOODLEBOLD_SETTING_CHECK, "4", 0, 0, 0, 0, NULL, NULL},
    {sizeof(doodlebold_setting), DOODLEBOLD_SETTING_CHECK, "5", 0, 0, 0, 0, NULL, NULL},
    {sizeof(doodlebold_setting), DOODLEBOLD_SETTING_CHECK, "6", 0, 0, 0, 0, NULL, NULL},
    {sizeof(doodlebold_setting), DOODLEBOLD_SETTING_CHECK, "7", 0, 0, 0, 0, NULL, NULL},
    {sizeof(doodlebold_setting), DOODLEBOLD_SETTING_CHECK, "8", 0, 0, 0, 0, NULL, NULL},
    {sizeof(doodlebold_setting), DOODLEBOLD_SETTING_CHECK, "9", 0, 0, 0, 0, NULL, NULL},
};
static const doodlebold_setting no_range[] = {
    {sizeof(doodlebold_setting), DOODLEBOLD_SETTING_SLIDER, "Amount", 10, 5, 7, 0, NULL, NULL},
};
static const doodlebold_setting no_entries[] = {
    {sizeof(doodlebold_setting), DOODLEBOLD_SETTING_CHOICE, "Kind", 0, 0, 0, 0, NULL, ";;"},
};
static const doodlebold_setting no_kind[] = {
    {sizeof(doodlebold_setting), 7, "Odd", 0, 0, 0, 0, NULL, NULL},
};

static const doodlebold_filter filters[] = {
    {sizeof(doodlebold_filter), "good", "Good", NULL, 0, 0, NULL, copy_apply},
    {sizeof(doodlebold_filter), "far", "Far", NULL, DOODLEBOLD_MOST_FILTER_REACH + 1, 0, NULL, copy_apply},
    {sizeof(doodlebold_filter), "many", "Many", NULL, 0, 9, nine, copy_apply},
    {sizeof(doodlebold_filter), "range", "Range", NULL, 0, 1, no_range, copy_apply},
    {sizeof(doodlebold_filter), "entries", "Entries", NULL, 0, 1, no_entries, copy_apply},
    {sizeof(doodlebold_filter), "kind", "Kind", NULL, 0, 1, no_kind, copy_apply},
    {sizeof(doodlebold_filter), "apply", "No apply", NULL, 0, 0, NULL, NULL},
    {sizeof(doodlebold_filter), "good", "Good again", NULL, 0, 0, NULL, copy_apply},
};
#define NAME "Filter bad"

#elif defined(SUFFIXES)
#define SUFFIXED(label, suffix) {sizeof(doodlebold_setting), DOODLEBOLD_SETTING_SLIDER, label, 0, 100, 0, 0, suffix, NULL}
static const doodlebold_setting suffixed[] = {
    SUFFIXED("Space", " px"),
    SUFFIXED("No space", "%"),
    SUFFIXED("More spaces", "   px  wide "),
    SUFFIXED("Only spaces", " \t\r\n "),
    SUFFIXED("Tab first", "\tpx"),
    SUFFIXED("Line break first", "\npx\nwide"),
    SUFFIXED("Space and lines", " px\nwide"),
    /* 70 characters after the space, past the 64 that are shown. */
    SUFFIXED("Too long", " 1234567890123456789012345678901234567890123456789012345678901234567890"),
};

static const doodlebold_filter filters[] = {
    {sizeof(doodlebold_filter), "suffixes", "Suffixes", NULL, 0, sizeof suffixed / sizeof suffixed[0], suffixed, copy_apply},
};
#define NAME "Filter suffixes"

#elif defined(LATER_SIZE)
/* A filter as a later version of the header might have it: this one's fields, then one more. */
typedef struct later_filter {
    doodlebold_filter filter;
    double later_field;
} later_filter;

static const later_filter later[] = {
    {{sizeof(later_filter), "copy", "Copy", NULL, 0, 0, NULL, copy_apply}, 1.0},
    {{sizeof(later_filter), "shift", "Shift", NULL, 1, 0, NULL, shift_apply}, 2.0},
};
#define filters (&later[0].filter)
#define FILTER_COUNT (sizeof later / sizeof later[0])
#define NAME "Filter later"
#endif

#ifndef FILTER_COUNT
#define FILTER_COUNT (sizeof filters / sizeof filters[0])
#endif

static const doodlebold_plugin plugin = {
    sizeof(doodlebold_plugin), DOODLEBOLD_PLUGIN_API_VERSION, NAME, 0, NULL, NULL, NULL, FILTER_COUNT, filters,
};

DOODLEBOLD_PLUGIN_EXPORT const doodlebold_plugin* doodlebold_plugin_entry(uint32_t program_api_version) {
    (void)program_api_version;
    return &plugin;
}
