/*
 * Doodlebold plugins, interface version 1.
 *
 * A plugin is a shared library (.so, .dll or .dylib) that adds file formats to Doodlebold's Open and Save, filters to its
 * Effects menu, or both, and may say what it is and where its source is (doodlebold_plugin's description and source_url), for
 * Options > Plugins. It exports one C function, doodlebold_plugin_entry(), and everything that crosses between the plugin and
 * the program is a plain C struct or a C function pointer: no Qt and no C++, so a plugin can be built with any C compiler.
 * plugins/examples/farbfeld/ (a format) and plugins/examples/sepia/ (a filter) are complete examples.
 *
 * The rules:
 * - Text is UTF-8 and ends with a 0 byte.
 * - Pixels are RGBA, 16 bits per channel in the machine's own byte order, 0 to 65535, with straight (not premultiplied) alpha.
 *   Rows run top to bottom; `stride` is the number of bytes from the start of one row to the start of the next.
 * - Masks are 16-bit coverage values, one per pixel: 0 hides the layer there, 65535 shows it.
 * - Layers are given bottom to top, and a layer's parent folder is given before the layers inside it.
 * - The program may call read(), write() and apply() from any thread, and from several threads at once, so they must not keep
 *   state between calls.
 * - Every struct starts with its own size, `struct_size`, so that a later version can add fields at the end. Whoever fills
 *   a struct sets it to sizeof() the struct as they compiled it. In the arrays of filters, of settings and of text runs the
 *   program steps from one element to the next by the first element's struct_size, so every element of an array has the same.
 * - A plugin runs in a process of its own, never inside Doodlebold, and only once the user has allowed that very file. It
 *   gets a file's bytes in read() and gives everything back through these functions. It may not open files, use the network,
 *   or start programs or threads: Windows refuses (an AppContainer), and on Linux the process ends at the attempt (seccomp).
 *   What it prints is discarded. It is loaded from a copy of itself, so it must be one self-contained file: link what it
 *   needs statically.
 */
#ifndef DOODLEBOLD_FORMAT_PLUGIN_H
#define DOODLEBOLD_FORMAT_PLUGIN_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The interface version this header describes. A later version that can't keep working with plugins built for this one gets
 * a new number, and the program says which versions it loads. */
#define DOODLEBOLD_PLUGIN_API_VERSION 1u

#if defined(_WIN32)
#define DOODLEBOLD_PLUGIN_EXPORT __declspec(dllexport)
#else
#define DOODLEBOLD_PLUGIN_EXPORT __attribute__((visibility("default")))
#endif

/* What read() and write() return. */
enum {
    DOODLEBOLD_OK = 0,
    DOODLEBOLD_ERROR_NOT_THIS_FORMAT = 1, /* the bytes are not a file of this format */
    DOODLEBOLD_ERROR_TRUNCATED = 2,       /* the file ends too soon */
    DOODLEBOLD_ERROR_CORRUPT = 3,         /* a size, count or value in the file is wrong */
    DOODLEBOLD_ERROR_UNSUPPORTED = 4,     /* a valid file using something this plugin can't read */
    DOODLEBOLD_ERROR_TOO_LARGE = 5,       /* too big to open, or the program refused a size */
    DOODLEBOLD_ERROR_WRITE_FAILED = 6,    /* the program couldn't take the bytes, or couldn't give the pixels */
    DOODLEBOLD_ERROR_OUT_OF_MEMORY = 7
};

/* doodlebold_layer.kind */
enum {
    DOODLEBOLD_LAYER_PIXELS = 0,
    DOODLEBOLD_LAYER_FOLDER = 1,
    DOODLEBOLD_LAYER_TEXT = 2   /* reading only, and only through add_text_layer(); add_layer() refuses it */
};

