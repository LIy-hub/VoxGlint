#include "PyramidLayoutCache.h"
#include "PyramidCacheRead.h"

#include "ClipmapArena.h"
#include "GenericPlatform/GenericPlatformFile.h"
#include "MinecraftAnvil.h"

namespace MinecraftVoxelClipmap
{
namespace
{
DEFINE_LOG_CATEGORY_STATIC(LogPyramidLayout, Log, All);
constexpr uint32 LayoutVersion = 15; // Includes retained L1 log geometry.
constexpr char LayoutMagic[8] = {'V', 'G', 'L', 'O', 'D', '0', '0', '1'};
constexpr int32 MaxPackedLayoutFileBytes = 256 * 1024 * 1024;

#pragma pack(push, 1)
struct FStoredLayout
{
    char Magic[8]{};
    uint32 Version = LayoutVersion;
    int32 X = 0, Z = 0, MinY = 0, Height = 0, OuterLod = 0;
    int32 Radius = 0, Density = 0, MaxVoxel = 0;
    int32 DistanceBytes = 0, EdgeInner = 0, TileCount = 0;
    int64 PayloadBytes = 0;
    uint64 RegionStamp = 0, DataHash = 0;
};

struct FStoredBounds
{
    float Min[3], Max[3];

    static FStoredBounds From(const FBox3f& B)
    {
        return {{B.Min.X, B.Min.Y, B.Min.Z}, {B.Max.X, B.Max.Y, B.Max.Z}};
    }

    bool Decode(FBox3f& B) const
    {
        for (int32 A = 0; A < 3; ++A)
            if (!FMath::IsFinite(Min[A]) || !FMath::IsFinite(Max[A]) || Min[A] > Max[A]
                || Min[A] < -33 || Max[A] > 33) return false;
        B = FBox3f(FVector3f(Min[0], Min[1], Min[2]), FVector3f(Max[0], Max[1], Max[2]));
        return true;
    }
};

struct FStoredTile
{
    int32 X, Y, Z, Lod;
    int32 Quads, SubBricks, LightWords;
    FXxHash128 Hash;
    FStoredBounds Bounds;
};

struct FStoredSubBrick
{
    int32 X, Y, Z, Step;
    int32 Count, Channel, LightWordOffset;
    uint32 WaterReceiver;
    FStoredBounds Bounds;
};
#pragma pack(pop)

bool ReadLayout(IFileHandle& File, FStoredLayout& Header)
{
    return File.Read(reinterpret_cast<uint8*>(&Header), sizeof(Header))
        && FMemory::Memcmp(Header.Magic, LayoutMagic, sizeof(LayoutMagic)) == 0 && Header.Version == LayoutVersion;
}

class FLayoutBytes
{
public:
    FLayoutBytes(IFileHandle& InFile, int64 InSize) : File(InFile), Size(InSize) {}

    bool Read(void* Out, int64 Length)
    {
        if (Length < 0 || Length > Remaining()) return false;
        if (Length)
        {
            if (!File.Read(static_cast<uint8*>(Out), Length)) return false;
            Hash.Update(Out, Length);
        }
        Offset += Length;
        return true;
    }

    template <typename T>
    bool Read(T& Value) { return Read(&Value, sizeof(T)); }

