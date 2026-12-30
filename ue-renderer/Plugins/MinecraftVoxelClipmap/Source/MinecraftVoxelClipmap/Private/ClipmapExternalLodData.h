#pragma once

#include "ClipmapExternalLod.h"
#include "Hash/Blake3.h"
#include "ClipmapPackedData.h"
#include "ClipmapSunOcclusion.h"
#include "ClipmapVoxyWaterEdge.h"

namespace MinecraftVoxelClipmap
{
inline constexpr uint16 ExternalLodMissingColumn = 0xffff;
inline constexpr uint16 ExternalLodWaterUnits = 4096;
inline constexpr uint8 ExternalLodConfigureFluidCorners = 1 << 0;
inline constexpr uint8 ExternalLodConfigureVoxyModels = 1 << 1;
inline constexpr uint8 ExternalLodCornerSolid = 1 << 2;

inline int32 DistantHorizonsRootDetail(int32 RequestedChunks)
{
    // DH QuadTree uses the view diameter in blocks. Its native section detail
    // adds six bits for the 64-by-64 sample grid, independent of wire subpages.
    const uint32 Diameter = uint32(FMath::Clamp(RequestedChunks, MinRadiusChunks, MaxRadiusChunks)) * (2 * ChunkEdge);
    return int32(FMath::FloorLog2(Diameter)) - 6;
}

inline bool UsesDistantHorizonsRootGuard(const FExternalLodConfig& Config)
{
    // At low radii the DH root can be the requested leaf (e.g. CHUNK at 32).
    // The wire does not carry that local resolution setting.
    return Config.Source == EExternalLodSource::DistantHorizons && Config.Radius >= 256;
}

inline bool IsRenderableExternalLodDetail(const FExternalLodConfig& Config, uint8 Detail)
{
    // The P2 DH roots always need refinement. Upstream LodQuadTree disables
    // these roots when the children aren't ready, rather than using root geometry as fallback.
    return !UsesDistantHorizonsRootGuard(Config) || Detail < DistantHorizonsRootDetail(Config.Radius);
}

enum class EExternalLodRecord : uint8 { Configure = 1, Dictionary, Upsert, Remove, VoxyModel, VoxyModelBinding, VoxyModelTint };

struct FExternalLodCoalescingWindow
{
    static constexpr double MaxWaitSeconds = 0.025;
    static constexpr int32 DirtyPageLimit = 256;
    static constexpr int64 AdditionalPageBytes = 8ll * 1024 * 1024;

    bool TryOpen(bool bCommittedEpoch, bool bFullDrain, int32 DirtyPages, double Now)
    {
        if (IsOpen() || !bCommittedEpoch || !bFullDrain || DirtyPages <= 0 || DirtyPages >= DirtyPageLimit) return false;
        Deadline = Now + MaxWaitSeconds;
        return true;
    }

    bool IsOpen() const { return Deadline.IsSet(); }
    bool ShouldWait(double Now, uint64 Available, bool bConfigureWaiting) const
    {
        return Deadline.IsSet() && !bConfigureWaiting && Available < ExternalLodSlotCount && Now < *Deadline;
    }

    void Reset() { Deadline.Reset(); }

private:
    TOptional<double> Deadline;
};

struct FExternalLodKey
{
    FIntVector Origin = FIntVector::ZeroValue;
    uint8 Detail = 0;
    bool operator==(const FExternalLodKey&) const = default;
    friend uint32 GetTypeHash(const FExternalLodKey& Key) { return HashCombine(GetTypeHash(Key.Origin), Key.Detail); }
};

struct FExternalLodAppearance
{
    uint32 Block, Biome;
    uint8 Light, Flags;
    uint16 WaterTop;

    bool IsSolid() const { return (Flags & 1) != 0; }
    bool IsWater() const { return (Flags & 2) != 0; }
    bool IsCornerSolid() const { return (Flags & ExternalLodCornerSolid) != 0; }
    bool operator==(const FExternalLodAppearance&) const = default;
    friend uint32 GetTypeHash(const FExternalLodAppearance& Value)
    {
        return HashCombineFast(HashCombineFast(Value.Block, Value.Biome),
            uint32(Value.Light) | (uint32(Value.Flags) << 8) | (uint32(Value.WaterTop) << 16));
    }
};
static_assert(sizeof(FExternalLodAppearance) == 12);

struct FExternalLodSpan
{
    uint16 Begin, End;
    uint32 Block, Biome;
    uint8 Light, Flags;
    uint16 WaterTop;

