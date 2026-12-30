#include "PomHeightReceiver.h"

#include <algorithm>
#include <cstring>
#include <utility>

namespace McPomHeight
{
namespace
{
constexpr std::size_t BeginHeader = 82, RectBytes = 16, RowsHeader = 14;
constexpr std::size_t CommitBytes = 40, AbortBytes = 8, MaxRowBytes = 256 * 1024;
constexpr std::uint16_t MaxEdge = 16384, MaxMips = 15, MaxSprites = 255;

std::uint16_t U16(const std::uint8_t* p)
{
    return std::uint16_t((std::uint16_t(p[0]) << 8) | p[1]);
}
std::uint32_t U32(const std::uint8_t* p)
{
    return (std::uint32_t(p[0]) << 24) | (std::uint32_t(p[1]) << 16) |
           (std::uint32_t(p[2]) << 8) | p[3];
}
Rect ReadRect(const std::uint8_t* p)
{
    return Rect{U16(p), U16(p + 2), U16(p + 4), U16(p + 6)};
}
bool ValidRect(const Rect& r, std::uint16_t w, std::uint16_t h)
{
    return r.MinX < r.MaxX && r.MinY < r.MaxY && r.MaxX <= w && r.MaxY <= h;
}
bool Contains(const Rect& outer, const Rect& inner)
{
    return inner.MinX >= outer.MinX && inner.MinY >= outer.MinY &&
           inner.MaxX <= outer.MaxX && inner.MaxY <= outer.MaxY;
}
bool Overlaps(const Rect& a, const Rect& b)
{
    return a.MinX < b.MaxX && a.MaxX > b.MinX && a.MinY < b.MaxY && a.MaxY > b.MinY;
}
bool Layout(const Base& base)
{
    return base.Scene && base.Generation && base.Width && base.Height &&
           base.Width <= MaxEdge && base.Height <= MaxEdge && base.Mips &&
           base.Mips <= MaxMips && (std::min(base.Width, base.Height) >> (base.Mips - 1));
}
std::size_t PlaneBytes(const Base& base)
{
    // MaxEdge and MaxMips are already validated: all products and their
    // geometric series fit even on 32-bit size_t (less than 358MB).
    std::size_t result = 0;
    for (std::uint16_t mip = 0; mip < base.Mips; ++mip)
        result += std::size_t(base.Width >> mip) * (base.Height >> mip);
    return result;
}
} // namespace

Receiver::Receiver(DigestProvider provider, std::size_t memoryBudget)
    : Provider(provider), Budget(memoryBudget)
{
}

void Receiver::ClearPlane()
{
    bStaging = bReady = false;
    Plane = ReadyPlane{};
    std::vector<std::uint8_t>().swap(Prefix);
    Offset = NextMip = NextRow = 0;
}

void Receiver::Reset()
{
    ClearPlane();
    Expected = Base{};
    bExpected = bAllowedBegin = false;
}

bool Receiver::Fail()
{
    ClearPlane();
    bAllowedBegin = false;
    return false;
}

bool Receiver::Expect(const Base& base)
{
    // An idempotent duplicate expectation must not reset a completed or failed
    // generation and thereby permit replay. Caller Reset denotes a real base
    // identity invalidation; new generations must have a different identity.
    if (bExpected && Expected.Scene == base.Scene && Expected.Generation == base.Generation)
    {
        if (Expected.Width == base.Width && Expected.Height == base.Height &&
            Expected.Mips == base.Mips && Expected.Key == base.Key)
            return bAllowedBegin || bStaging || bReady;
        return Fail();
    }
    Reset();
    if (!Provider || !Layout(base) || PlaneBytes(base) > Budget)
        return false;
    Expected = base;
    bExpected = bAllowedBegin = true;
    return true;
}

bool Receiver::Accept(std::uint8_t kind, const std::uint8_t* data, std::size_t size)
{
    if (!bExpected || !data || size < 8)
        return Fail();

    const auto scene = U32(data), generation = U32(data + 4);
    if (!scene || !generation || scene != Expected.Scene || generation != Expected.Generation)
        return Fail();

    if (kind == BeginKind)
    {
        if (!bAllowedBegin || bStaging || bReady ||
            size < BeginHeader || size > BeginHeader + MaxSprites * RectBytes)
            return Fail();
        const auto width = U16(data + 8), height = U16(data + 10), mips = U16(data + 12);
        const auto flags = U16(data + 14), count = U16(data + 16);
        if (width != Expected.Width || height != Expected.Height || mips != Expected.Mips ||
            flags || !count || count > MaxSprites || size != BeginHeader + count * RectBytes ||
            !std::equal(Expected.Key.begin(), Expected.Key.end(), data + 18))
            return Fail();
        std::vector<SampleRect> sprites;
        sprites.reserve(count);
        for (std::size_t i = 0; i < count; ++i)
        {
            const auto p = data + BeginHeader + i * RectBytes;
            const SampleRect current{ReadRect(p), ReadRect(p + 8)};
            if (!ValidRect(current.Padded, width, height) ||
                !ValidRect(current.Content, width, height) ||
                !Contains(current.Padded, current.Content) ||
                current.Content.MaxX - current.Content.MinX < 4 ||
                current.Content.MaxY - current.Content.MinY < 4)
                return Fail();
            for (const auto& s : sprites)
                if (Overlaps(current.Padded, s.Padded))
                    return Fail();
            sprites.push_back(current);
        }
        // All metadata and budget have been checked before allocating.
        Plane.Identity = Expected;
        std::copy_n(data + 50, Plane.HeightRevision.size(), Plane.HeightRevision.begin());
        Plane.Sprites = std::move(sprites);
        Plane.Depth.resize(PlaneBytes(Expected));
        Prefix.assign(data, data + size);
        bAllowedBegin = false;
        bStaging = true;
        return true;
    }
    if (kind == AbortKind)
    {
        if (size != AbortBytes || (!bAllowedBegin && !bStaging))
            return Fail();
        ClearPlane();
        bAllowedBegin = false;
        return true;
    }
    if (!bStaging || bReady)
        return Fail();

    if (kind == RowsKind)
    {
        if (size <= RowsHeader || size > RowsHeader + MaxRowBytes)
            return Fail();
        const auto mip = U16(data + 8), first = U16(data + 10), rows = U16(data + 12);
        if (mip >= Expected.Mips || mip != NextMip || first != NextRow || !rows)
            return Fail();
        const unsigned width = Expected.Width >> mip, height = Expected.Height >> mip;
        if (first >= height || rows > height - first)
            return Fail();
        const auto bytes = std::size_t(width) * rows;
        if (bytes > MaxRowBytes || size != RowsHeader + bytes ||
            Offset > Plane.Depth.size() || bytes > Plane.Depth.size() - Offset)
            return Fail();
        std::copy_n(data + RowsHeader, bytes, Plane.Depth.data() + Offset);
        Offset += bytes;
        NextRow = std::uint16_t(first + rows);
        if (NextRow == height)
        {
            NextRow = 0;
            ++NextMip;
        }
        return true;
    }
    if (kind == CommitKind)
    {
        if (size != CommitBytes || NextMip != Expected.Mips || NextRow ||
            Offset != Plane.Depth.size())
            return Fail();
        Digest digest{};
        if (!Provider(Prefix.data(), Prefix.size(), Plane.Depth.data(), Plane.Depth.size(), digest) ||
            !std::equal(digest.begin(), digest.end(), data + 8))
            return Fail();
        bStaging = false;
        bReady = true;
        std::vector<std::uint8_t>().swap(Prefix);
        return true;
    }
    return Fail();
}
} // namespace McPomHeight
