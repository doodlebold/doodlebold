/*
 * An example Doodlebold filter plugin: Sepia Tone, in plain C. It gives no file formats, only a filter in Effects.
 *
 * Each pixel's colour goes through the usual sepia mix of its red, green and blue (the weights below, widely published), and
 * Amount blends from the pixel as it was (0 %) to the full tone (100 %). It reads no neighbours: its reach is 0.
 */
#include <doodlebold/format_plugin.h>

#define CHANNEL_MAX 65535.0
#define PERCENT 100.0

/* The sepia mix: each output channel's weights for red, green and blue. */
static const double sepia[3][3] = {
    {0.393, 0.769, 0.189},
    {0.349, 0.686, 0.168},
    {0.272, 0.534, 0.131},
};

/* Amount's range and start, in percent. */
#define AMOUNT_MIN 0.0
#define AMOUNT_MAX 100.0
#define AMOUNT_START 100.0

static uint16_t clamped(double v) {
    if (v <= 0.0)
        return 0;
    if (v >= CHANNEL_MAX)
        return (uint16_t)CHANNEL_MAX;
    return (uint16_t)(v + 0.5);
}

static int sepia_apply(const doodlebold_filter_host* host) {
    const double amount = host->settings[0] / PERCENT;
    int32_t x, y;
    int c, k;
    for (y = 0; y < host->height; ++y) {
        /* With no reach, the rectangle's pixels start at the corner of `pixels`. */
        const uint16_t* in = (const uint16_t*)((const char*)host->pixels + (size_t)y * host->stride);
        uint16_t* out = (uint16_t*)((char*)host->out + (size_t)y * host->out_stride);
        for (x = 0; x < host->width; ++x, in += 4, out += 4) {
            for (c = 0; c < 3; ++c) {
                double toned = 0.0;
                for (k = 0; k < 3; ++k)
                    toned += sepia[c][k] * in[k];
                out[c] = clamped(in[c] + (toned - in[c]) * amount);
            }
            out[3] = in[3];
        }
    }
    return DOODLEBOLD_OK;
}

static const doodlebold_setting settings[] = {
    {sizeof(doodlebold_setting), DOODLEBOLD_SETTING_SLIDER, "Amount", AMOUNT_MIN, AMOUNT_MAX, AMOUNT_START, 0, "%", NULL},
};

static const doodlebold_filter filters[] = {
    {sizeof(doodlebold_filter), "sepia", "Sepia Tone", "Gives the layer the brown of an old photograph.", 0,
     sizeof settings / sizeof settings[0], settings, sepia_apply},
};

static const doodlebold_plugin plugin = {
    sizeof(doodlebold_plugin),
    DOODLEBOLD_PLUGIN_API_VERSION,
    "Sepia",
    0,
    NULL,
    "Adds Sepia Tone to Effects. The example filter plugin.",
    "https://github.com/doodlebold/doodlebold/tree/main/plugins/examples/sepia",
    sizeof filters / sizeof filters[0],
    filters,
};

DOODLEBOLD_PLUGIN_EXPORT const doodlebold_plugin* doodlebold_plugin_entry(uint32_t program_api_version) {
    (void)program_api_version;
    return &plugin;
}