    bool IsSolid() const { return (Flags & 1) != 0; }
    bool IsWater() const { return (Flags & 2) != 0; }
    bool IsCornerSolid() const { return (Flags & ExternalLodCornerSolid) != 0; }
    FExternalLodAppearance Appearance() const { return {Block, Biome, Light, Flags, WaterTop}; }
    bool operator==(const FExternalLodSpan&) const = default;
};
static_assert(sizeof(FExternalLodSpan) == 16);

struct FExternalLodColumn
{
    int32 First;
    uint16 Count;
    bool operator==(const FExternalLodColumn&) const = default;
};

namespace VoxyColumnPacking
{
inline constexpr int32 Edge = 32;
inline constexpr int32 ColumnCount = Edge * Edge;
inline constexpr int32 KnownBytes = ColumnCount / 8;
// The original column directory ends with a sentinel span index. Its alignment
// padding now holds the record stride. Indexed pages append their palette last.
inline constexpr int32 EndOffset = KnownBytes + ColumnCount * sizeof(uint16);
inline constexpr int32 StrideOffset = EndOffset + sizeof(uint16);
inline constexpr int32 SpanOffset = (StrideOffset + 1 + 7) & ~7;
inline constexpr int32 EndpointBits = 10;
inline constexpr uint32 MaxBlock = (1u << 20) - 1;
inline constexpr uint32 MaxBiome = (1u << 11) - 1;
static_assert(ColumnCount * Edge <= MAX_uint16 && ExternalLodWaterUnits == (1u << 12));
static_assert(Edge * Edge == (1 << EndpointBits) && SpanOffset == 2184);

inline bool IsKnown(const uint8* Data, int32 Index)
{
    return (Data[Index >> 3] & (1u << (Index & 7))) != 0;
}

template <typename T> T Load(const uint8* Data)
{
    T Value;
    FMemory::Memcpy(&Value, Data, sizeof(Value));
    return Value;
}
}

// Borrows an immutable column. DH carries the previous endpoint while walking
// that column; each packed Voxy span has both endpoints.
class FExternalLodColumnReader
{
public:
    uint16 GetCount() const { return Remaining; }
    bool IsKnown() const { return Remaining != ExternalLodMissingColumn; }
    bool HasSpans() const { return IsKnown() && Remaining != 0; }
    FExternalLodSpan Next()
    {
        check(HasSpans());
        --Remaining;
        if (Raw) return *Raw++;
        if (VoxyDetail == MAX_uint8) return NextPacked();

        if (SpanBytes != sizeof(uint64))
        {
            uint32 Ref = VoxyColumnPacking::Load<uint16>(Packed);
            if (SpanBytes == 3) Ref |= uint32(Packed[2]) << 16;
            Packed += SpanBytes;
            const auto Value = VoxyColumnPacking::Load<FExternalLodAppearance>(
                Materials + (Ref >> VoxyColumnPacking::EndpointBits) * sizeof(FExternalLodAppearance));
            return {uint16((Ref & 31) << VoxyDetail), uint16((((Ref >> 5) & 31) + 1) << VoxyDetail),
                Value.Block, Value.Biome, Value.Light, Value.Flags, Value.WaterTop};
        }
        const uint64 Word = VoxyColumnPacking::Load<uint64>(Packed);
        Packed += sizeof(Word);
        const uint8 Flags = uint8((Word >> 18) & 7);
        const uint16 WaterTop = (Flags & 2) ? uint16(((Word >> 21) & 4095) + 1) : 0;
        return {uint16((Word & 31) << VoxyDetail), uint16((((Word >> 5) & 31) + 1) << VoxyDetail),
            uint32((Word >> 33) & VoxyColumnPacking::MaxBlock), uint32(Word >> 53), uint8((Word >> 10) & 255),
            Flags, WaterTop};
    }

private:
    friend struct FExternalLodPage;
    FExternalLodSpan NextPacked();

