#pragma once
#include "PomHeightReceiver.h"
#include <algorithm>

namespace McPomHeight
{
// Each cell stores unpadded content edges (base texels, RGBA16 UNORM).
// A zero cell is ineligible. Deliberately omit cells crossing a content edge;
// shader should additionally validate UV within the returned content rectangle.
struct Lookup
{
    std::uint16_t Width = 0, Height = 0;
    std::vector<Rect> Cells;
};

inline Lookup BuildLookup(const ReadyPlane& plane)
{
    const auto w = plane.Identity.Width, h = plane.Identity.Height;
    if (!w || !h || w > 16384 || h > 16384 || plane.Sprites.empty()) return {};
    unsigned mx = w, my = h;
    for (const auto& sprite : plane.Sprites)
    {
        const auto& r = sprite.Content;
        if (r.MinX >= r.MaxX || r.MinY >= r.MaxY || r.MaxX > w || r.MaxY > h) return {};
        mx |= r.MinX | r.MaxX;
        my |= r.MinY | r.MaxY;
    }
    unsigned sx = 1, sy = 1;
    while (!(mx & sx)) sx <<= 1;
    while (!(my & sy)) sy <<= 1;
    Lookup out;
    out.Width = static_cast<std::uint16_t>(std::min<unsigned>(2048, w / sx));
    out.Height = static_cast<std::uint16_t>(std::min<unsigned>(2048, h / sy));
    out.Cells.resize(std::size_t(out.Width) * out.Height);
    for (const auto& sprite : plane.Sprites)
    {
        const auto& r = sprite.Content;
        const unsigned left = (unsigned(r.MinX) * out.Width + w - 1) / w;
        const unsigned top = (unsigned(r.MinY) * out.Height + h - 1) / h;
        const unsigned right = unsigned(r.MaxX) * out.Width / w;
        const unsigned bottom = unsigned(r.MaxY) * out.Height / h;
        for (unsigned y = top; y < bottom; ++y)
            for (unsigned x = left; x < right; ++x)
                out.Cells[std::size_t(y) * out.Width + x] = r;
    }
    return out;
}
}
