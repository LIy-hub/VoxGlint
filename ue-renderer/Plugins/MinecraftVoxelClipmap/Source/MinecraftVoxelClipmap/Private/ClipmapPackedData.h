#pragma once

#include "MinecraftVoxelClipmap.h"
#include "MinecraftAnvil.h"

namespace MinecraftVoxelClipmap
{
inline constexpr uint32 ClipmapMaterialCount = 4096;
inline constexpr uint32 CanonicalVisualIdBase = 1536; // Bank 3 (unused Water|Vegetation combination): 512 Ring-0 textured block IDs.
inline constexpr uint32 CanonicalVisualIdEnd = CanonicalVisualIdBase + uint32(MinecraftAnvil::MaxCanonicalBlockVisuals);
inline constexpr uint32 ClipmapQuadsPerDraw = 65536;
inline constexpr uint32 ClipmapVisibleQuadsPerBlock = 64;
inline constexpr uint16 ClipmapQuadIndices[] = {0, 1, 2, 2, 1, 3};
// Native brick words have a zero step code. The nonzero high bit here chooses
// the two-word DH solid without colliding with a built-in step or light tail.
inline constexpr int32 ClipmapNativeWideBrick = 0;
inline constexpr int32 ClipmapNativeDhSolidBrick = 64;
inline constexpr uint8 ClipmapNativeWideQuadWords = 4;
inline constexpr uint8 ClipmapNativeDhSolidQuadWords = 2;

inline constexpr bool IsClipmapNativeBrick(int32 Word)
{
    return Word == ClipmapNativeWideBrick || Word == ClipmapNativeDhSolidBrick;
}

inline constexpr uint8 ClipmapQuadWordsPerFace(int32 Word)
{
    return Word == ClipmapNativeDhSolidBrick ? ClipmapNativeDhSolidQuadWords
         : Word == ClipmapNativeWideBrick ? ClipmapNativeWideQuadWords : 1;
}

// Match the cubic receiver curve. Levels 0..4 are below 2% of the level-15
// response. Keep the hottest levels separate to preserve the lamp-side peak.
inline uint8 QuantizeClipmapBlockLight(uint8 Level)
{
    constexpr uint8 Levels[] = {0, 0, 0, 0, 0, 6, 6, 6, 8, 8, 10, 10, 12, 12, 14, 15};
    return Levels[FMath::Min<uint8>(Level, 15)];
}

inline int32 GetClipmapBlockLightWordCount(int32 FirstQuad, int32 QuadCount)
{
    return ((FirstQuad & 3) + QuadCount + 3) / 4;
}

// The low nibble is the brightest cell centre in a quad. Each two-bit tangent
// code specifies constant (0), falling (3) or rising (1). U=2,V=0 is reserved
// for coarse solid/water contact, where both light slopes are always zero.
inline constexpr uint8 ClipmapCoarseWaterContact = 0x20;
inline constexpr bool IsClipmapCoarseWaterContact(uint8 Code)
{
    return (Code & 0xf0u) == ClipmapCoarseWaterContact;
}

inline uint8 PackClipmapFaceLight(uint8 Peak, int32 DeltaU, int32 DeltaV)
{
    check(Peak <= 15 && FMath::Abs(DeltaU) <= 1 && FMath::Abs(DeltaV) <= 1);
    return Peak | (uint8(DeltaU & 3) << 4) | (uint8(DeltaV & 3) << 6);
}

// Slabs are page-aligned. Pad the start of each lit brick so the global
// quad index also selects the byte within its light word.
inline int32 PackClipmapBlockLight(TArray<uint32>& Words, int32 FirstQuad, TConstArrayView<uint8> Codes)
{
    const int32 Offset = Words.AddZeroed(GetClipmapBlockLightWordCount(FirstQuad, Codes.Num()));
    for (int32 Index = 0; Index < Codes.Num(); ++Index)
    {
        const int32 Byte = (FirstQuad & 3) + Index;
        Words[Offset + Byte / 4] |= uint32(Codes[Index]) << (8 * (Byte & 3));
    }
    return Offset;
}

inline constexpr uint32 PackedClipmapWaterReceiverStepCode = 3u; // Reserved step code for a 1-block solid brick.

// Keep the 16-byte brick GPU ABI. The low six bits encode the step and receiver flag;
// the high 26 bits rebase a global quad word index into the same slab's light tail.
inline uint32 PackClipmapBrickStepAndLight(int32 SignedVoxelSize, uint32 WordDelta, bool bWaterReceiver = false)
{
    check(SignedVoxelSize >= -16 && SignedVoxelSize <= 16 && FMath::IsPowerOfTwo(FMath::Abs(SignedVoxelSize))
        && (!bWaterReceiver || SignedVoxelSize == 1) && WordDelta < (1u << 26));
    const uint32 StepCode = bWaterReceiver ? PackedClipmapWaterReceiverStepCode : uint32(SignedVoxelSize) & 63u;
    return StepCode | (WordDelta << 6);
}

// In a negative-step (saved water) brick the material does not read vertex AO
// or packed roughness. Use those bits for the two vertical endpoints.
inline uint8 GetPackedSavedWaterTopDrop(const FPackedClipmapQuad& Quad)
{
    return Quad.GetCornerAo() & 31u;
}

inline uint8 GetPackedSavedWaterBottomRise(const FPackedClipmapQuad& Quad)
{
    return (Quad.GetCornerAo() >> 5) | (((Quad.Word1 >> 6) & 3u) << 3);
}

inline float SavedWaterOffsetBlocks(uint8 TopDrop, uint8 BottomRise)
{
    if (TopDrop) return -(float(TopDrop) - 0.875f);
    if (BottomRise) return float(BottomRise) - 0.125f;
    return 0.0f;
}

// Legacy vertices carry a signed fractional-voxel adjustment in the high byte
// of Word1. The highest magnitude bit stores the tile's dyadic scale.
inline float DecodeLegacySavedWaterOffset(uint32 VertexWord, uint32 MaterialWord)
{
    if (!(VertexWord & VertexSaveWater)) return 0.0f;
    const uint32 Code = MaterialWord >> 24;
    const uint32 Magnitude = Code & 127u;
    const uint32 Step = 1u << FMath::FloorLog2(Magnitude);
    const float Fraction = (float(Magnitude - Step) + 0.125f) / float(Step);
    return Code & 128u ? 1.0f - Fraction : -Fraction;
}

inline bool IsCanonicalVisualMaterialId(uint32 Id)
{
    return Id >= CanonicalVisualIdBase && Id < CanonicalVisualIdEnd;
}

inline int32 CanonicalVisualIndexFromMaterialId(uint32 Id)
{
    return IsCanonicalVisualMaterialId(Id) ? int32(Id - CanonicalVisualIdBase) : INDEX_NONE;
}

inline uint16 MakeCanonicalVisualMaterialId(uint16 VisualIndex)
{
    return uint16(CanonicalVisualIdBase + VisualIndex);
}

enum EPackedClipmapMaterial : uint32
{
    PackedWater = 1,
    PackedVegetation = 2,
    PackedEmissive = 4
};

struct FPackedClipmapMaterialGpu
{
    uint32 LinearAlbedoRGB8;
    uint32 Properties; // Roughness UNORM8, perturbation UNORM8, then EPackedClipmapMaterial.
};
static_assert(sizeof(FPackedClipmapMaterialGpu) == 8);

inline FPackedClipmapMaterialGpu GetPackedClipmapMaterial(uint32 Id)
{
    if (IsCanonicalVisualMaterialId(Id))
    {
        const MinecraftAnvil::FCanonicalBlockVisualProps Props =
            MinecraftAnvil::GetCanonicalBlockVisualProps(int32(Id - CanonicalVisualIdBase));
        const uint32 Flags = (Props.bVegetation ? PackedVegetation : 0u) | (Props.bEmissive ? PackedEmissive : 0u);
        const uint8 Variation = Props.bVegetation ? 18 : 9;
        return {Props.LinearAlbedoRGB8, uint32(Props.Roughness) | (uint32(Variation) << 8) | (Flags << 16)};
    }
    const uint32 Flags = Id >> 9;
    const uint8 Variation = Flags & PackedWater ? 5 : Flags & PackedVegetation ? 18 : 9;
    const uint32 Roughness = (((Id >> 6) & 7) * 255 + 3) / 7;
    const uint32 R = (Id & 3) * 64 + 63;
    const uint32 G = ((Id >> 2) & 3) * 64 + 63;
    const uint32 B = ((Id >> 4) & 3) * 64 + 63;
    return {R | (G << 8) | (B << 16), Roughness | (uint32(Variation) << 8) | (Flags << 16)};
}

inline uint16 GetPackedClipmapMaterialId(uint32 LinearMaterial, bool bVegetation)
{
    const uint32 Flags = ((LinearMaterial & MaterialWater) ? PackedWater : 0)
        | (bVegetation ? PackedVegetation : 0) | ((LinearMaterial & MaterialEmissive) ? PackedEmissive : 0);
    const uint32 Roughness = (((LinearMaterial >> 24) & 31) * 7 + 15) / 31;
    return ((LinearMaterial >> 6) & 3) | (((LinearMaterial >> 14) & 3) << 2)
        | (((LinearMaterial >> 22) & 3) << 4) | (Roughness << 6) | (Flags << 9);
}

inline uint16 GetPackedClipmapBiomeTint(uint32 LinearMaterial)
{
    // Anvil supplies biome-modulated linear RGB. Keep its high bits in the global
    // albedo LUT and quantize the residual in perceptual space for each face.
    uint16 Tint = 0;
    for (int32 Channel = 0; Channel < 3; ++Channel)
    {
        const uint32 Color = (LinearMaterial >> (8 * Channel)) & 255;
        const float Albedo = float(Color | 63);
        const uint16 Index = FMath::RoundToInt(15.0f * FMath::Sqrt(Color / Albedo));
        Tint |= Index << (4 * Channel);
    }
    return Tint;
}

// Keep in sync with ClipmapQuadVertexFactory.ush. The shared indices connect slots
// 1 and 2. Rotate their logical corner IDs to match the Legacy AO diagonal.
inline uint8 GetPackedClipmapCorner(uint8 Ao, EFace Face, uint32 Slot)
{
    const uint8 A = Ao & 3, B = (Ao >> 2) & 3, C = (Ao >> 4) & 3, D = Ao >> 6;
    if ((uint8(Face) & 1) && (Slot == 1 || Slot == 2))
    {
        Slot = 3 - Slot;
    }
    constexpr uint8 Corners[] = {0, 1, 3, 2};
    return (Corners[Slot] + (A + C <= B + D)) & 3;
}
}