    const FExternalLodSpan* Raw = nullptr;
    const uint8* Packed = nullptr;
    const uint8* Materials = nullptr;
    const uint8* LightRefs = nullptr;
    uint16 Remaining = ExternalLodMissingColumn, PreviousEnd = 0, Height = 0;
    uint8 SpanBytes = 0, AppearanceBits = 0, MaterialBits = 0, VoxyDetail = MAX_uint8;
    bool bExplicitBegin = false;
};

struct FExternalLodMaterialKey
{
    uint32 Block, Biome; // Block zero denotes water. Biome zero is unspecified by the source.
    bool operator==(const FExternalLodMaterialKey&) const = default;
    friend uint32 GetTypeHash(const FExternalLodMaterialKey& Key) { return HashCombine(Key.Block, Key.Biome); }
};

struct FExternalLodCoveragePageSnapshot;

struct FExternalLodPage
{
    FExternalLodKey Key;
    uint64 Revision = 0;
    uint16 Width = 0, Depth = 0, Height = 0;
    uint8 Flags = 0, Children = 0;
    TArray<FExternalLodColumn> Columns;
    TArray<FExternalLodSpan> Spans;
    TArray<uint8> PackedColumns;
    TArray<FExternalLodMaterialKey> MaterialKeys;
    TSharedPtr<const FExternalLodCoveragePageSnapshot, ESPMode::ThreadSafe> Coverage;
    int64 Covered = 0, Empty = 0, Missing = 0, Water = 0, Waterbed = 0;

    int32 Step() const { return 1 << Key.Detail; }
    FIntVector Max() const { return Key.Origin + FIntVector(Width * Step(), Height, Depth * Step()); }
    int32 NumColumns() const { return int32(Width) * Depth; }
    int64 GetBytes() const;
    bool HasSameContents(const FExternalLodPage& Other) const;
    bool CompactDistantHorizons();
    bool CompactVoxy();
    bool IsKnownColumn(int32 Index) const;

    FExternalLodColumnReader ReadColumn(int32 Index) const
    {
        if (!PackedColumns.IsEmpty())
            return Width == VoxyColumnPacking::Edge ? ReadPackedVoxyColumn(Index) : ReadPackedDhColumn(Index);
        const auto& Column = Columns[Index];
        FExternalLodColumnReader Reader;
        Reader.Remaining = Column.Count;
        if (Reader.HasSpans()) Reader.Raw = &Spans[Column.First];
        return Reader;
    }

    FExternalLodColumnReader At(int32 X, int32 Z) const
    {
        const FIntVector O = Key.Origin;
        if (X < O.X || Z < O.Z || X >= O.X + Width * Step() || Z >= O.Z + Depth * Step()) return {};
        return ReadColumn(((Z - O.Z) >> Key.Detail) * Width + ((X - O.X) >> Key.Detail));
    }

private:
    FExternalLodColumnReader ReadPackedDhColumn(int32 Index) const;
    FExternalLodColumnReader ReadPackedVoxyColumn(int32 Index) const
    {
        check(Index >= 0 && Index < VoxyColumnPacking::ColumnCount);
        FExternalLodColumnReader Reader;
        const uint8* Data = PackedColumns.GetData();
        if (!VoxyColumnPacking::IsKnown(Data, Index)) return Reader;

        const uint8* Offsets = Data + VoxyColumnPacking::KnownBytes + Index * sizeof(uint16);
        const uint16 First = VoxyColumnPacking::Load<uint16>(Offsets);
        const uint16 Last = VoxyColumnPacking::Load<uint16>(Offsets + sizeof(uint16));
        Reader.Remaining = Last - First;
        Reader.SpanBytes = Data[VoxyColumnPacking::StrideOffset];
        const auto* Records = Data + VoxyColumnPacking::SpanOffset;
        Reader.Packed = Records + First * Reader.SpanBytes;
        Reader.Materials = Records + VoxyColumnPacking::Load<uint16>(Data + VoxyColumnPacking::EndOffset) * Reader.SpanBytes;
        Reader.VoxyDetail = Key.Detail;
        return Reader;
    }
};

// A changed page can affect a neighbor only if some changed sample and
// some receiving sample can both win finest-page ownership. Test both
// directions, keeping a block of seam space for side faces and fluid corners.
template <typename Lookup>
bool VoxyPageDependency(const FExternalLodKey& Changed, FIntVector Min, FIntVector Max,
    const FExternalLodPage& Neighbor, Lookup&& FindPage)
{
    if (Neighbor.Key == Changed) return true;
    const auto Exposed = [&](uint8 Detail, FIntVector Lo, FIntVector Hi)
    {
        if (Detail == 0) return true;
        constexpr int32 Edge = VoxyColumnPacking::Edge;
        Lo.X &= -Edge;
        Lo.Y &= -Edge;
        Lo.Z &= -Edge;
        for (int32 Y = Lo.Y; Y < Hi.Y; Y += Edge)
            for (int32 Z = Lo.Z; Z < Hi.Z; Z += Edge)
                for (int32 X = Lo.X; X < Hi.X; X += Edge)
                {
                    bool bCovered = false;
                    for (int32 Level = Detail - 1; Level >= 0; --Level)
                    {
                        const int32 Mask = -(Edge << Level);
                        const FExternalLodKey Key{{X & Mask, Y & Mask, Z & Mask}, uint8(Level)};
                        // Never rely on the old coverage of the page being removed/replaced.
                        if (Key == Changed) continue;
                        const auto* Page = FindPage(Key);
                        if (Page && Page->Covered == Page->NumColumns())
                        {
                            bCovered = true;
                            break;
                        }
                    }
                    if (!bCovered) return true;
                }
        return false;
    };
    const FIntVector Halo(1);
    const FIntVector OtherMin = Neighbor.Key.Origin, OtherMax = Neighbor.Max();
    return Exposed(Changed.Detail, Min.ComponentMax(OtherMin - Halo), Max.ComponentMin(OtherMax + Halo))
        && Exposed(Neighbor.Key.Detail, OtherMin.ComponentMax(Min - Halo), OtherMax.ComponentMin(Max + Halo));
}

inline constexpr uint32 ExternalLodVoxyMaxModelId = 65536;
inline constexpr int32 ExternalLodVoxyTextureBytes = 8160;

struct FExternalLodVoxyModel
{
    uint32 Id = 0, FlagsA = 0, StaticTint = 0;
    uint64 Metadata = 0;
    uint32 Faces[6]{};
    uint16 GpuSlot = 0;
    FBlake3Hash TextureHash;
    TSharedPtr<const TArray<uint8>, ESPMode::ThreadSafe> Rgba;

