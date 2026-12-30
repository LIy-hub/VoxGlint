#pragma once

#include <cstdint>

namespace BridgeFluid::Environment
{
    // One loaded column at one actual surface. Never project this evidence onto another
    // vertical layer. Zero bed/vegetation/precipitation bits carry no positive evidence.
    // A consumer chooses its own response; the observation has no colours, drag or emission.
    using Word = std::uint32_t;
    enum : Word
    {
        Sky = 1u << 14, Snow = 1u << 15, Rain = 1u << 16, Cold = 1u << 17,
        Free = 1u << 18, Cover = 1u << 19, SandBank = 1u << 20, Valid = 1u << 21
    };
    constexpr Word Sand = 1, Mud = 2, Rock = 3, Gravel = 4, Coral = 5;
    struct FObservation
    {
        Word Source = 0;
        // Matching nonzero generation required for static evidence. Layer slots may change.
        std::uint64_t Token = 0;
        std::uint16_t Group = 0;
        bool Current(std::uint64_t Committed) const
        {
            return (Source & Valid) && Group != 0 && Token && Token == Committed;
        }
        Word Bed() const { return Source & 7; }
        Word Plant() const { return (Source >> 11) & 7; }
        Word IceEdges() const { return (Source >> 3) & 15; }
        Word BankEdges() const { return (Source >> 7) & 15; }
    };

    // Read-only frame conditions in MC horizontal axes. Precipitation is the world intensity,
    // not the camera climate. Use only with the cell's own sky and precipitation evidence.
    struct FClimate
    {
        float WX = 0, WZ = 0, Precipitation = 0, Sun = 0;
    };
}
