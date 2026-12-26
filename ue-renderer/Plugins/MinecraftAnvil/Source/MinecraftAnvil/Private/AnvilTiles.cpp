#include "AnvilTiles.h"

#include "AnvilSurface.h"
#include "Async/ParallelFor.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformFileManager.h"
#include "Hash/xxhash.h"
#include "Misc/Paths.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"

namespace MinecraftAnvil
{
namespace
{
constexpr int32 PageWidth = 8;
constexpr int32 PageChunkCount = PageWidth * PageWidth;
constexpr int32 MaxPageSamples = PageChunkCount * ChunkVoxels;
constexpr int32 MaxExternalFiles = PageChunkCount + PageWidth * 4;
constexpr int32 MaxCacheFileBytes = MaxPageSamples * sizeof(FSurfaceVoxel) + 16 * 1024;
constexpr uint32 CacheMagic = 0x4c564e41; // ANVL
// Includes the extraction rules, built-in materials and binary layout.
constexpr uint32 CacheVersion = 4; // Surface samples carry saved block light in the high sky-light nibble.

struct FPageRegionStamp
{
    FIntPoint Region;
    FRegionStamp Stamp;
    bool operator==(const FPageRegionStamp&) const = default;
};

struct FPage
{
    FChunkTile Chunks[PageChunkCount];
    TArray<FSurfaceVoxel> Samples;
    TArray<FExternalStamp> External;
    TArray<FPageRegionStamp, TInlineAllocator<3>> Regions;
};

bool InPageWithHalo(FIntPoint Chunk, FIntPoint Base)
{
    const int64 X = int64(Chunk.X) - Base.X;
    const int64 Z = int64(Chunk.Y) - Base.Y;
    const bool bXInPage = X >= 0 && X < PageWidth;
    const bool bZInPage = Z >= 0 && Z < PageWidth;
    return (bXInPage && Z >= -1 && Z <= PageWidth) || (bZInPage && X >= -1 && X <= PageWidth);
}

class FPageSources
{
public:
    FPageSources(const FString& InDirectory, FIntPoint Base) : Directory(InDirectory)
    {
        const FIntPoint Positions[] = {Base, Base - FIntPoint(1, 0), Base + FIntPoint(PageWidth, 0),
            Base - FIntPoint(0, 1), Base + FIntPoint(0, PageWidth)};
        for (FIntPoint Chunk : Positions)
        {
            const FIntPoint Region = FRegionFile::RegionOf(Chunk);
            if (!MakeArrayView(Coordinates, Count).Contains(Region))
            {
                check(Count < UE_ARRAY_COUNT(Files));
                Coordinates[Count] = Region;
                Files[Count].Open(Directory, Region);
                ++Count;
            }
        }
    }

    const FRegionFile& ForChunk(FIntPoint Chunk) const
    {
        const int32 Index = MakeArrayView(Coordinates, Count).Find(FRegionFile::RegionOf(Chunk));
        check(Index != INDEX_NONE);
        return Files[Index];
    }

    bool IsUnchanged(TConstArrayView<FExternalStamp> External) const
    {
        for (int32 Index = 0; Index < Count; ++Index)
        {
            FRegionFile Current;
            Current.Open(Directory, Coordinates[Index]);
            if (!(Current.Stamp == Files[Index].Stamp)) { return false; }
        }
        return ExternalUnchanged(External);
    }

    bool ExternalUnchanged(TConstArrayView<FExternalStamp> External) const
    {
        for (const FExternalStamp& Entry : External)
        {
            FSharedReadFile Current;
            if (!(Current.Open(FRegionFile::ExternalPath(Directory, Entry.Chunk)) == Entry.File)) { return false; }
        }
        return true;
    }

    FPageRegionStamp StampAt(int32 Index) const
    {
        return {Coordinates[Index], Files[Index].Stamp};
    }

    bool Matches(const FPageSources& Other) const
    {
        if (Count != Other.Count) return false;
        for (int32 Index = 0; Index < Count; ++Index)
        {
            if (StampAt(Index) != Other.StampAt(Index)) return false;
        }
        return true;
    }

    void SaveRegionStamps(FPage& Page) const
    {
        Page.Regions.Reset();
        for (int32 Index = 0; Index < Count; ++Index)
        {
            Page.Regions.Add(StampAt(Index));
        }
    }