    int64 Remaining() const { return Size - Offset; }
    uint64 GetHash() const { return Hash.Finalize().Hash; }

private:
    IFileHandle& File;
    FXxHash64Builder Hash;
    int64 Size;
    int64 Offset = 0;
};

bool DecodeLightRange(const FStoredSubBrick& Sub, int32 FirstQuad, int32 TotalWords, int32& NextLightWord)
{
    if (Sub.LightWordOffset == INDEX_NONE) return true;
    if (Sub.Channel != int32(EChannel::Solid) || Sub.LightWordOffset != NextLightWord) return false;
    const int32 Words = GetClipmapBlockLightWordCount(FirstQuad, Sub.Count);
    if (Words > TotalWords - NextLightWord) return false;
    NextLightWord += Words;
    return true;
}

bool IsValidStoredBrickStep(const FStoredSubBrick& Sub, int32 TileStep)
{
    const int64 Size = FMath::Abs(int64(Sub.Step));
    return (Size == TileStep || Size * 2 == TileStep)
        && (Sub.Step > 0 || Sub.Channel == int32(EChannel::Water))
        && (Sub.WaterReceiver == 0 || (Sub.WaterReceiver == 1 && TileStep == 1 && Sub.Step == 1
            && Sub.Channel == int32(EChannel::Solid)));
}
}

FString GetPyramidLayoutCachePath(const IPyramidVoxelSource& Source, const FBuildSettings& Settings, bool bLiveJoin)
{
    // Retain the latest center for each quality and sampling configuration.
    return Source.GetPyramidDirectory() / FString::Printf(TEXT("packed.%d.%d.%d.%d.vglod"),
        Settings.Radius, Settings.DensityPercent, Settings.MaxVoxelSize, int32(bLiveJoin));
}

bool RestorePyramidLayout(const FString& Path, IPyramidVoxelSource& Source, const FLayout& Layout,
    const FBuildCancellation& Cancellation, FBuildMemoryTracker& Memory)
{
    const double Start = FPlatformTime::Seconds();
    IPlatformFile& Files = IPlatformFile::GetPlatformPhysical();
    auto Opened = Files.OpenRead(*Path, PyramidCacheReadFlags);
    if (!Opened.HasValue()) return false;
    const auto Reject = [&](const TCHAR* Reason)
    {
        UE_LOG(LogPyramidLayout, Display, TEXT("Pyramid packed restore rejected: reason=%s path=%s"), Reason, *Path);
        return false;
    };
    TUniquePtr<IFileHandle> File(MoveTemp(Opened.GetValue()));
    const int64 BodySize = File->Size() - int64(sizeof(FStoredLayout));
    FStoredLayout Header;
    FBuildResult& Result = Memory.Result;
    const FBuildSettings& Settings = Result.Settings;
    check(Settings.Backend == EClipmapBackend::PackedArena);
    const FIntPoint Center = (Layout.RequestedBounds.Min + Layout.RequestedBounds.Max) / (2 * ChunkEdge);
    const FIntRect RequestedColumns(Layout.RequestedBounds.Min / ChunkEdge, Layout.RequestedBounds.Max / ChunkEdge);
    const int32 MaxDistanceBytes = RequestedColumns.Width() * RequestedColumns.Height();
    if (BodySize < 1 || BodySize > MaxPackedLayoutFileBytes || !ReadLayout(*File, Header)
        || Header.X != Center.X || Header.Z != Center.Y || Header.MinY != Layout.MinY || Header.Height != Layout.Height
        || Header.OuterLod != Result.OuterLod || Header.Radius != Settings.Radius || Header.Density != Settings.DensityPercent
        || Header.MaxVoxel != Settings.MaxVoxelSize || Header.EdgeInner < 0 || Header.EdgeInner > Settings.Radius
        || (Header.DistanceBytes != 0 && Header.DistanceBytes != MaxDistanceBytes) || Header.TileCount < 1
        || Header.TileCount > Layout.Tiles.Num() || Header.PayloadBytes < 1 || Header.PayloadBytes > BodySize
        || (Settings.bLimitLayoutMemory && Header.PayloadBytes > Settings.MemoryBudgetBytes)) return Reject(TEXT("HeaderOrSettings"));
    uint64 RegionStamp = 0;
    if (Cancellation.IsCancelled()) return false;
    if (!Source.GetLayoutStamp(RequestedColumns, RegionStamp)) return Reject(TEXT("McaHeaderOrRegionalCacheChanged"));
    if (RegionStamp != Header.RegionStamp)
    {
        UE_LOG(LogPyramidLayout, Display, TEXT("Pyramid packed region stamp: current=%llu stored=%llu"),
            RegionStamp, Header.RegionStamp);
        return Reject(TEXT("RegionGenerationChanged"));
    }
    FLayoutBytes Bytes(*File, BodySize);
    TArray<uint8> Distance;
    Distance.SetNumUninitialized(Header.DistanceBytes);
    if (!Bytes.Read(Distance.GetData(), Distance.Num())) return Reject(TEXT("Coverage"));
    TArray<FTileMesh> Tiles;
    Tiles.Reserve(Header.TileCount);
    TSet<FTileKey> Seen;
    int64 PayloadBytes = 0, QuadCount = 0, BufferMemory = 0;
    int32 BrickCount = 0;
    for (int32 I = 0; I < Header.TileCount; ++I)
    {
        if (Cancellation.IsCancelled()) return false;
        FStoredTile Stored;
        if (!Bytes.Read(Stored) || Stored.Lod < 0 || Stored.Lod >= Layout.NumBands
            || Stored.Quads < 1 || Stored.Quads > int32(ClipmapStagingSlotBytes / sizeof(FPackedClipmapQuad))
            || Stored.Quads > Bytes.Remaining() / int32(sizeof(FPackedClipmapQuad))
            || Stored.SubBricks < 1 || Stored.SubBricks > 18 || Stored.LightWords < 0
            || int64(Stored.LightWords) * sizeof(uint32) + int64(Stored.Quads) * sizeof(FPackedClipmapQuad)
                + int64(Stored.SubBricks) * sizeof(FPackedClipmapBrickGpu) > ClipmapStagingSlotBytes)
            return Reject(TEXT("TileHeader"));
        FTileMesh& Mesh = Tiles.AddDefaulted_GetRef();
        const int32 Span = TileEdge << Stored.Lod;
        if (Stored.Y < 0 || Stored.Y >= FMath::DivideAndRoundUp(Layout.Height, Span)
            || FMath::Abs(int64(Stored.X)) > MAX_int32 / Span - 1 || FMath::Abs(int64(Stored.Z)) > MAX_int32 / Span - 1
            || !Stored.Bounds.Decode(Mesh.LocalBounds)) return Reject(TEXT("TileBounds"));
        Mesh.Key = {FIntVector(Stored.X, Stored.Y, Stored.Z), uint8(Stored.Lod)};
        Mesh.Origin = FIntVector(Stored.X * Span, Layout.MinY + Stored.Y * Span, Stored.Z * Span);
        const FWorkingTile* Planned = Layout.FindTile(Mesh.Origin);
        if (!Planned || Planned->Key != Mesh.Key || Seen.Contains(Mesh.Key)) return Reject(TEXT("TileKey"));
        Seen.Add(Mesh.Key);
        Mesh.MeshHash = Stored.Hash;
        Mesh.Packed = MakeUnique<FPackedTileMesh>();
        FPackedTileMesh& Packed = *Mesh.Packed;
        Packed.Quads.SetNumUninitialized(Stored.Quads);
        if (!Bytes.Read(Packed.Quads.GetData(), Packed.GetQuadBytes())) return Reject(TEXT("TileQuads"));
        int32 QuadOffset = 0, LightOffset = 0;
        Packed.Bricks.Reserve(Stored.SubBricks);
        for (int32 B = 0; B < Stored.SubBricks; ++B)
        {
            FStoredSubBrick Sub;
            if (!Bytes.Read(Sub) || Sub.Count < 1 || Sub.Count > Stored.Quads - QuadOffset || Sub.Channel < 0 || Sub.Channel > 1
                || !IsValidStoredBrickStep(Sub, Mesh.Key.GetVoxelSize())) return Reject(TEXT("SubBrickFields"));
            FPackedClipmapBrick& Brick = Packed.Bricks.AddDefaulted_GetRef();
            Brick.Gpu = {FIntVector(Sub.X, Sub.Y, Sub.Z), Sub.Step};
            Brick.FirstQuad = QuadOffset;
            Brick.QuadCount = Sub.Count;
            Brick.Channel = EChannel(Sub.Channel);
            Brick.bWaterReceiver = Sub.WaterReceiver != 0;
            Brick.LightWordOffset = Sub.LightWordOffset;
            if (!Sub.Bounds.Decode(Brick.LocalBounds)
                || !DecodeLightRange(Sub, QuadOffset, Stored.LightWords, LightOffset)) return Reject(TEXT("SubBrickBoundsOrLight"));
            QuadOffset += Sub.Count;
        }
        if (QuadOffset != Stored.Quads || LightOffset != Stored.LightWords) return Reject(TEXT("SubBrickRanges"));
        Packed.BlockLightWords.SetNumUninitialized(Stored.LightWords);
        if (!Bytes.Read(Packed.BlockLightWords.GetData(), Packed.GetBlockLightBytes())) return Reject(TEXT("TileBlockLight"));
        PayloadBytes += Packed.GetGpuBytes();
        BufferMemory += Packed.GetAllocatedSize();
        BrickCount += Stored.SubBricks;
        QuadCount += Stored.Quads;
    }
    if (PayloadBytes != Header.PayloadBytes || Bytes.Remaining() || Bytes.GetHash() != Header.DataHash
        || (Settings.bLimitLayoutMemory && BrickCount > Settings.CandidateTileLimit)) return Reject(TEXT("PayloadIntegrityOrBudget"));
    Source.VisitColumns(RequestedColumns, [](FIntPoint) {});
    Result.Tiles = MoveTemp(Tiles);
    Result.SaveEdgeDistance = MoveTemp(Distance);
    Result.SaveEdgeInnerChunks = Header.EdgeInner;
    Result.Stats.NonEmptyTiles = Header.TileCount;
    Result.Stats.PackedSubBricks = BrickCount;
    Result.Stats.PackedQuads = QuadCount;
    Result.Stats.BufferBytes = PayloadBytes;
    Result.Stats.Vertices = 4 * QuadCount;
    Result.Stats.Triangles = 2 * QuadCount;
    Result.Stats.SnapshotReadMs = (FPlatformTime::Seconds() - Start) * 1000.0;
    Memory.Bytes.ResultMetadataBytes = Result.Tiles.GetAllocatedSize() + int64(Result.Tiles.Num()) * sizeof(FPackedTileMesh);
    Memory.Bytes.ResultBufferBytes = BufferMemory;
    Memory.Bytes.CoverageBytes = Result.SaveEdgeDistance.GetAllocatedSize();
    Memory.Bytes.SamplingScratchBytes = Seen.GetAllocatedSize();
    Result.Stats.AllocatedMeshBytes = Memory.Bytes.GetResultBytes();
    return Memory.Record();
}

bool SavePyramidLayout(const FString& Path, uint64 RegionStamp, FIntPoint Center, const FBuildResult& Result,
    const FBuildCancellation& Cancellation)
{
    if (Result.Tiles.IsEmpty() || Result.Stats.BufferBytes > MaxPackedLayoutFileBytes || Cancellation.IsCancelled()) return false;
    FStoredLayout Header;
    FMemory::Memcpy(Header.Magic, LayoutMagic, sizeof(LayoutMagic));
    Header.X = Center.X;
    Header.Z = Center.Y;
    Header.MinY = Result.DimensionMinY;
    Header.Height = Result.DimensionHeight;
    Header.OuterLod = Result.OuterLod;
    Header.Radius = Result.Settings.Radius;
    Header.Density = Result.Settings.DensityPercent;
    Header.MaxVoxel = Result.Settings.MaxVoxelSize;
    Header.DistanceBytes = Result.SaveEdgeDistance.Num();
    Header.EdgeInner = Result.SaveEdgeInnerChunks;
    Header.TileCount = Result.Tiles.Num();
    Header.PayloadBytes = Result.Stats.BufferBytes;
    Header.RegionStamp = RegionStamp;
    const FString Temporary = Path + TEXT(".") + FGuid::NewGuid().ToString(EGuidFormats::Digits) + TEXT(".tmp");
    IPlatformFile& Files = IPlatformFile::GetPlatformPhysical();
    const auto Write = [&]
    {
        TUniquePtr<IFileHandle> File(Files.OpenWrite(*Temporary));
        if (!File || !File->Write(reinterpret_cast<const uint8*>(&Header), sizeof(Header))) return false;
        FXxHash64Builder Hash;
        const auto Bytes = [&File, &Hash](const void* P, int32 Length)
        {
            if (!Length) return true;
            Hash.Update(P, Length);
            return File->Write(static_cast<const uint8*>(P), Length);
        };
        if (!Bytes(Result.SaveEdgeDistance.GetData(), Result.SaveEdgeDistance.Num())) return false;
        for (const FTileMesh& Mesh : Result.Tiles)
        {
            if (Cancellation.IsCancelled()) return false;
            const FPackedTileMesh& Packed = *Mesh.Packed;
            const FIntVector& Coordinate = Mesh.Key.Coordinate;
            const FStoredTile Tile{Coordinate.X, Coordinate.Y, Coordinate.Z, Mesh.Key.Lod, Packed.Quads.Num(),
                Packed.Bricks.Num(), Packed.BlockLightWords.Num(), Mesh.MeshHash, FStoredBounds::From(Mesh.LocalBounds)};
            if (!Bytes(&Tile, sizeof(Tile)) || !Bytes(Packed.Quads.GetData(), Packed.GetQuadBytes())) return false;
            for (const FPackedClipmapBrick& Brick : Packed.Bricks)
            {
                const FIntVector& At = Brick.Gpu.BrickWorldOrigin;
                const FStoredSubBrick Stored{At.X, At.Y, At.Z, Brick.Gpu.SignedVoxelSize, Brick.QuadCount,
                    int32(Brick.Channel), Brick.LightWordOffset, uint32(Brick.bWaterReceiver), FStoredBounds::From(Brick.LocalBounds)};
                if (!Bytes(&Stored, sizeof(Stored))) return false;
            }
            if (!Bytes(Packed.BlockLightWords.GetData(), Packed.GetBlockLightBytes())) return false;
        }
        Header.DataHash = Hash.Finalize().Hash;
        if (File->Tell() > int64(MaxPackedLayoutFileBytes) + int64(sizeof(Header)) || !File->Seek(0)
            || !File->Write(reinterpret_cast<const uint8*>(&Header), sizeof(Header)) || !File->Flush(true)) return false;
        File.Reset();
        return !Cancellation.IsCancelled() && MinecraftAnvil::ReplaceCacheFile(Temporary, Path);
    };
    if (Write()) return true;
    Files.DeleteFile(*Temporary);
    return false;
}

namespace
{
constexpr uint64 StreamTileMagic = 0x31454c4954475655ull;
constexpr uint32 StreamTileVersion = 13; // Same L1 log geometry as the complete layout.

struct FStreamTileHeader
{
    uint64 Magic = StreamTileMagic;
    uint64 Stamp = 0, Checksum = 0;
    uint32 Version = StreamTileVersion;
    int32 Quads = 0, Bricks = 0, LightWords = 0;
};
}

bool RestoreStreamTile(const FString& Path, uint64 ContentStamp, FTileMesh& Mesh)
{
    auto Read = IPlatformFile::GetPlatformPhysical().OpenRead(*Path, PyramidCacheReadFlags);
    if (!Read.HasValue()) return false;
    TUniquePtr<IFileHandle> File(MoveTemp(Read.GetValue()));
    FStreamTileHeader Header;
    if (!File->Read(reinterpret_cast<uint8*>(&Header), sizeof(Header)) || Header.Magic != StreamTileMagic
        || Header.Version != StreamTileVersion || Header.Stamp != ContentStamp
        || Header.Quads < 0 || Header.Quads > int32(ClipmapStagingSlotBytes / sizeof(FPackedClipmapQuad))
        || Header.Bricks < 0 || Header.Bricks > 18 || (Header.Quads == 0) != (Header.Bricks == 0)
        || Header.LightWords < 0 || (Header.Quads == 0 && Header.LightWords != 0)) return false;
    const int64 GeometryBytes = int64(Header.Quads) * sizeof(FPackedClipmapQuad) + int64(Header.LightWords) * sizeof(uint32);
    if (GeometryBytes + Header.Bricks * sizeof(FPackedClipmapBrickGpu) > ClipmapStagingSlotBytes) return false;
    const int64 Expected = Header.Quads == 0 ? 0 : sizeof(FStoredTile) + GeometryBytes
        + Header.Bricks * sizeof(FStoredSubBrick);
    if (File->Size() != sizeof(Header) + Expected) return false;
    if (Expected == 0) return true;

    FLayoutBytes Bytes(*File, Expected);
    FStoredTile Stored;
    FBox3f Bounds;
    if (!Bytes.Read(Stored) || FIntVector(Stored.X, Stored.Y, Stored.Z) != Mesh.Key.Coordinate
        || Stored.Lod != Mesh.Key.Lod || Stored.Quads != Header.Quads || Stored.SubBricks != Header.Bricks
        || Stored.LightWords != Header.LightWords
        || !Stored.Bounds.Decode(Bounds)) return false;
    auto Packed = MakeUnique<FPackedTileMesh>();
    Packed->Quads.SetNumUninitialized(Header.Quads);
    if (!Bytes.Read(Packed->Quads.GetData(), Packed->GetQuadBytes())) return false;
    Packed->Bricks.Reserve(Header.Bricks);
    int32 Offset = 0, LightOffset = 0;
    for (int32 Index = 0; Index < Header.Bricks; ++Index)
    {
        FStoredSubBrick Sub;
        const int32 Step = Mesh.Key.GetVoxelSize();
        if (!Bytes.Read(Sub) || Sub.Count <= 0 || Sub.Count > Header.Quads - Offset
            || Sub.Channel < 0 || Sub.Channel > 1 || !IsValidStoredBrickStep(Sub, Step)) return false;
        const FIntVector Origin(Sub.X, Sub.Y, Sub.Z);
        const FIntVector Delta = Origin - Mesh.Origin;
        if (Delta.GetMin() < 0 || Delta.GetMax() > TileEdge * Step / 2) return false;
        FPackedClipmapBrick& Brick = Packed->Bricks.AddDefaulted_GetRef();
        Brick.Gpu = {Origin, Sub.Step};
        Brick.FirstQuad = Offset;
        Brick.QuadCount = Sub.Count;
        Brick.Channel = EChannel(Sub.Channel);
        Brick.bWaterReceiver = Sub.WaterReceiver != 0;
        Brick.LightWordOffset = Sub.LightWordOffset;
        if (!Sub.Bounds.Decode(Brick.LocalBounds) || !DecodeLightRange(Sub, Offset, Header.LightWords, LightOffset)) return false;
        Offset += Sub.Count;
    }
    if (Offset != Header.Quads || LightOffset != Header.LightWords) return false;
    Packed->BlockLightWords.SetNumUninitialized(Header.LightWords);
    if (!Bytes.Read(Packed->BlockLightWords.GetData(), Packed->GetBlockLightBytes())
        || Bytes.Remaining() || Bytes.GetHash() != Header.Checksum) return false;
    Mesh.LocalBounds = Bounds;
    Mesh.MeshHash = Stored.Hash;
    Mesh.Packed = MoveTemp(Packed);
    return true;
}

bool SaveStreamTile(const FString& Path, uint64 ContentStamp, const FTileMesh& Mesh, TFunctionRef<bool()> IsCurrent)
{
    if (!IsCurrent()) return false;
    IPlatformFile& Files = IPlatformFile::GetPlatformPhysical();
    if (!Files.CreateDirectoryTree(*FPaths::GetPath(Path))) return false;
    FStreamTileHeader Header;
    Header.Stamp = ContentStamp;
    const FString Temporary = Path + TEXT(".") + FGuid::NewGuid().ToString(EGuidFormats::Digits) + TEXT(".tmp");
    const auto Write = [&]()
    {
        TUniquePtr<IFileHandle> File(Files.OpenWrite(*Temporary));
        if (!File) return false;
        if (!Mesh.Packed) return File->Write(reinterpret_cast<const uint8*>(&Header), sizeof(Header));
        if (!File->Write(reinterpret_cast<const uint8*>(&Header), sizeof(Header))) return false;
        const FPackedTileMesh& Packed = *Mesh.Packed;
        Header.Quads = Packed.Quads.Num();
        Header.Bricks = Packed.Bricks.Num();
        Header.LightWords = Packed.BlockLightWords.Num();
        FXxHash64Builder Hash;
        const auto Bytes = [&](const void* Data, int64 Size)
        {
            Hash.Update(Data, Size);
            return File->Write(static_cast<const uint8*>(Data), Size);
        };
        const FIntVector& At = Mesh.Key.Coordinate;
        const FStoredTile Tile{At.X, At.Y, At.Z, Mesh.Key.Lod, Header.Quads, Header.Bricks, Header.LightWords, Mesh.MeshHash,
            FStoredBounds::From(Mesh.LocalBounds)};
        if (!Bytes(&Tile, sizeof(Tile)) || !Bytes(Packed.Quads.GetData(), Packed.GetQuadBytes())) return false;
        for (const FPackedClipmapBrick& Brick : Packed.Bricks)
        {
            const auto& Origin = Brick.Gpu.BrickWorldOrigin;
            const FStoredSubBrick Stored{Origin.X, Origin.Y, Origin.Z, Brick.Gpu.SignedVoxelSize, Brick.QuadCount,
                int32(Brick.Channel), Brick.LightWordOffset, uint32(Brick.bWaterReceiver), FStoredBounds::From(Brick.LocalBounds)};
            if (!Bytes(&Stored, sizeof(Stored))) return false;
        }
        if (!Bytes(Packed.BlockLightWords.GetData(), Packed.GetBlockLightBytes())) return false;
        Header.Checksum = Hash.Finalize().Hash;
        return File->Seek(0) && File->Write(reinterpret_cast<const uint8*>(&Header), sizeof(Header));
    };
    if (Write() && IsCurrent() && MinecraftAnvil::ReplaceCacheFile(Temporary, Path)) return true;
    Files.DeleteFile(*Temporary);
    return false;
}
}
