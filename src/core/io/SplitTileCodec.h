#pragma once

#include <QByteArray>

#include <cstddef>
#include <cstdint>

// A layer tile packed after saying what it holds (DoodleFormat.cpp's Codec::Split, files of kSplitTilesVersion). Today's codecs
// pack a tile's 16-bit words as they are; most tiles say less than that:
// - a flat tile is one pixel;
// - a channel the same everywhere is one value;
// - a channel of 8-bit levels (v × 257, as pictures and video bring) is coded as the levels, half the bytes;
// - a tile of 8-bit straight colour times 8-bit alpha (a picture with transparency, as it is imported) is coded as the straight
//   colour, which the premultiplied words repeat with noise in their low bits;
// - where alpha is 0, colour is 0 (premultiplied), so it isn't coded there;
// - a channel of few distinct values (drawn layers have a few dozen) is coded as places in a list of them.
// What is left is filtered by the left neighbour, split into low and high byte planes and deflated (qCompress), as today's
// PlanesDelta is.
// Lossless: every word comes back exactly, for any tile, including tiles the program never makes (colour above alpha and the like).
// Measured on a corpus of paintings, imported pictures, brush strokes and video (lossless-codec research): see SplitTileCodec.cpp.
namespace doodlebold::split_codec {

// The tile's 4 × 64 × 64 words (premultiplied RGBA, interleaved, as Tile holds them) packed, without a codec byte.
QByteArray pack(const std::uint16_t* values);

// Unpacks what pack made into `values` (4 × 64 × 64 words). Any other bytes are refused (false) without reading or writing past
// what is given, and without allocating: the stream is inflated into a buffer of a tile's most, a thread's own, and every length,
// count, kind and value is checked.
bool unpack(const std::uint8_t* packed, std::size_t size, std::uint16_t* values);

}
