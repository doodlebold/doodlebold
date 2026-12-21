#pragma once

// The messages between Doodlebold and doodlebold-plugin-host, the process a format plugin runs in (plugin-process-design): over
// pipes of their own on Windows and the helper's standard input and output on Linux, each a type, a length and that many bytes.
// Both ends check every message; one that doesn't fit ends the call. Plain C++, no Qt, so the helper needs no library beside it in its sandbox.
#include <doodlebold/format_plugin.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <optional>
#include <string>
#include <vector>

namespace doodlebold::plugin_host {

// The most layers one write sends the helper: as many as a file may hold (the .doodle reader's 20,000).
inline constexpr std::uint32_t kMostLayers = 20000;

// The widest layer a plugin may hand over, in pixels: four times the largest canvas, so one band of it always fits a message.
inline constexpr std::int32_t kWidestLayer = 65536;

// The protocol's version: a helper of another one is refused at its first answer. 2: the Description carries the plugin's
// description and source address. 3: it carries the plugin's filters, and Filter runs one. 4: AddTextLayer adds a text layer.
// 5: each of its runs says whether its size is the font's whole height.
inline constexpr std::uint32_t kProtocolVersion = 5;

// The most filters a plugin's description may hold, as many as formats (PluginLoader's kMaxFormatsPerPlugin): one that gives more is
// described with none, and skipped.
inline constexpr std::uint32_t kMostFilters = 64;

// Pixels cross in bands of this many rows, so neither side holds a layer twice in full: a tile row's height.
inline constexpr std::uint32_t kBandRows = 64;

// The most one message may carry, in bytes: the largest band (kBandRows rows of the widest layer at 8 bytes a pixel) with room
// for its header. A length past it is a broken or hostile helper.
inline constexpr std::uint64_t kMostMessageBytes = std::uint64_t{kBandRows} * std::uint64_t{kWidestLayer} * 8u + 4096u;

// The most a file's bytes may be when they go to the helper whole (a plugin reads from memory): the plugin reader's own limit.
inline constexpr std::uint64_t kMostFileBytes = 1500ull << 20;

// The longest text (a note, an error, a name) taken from a helper, in bytes.
inline constexpr std::uint32_t kMostTextBytes = 4096;

enum class Message : std::uint32_t {
    // Doodlebold to the helper.
    Describe = 1,   // → Description
    Recognize = 2,  // u32 format, the file's first bytes → Recognized
    Read = 3,       // u32 format, the file → SetCanvas, AddLayer…, Note, SetError, then ReadDone
    Write = 4,      // u32 format, the canvas, the layers' numbers → GetPlane…, WriteBytes…, SetError, then WriteDone
    Reply = 5,      // i32: the answer to SetCanvas, AddLayer, GetPlane and WriteBytes
    Band = 6,       // a band of a plane asked for with GetPlane: u32 first row, u32 rows, the values
    Quit = 7,
    // u32 filter, i32 canvas width and height, i32 x, y, width, height, u32 seed, u32 count, the settings' f64 values, then the
    // rectangle and its reach's pixels → SetError…, then FilterDone
    Filter = 8,
    // The helper to Doodlebold.
    // u32 protocol, u32 API version, texts name, description and source, u32 count, each format's numbers and texts, u32 count,
    // each filter's (putFilter)
    Description = 101,
    Recognized = 102,   // u8
    SetCanvas = 103,    // i32 width, i32 height, f64 ppi, u8[4] background → Reply
    AddLayer = 104,     // the layer's numbers and texts, then its planes as LayerBand messages → Reply
    LayerBand = 105,    // u8 plane (0 pixels, 1 mask), u32 first row, u32 rows, the values
    Note = 106,         // text
    SetError = 107,     // text
    ReadDone = 108,     // i32 the plugin's result
    GetPlane = 109,     // u8 plane (0 pixels, 1 mask, 2 the composite), u32 layer → Band…, then Reply
    WriteBytes = 110,   // the bytes to append → Reply
    WriteDone = 111,    // i32 the plugin's result
    Failed = 112,       // text: the helper couldn't load the plugin or keep to its restrictions
    FilterDone = 113,  // i32 the plugin's result, then, when it is DOODLEBOLD_OK, the rectangle's new pixels
    AddTextLayer = 114,  // the layer's numbers and texts, its text (putTextContent), then its mask as LayerBand messages → Reply
};

// The planes GetPlane and LayerBand name.
enum class Plane : std::uint8_t {
    Pixels = 0,
    Mask = 1,
    Composite = 2,
};

// A message's bytes, written and read in the machine's own order (both ends are the same build on the same machine).
class Bytes {
public:
    Bytes() = default;
    explicit Bytes(std::vector<std::uint8_t> data) : m_data(std::move(data)) {}

