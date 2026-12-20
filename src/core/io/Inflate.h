#pragma once

#include <QByteArray>

#include <cstddef>
#include <cstdint>
#include <optional>

// Inflating zlib streams read from files, never past the size they must unpack to. qUncompress takes the size it is given as a
// hint and inflates whatever the stream holds (a 254 KB stream to 256 MB, tried on Qt 6.11), so a small damaged or crafted file
// could take the memory: every stream from a file is inflated here instead.
namespace doodlebold::io {

// The zlib stream `stream` (`size` bytes, its two-byte header first) inflated into `out`, which takes `expected` bytes. True only
// if the stream is whole and ends at exactly `expected` bytes; nothing is ever written past `out + expected`.
bool inflateInto(std::uint8_t* out, std::size_t expected, const std::uint8_t* stream, std::size_t size);

// A stream as qCompress writes it (its unpacked size in 4 bytes, big-endian, then the zlib stream) inflated, if the size it gives
// is at most `most` and the stream ends at exactly that size; nothing otherwise, or when it gives 0 (no caller packs nothing).
std::optional<QByteArray> unpackQCompressed(const std::uint8_t* data, std::size_t size, std::size_t most);

}
