#include "core/selection/SelectionMask.h"

#include <algorithm>
#include <cstring>
#include <vector>

namespace doodlebold {

namespace {

constexpr int kTile = SelectionTile::kSize;
constexpr std::uint16_t kOne = SelectionMask::kOne;

const SelectionTilePtr& fullTile() {
    static const SelectionTilePtr tile = [] {
        auto t = std::make_shared<SelectionTile>();
        t->v.fill(kOne);
        return SelectionTilePtr(std::move(t));
    }();
    return tile;
}

bool allEqual(const SelectionTile& t, std::uint16_t value) {
    return std::ranges::all_of(t.v, [value](std::uint16_t v) { return v == value; });
}

}

const SelectionMask::TileList& SelectionMask::noTiles() {
    static const TileList none;
    return none;
}

SelectionMask::TileList& SelectionMask::ownTiles() {
    if (!m_tiles)
        m_tiles = std::make_shared<TileList>();
    else if (m_tiles.use_count() > 1)
        m_tiles = std::make_shared<TileList>(*m_tiles);
    return *m_tiles;
}

void SelectionMask::dropTile(TileCoord c) {
    if (tiles().contains(c))
        ownTiles().erase(c);
}

QRect SelectionMask::tileRange(const QRect& r) const {
    const QRect c = r.intersected(area());
    if (c.isEmpty())
        return {};
    return QRect(QPoint(TiledImage::tileOf(c.left()), TiledImage::tileOf(c.top())),
                 QPoint(TiledImage::tileOf(c.right()), TiledImage::tileOf(c.bottom())));
}

bool SelectionMask::isFull(const SelectionTile* t) {
    return t == fullTile().get();
}

const SelectionTile* SelectionMask::tile(int tx, int ty) const {
    const auto it = tiles().find(TileCoord{tx, ty});
    return it == tiles().end() ? nullptr : it->second.get();
}

SelectionTilePtr SelectionMask::tileShared(int tx, int ty) const {
    const auto it = tiles().find(TileCoord{tx, ty});
    return it == tiles().end() ? nullptr : it->second;
}

SelectionTile* SelectionMask::writableTile(int tx, int ty) {
    SelectionTilePtr& slot = ownTiles()[TileCoord{tx, ty}];
    if (!slot)
        slot = std::make_shared<SelectionTile>();
    else if (slot.use_count() > 1)  // shared with a snapshot, or the full tile
        slot = std::make_shared<SelectionTile>(*slot);
    return const_cast<SelectionTile*>(slot.get());  // the map owns the only reference now
}

void SelectionMask::setTile(int tx, int ty, SelectionTilePtr t) {
    if (t)
        ownTiles()[TileCoord{tx, ty}] = std::move(t);
    else
        dropTile(TileCoord{tx, ty});
}

bool SelectionMask::isEdgeTile(int tx, int ty) const {
    return !area().contains(tileRect(tx, ty));
}

void SelectionMask::setUniform(int tx, int ty, int value) {
    if (value <= 0) {
        dropTile(TileCoord{tx, ty});
    } else if (value >= kOne && !isEdgeTile(tx, ty)) {
        ownTiles()[TileCoord{tx, ty}] = fullTile();
    } else {
        SelectionTile* t = writableTile(tx, ty);
        const QRect in = tileRect(tx, ty).intersected(area());
        t->v.fill(0);
        for (int y = in.top(); y <= in.bottom(); ++y)
            std::fill_n(t->row(y - ty * kTile), in.width(), static_cast<std::uint16_t>(std::min(value, kOne)));
    }
}

void SelectionMask::writeRow(int y, int x0, int n, const std::uint16_t* values) {
    if (y < 0 || y >= m_size.height())
        return;
    const int xa = std::max(x0, 0), xb = std::min(x0 + n, m_size.width());
    for (int x = xa; x < xb;) {
        const int tx = x / kTile, ty = y / kTile;
        const int end = std::min(xb, (tx + 1) * kTile);
        const std::uint16_t* src = values + (x - x0);
        const std::size_t count = static_cast<std::size_t>(end - x);
        if (tile(tx, ty) || std::any_of(src, src + count, [](std::uint16_t v) { return v != 0; }))
            std::memcpy(writableTile(tx, ty)->row(y % kTile) + (x - tx * kTile), src, count * sizeof(std::uint16_t));
        x = end;
    }
}

void SelectionMask::fillRect(const QRect& r, int value) {
    const QRect in = r.intersected(area());
    const QRect range = tileRange(in);
    const std::uint16_t v = static_cast<std::uint16_t>(std::clamp(value, 0, int(kOne)));
    for (int ty = range.top(); ty <= range.bottom(); ++ty)
        for (int tx = range.left(); tx <= range.right(); ++tx) {
            const QRect part = tileRect(tx, ty).intersected(in);
            if (part == tileRect(tx, ty)) {
                setUniform(tx, ty, v);
                continue;
            }
            if (v == 0 && !tile(tx, ty))
                continue;
            SelectionTile* t = writableTile(tx, ty);
            for (int y = part.top(); y <= part.bottom(); ++y)
                std::fill_n(t->row(y - ty * kTile) + (part.left() - tx * kTile), part.width(), v);
        }
}

// Looks first and writes only if there is something to change, so a list shared with a copy stays shared when nothing does.
void SelectionMask::squeeze() {
    std::vector<TileCoord> empty, full;
    for (const auto& [coord, t] : tiles()) {
        if (isFull(t.get()))
            continue;
        if (!t || allEqual(*t, 0))
            empty.push_back(coord);
        else if (!isEdgeTile(coord.x, coord.y) && allEqual(*t, kOne))
            full.push_back(coord);
    }
    if (empty.empty() && full.empty())
        return;
    TileList& list = ownTiles();
    for (const TileCoord c : empty)
        list.erase(c);
    for (const TileCoord c : full)
        list.find(c)->second = fullTile();
}

std::int64_t SelectionMask::allocated() const {
    const auto own = std::ranges::count_if(tiles(), [](const auto& entry) { return !isFull(entry.second.get()); });
    return std::int64_t{own} * std::int64_t{sizeof(SelectionTile)};
}

int SelectionMask::at(int x, int y) const {
    if (!rect().contains(x, y))
        return 0;
    const SelectionTile* t = tile(x / kTile, y / kTile);
    return t ? t->row(y % kTile)[x % kTile] : 0;
}

void SelectionMask::row(int y, int x0, int n, std::uint16_t* out) const {
    rowWithin(rect(), y, x0, n, out);
}

void SelectionMask::storedRow(int y, int x0, int n, std::uint16_t* out) const {
    rowWithin(area(), y, x0, n, out);
}

void SelectionMask::rowWithin(const QRect& clip, int y, int x0, int n, std::uint16_t* out) const {
    std::fill(out, out + n, std::uint16_t{0});
    if (y < clip.top() || y > clip.bottom())
        return;
    const int ty = TiledImage::tileOf(y);
    const int xa = std::max(x0, clip.left()), xb = std::min(x0 + n, clip.right() + 1);
    for (int x = xa; x < xb;) {
        const int tx = TiledImage::tileOf(x);
        const int end = std::min(xb, (tx + 1) * kTile);
        if (const SelectionTile* t = tile(tx, ty))
            std::memcpy(out + (x - x0), t->row(y - ty * kTile) + (x - tx * kTile),
                        static_cast<std::size_t>(end - x) * sizeof(std::uint16_t));
        x = end;
    }
}

QRect SelectionMask::bounds(bool exact) const {
    return boundsWithin(rect(), exact);
}

QRect SelectionMask::storedBounds(bool exact) const {
    return boundsWithin(area(), exact);
}

bool SelectionMask::holdsOffCanvas() const {
    for (const auto& [coord, t] : tiles()) {
        const QRect tr = coord.pixelRect();
        if (!t || rect().contains(tr))
            continue;
        for (int y = 0; y < kTile; ++y)
            for (int x = 0; x < kTile; ++x)
                if (t->row(y)[x] && !rect().contains(tr.left() + x, tr.top() + y))
                    return true;
    }
    return false;
}

SelectionMask SelectionMask::onCanvas() const {
    if (!m_offCanvas)
        return *this;
    SelectionMask out(m_size);
    std::array<std::uint16_t, kTile> values{};
    for (const auto& [coord, t] : tiles()) {
        const QRect tr = coord.pixelRect();
        if (!t || !tr.intersects(rect()))
            continue;
        if (rect().contains(tr)) {
            out.setTile(coord.x, coord.y, t);
            continue;
        }
        const QRect in = tr.intersected(rect());
        for (int y = in.top(); y <= in.bottom(); ++y) {
            row(y, in.left(), in.width(), values.data());
            out.writeRow(y, in.left(), in.width(), values.data());
        }
    }
    out.squeeze();
    return out;
}

QRect SelectionMask::boundsWithin(const QRect& clip, bool exact) const {
    QRect b;
    for (const auto& [coord, t] : tiles()) {
        const QRect tr = coord.pixelRect().intersected(clip);
        if (!exact || isFull(t.get())) {
            b |= tr;
            continue;
        }
        int x0 = kTile, y0 = kTile, x1 = -1, y1 = -1;
        for (int y = 0; y < kTile; ++y) {
            const std::uint16_t* r = t->row(y);
            for (int x = 0; x < kTile; ++x)
                if (r[x]) {
                    x0 = std::min(x0, x);
                    x1 = std::max(x1, x);
                    y0 = std::min(y0, y);
                    y1 = std::max(y1, y);
                }
        }
        if (x1 >= 0)
            b |= QRect(QPoint(coord.x * kTile + x0, coord.y * kTile + y0), QPoint(coord.x * kTile + x1, coord.y * kTile + y1))
                     .intersected(clip);
    }
    return b;
}

QImage SelectionMask::toImage(const QRect& r) const {
    QImage img(r.size(), QImage::Format_Alpha8);
    img.fill(0);
    const QRect tr = tileRange(r);
    if (tr.isEmpty())
        return img;
    for (int ty = tr.top(); ty <= tr.bottom(); ++ty)
        for (int tx = tr.left(); tx <= tr.right(); ++tx) {
            const SelectionTile* t = tile(tx, ty);
            if (!t)
                continue;
            const QRect part = tileRect(tx, ty).intersected(r).intersected(rect());
            for (int y = part.top(); y <= part.bottom(); ++y) {
                std::uint8_t* dst = img.scanLine(y - r.top()) + (part.left() - r.left());
                const std::uint16_t* src = t->row(y - ty * kTile) + (part.left() - tx * kTile);
                for (int i = 0; i < part.width(); ++i)
                    dst[i] = toUnorm8(src[i]);
            }
        }
    return img;
}

QRect SelectionMask::differingArea(const SelectionMask* o) const {
    const TileList& mine = tiles();
    const TileList& other = o ? o->tiles() : noTiles();
    if (&mine == &other)  // one list shared by both: neither was written since the copy
        return {};
    const auto differs = [](const SelectionTilePtr& a, const SelectionTilePtr& b) { return a != b && (!a || !b || a->v != b->v); };
    QRect area;
    for (const auto& [coord, t] : mine) {
        const auto it = other.find(coord);
        if (differs(t, it == other.end() ? nullptr : it->second))
            area |= coord.pixelRect();
    }
    for (const auto& [coord, t] : other)
        if (!mine.contains(coord))
            area |= coord.pixelRect();
    return area;
}

QRect selectionChangedArea(const std::optional<SelectionMask>& a, const std::optional<SelectionMask>& b) {
    if (a)
        return a->differingArea(b ? &*b : nullptr);
    return b ? b->differingArea(nullptr) : QRect();
}

}