    bool CanReuse(const FPage& Page) const
    {
        if (Page.Regions.Num() != Count) return false;
        for (int32 Index = 0; Index < Count; ++Index)
        {
            if (StampAt(Index) != Page.Regions[Index]) return false;
        }
        return ExternalUnchanged(Page.External);
    }

    const FString& Directory;
    int32 Count = 0;
    FIntPoint Coordinates[3];
    FRegionFile Files[3];
};

// Win32 region reads update a file cursor, so each parallel decoder owns its handles and scratch.
struct FPageDecodeLane
{
    FPageDecodeLane(const FString& Directory, FIntPoint Base)
        : Sources(Directory, Base), Decoder(Materials) {}

    FPageSources Sources;
    FMaterialTable Materials;
    FChunkDecoder Decoder;
    FChunkInflater Inflater;
    TArray<uint8> Compressed;
    TArray<FExternalStamp> External;
};

bool SerializePage(FArchive& Ar, FIntPoint Base, const FPageSources& Sources, uint64 MappingHash, FPage& Page)
{
    uint32 Magic = CacheMagic;
    uint32 Version = CacheVersion;
    FIntPoint SavedBase = Base;
    uint64 SavedMappingHash = MappingHash;
    int32 SourceCount = Sources.Count;
    Ar << Magic << Version << SavedBase.X << SavedBase.Y << SavedMappingHash << SourceCount;
    if (Ar.IsError() || Magic != CacheMagic || Version != CacheVersion || SavedBase != Base ||
        SavedMappingHash != MappingHash || SourceCount != Sources.Count) { return false; }

    for (int32 Index = 0; Index < SourceCount; ++Index)
    {
        const FIntPoint ExpectedRegion = Sources.Coordinates[Index];
        FIntPoint SavedRegion = ExpectedRegion;
        FRegionStamp Stamp = Sources.Files[Index].Stamp;
        Ar << SavedRegion.X << SavedRegion.Y;
        Stamp.Serialize(Ar);
        if (Ar.IsError() || SavedRegion != ExpectedRegion || !(Stamp == Sources.Files[Index].Stamp) ||
            Stamp.File.State == EFileState::Unreadable) { return false; }
    }

    int32 ExternalCount = Page.External.Num();
    int32 SampleCount = Page.Samples.Num();
    Ar << ExternalCount << SampleCount;
    if (Ar.IsError() || ExternalCount < 0 || ExternalCount > MaxExternalFiles ||
        SampleCount < 0 || SampleCount > MaxPageSamples) { return false; }
    if (Ar.IsLoading())
    {
        Page.External.SetNum(ExternalCount, EAllowShrinking::No);
    }
    for (FExternalStamp& Entry : Page.External)
    {
        Ar << Entry.Chunk.X << Entry.Chunk.Y;
        Entry.File.Serialize(Ar);
        if (Ar.IsError() || Entry.File.State != EFileState::Open || !InPageWithHalo(Entry.Chunk, Base)) { return false; }
    }

    int32 SampleOffset = 0;
    for (int32 Index = 0; Index < PageChunkCount; ++Index)
    {
        FChunkTile& Tile = Page.Chunks[Index];
        uint8 Status = uint8(Tile.Status);
        Ar << Status << Tile.NonAirVoxels << Tile.SurfaceVoxels << Tile.SampleCount;
        if (Ar.IsError() || (Status != uint8(EChunkStatus::Loaded) && Status != uint8(EChunkStatus::Missing)) ||
            Tile.SampleCount < 0 || Tile.SampleCount > ChunkVoxels || Tile.SampleCount > Tile.SurfaceVoxels ||
            Tile.SurfaceVoxels > Tile.NonAirVoxels || Tile.NonAirVoxels > ChunkVoxels ||
            (Status == uint8(EChunkStatus::Missing) && Tile.NonAirVoxels != 0)) { return false; }
        Tile.Status = EChunkStatus(Status);
        Tile.Chunk = Base + FIntPoint(Index % PageWidth, Index / PageWidth);
        Tile.SampleOffset = SampleOffset;
        SampleOffset += Tile.SampleCount;
    }
    if (SampleOffset != SampleCount) { return false; }

    const int64 DataBytes = int64(SampleCount) * sizeof(FSurfaceVoxel);
    if (Ar.IsLoading())
    {
        if (Ar.TotalSize() - Ar.Tell() != DataBytes) { return false; }
        Page.Samples.SetNumUninitialized(SampleCount, EAllowShrinking::No);
    }
    // FSurfaceVoxel is a fixed 12-byte record on Win64. No native floats or pointers are serialized.
    if (DataBytes) { Ar.Serialize(Page.Samples.GetData(), DataBytes); }
    return !Ar.IsError();
}

class FWindowWorker final : public ITileReader
{
public:
    explicit FWindowWorker(TFunction<bool()> InCancelled, int32 InParseWorkers = 1)
        : IsCancelled(MoveTemp(InCancelled)), Decoder(Materials), ParseWorkers(FMath::Clamp(InParseWorkers, 1, 4))
    {
    }
    FLoadResult Run(const FLoadRequest& Request);
    bool Initialize(const FTileReaderRequest& Request, const FString& MaterialOverrides, FString& Error);
    void BeginRead(TFunction<bool()> InCancelled, int32 InParseWorkers) override;
    void EndRead() override { IsCancelled = {}; }
    TConstArrayView<FSurfaceVoxel> Read(FIntPoint Chunk) override;
    const FLoadStats& GetStats() const override { return TileStats; }
    bool bClipmap = false;

private:
    static constexpr int32 BufferedRowWidth = PageWidth + 2;
    bool ReadPageCache(const FString& Path, FIntPoint Base, const FPageSources& Sources);
    bool WritePageCache(const FString& Path, FIntPoint Base, const FPageSources& Sources);
    bool BuildPage(FIntPoint Base, const FPageSources& Sources, FLoadStats& Stats);
    bool LoadPage(FIntPoint Base, FLoadStats& Stats);
    void AddPageToWindow(FIntPoint First, FLoadResult& Result, bool bCacheHit);