/* doodlebold_format.flags: what the format keeps, so the program can warn before a save that loses something. */
enum {
    DOODLEBOLD_FORMAT_LAYERS = 1u << 0,   /* keeps layers, not only the flattened picture */
    DOODLEBOLD_FORMAT_ALPHA = 1u << 1,    /* keeps transparency */
    DOODLEBOLD_FORMAT_LOSSLESS = 1u << 2  /* keeps everything listed in doodlebold_layer, at 16 bits */
};

/* One layer or folder. */
typedef struct doodlebold_layer {
    uint32_t struct_size;
    int32_t kind;           /* DOODLEBOLD_LAYER_PIXELS, DOODLEBOLD_LAYER_FOLDER, or for add_text_layer() DOODLEBOLD_LAYER_TEXT */
    int32_t parent;         /* the folder it is in: the number add_layer() gave that folder, or the folder's index in
                               doodlebold_write_host.layers; -1 for the top level */
    const char* name;       /* NULL or "": the program names it */
    const char* blend_mode; /* a key from src/core/layers/BlendMode.cpp, such as "normal" or "multiply"; NULL: "normal" */
    int32_t opacity;        /* 0 to 100 */
    int32_t visible;        /* 0 or 1 */
    int32_t clipping;       /* 1: clipped to the layer below */

    /* The pixels, a rectangle on the canvas; it may reach past the canvas, and what lies outside is cut off. A folder has
     * none: width and height 0. Nor does a text layer: its pixels are drawn from its text, and these fields aren't read. */
    int32_t x, y, width, height;
    const uint16_t* pixels; /* reading: width * height pixels; writing: NULL, fetch them with get_pixels() */
    size_t stride;

    /* The layer mask, if there is one. */
    int32_t has_mask;
    int32_t mask_enabled;          /* 0: the mask is kept but switched off */
    int32_t mask_x, mask_y, mask_width, mask_height;
    uint16_t mask_outside;         /* the coverage everywhere outside the mask's rectangle */
    const uint16_t* mask;          /* reading: mask_width * mask_height values; writing: NULL, fetch with get_mask() */
    size_t mask_stride;
} doodlebold_layer;

/* The most a text layer may hold, for add_text_layer(); text past one is refused. The text limits are generous because the
 * programs whose files plugins read may show no limit of their own (SAI2 shows none), and a real file must never be refused:
 * - Text bytes: all of a layer's runs together, in UTF-8. 4 MiB holds a million characters even if each takes four bytes (an
 *   emoji): several novels, far past the hundreds of thousands of characters a picture's text could reach.
 * - Runs: a style change per run. 65,536 lets every 64 bytes of the most text change style, far more than any lettering does.
 * - Font bytes: a family name's, longer than any installed.
 * - Size: the largest text size in pixels a .doodle file holds.
 * - Origin: the farthest a text's origin may be from the canvas's top-left corner either way, in pixels: four times the largest
 *   canvas side. */
#define DOODLEBOLD_MOST_TEXT_RUNS 65536u
#define DOODLEBOLD_MOST_TEXT_BYTES 4194304u
#define DOODLEBOLD_MOST_FONT_BYTES 256u
#define DOODLEBOLD_MOST_TEXT_SIZE 10000.0
#define DOODLEBOLD_MOST_TEXT_ORIGIN 65536.0