    // ModelQueries face bytes are in the source direction order.
    uint8 FaceMetadata(uint8 SourceFace) const { return uint8(Metadata >> (8 * SourceFace)); }
    bool FaceExists(uint8 SourceFace) const { return FaceMetadata(SourceFace) != 0xff; }
    bool FaceOccludes(uint8 SourceFace) const { return FaceExists(SourceFace) && (FaceMetadata(SourceFace) & 1); }
    bool UsesBiomeLut() const { return (FlagsA & 2) != 0; }
    bool IsTranslucent() const { return (FlagsA & 4) != 0; }
    bool IsShaded() const { return (FlagsA & 8) != 0; }
    bool IsDoubleSided() const { return (Metadata & (1ull << 50)) != 0; }
    bool CullsSame() const { return (Metadata & (1ull << 53)) != 0; }
    bool IsFullyOpaque() const { return (Metadata & (1ull << 54)) != 0; }
    uint8 LightEmission() const { return uint8((Metadata >> 55) & 15); }
    bool HasSameContents(const FExternalLodVoxyModel& Other) const;
};

using FExternalLodVoxyModelPtr = TSharedPtr<const FExternalLodVoxyModel, ESPMode::ThreadSafe>;

struct FExternalLodVoxyModelCatalog
{
    TMap<uint32, FExternalLodVoxyModelPtr> Models;
    TMap<uint32, uint32> Bindings;
    TMap<uint64, uint32> Tints;
    TArray<uint32> SlotToModel;

