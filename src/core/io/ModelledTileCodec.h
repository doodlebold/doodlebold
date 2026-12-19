#pragma once

#include <QByteArray>

#include <cstddef>
#include <cstdint>

// A layer tile packed with a model of its pixels (DoodleFormat.cpp's Codec::Modelled, files of kModelledTilesVersion). The tile is
// first planned as Split plans it (SplitTileCodec.h): a flat tile is one pixel, a channel the same everywhere one value, 8-bit
// levels and 8-bit straight colour coded as levels, a channel of few values as places in a list, no colour where alpha is 0. Then
// each coded value is predicted from its neighbours (the median edge predictor of LOCO-I), red and blue may lean on green's
// prediction error, and what is left is coded with an adaptive binary range coder: each residual's bit length in a context of how
// busy the neighbourhood is and how far off the pixel to the left was, the bit under its leading one with a model of its own, the
// rest as they are.
// Each tile is packed alone, so it can be read alone (SameAs, frames read on demand, decoding in parallel).
// Lossless: every word comes back exactly, for any tile. Measured on the lossless-codec research corpus: see ModelledTileCodec.cpp.
namespace doodlebold::modelled_codec {

// The tile's 4 × 64 × 64 words (premultiplied RGBA, interleaved, as Tile holds them) packed, without a codec byte.
QByteArray pack(const std::uint16_t* values);

// Unpacks what pack made into `values` (4 × 64 × 64 words). Any other bytes are refused (false) without reading or writing past
// what is given: every count, kind, length, palette place and bit length is checked, the coded stream must end exactly where its
// length says, and the raw bits exactly at the blob's end.
bool unpack(const std::uint8_t* packed, std::size_t size, std::uint16_t* values);

}
