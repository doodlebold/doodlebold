#include "core/transform/Lift.h"

#include "core/selection/SelectionOps.h"

#include <algorithm>
#include <unordered_set>
#include <vector>

namespace doodlebold::transform {

Lifted liftSelection(const TiledImage& layer, const SelectionMask& selection) {
    Lifted out{TiledImage(layer.size()), TiledImage(layer.size())};
    for (const auto& [c, tile] : layer.tiles()) {
        if (!tile)
            continue;
        const SelectionTile* sel = selection.tile(c.x, c.y);
        if (!sel) {
            out.rest.setTile(c.x, c.y, tile);
        } else if (SelectionMask::isFull(sel)) {
            out.part.setTile(c.x, c.y, tile);
        } else {
            auto part = std::make_shared<Tile>();
            auto rest = std::make_shared<Tile>();
            for (std::size_t i = 0; i < std::size_t(SelectionTile::kValues); ++i)
                for (std::size_t ch = 0; ch < 4; ++ch) {
                    const int v = tile->px[i * 4 + ch];
                    const int taken = mulChannel(v, sel->v[i]);
                    part->px[i * 4 + ch] = static_cast<Channel>(taken);
                    rest->px[i * 4 + ch] = static_cast<Channel>(v - taken);
                }
            out.part.setTile(c.x, c.y, std::move(part));
            out.rest.setTile(c.x, c.y, std::move(rest));
        }
    }
    out.part.squeeze();
    out.rest.squeeze();
    return out;
}

LiftedMask liftSelection(const SelectionMask& mask, const SelectionMask& selection) {
    LiftedMask out{SelectionMask(mask.size()), SelectionMask(mask.size())};
    if (mask.keepsOffCanvas()) {
        out.part.keepOffCanvas();
        out.rest.keepOffCanvas();
    }
    for (const auto& [c, tile] : mask.tiles()) {
        if (!tile)
            continue;
        const SelectionTile* sel = selection.tile(c.x, c.y);
        if (!sel) {
            out.rest.setTile(c.x, c.y, tile);
        } else if (SelectionMask::isFull(sel)) {
            out.part.setTile(c.x, c.y, tile);
        } else {
            auto part = std::make_shared<SelectionTile>();
            auto rest = std::make_shared<SelectionTile>();
            for (std::size_t i = 0; i < std::size_t(SelectionTile::kValues); ++i) {
                const int v = tile->v[i];
                const int taken = mulChannel(v, sel->v[i]);
                part->v[i] = static_cast<std::uint16_t>(taken);
                rest->v[i] = static_cast<std::uint16_t>(v - taken);
            }
            out.part.setTile(c.x, c.y, std::move(part));
            out.rest.setTile(c.x, c.y, std::move(rest));
        }
    }
    out.part.squeeze();
    out.rest.squeeze();
    return out;
}

SelectionMask composeOver(const SelectionMask& base, const SelectionMask& top) {
    SelectionMask out = base;
    for (const auto& [c, t] : top.tiles()) {
        const SelectionTile* b = base.tile(c.x, c.y);
        if (!t)
            continue;
        if (!b || SelectionMask::isFull(t.get())) {
            out.setTile(c.x, c.y, t);
            continue;
        }
        SelectionTile* o = out.writableTile(c.x, c.y);
        for (std::size_t i = 0; i < std::size_t(SelectionTile::kValues); ++i)
            o->v[i] =
                static_cast<std::uint16_t>(std::min(SelectionMask::kOne, t->v[i] + mulChannel(b->v[i], SelectionMask::kOne - t->v[i])));
    }
    out.squeeze();
    return out;
}

TiledImage composeOver(const TiledImage& base, const TiledImage& top) {
    TiledImage out = base;
    for (const auto& [c, t] : top.tiles()) {
        const Tile* b = base.tile(c.x, c.y);
        if (!t)
            continue;
        if (!b) {
            out.setTile(c.x, c.y, t);
            continue;
        }
        Tile* o = out.writableTile(c.x, c.y);
        for (std::size_t i = 0; i < std::size_t(Tile::kSize * Tile::kSize); ++i) {
            const int inverseAlpha = kChannelOne - t->px[i * 4 + 3];
            for (std::size_t ch = 0; ch < 4; ++ch)
                o->px[i * 4 + ch] =
                    static_cast<Channel>(std::min(kChannelOne, t->px[i * 4 + ch] + mulChannel(b->px[i * 4 + ch], inverseAlpha)));
        }
    }
    return out;
}

SelectionMask carryMask(const SelectionMask& mask, const QRect& box, const std::function<SelectionMask(const SelectionMask&)>& move,
                        const Landing& landing) {
    const SelectionMask moved = move(mask);
    SelectionMask out = mask;
    // Past the canvas a mask is there for its layer's paint alone: in the box, it went with the paint.
    const QRect canvas = mask.rect();
    std::vector<TileCoord> past;
    for (const auto& [c, t] : mask.tiles())
        if (t && c.pixelRect().intersects(box) && !canvas.contains(c.pixelRect()))
            past.push_back(c);
    for (const TileCoord c : past) {
        const QRect part = c.pixelRect() & box;
        if (part == c.pixelRect() && !part.intersects(canvas)) {
            out.setTile(c.x, c.y, nullptr);
            continue;
        }
        SelectionTile* o = out.writableTile(c.x, c.y);
        for (int y = part.top(); y <= part.bottom(); ++y)
            for (int x = part.left(); x <= part.right(); ++x)
                if (!canvas.contains(x, y))
                    o->row(y - c.y * SelectionTile::kSize)[x - c.x * SelectionTile::kSize] = 0;
    }
    // Where the part lands the mask is the part's, and elsewhere what it was: where the mask held nothing, the part alone.
    std::vector<TileCoord> held;
    for (const auto& [c, t] : out.tiles())
        if (t)
            held.push_back(c);
    const std::unordered_set<TileCoord, TileCoordHash> heldSet(held.begin(), held.end());
    const SelectionMask landed = landing(mask, held);
    for (const TileCoord c : held) {
        const SelectionTile* covered = landed.tile(c.x, c.y);
        if (!covered)
            continue;  // nothing lands here, the part neither
        if (SelectionMask::isFull(covered)) {
            out.setTile(c.x, c.y, moved.tileShared(c.x, c.y));
            continue;
        }
        const SelectionTile* part = moved.tile(c.x, c.y);
        const SelectionTile* old = out.tile(c.x, c.y);
        auto carried = std::make_shared<SelectionTile>();
        for (std::size_t i = 0; i < std::size_t(SelectionTile::kValues); ++i)
            carried->v[i] = static_cast<std::uint16_t>(
                std::min(SelectionMask::kOne, (part ? part->v[i] : 0) + mulChannel(old->v[i], SelectionMask::kOne - covered->v[i])));
        out.setTile(c.x, c.y, std::move(carried));
    }
    for (const auto& [c, t] : moved.tiles())
        if (t && !heldSet.contains(c))
            out.setTile(c.x, c.y, t);
    out.squeeze();
    return out;
}
}
