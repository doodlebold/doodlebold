#pragma once

#include <cstddef>
#include <memory>

namespace doodlebold::wand_areas {

// Rows a worker takes at a time in passes over the whole canvas: enough that a job outlasts the hand-out.
inline constexpr int kBandRows = 64;

inline int bandsOf(int rows) {
    return (rows + kBandRows - 1) / kBandRows;
}

// One value a pixel, row by row, left unset: each is written on the workers by the pass that makes the grid.
template <typename T> class PixelGrid {
public:
    PixelGrid() = default;
    PixelGrid(int width, int height)
        : m_width(width), m_height(height), m_values(new T[std::size_t(width) * std::size_t(height)]) {}  // NOLINT(modernize-make-unique)

    int width() const { return m_width; }
    int height() const { return m_height; }
    std::size_t size() const { return std::size_t(m_width) * std::size_t(m_height); }
    T* row(int y) { return m_values.get() + std::size_t(y) * std::size_t(m_width); }
    const T* row(int y) const { return m_values.get() + std::size_t(y) * std::size_t(m_width); }
    T& operator[](std::size_t i) { return m_values[i]; }
    const T& operator[](std::size_t i) const { return m_values[i]; }

private:
    int m_width = 0;
    int m_height = 0;
    std::unique_ptr<T[]> m_values;
};

}
