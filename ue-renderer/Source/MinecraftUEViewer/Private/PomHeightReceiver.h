#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace McPomHeight
{
using Digest = std::array<std::uint8_t, 32>;
constexpr std::uint8_t BeginKind = 59, RowsKind = 60, CommitKind = 61, AbortKind = 62;
constexpr std::uint64_t Capability = std::uint64_t(1) << 37;

struct Rect
{
    std::uint16_t MinX, MinY, MaxX, MaxY;
};
struct SampleRect
{
    Rect Padded, Content;
};

// The caller must supply the currently verified base atlas identity. Clearing
// this expectation on scene/atlas invalidation also clears all height state.
struct Base
{
    std::uint32_t Scene = 0, Generation = 0;
    std::uint16_t Width = 0, Height = 0, Mips = 0;
    Digest Key{};
};

struct ReadyPlane
{
    Base Identity{};
    Digest HeightRevision{};
    std::vector<SampleRect> Sprites;
    // Canonical mip/row order, contiguous; offsets are inferred from Identity.
    std::vector<std::uint8_t> Depth;
};

// Digest implementation is supplied by the platform (UE FSHA256 or independent
// native SHA provider). Return true only after a successful SHA-256 calculation.
// It hashes prefix followed by depth; no implicit framing, endian conversion,
// or digest substitution. The caller owns callback context and lifetime.
using DigestProvider = bool (*)(const std::uint8_t* prefix, std::size_t prefixSize,
                                const std::uint8_t* depth, std::size_t depthSize,
                                Digest& hash);

// Independent staged receiver. An invalid
// in-flight message invalidates staging and ready state. Exactly one explicit
// expectation permits a generation; a failed/replayed transaction cannot retry
// without the caller reasserting the validated base identity.
class Receiver
{
public:
    explicit Receiver(DigestProvider provider, std::size_t memoryBudget);
    bool Expect(const Base& base);
    void Reset();
    bool Accept(std::uint8_t kind, const std::uint8_t* data, std::size_t size);
    const std::vector<SampleRect>& Sprites() const { return Plane.Sprites; }
    const ReadyPlane* Ready() const { return bReady ? &Plane : nullptr; }

private:
    bool Fail();
    void ClearPlane();
    DigestProvider Provider;
    std::size_t Budget;
    Base Expected{};
    bool bExpected = false, bAllowedBegin = false, bStaging = false, bReady = false;
    ReadyPlane Plane{};
    std::vector<std::uint8_t> Prefix;
    std::size_t Offset = 0;
    std::uint16_t NextMip = 0, NextRow = 0;
};

} // namespace McPomHeight
