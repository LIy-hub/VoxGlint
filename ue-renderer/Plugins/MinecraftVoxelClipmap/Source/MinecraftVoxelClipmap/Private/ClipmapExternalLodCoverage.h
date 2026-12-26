#pragma once

#include "CoreMinimal.h"

namespace MinecraftVoxelClipmap
{
enum class EExternalLodCoverageFootprint : uint8 { Circle, Square };

struct FExternalLodCoverageQuery
{
    FIntPoint CenterBlock = FIntPoint::ZeroValue;
    int32 InnerRadius = 0, OuterRadius = 0; // Block centers. A positive inner radius excludes its boundary.
    int32 MinY = 0, Height = 0;
    uint8 MaxDetail = 0;
    EExternalLodCoverageFootprint Footprint = EExternalLodCoverageFootprint::Circle;
};

struct FExternalLodCoveragePage
{
    FIntVector Origin = FIntVector::ZeroValue;
    int32 Height = 0;
    uint8 Detail = 0, EdgeInSamples = 0;
    // Z-major native columns. A set bit includes both air and solid in the page's Y range.
    // An empty view means every column is known.
    TConstArrayView<uint64> KnownColumns;
};

enum class EExternalLodCoverageError : uint8 { None, InvalidQuery, InvalidPage, ConflictingPage, CapacityExceeded };

struct FExternalLodCoverageResult
{
    EExternalLodCoverageError Error = EExternalLodCoverageError::None;
    int64 RequiredColumns = 0, RequiredVolume = 0;
    int64 NativeFullHeightColumns = 0, NativeVolume = 0;
    int64 FullHeightColumns = 0, KnownVolume = 0;
    int64 FullHeightColumnsAtDetail = 0, KnownVolumeAtDetail = 0;
    TOptional<FIntVector> FirstMissing, FirstTooCoarse;
};

// Pages are the current committed snapshots of one source and epoch. Near masks have
// one bit per 16-block section from Query.MinY. Call off the game/render threads.
FExternalLodCoverageResult MeasureExternalLodCoverage(const FExternalLodCoverageQuery& Query,
    TConstArrayView<FExternalLodCoveragePage> Pages, const TMap<FIntPoint, uint32>& NearSections);
}