/* A stretch of a text layer's text in one style. */
typedef struct doodlebold_text_run {
    uint32_t struct_size;
    const char* text;      /* UTF-8, valid; may hold '\n', which starts a new line (no other wrapping); "" is skipped */
    const char* font;      /* the font family, such as "Cascadia Code"; NULL or "": the system's own. One that isn't installed
                              falls back as in Doodlebold's own text layers. */
    double size_px;        /* the font's size in canvas pixels, its em (or its whole height: size_is_height): more than 0, at
                              most DOODLEBOLD_MOST_TEXT_SIZE */
    int32_t bold;          /* 0 or 1 */
    int32_t italic;        /* 0 or 1 */
    uint8_t colour[3];     /* RGB 0 to 255; text is opaque, so fade it with the layer's opacity */

    /* Added later in version 1: a run built before it has a struct_size that stops short of it, and counts as 0; a program built
     * before it reads size_px as the em.
     * 1: size_px is the font's whole height, its ascent and descent together, as some programs give a text's size. Doodlebold
     * turns it into the em with the metrics of the font it draws with, which a plugin can't read, and keeps that as the layer's
     * size, so the layer is like any other afterwards. Its lines then lie size_px apart, or a pixel or two closer where the font
     * is drawn only at whole-pixel sizes.
     * 0: size_px is the em.
     * It is 64 bits wide so that it starts past the end of a run as plugins built before it compiled one: a 32-bit field would sit
     * in that run's padding, where they may have left anything, and its struct_size couldn't tell. */
    int64_t size_is_height;
} doodlebold_text_run;

/* A text layer's text, as Doodlebold keeps it: styled runs from an origin, drawn without wrapping. Runs one after another of
 * the same style become one. */
typedef struct doodlebold_text {
    uint32_t struct_size;
    double origin_x, origin_y;  /* canvas pixels: the top-left of the first line (vertical: the top-right of the first column);
                                   within DOODLEBOLD_MOST_TEXT_ORIGIN of 0 */
    int32_t vertical;           /* 1: lines are columns, from right to left */
    int32_t fit_to_pixel_grid;  /* 1: glyph outlines are fitted to whole pixels */
    uint32_t run_count;         /* 0 to DOODLEBOLD_MOST_TEXT_RUNS; 0: an empty text layer */
    const doodlebold_text_run* runs;
} doodlebold_text;

/* What the program gives read(). Every function takes `context` as its first argument. */
typedef struct doodlebold_read_host {
    uint32_t struct_size;
    void* context;
    const uint8_t* data; /* the whole file */
    size_t size;

    /* Call first, once. `background` is RGBA 0 to 255; alpha 0 means a transparent canvas. ppi: pixels per inch, 1 to 100000;
     * 0 (or any other value) for the program's default. Returns 0 if the size is refused (too large or not positive): return DOODLEBOLD_ERROR_TOO_LARGE. */
    int (*set_canvas)(void* context, int32_t width, int32_t height, double ppi, const uint8_t background[4]);
    /* Adds a layer on top of the others in its folder, copying everything, so `layer` and its pixels can be freed after.
     * Returns the layer's number (0, 1, 2 …), used as `parent` by layers inside a folder, or -1 if refused (a bad parent,
     * folders too deep, a size refused): return DOODLEBOLD_ERROR_CORRUPT. */
    int32_t (*add_layer)(void* context, const doodlebold_layer* layer);
    /* Something the reader skipped or changed, shown to the user once the file is open. */
    void (*note)(void* context, const char* text);
    /* What exactly went wrong, shown with the error read() returns. */
    void (*set_error)(void* context, const char* text);

    /* Added later in version 1: a program built before it gives a struct_size that stops short of it, and takes no text
     * layers. Use it only when
     *     host->struct_size >= offsetof(doodlebold_read_host, add_text_layer) + sizeof host->add_text_layer
     *     && host->add_text_layer != NULL
     * and otherwise add the layer some other way, such as empty pixels with a note.
     * Adds an editable text layer as add_layer() adds a layer, copying everything: `layer->kind` is DOODLEBOLD_LAYER_TEXT; its
     * name (NULL or "": the program names it), parent, blend mode, opacity, visibility, clipping and mask are read as any
     * layer's, and its pixels are drawn from `text`. Returns the layer's number, or -1 if refused: a bad parent or kind, text
     * past the limits above or not UTF-8, a size or origin that isn't a finite number within them, or text that would draw
     * over a larger area than the largest canvas. A text layer is only read: write() is given it as DOODLEBOLD_LAYER_PIXELS,
     * its drawn pixels. */
    int32_t (*add_text_layer)(void* context, const doodlebold_layer* layer, const doodlebold_text* text);
} doodlebold_read_host;