    static uint64 TintKey(uint32 Model, uint32 Biome) { return (uint64(Model) << 32) | Biome; }
    const uint32* FindTint(uint32 Model, uint32 Biome) const { return Tints.Find(TintKey(Model, Biome)); }
    const FExternalLodVoxyModelPtr* FindBlock(uint32 Block) const
    {
        const uint32* Model = Bindings.Find(Block);
        return Model ? Models.Find(*Model) : nullptr;
    }
};

struct FExternalLodDictionary
{
    TMap<uint32, FString> Blocks, Biomes;
    FExternalLodVoxyModelCatalog Voxy;
};

struct FExternalLodVoxyModelUploads
{
    uint32 WorldSerial = 0, Epoch = 0;
    TArray<FExternalLodVoxyModelPtr> Models;
};

struct FExternalLodDecoded
{
    EExternalLodRecord Kind{};
    EExternalLodSource Source{};
    uint8 Detail = 0, Flags = 0;
    uint32 World = 0, Epoch = 0;
    uint64 Revision = 0;
    FIntVector Origin = FIntVector::ZeroValue;
    uint16 Width = 0, Depth = 0, Height = 0, Count = 0;
    uint32 Aux = 0;
    FString Dimension;
    FExternalLodDictionary Entries;
    FExternalLodPage Page;
};

// Decode into temporary storage. Invalid records never mutate the accepted dictionary or pages.
bool ReadExternalLodHeader(TConstArrayView<uint8> Slot, FExternalLodDecoded& Out, uint32& UsedBytes);
bool DecodeExternalLodRecord(TConstArrayView<uint8> Bytes, const FExternalLodConfig& Config,
    const FExternalLodDictionary& Dictionary, FExternalLodDecoded& Out);

struct FExternalLodMesh
{
    FExternalLodKey Key;
    uint64 WatchedRevision = 0;
    FBox WorldBounds{ForceInit};
    TSharedPtr<const FExternalLodCoveragePageSnapshot, ESPMode::ThreadSafe> Coverage;
    TArray<FPackedTileMesh, TInlineAllocator<1>> Pieces;
    FClipmapSunTile::FPtr SunTile;
    FClipmapVoxySurfaceTile::FPtr VoxySurface;
    int32 SolidFaces = 0, WaterFaces = 0, SlopedWaterFaces = 0;
    int64 UnresolvedBlocks = 0, UnresolvedBiomes = 0, StagingBytes = 0;
    int32 UnresolvedVoxyModels = 0;
    int64 PackedBudgetExceededBytes = 0;

    int64 GetAllocatedSize() const
    {
        int64 Bytes = Pieces.GetAllocatedSize();
        for (const auto& Piece : Pieces) Bytes += Piece.GetAllocatedSize();
        return Bytes + (SunTile ? SunTile->GetAllocatedSize() : 0)
            + (VoxySurface ? sizeof(FClipmapVoxySurfaceTile) : 0);
    }
};

// A deferred, invisible bootstrap may accept a mesh without taking ownership of rendering.
// Visible batches only succeed after their slot publication reaches the render thread.
struct FExternalLodBatchFeedback
{
    enum class EState : uint8 { Pending, Accepted, Cancelled, ArenaCapacity, BootstrapCpuCapacity };
    TAtomic<EState> State{EState::Pending};
    int64 RequiredBytes = 0, AvailableBytes = 0;
    uint64 ArenaReleaseSequence = 0;
    FExternalLodArenaSpace ArenaRequired;
};

struct FExternalLodRenderBatch
{
    ~FExternalLodRenderBatch();
    void Resolve(FExternalLodBatchFeedback::EState Result, int64 RequiredBytes = 0, int64 AvailableBytes = 0,
        uint64 ArenaReleaseSequence = 0, FExternalLodArenaSpace ArenaRequired = {});
    void AcknowledgePublication();