    template <typename T> void put(T value) {
        const auto* p = reinterpret_cast<const std::uint8_t*>(&value);
        m_data.insert(m_data.end(), p, p + sizeof value);
    }
    void putBytes(const void* data, std::size_t size) {
        const auto* p = static_cast<const std::uint8_t*>(data);
        m_data.insert(m_data.end(), p, p + size);
    }
    // At most `most` bytes of `text`: a longer one is cut there.
    void putText(const char* text, std::uint32_t most = kMostTextBytes) {
        const std::size_t n = text ? std::min<std::size_t>(std::strlen(text), most) : 0;
        put(static_cast<std::uint32_t>(n));
        putBytes(text, n);
    }

    template <typename T> std::optional<T> get() {
        if (m_at + sizeof(T) > m_data.size())
            return std::nullopt;
        T value;
        std::memcpy(&value, m_data.data() + m_at, sizeof value);
        m_at += sizeof value;
        return value;
    }
    // Points into the message; nullptr when it holds fewer than `size` bytes more.
    const std::uint8_t* getBytes(std::size_t size) {
        if (size > m_data.size() - m_at)
            return nullptr;
        const std::uint8_t* p = m_data.data() + m_at;
        m_at += size;
        return p;
    }
    // Nothing when the text is longer than `most` bytes, or the message ends first.
    std::optional<std::string> getText(std::uint32_t most = kMostTextBytes) {
        const auto n = get<std::uint32_t>();
        if (!n || *n > most)
            return std::nullopt;
        const std::uint8_t* p = getBytes(*n);
        return p ? std::optional(std::string(reinterpret_cast<const char*>(p), *n)) : std::nullopt;
    }
    bool atEnd() const { return m_at == m_data.size(); }
    std::size_t left() const { return m_data.size() - m_at; }