/* What the program gives write(). Every function takes `context` as its first argument. */
typedef struct doodlebold_write_host {
    uint32_t struct_size;
    void* context;
    int32_t width, height;
    double ppi;
    uint8_t background[4];           /* RGBA; alpha 0: a transparent canvas */
    uint32_t layer_count;
    const doodlebold_layer* layers;  /* bottom to top, each folder before the layers inside it; a text layer comes as
                                        DOODLEBOLD_LAYER_PIXELS, its drawn pixels, never as DOODLEBOLD_LAYER_TEXT */

    /* Fill `out` with a layer's pixels (its width * height) or its mask (mask_width * mask_height). Return 1, or 0 on failure. */
    int (*get_pixels)(void* context, uint32_t layer, uint16_t* out, size_t stride);
    int (*get_mask)(void* context, uint32_t layer, uint16_t* out, size_t stride);
    /* The whole canvas as one picture (width * height): over transparency when the canvas is transparent, otherwise over the
     * background colour, as the canvas shows it. For formats with one picture. */
    int (*get_composite)(void* context, uint16_t* out, size_t stride);
    /* Append bytes to the file. Returns 1, or 0 on failure: return DOODLEBOLD_ERROR_WRITE_FAILED. */
    int (*write)(void* context, const void* bytes, size_t size);
    void (*set_error)(void* context, const char* text);
} doodlebold_write_host;

/* One file format. */
typedef struct doodlebold_format {
    uint32_t struct_size;
    const char* id;          /* unique and never changing, such as "farbfeld" */
    const char* name;        /* for the file dialogs, such as "Farbfeld image" */
    const char* extensions;  /* lower case without dots, separated by ';', the first the default: "ff" */
    uint32_t flags;          /* DOODLEBOLD_FORMAT_* */
    /* The first bytes of a file (up to 4096): 1 if they are this format, for files with a missing or wrong extension. May be
     * NULL. */
    int (*recognizes)(const uint8_t* data, size_t size);
    int (*read)(const doodlebold_read_host* host);    /* NULL: can't open */
    int (*write)(const doodlebold_write_host* host);  /* NULL: can't save */
} doodlebold_format;

/* The most settings a filter may have, the farthest it may read round a pixel (in pixels), the most choices one setting may
 * offer, and the largest rectangle apply() is given to fill (in pixels a side). A filter past a limit is skipped. */
#define DOODLEBOLD_MOST_FILTER_SETTINGS 8u
#define DOODLEBOLD_MOST_FILTER_REACH 256
#define DOODLEBOLD_MOST_SETTING_CHOICES 32u
#define DOODLEBOLD_MOST_SETTING_DECIMALS 4
#define DOODLEBOLD_MOST_FILTER_SIDE 256

/* doodlebold_setting.kind: how the filter's dialog asks for the value. */
enum {
    DOODLEBOLD_SETTING_SLIDER = 0, /* a number from minimum to maximum */
    DOODLEBOLD_SETTING_CHECK = 1,  /* a check box: 0 or 1 */
    DOODLEBOLD_SETTING_CHOICE = 2  /* one of `choices`: its index, from 0 */
};

/* One value a filter's dialog asks for. Doodlebold draws the dialog; the filter only gets the values. */
typedef struct doodlebold_setting {
    uint32_t struct_size;
    int32_t kind;           /* DOODLEBOLD_SETTING_* */
    const char* label;      /* shown beside it, such as "Amount" */
    double minimum;         /* a slider's range; minimum < maximum */
    double maximum;
    double start;           /* the value the dialog opens with: within a slider's range, 0 or 1, or a choice's index */
    int32_t decimals;       /* a slider's digits after the point, 0 to DOODLEBOLD_MOST_SETTING_DECIMALS */
    const char* suffix;     /* written after a slider's value, such as " px" or "%"; may be NULL */
    const char* choices;    /* a choice's entries, separated by ';': "Soft;Hard" */
} doodlebold_setting;

