#pragma once

#include "core/raster/Channel.h"
#include "core/raster/TiledImage.h"

#include <QImage>
#include <QRect>
#include <QSize>

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <unordered_map>

namespace doodlebold {

struct SelectionTile {
    static constexpr int kSize = Tile::kSize;
    static constexpr int kValues = kSize * kSize;
    std::array<std::uint16_t, kValues> v{};

    std::uint16_t* row(int y) { return v.data() + y * kSize; }
    const std::uint16_t* row(int y) const { return v.data() + y * kSize; }
};

using SelectionTilePtr = std::shared_ptr<const SelectionTile>;

// Per-pixel selection coverage, 0 … kOne (the layers' own scale), so it weights a pixel with the same integer
// arithmetic as a brush mask. Sparse 64×64 copy-on-write tiles: a missing tile is 0, a fully selected tile is one shared "full"
// tile. The list of tiles is shared the same way: a copy costs one pointer until one of the two is written. Edits go through writableTile()/writeRow() and then squeeze(), which restores the invariant: no stored tile is
// all-zero, every all-full tile inside its area is the shared one. "No selection" is not an empty mask: Document keeps a
// std::optional<SelectionMask> (missing = the whole canvas is editable) and never stores an empty mask.
// Its area is the canvas: pixels outside it are always 0. A layer's mask keeps what is moved past the canvas's edge, as the
// layer's pixels do (keepOffCanvas): its area reaches TiledImage::kOffCanvas past the canvas. Reading (at, row, bounds,
// toImage) still sees the canvas alone, so drawing and the files of other programs never meet what lies past it; the moves,
// the .doodle file and Apply read it through tile(), storedRow() and storedBounds().
class SelectionMask {
public:
    static constexpr int kOne = kChannelOne;

    SelectionMask() = default;
    explicit SelectionMask(const QSize& size) : m_size(size) {}

    QSize size() const { return m_size; }
    QRect rect() const { return QRect(QPoint(0, 0), m_size); }
    // A layer's mask: from now on it keeps what is moved past the canvas (kept by the moves, which give it to what they make).
    void keepOffCanvas() { m_offCanvas = true; }
    bool keepsOffCanvas() const { return m_offCanvas; }
    // Where it may hold values: the canvas, or a layer mask's reach past it.
    QRect area() const { return m_offCanvas ? rect().adjusted(-kOffCanvas, -kOffCanvas, kOffCanvas, kOffCanvas) : rect(); }
    static constexpr int kOffCanvas = TiledImage::kOffCanvas;
    int tilesX() const { return (m_size.width() + SelectionTile::kSize - 1) / SelectionTile::kSize; }
    int tilesY() const { return (m_size.height() + SelectionTile::kSize - 1) / SelectionTile::kSize; }
    static QRect tileRect(int tx, int ty) { return TileCoord{tx, ty}.pixelRect(); }
    QRect tileRange(const QRect& r) const;

    bool isEmpty() const { return tiles().empty(); }
    int at(int x, int y) const;
    void row(int y, int x0, int n, std::uint16_t* out) const;
    QRect bounds(bool exact = false) const;
    // The same, past the canvas too; and whether it holds anything there (a .doodle file then takes the version that keeps it).
    void storedRow(int y, int x0, int n, std::uint16_t* out) const;
    QRect storedBounds(bool exact = false) const;
    bool holdsOffCanvas() const;
    // The canvas's part alone, as a selection: for a selection made from a layer's mask, and for other programs' files.
    SelectionMask onCanvas() const;

    const SelectionTile* tile(int tx, int ty) const;
    SelectionTilePtr tileShared(int tx, int ty) const;
    static bool isFull(const SelectionTile* t);
    // Write access: allocates a zero tile, or copies a shared one (the full tile included). Call squeeze() when done.
    SelectionTile* writableTile(int tx, int ty);
    void setTile(int tx, int ty, SelectionTilePtr t);
    void setUniform(int tx, int ty, int value);
    // True for the tiles reaching past its area (the canvas's right and bottom edge, when the canvas size is not a multiple of
    // 64): they hold real data
    bool isEdgeTile(int tx, int ty) const;
    // Tiles that would stay zero are not allocated; call squeeze() when done.
    void writeRow(int y, int x0, int n, const std::uint16_t* values);
    // Every pixel of r inside its area set to value, past the canvas too. Call squeeze() when done.
    void fillRect(const QRect& r, int value);
    void squeeze();
    using TileList = std::unordered_map<TileCoord, SelectionTilePtr, TileCoordHash>;
    const TileList& tiles() const { return m_tiles ? *m_tiles : noTiles(); }
    // The bytes its tiles take, the shared full tile's apart; and what they would take if every tile held values of its own, the
    // most it can come to while it is written, before squeeze().
    std::int64_t allocated() const;
    std::int64_t allocatedIfNoneShared() const { return std::int64_t{tilesX()} * tilesY() * std::int64_t{sizeof(SelectionTile)}; }

    QImage toImage(const QRect& r) const;
    QImage toImage() const { return toImage(rect()); }

    bool operator==(const SelectionMask& o) const { return m_size == o.m_size && differingArea(&o).isEmpty(); }
    // Pixels of the tiles that differ between this mask and `o` (null = no selection, compared as an empty mask): the
    QRect differingArea(const SelectionMask* o) const;

private:
    static const TileList& noTiles();
    void rowWithin(const QRect& clip, int y, int x0, int n, std::uint16_t* out) const;
    QRect boundsWithin(const QRect& clip, bool exact) const;
    // The list to write to: copied first if a copy of the mask still shares it, so the copy never sees the write.
    TileList& ownTiles();
    // Removes the tile at `c`, leaving a shared list shared when there is none to remove.
    void dropTile(TileCoord c);

    QSize m_size;
    bool m_offCanvas = false;
    // Shared with copies of this mask until one of them is written (ownTiles); null for a mask that has had no tiles.
    std::shared_ptr<TileList> m_tiles;
};

QRect selectionChangedArea(const std::optional<SelectionMask>& a, const std::optional<SelectionMask>& b);

}
