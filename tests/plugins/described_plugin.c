/*
 * Test plugins for the description a plugin gives of itself, one per build, chosen by a define:
 *   DESCRIBED     a description with markup in it and an https source address
 *   PLAIN_SOURCE  a source address that isn't https
 *   OLD_SIZE      built before the description fields: its struct_size stops short of them, so what they hold is never read
 *   DESCRIBED_ONLY  built before the filter fields: its struct_size stops short of them, so what they hold is never read
 */
#include <doodlebold/format_plugin.h>

#include <stddef.h>

static int read_nothing(const doodlebold_read_host* host) {
    (void)host;
    return DOODLEBOLD_ERROR_UNSUPPORTED;
}

static const doodlebold_format formats[] = {
    {sizeof(doodlebold_format), "described", "Described test", "describedtest", 0, NULL, read_nothing, NULL},
};

#if defined(OLD_SIZE)
#define SIZE offsetof(doodlebold_plugin, description)
#define DESCRIPTION "Past the struct's end: never read."
#define SOURCE "https://example.com/never-read"
#elif defined(PLAIN_SOURCE)
#define SIZE sizeof(doodlebold_plugin)
#define DESCRIPTION "Plain."
#define SOURCE "javascript:alert(1)"
#else
#define SIZE sizeof(doodlebold_plugin)
#define DESCRIPTION "Reads <b>nothing</b> & says so."
#define SOURCE "https://example.com/described?a=1&b=2"
#endif

#if defined(DESCRIBED_ONLY)
#undef SIZE
#define SIZE offsetof(doodlebold_plugin, filter_count)
/* Past the struct's end: never read. Read as filters, the formats would be nonsense. */
#define FILTER_COUNT 5
#define FILTERS ((const doodlebold_filter*)(const void*)formats)
#else
#define FILTER_COUNT 0
#define FILTERS NULL
#endif

static const doodlebold_plugin plugin = {
    SIZE, DOODLEBOLD_PLUGIN_API_VERSION, "Described & test", 1, formats, DESCRIPTION, SOURCE, FILTER_COUNT, FILTERS,
};

DOODLEBOLD_PLUGIN_EXPORT const doodlebold_plugin* doodlebold_plugin_entry(uint32_t program_api_version) {
    (void)program_api_version;
    return &plugin;
}
