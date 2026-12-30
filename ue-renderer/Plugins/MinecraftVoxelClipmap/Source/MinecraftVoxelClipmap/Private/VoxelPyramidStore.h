#pragma once

#include "AnvilClipmapSource.h"
#include "MinecraftAnvil.h"

namespace MinecraftVoxelClipmap
{
inline constexpr uint32 PyramidPresent = 1u << 28;
inline constexpr uint32 PyramidWater = 1u << 29;
inline constexpr uint32 PyramidOpaque = 1u << 30;
inline constexpr uint32 PyramidSurface = 1u << 31;
inline constexpr uint32 PyramidSkyMask = 15u << 24;
inline constexpr uint32 PyramidKnownAirSky = 1u << 23;
inline constexpr uint32 PyramidKnownAirBlock = 1u << 22;
// Wet word: RGB palette indices (15), water top drop (5), vegetation (1), saved
// block light (3), sky (4), present, emissive, high block light bit, surface.
inline constexpr uint32 PyramidWetLightMask = (7u << 21) | PyramidOpaque;
inline constexpr uint32 PyramidWetTopMask = 31u << 15;
inline constexpr uint32 PyramidWetVegetation = 1u << 20;
inline constexpr uint32 PyramidWetEmissive = 1u << 29;
// Dry Water word: saved light in bits 0..3, six retained face levels in bits 4..27 (EFace order),
// bit 28 clear and leaf volume coverage in bits 29..31 (zero for non-leaves).
inline constexpr uint32 PyramidDryLightMask = (1u << 28) - 1;
inline constexpr uint32 PyramidDryLeafMask = 7u << 29;
// Bit 29 of SOLID tags dry, unlit detail. In a non-opaque crown the
// low byte is the combined occupancy. In an opaque L1 vertical log it
// records only matching wood. Other solids forbid cutting that log,
// but the matching bits can still prove contact with the next one.
inline constexpr uint32 PyramidLeafShape = 1u << 29;
inline constexpr uint32 PyramidMixedLog = 1u << 8;

inline uint16 GetPyramidLogShape(const FPyramidCell& Cell)
{
    constexpr uint32 Flags = PyramidPresent | PyramidOpaque | PyramidLeafShape;
    return (Cell.Solid & Flags) == Flags ? uint16(Cell.Water) : 0;
}
inline constexpr int32 PyramidCellCount = TileEdge * TileEdge * TileEdge;

uint32 MakePyramidMaterial(uint32 LinearMaterial, uint8 Sky, bool bVegetation, bool bSurface);
uint32 MakePyramidCanonicalMaterial(uint16 VisualIndex, uint16 BiomeTintRGB444, uint8 Sky, bool bOpaque, bool bSurface);
uint32 DecodePyramidMaterial(uint32 Material);
uint32 DecodePyramidWaterWord(uint32 Word);

inline uint32 SelectPyramidMaterial(const FPyramidCell& Cell)
{
    const uint32 Solid = Cell.Solid & PyramidPresent ? Cell.Solid & ~PyramidLeafShape : 0;
    if ((Cell.Water & PyramidPresent) && (!Solid || (Cell.Water & PyramidSurface)))
        return DecodePyramidWaterWord(Cell.Water);
    return Solid;
}

inline uint8 GetPyramidWaterTopDrop(const FPyramidCell& Cell)
{
    return (Cell.Water & PyramidPresent) ? uint8((Cell.Water & PyramidWetTopMask) >> 15) : 0;
}

inline uint32 GetPyramidLight(const FPyramidCell& Cell)
{
    if (Cell.Solid & PyramidLeafShape) return 0;
    return (Cell.Water & PyramidPresent) ? ((Cell.Water >> 21) & 7) | ((Cell.Water >> 27) & 8)
        : Cell.Water & PyramidDryLightMask;
}

inline uint32 GetPyramidLeafCoverage(const FPyramidCell& Cell)
{
    return (Cell.Water & PyramidPresent) ? 0 : Cell.Water >> 29;
}

inline uint8 GetPyramidLeafOctants(const FPyramidCell& Cell)
{
    if (!GetPyramidLeafCoverage(Cell)) return 0;
    return Cell.Solid & PyramidLeafShape ? uint8(Cell.Water) : 0xff;
}

inline void SetPyramidLight(FPyramidCell& Cell, uint32 Light)
{
    if (Cell.Water & PyramidPresent)
    {
        Cell.Water = (Cell.Water & ~PyramidWetLightMask) | ((Light & 7) << 21) | ((Light & 8) << 27);
    }
    else
    {
        if (Cell.Solid & PyramidLeafShape)
        {
            if (!Light) return;
            Cell.Solid &= ~PyramidLeafShape;
        }
        Cell.Water = (Cell.Water & PyramidDryLeafMask) | (Light & PyramidDryLightMask);
    }
}

inline uint8 GetPyramidNeighborSky(const FPyramidCell& Cell)
{
    if ((Cell.Water & PyramidPresent) && (!(Cell.Solid & PyramidPresent) || (Cell.Water & PyramidSurface)))
        return uint8((Cell.Water & PyramidSkyMask) >> 24);
    return Cell.Solid & PyramidOpaque ? 0 : uint8((Cell.Solid & PyramidSkyMask) >> 24);
}
FPyramidCell ReducePyramidCell(const FPyramidCell (&Children)[8], int32 ChildSize = 1);
uint64 GetPyramidMaterialLutHash();

class FVoxelPyramidStore
{
public:
    FVoxelPyramidStore(const FAnvilSourceSettings& Settings, FString ResolvedRegionDirectory, bool bStreaming = false);
    ~FVoxelPyramidStore();

