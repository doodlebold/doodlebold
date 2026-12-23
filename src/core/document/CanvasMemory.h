#pragma once

#include <QPoint>
#include <QSize>
#include <QString>

#include <cstdint>
#include <functional>
#include <utility>
#include <vector>

namespace doodlebold {

class SelectionMask;
class TiledImage;
struct DocumentState;
struct LayerNode;
struct PackedFrame;

// Whether a canvas size fits in the memory Doodlebold may still take, for the dialogs that ask for one: what a new size needs, a
// little high and never low, against what is left. The edits themselves work without it (Document::scaleImage, resizeCanvas).
namespace canvas_memory {

// Where on a canvas something is painted, in squares of kCell pixels, a bit for each: how many tiles a new size makes is counted from
// it without looking at a pixel again.
class Cover {
public:
    // The squares' side. Whole tiles (64) counted twice what line art comes to at double its size, for a thin line's tile spreads into
    // tiles the line isn't in; 8 counts it within a few percent, and a layer's map is at most 0.5 MB.
    static constexpr int kCell = 8;

    explicit Cover(const QSize& canvas);
    void set(int cellX, int cellY) { m_bits[index(cellX, cellY)] |= bit(cellX); }
    // Adds row `cellY`'s bits to `row`, which has rowWords() words.
    void addRow(int cellY, std::vector<std::uint64_t>& row) const;
    std::size_t rowWords() const { return m_words; }
    // Whether `row` has a bit in the run first … last.
    static bool anyIn(const std::vector<std::uint64_t>& row, const std::pair<int, int>& run);
    bool isEmpty() const;

private:
    static constexpr int kBits = 64;
    static std::uint64_t bit(int cellX) { return std::uint64_t{1} << (cellX % kBits); }
    std::size_t index(int cellX, int cellY) const { return std::size_t(cellY) * m_words + std::size_t(cellX / kBits); }

    std::size_t m_words = 0;
    std::vector<std::uint64_t> m_bits;
};

// Where layers are painted, looked up once when a dialog opens. The layers of one frame, or a picture's.
class Painted {
public:
    Painted(const QSize& canvas, const std::vector<LayerNode>& layers, const SelectionMask* selection = nullptr);

    // A frame packed in the frame store: where its tiles are is known, not where in them it is painted, so each counts as painted all
    // over and an enlarged one comes out higher.
    Painted(const QSize& canvas, const PackedFrame& frame);

    // What the layers, masks and selection take once scaled to `size`, and once the canvas is `size` with the picture moved by
    // `offset`: all of it new tiles, as both edits make them, beside the old ones, which the undo step keeps.
    std::int64_t scaledBytes(const QSize& size) const;
    std::int64_t resizedBytes(const QSize& size, const QPoint& offset) const;

private:
    // A mask's tiles share one tile where they are full, so only those made from something else too take memory.
    struct Mask {
        Cover any, notFull;
    };
    static Mask maskOf(const QSize& canvas, const SelectionMask& mask);

    QSize m_canvas;
    std::vector<Cover> m_pixels;
    std::vector<Mask> m_masks;
};

// What a canvas needs to change its size: looked up once, when a dialog opens, without reading a frame from disk.
class CanvasNeeds {
public:
    explicit CanvasNeeds(const DocumentState& state);
    // For the canvas to be `size`; `newTiles`: what a frame's layers take then (Painted).
    std::int64_t total(const QSize& size, const std::function<std::int64_t(const Painted&)>& newTiles) const;

private:
    friend class FrameCheck;
    std::int64_t atPlayhead(const QSize& size, const std::function<std::int64_t(const Painted&)>& newTiles) const;

    QSize m_canvas;
    bool m_twoPictures = false;  // shown, or may be: an animation's own and the one with its onion skins and faded tracks
    bool m_styled = false;  // a layer shows styles, whose tiles the picture on screen keeps (styles::StyleCache)
    Painted m_stack;
    // The frames away from the playhead whose layers are in memory or packed. One whose pixels wait in its file counts as nothing.
    std::vector<Painted> m_frames;
};

// What the picture on screen takes for a canvas this size (Projection), with the smaller copies a view zoomed out keeps.
std::int64_t screenBytes(const QSize& canvas);
// The part of it a canvas on screen lets go of when its size changes: the picture, for the copies aren't always there.
std::int64_t screenBytesFreed(const QSize& canvas);
// What a new canvas needs: one layer painted all over, and the picture on screen.
std::int64_t newCanvasNeeds(const QSize& canvas);

// Whether `needs` bytes fit in what is free, as makeRoomFor makes room for a stroke: if they don't, the animation frames that give way
// are let go of first. True when the memory there is isn't known.
bool makeRoom(std::int64_t needs);

// Asked for each frame of an animation just before its size changes (Document::FrameFits): the dialog can't count the frames whose
// pixels wait in a file. Those at the playhead are never refused: every frame's answer keeps room for them.
class FrameCheck {
public:
    // Made just before the edit of `state` to `size`; `newTiles`: what a frame's layers take after it.
    FrameCheck(const DocumentState& state, const QSize& size, std::function<std::int64_t(const Painted&)> newTiles);
    bool fits(const DocumentState& frame);
    // Why a frame didn't fit; empty while they all have.
    QString whyNot() const { return m_whyNot; }

private:
    std::function<std::int64_t(const Painted&)> m_newTiles;
    std::int64_t m_atPlayhead = 0;  // what the layers at the playhead and the picture on screen need, last
    std::int64_t m_heldBefore = 0;
    QString m_whyNot;
};

// What is left of the memory Doodlebold may use.
class Left {
public:
    // Why a size that needs this much can't be had; empty when it fits, or when the memory there is isn't known. Memory freed and
    // kept for later counts as held at first, so before the first no it is given back, once.
    QString whyNot(std::int64_t needs);

private:
    bool m_gaveBack = false;
};

}

}