/* What the program gives apply(): one rectangle of the layer to fill. Every function takes `context` as its first argument. */
typedef struct doodlebold_filter_host {
    uint32_t struct_size;
    void* context;
    int32_t canvas_width, canvas_height;
    /* The rectangle to fill, in canvas pixels. The program chooses its size, at most DOODLEBOLD_MOST_FILTER_SIDE a side, so a
     * pixel's result must depend only on its place, the pixels within the filter's reach, the settings and the seed. A filter
     * with reach 0 changes only the layer's own pixels, and its rectangle may lie partly outside the canvas, where a layer can
     * reach; one with a reach changes only what lies on the canvas. */
    int32_t x, y, width, height;
    int32_t reach;          /* the filter's own reach: `pixels` holds the rectangle and this many pixels on each side round it */
    /* (width + 2 * reach) * (height + 2 * reach) pixels, the rectangle's first at (reach, reach). Beyond the canvas's edge, a filter
     * with a reach reads the edge's pixels carried on outwards. */
    const uint16_t* pixels;
    size_t stride;
    uint16_t* out;          /* width * height pixels to write: the rectangle's new pixels */
    size_t out_stride;
    uint32_t setting_count; /* the filter's setting_count */
    const double* settings; /* each setting's value, in the filter's order: a slider's number, a check box's 0 or 1, a choice's index */
    uint32_t seed;          /* new each time the dialog opens: for grain and the like that should look the same across the picture */
    /* What exactly went wrong, shown with the error apply() returns. */
    void (*set_error)(void* context, const char* text);
} doodlebold_filter_host;

/* One filter, an entry in the Effects menu under the plugin's name. */
typedef struct doodlebold_filter {
    uint32_t struct_size;
    const char* id;          /* unique in the plugin and never changing, such as "sepia" */
    const char* name;        /* the menu entry and the dialog's title, such as "Sepia Tone" */
    const char* description; /* a sentence shown in its dialog; may be NULL */
    int32_t reach;           /* how far round each pixel it reads, 0 to DOODLEBOLD_MOST_FILTER_REACH: 0 for a filter of colours alone */
    uint32_t setting_count;  /* 0 to DOODLEBOLD_MOST_FILTER_SETTINGS; with none, the filter applies at once, without a dialog */
    const doodlebold_setting* settings;
    /* Fills host->out; returns DOODLEBOLD_OK, or an error with set_error() saying why. */
    int (*apply)(const doodlebold_filter_host* host);
} doodlebold_filter;

/* What the plugin gives the program. It must stay valid while the plugin is loaded: a static const struct is right. */
typedef struct doodlebold_plugin {
    uint32_t struct_size;
    uint32_t api_version;  /* DOODLEBOLD_PLUGIN_API_VERSION, as the plugin was built */
    const char* name;      /* for notes and Options > Plugins, such as "Farbfeld" */
    uint32_t format_count;
    const doodlebold_format* formats;

    /* Added later in version 1: a plugin built before them has a struct_size that stops short of them, and they count as NULL.
     * Both may be NULL. Options > Plugins shows them as plain text. */
    const char* description;  /* what the plugin is, in a sentence or two */
    const char* source_url;   /* where its source is, such as its GitHub page; shown as a link only if it starts "https://" */

    /* Added later in version 1, as the two above: a plugin built before them gives no filters. A plugin may give filters and
     * no formats. */
    uint32_t filter_count;
    const doodlebold_filter* filters;
} doodlebold_plugin;

/* The one function a plugin exports. `program_api_version` is the newest interface version the program knows; return NULL
 * to decline. */
typedef const doodlebold_plugin* (*doodlebold_plugin_entry_fn)(uint32_t program_api_version);
#define DOODLEBOLD_PLUGIN_ENTRY "doodlebold_plugin_entry"

#ifdef __cplusplus
}
#endif

#endif