    void Begin(TFunction<bool()> InCancelled, int32 InWorkers);
    FSourceStats End();
    bool ReadBrick(const FTileKey& Key, FPyramidBrick& Brick, FString& Error);
    void VisitColumns(const FIntRect& Bounds, TFunctionRef<void(FIntPoint)> MarkLoaded);
    bool PatchColumns(TConstArrayView<FIntPoint> Requested, TArray<FIntPoint>& Changed, bool& bCoverageChanged);
    bool GetLayoutStamp(const FIntRect& Bounds, uint64& Stamp);
    bool GetBrickStamp(const FTileKey& Key, uint64& Stamp, bool& bGeometry, bool& bOpaque);
    EPyramidBrickLookup QueryStreamBrick(const FTileKey& Key, uint64& Stamp, bool& bGeometry, bool& bOpaque,
        bool bAllowBake, bool bRetainBootstrapSnapshot = false);
    TArray<FIntPoint> PrepareStreamRegionBatch(TConstArrayView<FTileKey> Keys, int32 MaxColdRegions,
        int64 ScratchBudget = MAX_int64, int64* ReservedBytes = nullptr);
    EPyramidBrickLookup ReadPreparedStreamBrick(const FTileKey& Key, FPyramidBrick& Brick);
    TArray<FIntPoint> TakeBootstrapRevalidation() { return MoveTemp(BootstrapRevalidation); }
    void TakeStreamBrickChanges(TArray<FTileKey>& Out);
    TBitArray<>* FindDeferredStreamSaves(FIntPoint Coordinate);
    int64 GetStreamingRegionScratchBytes() const { return StreamingRegionScratch.Load(); }
    void VisitStreamingColumns(const FIntRect& Bounds, TFunctionRef<void(FIntPoint, bool)> MarkColumn);
    // Only verified, pre-terrain protochunks. Missing, unknown or fully generated void columns return false.
    bool HasKnownEmptyColumn(FIntPoint Chunk) const;
    void PatchStreamingColumns(TConstArrayView<FIntPoint> Requested, TArray<FIntPoint>& Changed,
        TArray<FIntPoint>& Deferred, bool& bCoverageChanged);
    const FSourceStats& GetStats() const { return Stats; }
    const FString& GetDirectory() const { return Directory; }

private:
    struct FRegion;
    FRegion& Probe(FIntPoint Coordinate);
    void RefreshHeader(FRegion& Region);
    bool PrepareForStream(FRegion& Region, TConstArrayView<FIntPoint> Forced, bool bRebuild = false);
    int64 RegionScratchReservation(int32 EntryCount) const;
    bool PatchRegion(FIntPoint Coordinate, TConstArrayView<FIntPoint> Forced, TArray<FIntPoint>& Changed, bool& bCoverageChanged);
    bool Prepare(FRegion& Region, TConstArrayView<FIntPoint> Forced, bool bRebuild = false, FSourceStats* Accounting = nullptr);
    bool ReadRegionBrick(FRegion& Region, const FTileKey& Key, FPyramidBrick& Brick);

    const FString AnvilDirectory, Directory;
    const int32 MinY, Height;
    const bool bHasSky, bStreaming;
    TFunction<bool()> Cancelled;
    int32 Workers = 1;
    FCriticalSection RegionIndexLock;
    TMap<FIntPoint, TUniquePtr<FRegion>> Regions;
    FSourceStats Stats;
    TAtomic<int64> StreamingRegionScratch{0};
    TArray<FIntPoint> BootstrapRevalidation;
};
}