    const std::vector<std::uint8_t>& data() const { return m_data; }
    std::vector<std::uint8_t>& data() { return m_data; }

private:
    std::vector<std::uint8_t> m_data;
    std::size_t m_at = 0;
};

// A message as it travels: its type and length, then its bytes.
struct Header {
    std::uint32_t type;
    std::uint64_t length;
};

// A layer's numbers and texts, without its planes (they follow as bands).
inline void putLayer(Bytes& b, const doodlebold_layer& l) {
    for (const std::int32_t v : {l.kind, l.parent, l.opacity, l.visible, l.clipping, l.x, l.y, l.width, l.height, l.has_mask,
                                 l.mask_enabled, l.mask_x, l.mask_y, l.mask_width, l.mask_height})
        b.put(v);
    b.put(l.mask_outside);
    b.putText(l.name);
    b.putText(l.blend_mode);
}

// The layer putLayer wrote, its texts kept in `texts` (which must outlive it). Its planes are left null.
inline bool getLayer(Bytes& b, doodlebold_layer& l, std::deque<std::string>& texts) {
    l = doodlebold_layer{};
    l.struct_size = sizeof l;
    std::int32_t* fields[] = {&l.kind,  &l.parent,   &l.opacity,  &l.visible,      &l.clipping,    &l.x,          &l.y,          &l.width,
                              &l.height, &l.has_mask, &l.mask_enabled, &l.mask_x, &l.mask_y, &l.mask_width, &l.mask_height};
    for (std::int32_t* field : fields) {
        const auto v = b.get<std::int32_t>();
        if (!v)
            return false;
        *field = *v;
    }
    const auto outside = b.get<std::uint16_t>();
    auto name = b.getText(), blend = b.getText();
    if (!outside || !name || !blend)
        return false;
    l.mask_outside = *outside;
    l.name = texts.emplace_back(std::move(*name)).c_str();
    l.blend_mode = blend->empty() ? nullptr : texts.emplace_back(std::move(*blend)).c_str();
    return true;
}

// ---- Text layers ----

// The length of `text` if it is at most `most` bytes, or else more than `most`, without reading past that.
inline std::size_t lengthWithin(const char* text, std::size_t most) {
    std::size_t n = 0;
    while (n <= most && text[n] != 0)
        ++n;
    return n;
}

// Run i of a plugin's text, each the first one's struct_size from the one before (format_plugin.h).
inline const doodlebold_text_run& runAt(const doodlebold_text& t, std::uint32_t i) {
    return *reinterpret_cast<const doodlebold_text_run*>(reinterpret_cast<const char*>(t.runs) + std::size_t(t.runs->struct_size) * i);
}

// A run as plugins built before size_is_height made one: its fields up to there, padded as the struct is. A run's struct_size
// may be this; size_is_height is 64 bits wide so that it starts here, past the padding (format_plugin.h).
inline constexpr std::size_t kFirstRunSize = offsetof(doodlebold_text_run, size_is_height);
static_assert(kFirstRunSize % alignof(doodlebold_text_run) == 0 &&
                  kFirstRunSize - (offsetof(doodlebold_text_run, colour) + sizeof(doodlebold_text_run::colour)) <
                      alignof(doodlebold_text_run),
              "size_is_height starts where the run first ended, not in its padding");

// Whether a run's size_px is the font's whole height: never for a run that stops short of the field.
inline bool sizeIsHeight(const doodlebold_text_run& r) {
    return r.struct_size >= offsetof(doodlebold_text_run, size_is_height) + sizeof r.size_is_height && r.size_is_height != 0;
}

// Whether a plugin's text keeps to the limits in format_plugin.h that need only counting: its structs' sizes, its run count,
// and its texts' lengths. Both ends check it: the helper before it sends a text, Doodlebold (PluginFormat) before it takes one,
// which also checks the numbers and the UTF-8.
inline bool textCountsFit(const doodlebold_text& t) {
    if (t.struct_size < sizeof(doodlebold_text) || t.run_count > DOODLEBOLD_MOST_TEXT_RUNS || (t.run_count > 0 && !t.runs))
        return false;
    std::size_t bytes = 0;
    for (std::uint32_t i = 0; i < t.run_count; ++i) {
        const doodlebold_text_run& r = runAt(t, i);
        if (r.struct_size < kFirstRunSize || !r.text ||
            (r.font && lengthWithin(r.font, DOODLEBOLD_MOST_FONT_BYTES) > DOODLEBOLD_MOST_FONT_BYTES))
            return false;
        bytes += lengthWithin(r.text, DOODLEBOLD_MOST_TEXT_BYTES - bytes);
        if (bytes > DOODLEBOLD_MOST_TEXT_BYTES)
            return false;
    }
    return true;
}

// A text that textCountsFit passed: its origin and switches, then each run's text, font, size, bold, italic, colour and whether
// its size is the font's height.
inline void putTextContent(Bytes& b, const doodlebold_text& t) {
    b.put(t.origin_x), b.put(t.origin_y);
    b.put(static_cast<std::uint8_t>(t.vertical != 0)), b.put(static_cast<std::uint8_t>(t.fit_to_pixel_grid != 0));
    b.put(t.run_count);
    for (std::uint32_t i = 0; i < t.run_count; ++i) {
        const doodlebold_text_run& r = runAt(t, i);
        b.putText(r.text, DOODLEBOLD_MOST_TEXT_BYTES);
        b.putText(r.font, DOODLEBOLD_MOST_FONT_BYTES);
        b.put(r.size_px);
        b.put(static_cast<std::uint8_t>(r.bold != 0)), b.put(static_cast<std::uint8_t>(r.italic != 0));
        b.putBytes(r.colour, sizeof r.colour);
        b.put(static_cast<std::uint8_t>(sizeIsHeight(r)));
    }
}

// More than the largest AddTextLayer message can be, as each struct takes more than its fields as they are sent: the layer and its
// two texts, the text, and each run with its text's and font's lengths and the longest font, then all the text. One message holds it.
inline constexpr std::uint64_t kMostTextLayerBytes =
    sizeof(doodlebold_layer) + 2 * (sizeof(std::uint32_t) + kMostTextBytes) + sizeof(doodlebold_text) +
    std::uint64_t{DOODLEBOLD_MOST_TEXT_RUNS} * (sizeof(doodlebold_text_run) + 2 * sizeof(std::uint32_t) + DOODLEBOLD_MOST_FONT_BYTES) +
    DOODLEBOLD_MOST_TEXT_BYTES;
static_assert(kMostTextLayerBytes <= kMostMessageBytes, "a text layer at the limits fits in one message");

// The text putTextContent wrote, with what its structs point to; refused past the counting limits or with a 0 byte in a text.
// Its numbers and UTF-8 are left for PluginFormat to check.
struct ReceivedText {
    doodlebold_text text{};
    std::vector<doodlebold_text_run> runs;
    std::deque<std::string> strings;
};

inline std::optional<std::string> getTextWithout0(Bytes& b, std::uint32_t most) {
    auto text = b.getText(most);
    if (text && text->find('\0') != std::string::npos)
        return std::nullopt;
    return text;
}

inline bool getTextContent(Bytes& b, ReceivedText& out) {
    doodlebold_text& t = out.text;
    t = doodlebold_text{};
    t.struct_size = sizeof t;
    const auto x = b.get<double>(), y = b.get<double>();
    const auto vertical = b.get<std::uint8_t>(), fit = b.get<std::uint8_t>();
    const auto count = b.get<std::uint32_t>();
    if (!x || !y || !vertical || !fit || !count || *count > DOODLEBOLD_MOST_TEXT_RUNS)
        return false;
    t.origin_x = *x, t.origin_y = *y, t.vertical = *vertical, t.fit_to_pixel_grid = *fit;
    std::size_t bytes = 0;
    out.runs.assign(*count, doodlebold_text_run{});
    for (doodlebold_text_run& r : out.runs) {
        auto text = getTextWithout0(b, DOODLEBOLD_MOST_TEXT_BYTES), font = getTextWithout0(b, DOODLEBOLD_MOST_FONT_BYTES);
        const auto size = b.get<double>();
        const auto bold = b.get<std::uint8_t>(), italic = b.get<std::uint8_t>();
        const std::uint8_t* colour = b.getBytes(sizeof r.colour);
        const auto height = b.get<std::uint8_t>();
        if (!text || !font || !size || !bold || !italic || !colour || !height || (bytes += text->size()) > DOODLEBOLD_MOST_TEXT_BYTES)
            return false;
        r.struct_size = sizeof r;
        r.text = out.strings.emplace_back(std::move(*text)).c_str();
        r.font = out.strings.emplace_back(std::move(*font)).c_str();
        r.size_px = *size;
        r.bold = *bold, r.italic = *italic;
        std::memcpy(r.colour, colour, sizeof r.colour);
        r.size_is_height = *height;
    }
    t.run_count = *count;
    t.runs = out.runs.empty() ? nullptr : out.runs.data();
    return true;
}

}
