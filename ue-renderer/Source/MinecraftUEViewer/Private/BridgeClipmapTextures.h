#pragma once

#include "CoreMinimal.h"
#include "BridgeWire.h"
#include "Containers/ArrayView.h"
#include "Containers/StringView.h"
#include "Engine/Texture2DArray.h"
#include "Templates/Function.h"
#include "UObject/StrongObjectPtr.h"

class UTexture2D;

struct FClipmapRing0FaceLutEntry
{
    // Slice indices into UTexture2DArray (0xFFFF = untextured/fallback to vertex color).
    uint16 TopSlice = 0xFFFF;
    uint16 SideSlice = 0xFFFF;
    uint16 BottomSlice = 0xFFFF;
    uint16 OverlaySlice = 0xFFFF;
    uint32 TintAndFlags = 0; // bits 0..3: TintFaceMask (Top/Side/Bot/Overlay), bit 4: IsLeaves, bit 5: HasOverlay
    uint32 FallbackLinearRGB8 = 0; // Optional average texture RGB in linear space (0 = keep default LUT albedo)
};
static_assert(sizeof(FClipmapRing0FaceLutEntry) == 16);

// Both supported resolutions stay alive across atlas revisions and dimension changes.
struct FBridgeRing0TexturePool
{
    TStrongObjectPtr<UTexture2DArray> Standard;
    TStrongObjectPtr<UTexture2DArray> HighResolution;
    TStrongObjectPtr<UTexture2D> SourceRects;

    void Initialize();
    UTexture2DArray* Upload(int32 Edge, TArray<uint8>&& Pixels, TArray<FLinearColor>&& Rects);
};

class FBridgeClipmapTextureRegistry
{
public:
    static constexpr uint8 FlagIsLeaves = 1u << 0;
    static constexpr uint8 FlagHasSideOverlay = 1u << 1;

    static constexpr uint32 LutTintTop = 1u << 0;
    static constexpr uint32 LutTintSide = 1u << 1;
    static constexpr uint32 LutTintBottom = 1u << 2;
    static constexpr uint32 LutTintOverlay = 1u << 3;
    static constexpr uint32 LutFlagIsLeaves = 1u << 4;
    static constexpr uint32 LutFlagHasOverlay = 1u << 5;

    struct FSpriteRect
    {
        uint16 X = 0;
        uint16 Y = 0;
        uint16 W = 0;
        uint16 H = 0;

        bool IsValid() const { return W > 0 && H > 0; }
        bool operator==(const FSpriteRect& Other) const
        {
            return X == Other.X && Y == Other.Y && W == Other.W && H == Other.H;
        }
    };

    struct FEntry
    {
        int32 KeyOffset = 0;
        int32 KeyLen = 0;
        FSpriteRect Top;
        FSpriteRect Side;
        FSpriteRect Bottom;
        FSpriteRect Overlay;
        uint8 TintFaceMask = 0;
        uint8 Flags = 0;
    };

    void Reset();
    bool ParsePacket(BridgeWire::FReader Reader, int32 Size);

    bool HasEntries() const { return !Entries.IsEmpty(); }
    uint32 GetRevision() const { return Revision; }
    int32 GetEntryCount() const { return Entries.Num(); }
    int32 GetAtlasWidth() const { return ExpectedAtlasWidth; }
    int32 GetAtlasHeight() const { return ExpectedAtlasHeight; }
    FAnsiStringView GetEntryKey(const FEntry& Entry) const;
    TConstArrayView<FEntry> GetEntries() const { return Entries; }

    bool BuildAtlasArray(
        UTexture2D* VoxelAtlas,
        TFunctionRef<int32(FAnsiStringView)> ResolveVisualIndex,
        int32 MaxVisualCount,
        FBridgeRing0TexturePool& Pool,
        TStrongObjectPtr<UTexture2DArray>& OutArray,
        TArray<FClipmapRing0FaceLutEntry>& OutLut) const;

    bool BuildAtlasArray(
        TConstArrayView<uint8> BgraPixels,
        int32 AtlasW,
        int32 AtlasH,
        TFunctionRef<int32(FAnsiStringView)> ResolveVisualIndex,
        int32 MaxVisualCount,
        FBridgeRing0TexturePool& Pool,
        TStrongObjectPtr<UTexture2DArray>& OutArray,
        TArray<FClipmapRing0FaceLutEntry>& OutLut) const;

private:
    TArray<ANSICHAR> KeyStorage;
    TArray<FEntry> Entries;
    int32 ExpectedAtlasWidth = 0;
    int32 ExpectedAtlasHeight = 0;
    uint32 Revision = 0;
};