    struct FResidentPage
    {
        FPage Page;
        uint64 LastRead = 0;
        bool bCacheHit = false;
        uint64 ReadGeneration = 0;
    };
    TFunction<bool()> IsCancelled;
    FMaterialTable Materials;
    FChunkDecoder Decoder;
    FChunkInflater Inflater;
    FPage Page;
    TArray<FDecodedChunk> ChunkRows;
    FClipmapHeights HeightRows[3 * BufferedRowWidth];
    TArray<uint8> Compressed;
    TArray<uint8> CacheBuffer;
    FString RegionDirectory;
    FString CacheDirectory;
    bool bCacheDirectoryReady = false;
    bool bHasSky = true;
    bool bCaverns = false;
    uint64 ReadCounter = 0;
    uint64 ReadGeneration = 1;
    uint64 ResidentBytes = 0;
    TMap<FIntPoint, FResidentPage> ResidentPages;
    TSet<FIntPoint> Regions;
    FLoadStats TileStats;
    int32 ParseWorkers;
};

bool FWindowWorker::ReadPageCache(const FString& Path, FIntPoint Base, const FPageSources& Sources)
{
    FSharedReadFile File;
    const FFileStamp Stamp = File.Open(Path);
    if (Stamp.State != EFileState::Open || Stamp.Size <= sizeof(uint64) || Stamp.Size > MaxCacheFileBytes)
    {
        return false;
    }
    CacheBuffer.SetNumUninitialized(int32(Stamp.Size), EAllowShrinking::No);
    if (!File.ReadAt(0, CacheBuffer.GetData(), CacheBuffer.Num())) { return false; }

    const int32 BodyBytes = CacheBuffer.Num() - sizeof(uint64);
    uint64 Checksum;
    FMemory::Memcpy(&Checksum, CacheBuffer.GetData() + BodyBytes, sizeof(Checksum));
    if (Checksum != FXxHash64::HashBuffer(CacheBuffer.GetData(), BodyBytes).Hash) { return false; }

    FMemoryReader Ar(CacheBuffer, true);
    Ar.SetLimitSize(BodyBytes);
    return SerializePage(Ar, Base, Sources, Materials.OverridesHash, Page) && Sources.IsUnchanged(Page.External);
}

bool FWindowWorker::WritePageCache(const FString& Path, FIntPoint Base, const FPageSources& Sources)
{
    CacheBuffer.Reset();
    FMemoryWriter Ar(CacheBuffer, true);
    if (!SerializePage(Ar, Base, Sources, Materials.OverridesHash, Page)) { return false; }
    uint64 Checksum = FXxHash64::HashBuffer(CacheBuffer.GetData(), CacheBuffer.Num()).Hash;
    Ar << Checksum;

    const FString TempPath = Path + TEXT(".") + FGuid::NewGuid().ToString(EGuidFormats::Digits) + TEXT(".tmp");
    IFileManager& Files = IFileManager::Get();
    TUniquePtr<FArchive> Writer(Files.CreateFileWriter(*TempPath, FILEWRITE_NoReplaceExisting | FILEWRITE_Silent));
    if (!Writer) { return false; }
    Writer->Serialize(CacheBuffer.GetData(), CacheBuffer.Num());
    const bool bWritten = Writer->Close() && !Writer->IsError();
    Writer.Reset();
    if (bWritten && FSharedReadFile::Replace(TempPath, Path)) { return true; }
    Files.Delete(*TempPath, false, false, true);
    return false;
}

bool FWindowWorker::BuildPage(FIntPoint Base, const FPageSources& Sources, FLoadStats& Stats)
{
    Page.External.Reset();
    Page.Samples.Reset();
    if (ChunkRows.IsEmpty())
    {
        ChunkRows.SetNum(3 * BufferedRowWidth);
        Page.External.Reserve(MaxExternalFiles);
        Page.Samples.Reserve(PageChunkCount * 1024);
        Compressed.Reserve(64 * 1024);
    }

    TArray<TUniquePtr<FPageDecodeLane>, TInlineAllocator<3>> ParallelLanes;
    for (int32 Index = 1; Index < ParseWorkers; ++Index)
    {
        auto Lane = MakeUnique<FPageDecodeLane>(RegionDirectory, Base);
        if (Sources.Matches(Lane->Sources)) ParallelLanes.Add(MoveTemp(Lane));
    }
    const int32 LaneCount = ParallelLanes.Num() + 1;

    // Three reusable rows cover the current chunk and its four cardinal neighbors.
    bool bCacheable = true;
    for (int32 Row = 0; Row < PageWidth + 2; ++Row)
    {
        int32 Decompressions[4]{};
        check(LaneCount <= UE_ARRAY_COUNT(Decompressions));
        FDecodedChunk* Next = ChunkRows.GetData() + (Row % 3) * BufferedRowWidth;
        const auto Decode = [&](int32 LaneIndex)
        {
            FPageDecodeLane* Lane = LaneIndex == 0 ? nullptr : ParallelLanes[LaneIndex - 1].Get();
            const FPageSources& Input = Lane ? Lane->Sources : Sources;
            auto& Buffer = Lane ? Lane->Compressed : Compressed;
            auto& DecodeChunk = Lane ? Lane->Decoder : Decoder;
            auto& Inflate = Lane ? Lane->Inflater : Inflater;
            auto& ExternalStamps = Lane ? Lane->External : Page.External;
            for (int32 Col = LaneIndex; Col < BufferedRowWidth && !IsCancelled(); Col += LaneCount)
            {
                FDecodedChunk& Chunk = Next[Col];
                const FIntPoint Position = Base + FIntPoint(Col - 1, Row - 1);
                if (!InPageWithHalo(Position, Base)) { Chunk.Status = EChunkStatus::Missing; continue; }
                FBytes Nbt;
                Chunk.Status = Input.ForChunk(Position).ReadChunk(RegionDirectory, Position, Buffer, Inflate, Nbt,
                    ExternalStamps, &Decompressions[LaneIndex]);
                if (Chunk.Status == EChunkStatus::Loaded && !DecodeChunk.Decode(Nbt, Position, Chunk))
                {
                    Chunk.Status = EChunkStatus::Skipped;
                }
                if (bClipmap && !bCaverns && Chunk.Status == EChunkStatus::Loaded)
                {
                    FindClipmapHeights(Chunk, HeightRows[(Row % 3) * BufferedRowWidth + Col]);
                }
            }
        };
        if (LaneCount == 1) Decode(0);
        else ParallelFor(TEXT("MinecraftAnvil_DecodeRow"), LaneCount, 1, Decode, EParallelForFlags::BackgroundPriority);
        for (const int32 Count : Decompressions) Stats.McaDecompressions += Count;
        if (IsCancelled()) { return false; }
        for (int32 Col = 0; Col < BufferedRowWidth; ++Col)
        {
            bCacheable &= Next[Col].Status != EChunkStatus::Skipped;
        }
        if (Row < 2) { continue; }

        const FDecodedChunk* Current = ChunkRows.GetData() + ((Row - 1) % 3) * BufferedRowWidth;
        const FDecodedChunk* Previous = ChunkRows.GetData() + ((Row - 2) % 3) * BufferedRowWidth;
        for (int32 Col = 0; Col < PageWidth; ++Col)
        {
            FChunkTile& Tile = Page.Chunks[(Row - 2) * PageWidth + Col];
            Tile = {};
            Tile.Chunk = Base + FIntPoint(Col, Row - 2);
            if (bClipmap && !bCaverns)
            {
                const auto Heights = [&](const FDecodedChunk& Chunk) -> const FClipmapHeights*
                {
                    return Chunk.Status == EChunkStatus::Loaded ? &HeightRows[&Chunk - ChunkRows.GetData()] : nullptr;
                };
                const FClipmapHeights& Own = HeightRows[&Current[Col + 1] - ChunkRows.GetData()];
                ExtractClipmapSurface(Current[Col + 1], Own, Heights(Current[Col]), Heights(Current[Col + 2]),
                    Heights(Previous[Col + 1]), Heights(Next[Col + 1]), bHasSky, Tile, Page.Samples);
            }
            else
            {
                ExtractSurface(Current[Col + 1], Current[Col], Current[Col + 2], Previous[Col + 1], Next[Col + 1],
                    Tile, Page.Samples, bClipmap ? 1 : SampleStride);
                if (bClipmap)
                {
                    for (int32 Index = Tile.SampleOffset; Index < Page.Samples.Num(); ++Index)
                    {
                        Page.Samples[Index].SkyLight = 12;
                    }
                }
            }
        }
    }
    for (const auto& Lane : ParallelLanes)
    {
        Page.External.Append(Lane->External);
    }
    return bCacheable;
}

void FWindowWorker::AddPageToWindow(FIntPoint First, FLoadResult& Result, bool bCacheHit)
{
    for (const FChunkTile& Tile : Page.Chunks)
    {
        const FIntPoint Local = Tile.Chunk - First;
        if (Local.X < 0 || Local.X >= WindowWidth || Local.Y < 0 || Local.Y >= WindowWidth) { continue; }
        FChunkTile& Out = Result.Chunks[Local.X + Local.Y * WindowWidth];
        Out = Tile;
        Out.SampleOffset = Result.Samples.Num();

        switch (Tile.Status)
        {
        case EChunkStatus::Missing: ++Result.Stats.MissingChunks; break;
        case EChunkStatus::Skipped: ++Result.Stats.SkippedChunks; break;
        case EChunkStatus::Loaded:
            if (bCacheHit) { ++Result.Stats.CachedChunks; }
            else { ++Result.Stats.ParsedChunks; }
            Result.Stats.NonAirVoxels += Tile.NonAirVoxels;
            Result.Stats.SurfaceVoxels += Tile.SurfaceVoxels;
            if (Tile.SampleCount)
            {
                Result.Samples.Append(Page.Samples.GetData() + Tile.SampleOffset, Tile.SampleCount);
            }
            break;
        }
    }
}

bool FWindowWorker::LoadPage(FIntPoint Base, FLoadStats& Stats)
{
    Page.Regions.Reset();
    const FString Path = CacheDirectory / FString::Printf(TEXT("t.%d.%d.bin"), Base.X / PageWidth, Base.Y / PageWidth);
    for (int32 Attempt = 0; Attempt < 2; ++Attempt)
    {
        if (IsCancelled()) { return false; }
        const FPageSources Sources(RegionDirectory, Base);
        if (bClipmap && Sources.ForChunk(Base).Stamp.File.State == EFileState::Missing)
        {
            Page.Samples.Reset();
            for (int32 Index = 0; Index < PageChunkCount; ++Index)
            {
                Page.Chunks[Index] = {};
                Page.Chunks[Index].Chunk = Base + FIntPoint(Index % PageWidth, Index / PageWidth);
            }
            return false;
        }
        if (Attempt == 0 && bCacheDirectoryReady && ReadPageCache(Path, Base, Sources))
        {
            Sources.SaveRegionStamps(Page);
            Stats.CacheBytes += CacheBuffer.Num();
            return true;
        }

        const double ParseStart = FPlatformTime::Seconds();
        const bool bCacheable = BuildPage(Base, Sources, Stats);
        Stats.ParseMs += (FPlatformTime::Seconds() - ParseStart) * 1000.0;
        if (IsCancelled()) { return false; }
        const bool bUnchanged = Sources.IsUnchanged(Page.External);
        if (!bUnchanged && (Attempt == 0 || !bClipmap)) { continue; }

        if (bCacheable && bUnchanged)
        {
            Sources.SaveRegionStamps(Page);
            if (bCacheDirectoryReady && WritePageCache(Path, Base, Sources)) { Stats.CacheBytes += CacheBuffer.Num(); }
            else { ++Stats.CacheWriteFailures; }
        }
        return false;
    }

    // The source changed across both attempts. Keep its siblings and try this page again on the next request.
    for (int32 Index = 0; Index < PageChunkCount; ++Index)
    {
        Page.Chunks[Index] = {};
        Page.Chunks[Index].Chunk = Base + FIntPoint(Index % PageWidth, Index / PageWidth);
        Page.Chunks[Index].Status = EChunkStatus::Skipped;
    }
    Page.Samples.Reset();
    return false;
}

FString AbsolutePath(const FString& Path)
{
    FString Absolute = FPaths::ConvertRelativePathToFull(Path);
    FPaths::NormalizeDirectoryName(Absolute);
    return Absolute;
}

bool FWindowWorker::Initialize(const FTileReaderRequest& Request, const FString& MaterialOverrides, FString& Error)
{
    RegionDirectory = ResolveRegionDirectory(Request.SaveDirectory, Request.Dimension);
    if (RegionDirectory.IsEmpty())
    {
        Error = FString::Printf(TEXT("No Anvil region directory for '%s' in '%s'"), *Request.Dimension, *Request.SaveDirectory);
        return false;
    }
    if (!MaterialOverrides.IsEmpty() && !Materials.LoadOverrides(AbsolutePath(MaterialOverrides), Error))
    {
        return false;
    }
    bHasSky = Request.Dimension != TEXT("minecraft:the_nether") && Request.Dimension != TEXT("minecraft:the_end");
    bCaverns = Request.Dimension == TEXT("minecraft:the_nether");
    if (bClipmap)
    {
        Regions.Append(ReadRegionCoordinates(RegionDirectory));
    }
    const FString CacheRoot = Request.CacheDirectory.IsEmpty() ? FPaths::ProjectSavedDir() / TEXT("MinecraftAnvil") : Request.CacheDirectory;
    const FString SourceKey = bClipmap ? RegionDirectory + TEXT("|") + Request.Dimension : RegionDirectory;
    const FTCHARToUTF8 RegionUtf8(*SourceKey);
    TStringBuilder<33> WorldKey;
    WorldKey << FXxHash128::HashBuffer(RegionUtf8.Get(), RegionUtf8.Length());
    CacheDirectory = AbsolutePath(CacheRoot) / *WorldKey;
    bCacheDirectoryReady = FPlatformFileManager::Get().GetPlatformFile().CreateDirectoryTree(*CacheDirectory);
    return true;
}

void FWindowWorker::BeginRead(TFunction<bool()> InCancelled, int32 InParseWorkers)
{
    IsCancelled = MoveTemp(InCancelled);
    ParseWorkers = FMath::Clamp(InParseWorkers, 1, 4);
    ++ReadGeneration;
    TileStats = {};
    Regions.Reset();
    if (!IsCancelled()) Regions.Append(ReadRegionCoordinates(RegionDirectory));
}

TConstArrayView<FSurfaceVoxel> FWindowWorker::Read(FIntPoint Chunk)
{
    if (IsCancelled()) { return {}; }
    if (!Regions.Contains(FRegionFile::RegionOf(Chunk)))
    {
        ++TileStats.MissingChunks;
        return {};
    }
    const FIntPoint Base(FloorDiv(Chunk.X, PageWidth) * PageWidth, FloorDiv(Chunk.Y, PageWidth) * PageWidth);
    FResidentPage* Found = ResidentPages.Find(Base);
    if (Found && Found->ReadGeneration != ReadGeneration)
    {
        const FPageSources Sources(RegionDirectory, Base);
        if (Sources.CanReuse(Found->Page))
        {
            Found->bCacheHit = true;
            Found->ReadGeneration = ReadGeneration;
        }
        else
        {
            ResidentBytes -= Found->Page.Samples.GetAllocatedSize();
            ResidentPages.Remove(Base);
            Found = nullptr;
        }
    }
    if (!Found)
    {
        const bool bCacheHit = LoadPage(Base, TileStats);
        if (IsCancelled()) { return {}; }
        const uint64 Bytes = Page.Samples.GetAllocatedSize();
        constexpr int32 ResidentPageLimit = 40;
        constexpr uint64 ResidentByteLimit = 128ull * 1024 * 1024;
        while (!ResidentPages.IsEmpty() && (ResidentPages.Num() >= ResidentPageLimit || ResidentBytes + Bytes > ResidentByteLimit))
        {
            uint64 Oldest = MAX_uint64;
            FIntPoint KeyToRemove = FIntPoint::ZeroValue;
            for (const auto& Pair : ResidentPages)
            {
                if (Pair.Value.LastRead >= Oldest) { continue; }
                Oldest = Pair.Value.LastRead;
                KeyToRemove = Pair.Key;
            }
            ResidentBytes -= ResidentPages.FindChecked(KeyToRemove).Page.Samples.GetAllocatedSize();
            ResidentPages.Remove(KeyToRemove);
        }
        ResidentBytes += Bytes;
        Found = &ResidentPages.Add(Base, FResidentPage{MoveTemp(Page), 0, bCacheHit, ReadGeneration});
    }
    Found->LastRead = ++ReadCounter;
    const FIntPoint Local = Chunk - Base;
    const FChunkTile& Tile = Found->Page.Chunks[Local.X + Local.Y * PageWidth];
    switch (Tile.Status)
    {
    case EChunkStatus::Missing: ++TileStats.MissingChunks; break;
    case EChunkStatus::Skipped: ++TileStats.SkippedChunks; break;
    case EChunkStatus::Loaded:
        if (Found->bCacheHit) { ++TileStats.CachedChunks; }
        else { ++TileStats.ParsedChunks; }
        break;
    }
    return Tile.SampleCount ? MakeArrayView(Found->Page.Samples.GetData() + Tile.SampleOffset, Tile.SampleCount)
                            : TConstArrayView<FSurfaceVoxel>();
}

FLoadResult FWindowWorker::Run(const FLoadRequest& Request)
{
    FLoadResult Result;
    const double Start = FPlatformTime::Seconds();
    const FIntPoint Center = Request.CenterChunk;
    if (Request.SaveDirectory.IsEmpty() || Center.X < MIN_int32 + WindowWidth || Center.X > MAX_int32 - WindowWidth ||
        Center.Y < MIN_int32 + WindowWidth || Center.Y > MAX_int32 - WindowWidth)
    {
        Result.Error = TEXT("A save directory and valid Minecraft chunk coordinates are required");
        return Result;
    }
    if (!Initialize({Request.SaveDirectory, TEXT("minecraft:overworld"), Request.CacheDirectory},
        Request.MaterialOverrides, Result.Error)) { return Result; }

    const FIntPoint First = Center - FIntPoint(WindowWidth / 2, WindowWidth / 2);
    const FIntPoint Last = First + FIntPoint(WindowWidth - 1, WindowWidth - 1);
    const FIntPoint FirstPage(FloorDiv(First.X, PageWidth) * PageWidth, FloorDiv(First.Y, PageWidth) * PageWidth);
    Result.Chunks.SetNum(WindowWidth * WindowWidth);
    for (int32 Z = FirstPage.Y; Z <= Last.Y && !IsCancelled(); Z += PageWidth)
    {
        for (int32 X = FirstPage.X; X <= Last.X && !IsCancelled(); X += PageWidth)
        {
            const bool bCacheHit = LoadPage(FIntPoint(X, Z), Result.Stats);
            if (!IsCancelled()) { AddPageToWindow(First, Result, bCacheHit); }
        }
    }
    if (IsCancelled())
    {
        Result = {};
        Result.Error = TEXT("Anvil worker is shutting down");
    }
    Result.Stats.WorkerMs = (FPlatformTime::Seconds() - Start) * 1000.0;
    return Result;
}
}

FLoadResult LoadWindow(const FLoadRequest& Request, const TAtomic<bool>& Stopping)
{
    check(!IsInGameThread());
    return FWindowWorker([&Stopping] { return Stopping.Load(); }).Run(Request);
}

TUniquePtr<ITileReader> OpenTileReader(const FTileReaderRequest& Request, TFunction<bool()> IsCancelled, FString& Error)
{
    auto Reader = MakeUnique<FWindowWorker>(MoveTemp(IsCancelled), Request.ParseWorkers);
    Reader->bClipmap = true;
    if (!Reader->Initialize(Request, {}, Error)) { return nullptr; }
    return Reader;
}
}