    FExternalLodConfig Config;
    uint64 Revision = 0;
    double ConfiguredAt = 0.0;
    int64 ReservedMeshBytes = 0;
    TArray<FExternalLodMesh> Meshes;
    TArray<FExternalLodVoxyModelPtr> VoxyModels;
    TSharedPtr<FExternalLodBatchFeedback, ESPMode::ThreadSafe> Feedback;
    bool bFeedbackPosted = false;
};

inline constexpr uint32 ExternalLodQuadStride = ClipmapNativeWideQuadWords;
inline constexpr uint32 ExternalLodQuadWaterHeights = 1u << 24; // Upper byte of the packed color word.
inline constexpr uint32 ExternalLodQuadWaterReceiver = 1u << 25;
inline constexpr uint32 ExternalLodQuadVoxyModel = 1u << 26;
inline constexpr uint32 ExternalLodQuadVoxyShaded = 1u << 27;
inline constexpr uint32 ExternalLodQuadVoxyDoubleSided = 1u << 28;
inline constexpr uint32 ExternalLodQuadVoxyTranslucent = 1u << 29;
inline constexpr uint32 ExternalLodQuadVoxyMergedCutout = 1u << 30;
inline constexpr uint32 ExternalLodQuadVoxyLeaf = 1u << 31;
// The two layouts are disjoint. Models keep their tint in word 1, ordinary
// solids store RGB in the low bits and have no Voxy shading metadata.
inline constexpr uint32 ExternalLodModelWaterContact = 1u;
inline constexpr uint32 ExternalLodSolidWaterContact = 1u << 27;
inline constexpr int32 ExternalLodVoxyModelUnits = 64;

inline bool CanPackExternalLodDhSolid(uint8 Detail, const FIntVector& Min, const FIntVector& Max, FPackedClipmapQuad Visual)
{
    if (Detail > 4 || (Visual.Word0 & (ExternalLodQuadWaterHeights | ExternalLodQuadVoxyModel)) || (Visual.Word1 & (1u << 31)))
        return false;
    const int32 Edge = 8 << Detail;
    return Min.GetMin() >= 0 && Min.X <= Max.X && Min.Y <= Max.Y && Min.Z <= Max.Z
        && Max.X <= Edge && Max.Z <= Edge && Max.Y <= int32(MAX_uint16) * ExternalLodWaterUnits
        && !((Min.Y | Max.Y) & (ExternalLodWaterUnits - 1));
}

inline FPackedClipmapQuad PackExternalLodDhSolidBounds(const FIntVector& Min, const FIntVector& Max)
{
    return {uint32(Min.X) | (uint32(Min.Z) << 8) | (uint32(Max.X) << 16) | (uint32(Max.Z) << 24),
        uint32(Min.Y / ExternalLodWaterUnits) | (uint32(Max.Y / ExternalLodWaterUnits) << 16)};
}

// Expands for CPU consumers that already handle the wide native format. The
// source index and the brick start are storage addresses in uint2 units.
inline const FPackedClipmapQuad* ReadExternalLodQuad(const FPackedTileMesh& Piece, const FPackedClipmapBrick& Brick,
    int32 Face, FPackedClipmapQuad (&Wide)[ExternalLodQuadStride])
{
    checkSlow(IsClipmapNativeBrick(Brick.Gpu.SignedVoxelSize) && Face >= 0 && Face < Brick.QuadCount);
    const int32 Stride = ClipmapQuadWordsPerFace(Brick.Gpu.SignedVoxelSize);
    const int32 At = Brick.FirstQuad + Face * Stride;
    checkSlow(At >= 0 && At + Stride <= Piece.Quads.Num());
    const auto* Source = Piece.Quads.GetData() + At;
    if (Stride == ClipmapNativeWideQuadWords) return Source;
    const uint32 XZ = Source[0].Word0, Y = Source[0].Word1;
    Wide[0] = {XZ & 255u, (XZ >> 8) & 255u};
    Wide[1] = {(XZ >> 16) & 255u, XZ >> 24};
    Wide[2] = {(Y & 65535u) * ExternalLodWaterUnits, (Y >> 16) * ExternalLodWaterUnits};
    Wide[3] = Source[1];
    return Wide;
}

inline uint8 ExternalLodVoxyFace(EFace Face)
{
    constexpr uint8 Directions[] = {5, 4, 1, 0, 3, 2};
    return Directions[uint8(Face)];
}

// Model input uses the same stride and page origin as the ordinary native face.
// Voxy local XYZ endpoints are unsigned Q6, independent of the world origin.
inline void DecodeExternalLodVoxyBounds(const FPackedClipmapQuad* Data, FVector& Min, FVector& Max)
{
    constexpr double Unit = 1.0 / ExternalLodVoxyModelUnits;
    Min = FVector(Data[0].Word0 & 65535u, Data[1].Word0 & 65535u, Data[0].Word0 >> 16u) * Unit;
    Max = FVector(Data[0].Word1 & 65535u, Data[1].Word0 >> 16u, Data[0].Word1 >> 16u) * Unit;
}

FExternalLodMesh BuildExternalLodPage(const FExternalLodConfig& Config, const FExternalLodPage& Page,
    TConstArrayView<const FExternalLodPage*> Neighbors, const FExternalLodDictionary& Dictionary,
    MinecraftAnvil::FDynamicMaterialRegistry* Materials, int64 MaxPackedBytes = MAX_int64);
bool HasExternalLodDrawableFace(const FExternalLodMesh& Mesh, const FIntRect& DrawChunks,
    const TMap<FIntPoint, uint32>& LoadedSections, int32 MinY);
}
