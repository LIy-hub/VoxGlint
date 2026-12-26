#include "VoxelPyramidStore.h"

#if WITH_DEV_AUTOMATION_TESTS && PLATFORM_WINDOWS
#include "AnvilDynamicMaterials.h"
#include "ClipmapBuild.h"
#include "ClipmapPackedData.h"
#include "VoxelClipmapActor.h"
#include "Camera/CameraActor.h"
#include "Engine/Engine.h"
#include "GameFramework/PlayerController.h"
#include "GenericPlatform/GenericPlatformFile.h"
#include "HAL/IConsoleManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/CommandLine.h"
#include "Misc/Compression.h"
#include "Misc/FileHelper.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "HAL/FileManager.h"
#include "DynamicRHI.h"
#include "SceneInterface.h"
#include "Windows/WindowsHWrapper.h"

namespace MinecraftVoxelClipmap
{
namespace
{
constexpr int32 Sector = 4096, ChunkColumns = 1024;

void Put32(uint8* Dest, uint32 Value)
{
    for (int32 I = 0; I < 4; ++I) Dest[I] = uint8(Value >> (24 - 8 * I));
}

void Put32(TArray<uint8>& Data, uint32 Value)
{
    uint8 Bytes[4];
    Put32(Bytes, Value);
    Data.Append(Bytes, sizeof(Bytes));
}

void String(TArray<uint8>& Data, const ANSICHAR* Value)
{
    const int32 Size = FCStringAnsi::Strlen(Value);
    Data.Add(uint8(Size >> 8));
    Data.Add(uint8(Size));
    Data.Append(reinterpret_cast<const uint8*>(Value), Size);
}

void Tag(TArray<uint8>& Data, uint8 Type, const ANSICHAR* Name)
{
    Data.Add(Type);
    String(Data, Name);
}

bool CompressSector(TConstArrayView<uint8> Nbt, uint8* Output)
{
    FMemory::Memzero(Output, Sector);
    int32 Bytes = Sector - 5;
    if (!FCompression::CompressMemory(NAME_Zlib, Output + 5, Bytes, Nbt.GetData(), Nbt.Num())) return false;
    Put32(Output, Bytes + 1);
    Output[4] = 2;
    return true;
}

bool MakeSector(FIntPoint Chunk, const ANSICHAR* Material, uint8* Output, int32 Sections = 1)
{
    TArray<uint8> Nbt;
    Tag(Nbt, 10, "");
    Tag(Nbt, 3, "DataVersion");
    Put32(Nbt, 4903);
    Tag(Nbt, 3, "xPos");
    Put32(Nbt, Chunk.X);
    Tag(Nbt, 3, "zPos");
    Put32(Nbt, Chunk.Y);
    Tag(Nbt, 9, "sections");
    Nbt.Add(10);
    Put32(Nbt, Sections);
    for (int32 Y = 0; Y < Sections; ++Y)
    {
        Tag(Nbt, 1, "Y");
        Nbt.Add(uint8(Y));
        Tag(Nbt, 10, "block_states");
        Tag(Nbt, 9, "palette");
        Nbt.Add(10);
        Put32(Nbt, 1);
        Tag(Nbt, 8, "Name");
        String(Nbt, Material);
        Nbt.AddZeroed(3);
    }
    Nbt.Add(0);
    return CompressSector(Nbt, Output);
}

struct FFixture
{
    explicit FFixture(const TCHAR* Name)
    {
        FString Directory;
        if (!FParse::Value(FCommandLine::Get(), TEXT("PyramidTestDir="), Directory))
            Directory = FPaths::ProjectSavedDir() / TEXT("PyramidTests");
        Root = FPaths::ConvertRelativePathToFull(Directory) / Name / FGuid::NewGuid().ToString(EGuidFormats::Digits);
        Settings.SaveDirectory = Root / TEXT("region");
        Settings.PyramidDirectory = Root / TEXT("pyramid");
        Settings.Dimension = TEXT("minecraft:the_nether");
        Settings.DimensionMinY = 0;
        Settings.DimensionHeight = 32;
        Mca = Settings.SaveDirectory / TEXT("r.0.0.mca");
        IFileManager::Get().MakeDirectory(*Settings.SaveDirectory, true);
    }

    bool WriteRegion(int32 Count) const
    {
        TArray<uint8> Region;
        Region.SetNumZeroed((Count + 2) * Sector);
        for (int32 I = 0; I < Count; ++I)
        {
            const FIntPoint Chunk(I % 32, I / 32);
            const uint32 At = (I + 2) * Sector;
            Put32(Region.GetData() + 4 * I, ((I + 2) << 8) | 1);
            Put32(Region.GetData() + Sector + 4 * I, 1);
            if (!MakeSector(Chunk, "minecraft:stone", Region.GetData() + At)) return false;
        }
        return FFileHelper::SaveArrayToFile(Region, *Mca);
    }

    bool WriteSolidCube() const
    {
        TArray<uint8> Region;
        Region.SetNumZeroed((5 * 32 + 6 + 2) * Sector);
        for (int32 Z = 0; Z < 6; ++Z)
        {
            for (int32 X = 0; X < 6; ++X)
            {
                const int32 I = Z * 32 + X;
                Put32(Region.GetData() + 4 * I, ((I + 2) << 8) | 1);
                Put32(Region.GetData() + Sector + 4 * I, 1);
                if (!MakeSector(FIntPoint(X, Z), "minecraft:stone", Region.GetData() + (I + 2) * Sector, 6)) return false;
            }
        }
        return FFileHelper::SaveArrayToFile(Region, *Mca);
    }

    FString Root, Mca;
    FAnvilSourceSettings Settings;
};

class FNativeMcaWriter
{
public:
    explicit FNativeMcaWriter(const FString& Path)
        : File(CreateFileW(*Path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr))
    {
    }

    ~FNativeMcaWriter()
    {
        if (File != INVALID_HANDLE_VALUE) CloseHandle(File);
    }

    bool Change(int32 Index, bool bTimestamp, int32 Sections = 1, const ANSICHAR* Material = "minecraft:gold_block")
    {
        uint8 NewSector[Sector], Timestamp[4];
        Put32(Timestamp, 2);
        return File != INVALID_HANDLE_VALUE && MakeSector(FIntPoint(Index % 32, Index / 32), Material, NewSector, Sections)
            && Write((Index + 2) * Sector, NewSector, Sector)
            && (!bTimestamp || Write(Sector + Index * 4, Timestamp, sizeof(Timestamp)))
            && FlushFileBuffers(File);
    }

    bool TouchTimestamp(int32 Index)
    {
        uint8 Timestamp[4];
        Put32(Timestamp, 3);
        return File != INVALID_HANDLE_VALUE && Write(Sector + Index * 4, Timestamp, sizeof(Timestamp))
            && FlushFileBuffers(File);
    }

private:
    bool Write(int32 At, uint8* Data, uint32 Bytes)
    {
        LARGE_INTEGER Offset;
        Offset.QuadPart = At;
        DWORD Written = 0;
        return SetFilePointerEx(File, Offset, nullptr, FILE_BEGIN)
            && WriteFile(File, Data, Bytes, &Written, nullptr) && Written == Bytes;
    }

    HANDLE File;
};

FBuildResult BuildFixture(const FFixture& Fixture, TArray<FIntPoint> Dirty = {})
{
    return Async(EAsyncExecution::ThreadPool, [&Fixture, Dirty = MoveTemp(Dirty)]
    {
        const TSharedRef<IVoxelSource, ESPMode::ThreadSafe> Source = MakeAnvilClipmapSource(Fixture.Settings, false);
        FBuildSettings Settings;
        Settings.Radius = 32;
        Settings.Backend = EClipmapBackend::PackedArena;
        Settings.MaxVoxelSize = 16;
        Settings.ParseWorkers = 2;
        const TAtomic<bool> Stop{false};
        return Build(FIntPoint::ZeroValue, *Source, {Stop, {}}, Settings, Dirty, !Dirty.IsEmpty());
    }).Consume();
}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPyramidRoundtrip, "MinecraftVoxelClipmap.Pyramid.RoundtripAndCorruption",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FPyramidRoundtrip::RunTest(const FString&)
{
    FFixture Fixture(TEXT("roundtrip"));
    if (!TestTrue(TEXT("Wrote real compressed Anvil columns"), Fixture.WriteRegion(8))) return false;
    FVoxelPyramidStore Store(Fixture.Settings, Fixture.Settings.SaveDirectory);
    FPyramidBrick Brick;
    FString Error;
    const FTileKey Key{FIntVector::ZeroValue, 0};
    const auto Read = [&]
    {
        Store.Begin([] { return false; }, 2);
        const bool bOk = Store.ReadBrick(Key, Brick, Error);
        Store.VisitColumns(FIntRect(0, 0, 8, 1), [](FIntPoint) {});
        TestTrue(TEXT("Read LOD0 tile"), bOk);
        return Store.End();
    };
    const FSourceStats Cold = Read();
    const FPyramidCell Expected = Brick.At(0);
    TestTrue(TEXT("Buried solid survives"), (Expected.Solid & PyramidOpaque) != 0);
    TestEqual(TEXT("Cold decompressions"), Cold.McaDecompressions, 8);
    const FSourceStats Hot = Read();
    TestEqual(TEXT("Hot decompressions"), Hot.McaDecompressions, 0);
    TestEqual(TEXT("Hot cached columns"), Hot.CachedChunks, 8);
    TestTrue(TEXT("Read-back matches"), Brick.At(0) == Expected);
    const FString File = Store.GetDirectory() / TEXT("r.0.0.vgpyr");
    for (int32 Offset : {0, 8, 12, 8220, 8224, 9300, int32(INDEX_NONE)})
    {
        TArray<uint8> Bytes;
        if (!TestTrue(TEXT("Open voxel pyramid"), FFileHelper::LoadFileToArray(Bytes, *File))) return false;
        if (Offset == INDEX_NONE)
        {
            uint64 FirstPayload = 0;
            FMemory::Memcpy(&FirstPayload, Bytes.GetData() + 9300, sizeof(FirstPayload));
            if (!TestTrue(TEXT("The first brick has a bounded payload"), FirstPayload > 9300 && FirstPayload < uint64(Bytes.Num())))
                return false;
            Offset = int32(FirstPayload);
        }
        Bytes[Offset] ^= 0x55;
        if (!TestTrue(TEXT("Wrote corruption"), FFileHelper::SaveArrayToFile(Bytes, *File))) return false;
        const FSourceStats Recovered = Read();
        TestEqual(TEXT("Corrupt header or directory rebuilt from source"), Recovered.McaDecompressions, 8);
        TestTrue(TEXT("Rebuilt mesh cell matches"), Brick.At(0) == Expected);
    }
    AddInfo(FString::Printf(TEXT("Pyramid roundtrip: cold=%d hot=%d cached=%d corruption_cases=7 fixture=%s"),
        Cold.McaDecompressions, Hot.McaDecompressions, Hot.CachedChunks, *Fixture.Root));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPyramidHeaderDelta, "MinecraftVoxelClipmap.Pyramid.HeaderDeltaAndNativeSharing",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FPyramidHeaderDelta::RunTest(const FString&)
{
    FFixture Fixture(TEXT("delta"));
    if (!TestTrue(TEXT("Wrote full 1024-column region"), Fixture.WriteRegion(ChunkColumns))) return false;
    FVoxelPyramidStore Store(Fixture.Settings, Fixture.Settings.SaveDirectory);
    const auto Read = [&]
    {
        Store.Begin([] { return false; }, 4);
        Store.VisitColumns(FIntRect(0, 0, 32, 32), [](FIntPoint) {});
        return Store.End();
    };
    const FSourceStats Cold = Read();
    TestEqual(TEXT("Cold decompressions"), Cold.McaDecompressions, ChunkColumns);
    const FSourceStats Hot = Read();
    TestEqual(TEXT("Same file header decompressions"), Hot.McaDecompressions, 0);
    TestEqual(TEXT("Same file column cache hits"), Hot.CachedChunks, ChunkColumns);
    const FString CachePath = Store.GetDirectory() / TEXT("r.0.0.vgpyr");
    auto OldCache = IPlatformFile::GetPlatformPhysical().OpenRead(*CachePath, IPlatformFile::EOpenReadFlags::AllowDelete);
    if (!TestTrue(TEXT("Opened a concurrent reader on the previous pyramid"), OldCache.HasValue())) return false;
    TUniquePtr<IFileHandle> PreviousCache(MoveTemp(OldCache.GetValue()));
    uint8 BeforeReplace[8192], AfterReplace[8192];
    if (!TestTrue(TEXT("Read the previous cache contents"), PreviousCache->Read(BeforeReplace, sizeof(BeforeReplace)))) return false;
    FNativeMcaWriter Writer(Fixture.Mca);
    if (!TestTrue(TEXT("Write directly through a shared Win32 handle"),
        Writer.Change(0, true) && Writer.Change(31, true) && Writer.Change(1023, true))) return false;
    const FSourceStats Delta = Read();
    TestEqual(TEXT("Only three MCA columns actually inflated"), Delta.McaDecompressions, 3);
    TestEqual(TEXT("Three parsed columns"), Delta.ParsedChunks, 3);
    TestEqual(TEXT("1021 unaffected cached columns"), Delta.CachedChunks, 1021);
    TestEqual(TEXT("Rebuild only the affected region"), Delta.PyramidRegionsPatched, 1);
    TestTrue(TEXT("An old handle still sees the complete previous cache after the rename"),
        PreviousCache->Seek(0) && PreviousCache->Read(AfterReplace, sizeof(AfterReplace))
        && FMemory::Memcmp(BeforeReplace, AfterReplace, sizeof(BeforeReplace)) == 0);
    TestTrue(TEXT("Rebuild a subset of bricks"), Delta.PyramidBricksBaked < Cold.PyramidBricksBaked);
    TestEqual(TEXT("Reopen while the writer handle remains live"), Read().McaDecompressions, 0);
    const FIntRect Bounds(0, 0, 32, 32);
    uint64 Before = 0, After = 0;
    Store.Begin([] { return false; }, 4);
    TestTrue(TEXT("Get dependency stamp"), Store.GetLayoutStamp(Bounds, Before));
    Store.End();
    if (!TestTrue(TEXT("Rewrite just an MCA timestamp"), Writer.TouchTimestamp(23))) return false;
    Store.Begin([] { return false; }, 4);
    TestTrue(TEXT("Verify and mirror the newer MCA header"), Store.GetLayoutStamp(Bounds, After));
    const FSourceStats Metadata = Store.End();
    TestEqual(TEXT("A changed timestamp was read through MCA"), Metadata.McaDecompressions, 1);
    TestEqual(TEXT("Same voxel and coverage state retains the dependency stamp"), After, Before);
    TArray<uint8> Placeholder;
    if (!TestTrue(TEXT("Created a zero-byte placeholder region"), FFileHelper::SaveArrayToFile(Placeholder,
        *(Fixture.Settings.SaveDirectory / TEXT("r.-1.0.mca"))))) return false;
    Placeholder.SetNumZeroed(4096);
    if (!TestTrue(TEXT("Created a nonempty incomplete header"), FFileHelper::SaveArrayToFile(Placeholder,
        *(Fixture.Settings.SaveDirectory / TEXT("r.-2.0.mca"))))) return false;
    Store.Begin([] { return false; }, 4);
    TestTrue(TEXT("A zero-byte region has a stable missing-state stamp"),
        Store.GetLayoutStamp(FIntRect(-1, 0, 0, 1), After));
    TestFalse(TEXT("An incomplete nonempty header has no usable stamp"),
        Store.GetLayoutStamp(FIntRect(-33, 0, -32, 1), After));
    Store.VisitColumns(FIntRect(-1, 0, 0, 1), [](FIntPoint) {});
    Store.VisitColumns(FIntRect(-33, 0, -32, 1), [](FIntPoint) {});
    const FSourceStats Placeholders = Store.End();
    TestEqual(TEXT("Empty MCA remains source data missing"), Placeholders.MissingChunks, 1);
    TestEqual(TEXT("Nonempty incomplete MCA is skipped"), Placeholders.SkippedChunks, 1);
    AddInfo(FString::Printf(TEXT("Pyramid native delta: cold=%d same_header=%d delta=%d cache=%d modified_bricks=%d of %d fixture=%s"),
        Cold.McaDecompressions, Hot.McaDecompressions, Delta.McaDecompressions, Delta.CachedChunks,
        Delta.PyramidBricksBaked, Cold.PyramidBricksBaked, *Fixture.Root));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPyramidStreamingBackoff, "MinecraftVoxelClipmap.Pyramid.StreamingRegionBackoff",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FPyramidStreamingBackoff::RunTest(const FString&)
{
    FFixture Fixture(TEXT("streaming-region-backoff"));
    if (!TestTrue(TEXT("Wrote the independent good region"), Fixture.WriteRegion(4))) return false;
    TArray<uint8> IncompleteHeader;
    IncompleteHeader.SetNumZeroed(4096);
    if (!TestTrue(TEXT("Wrote the interrupted neighboring region header"), FFileHelper::SaveArrayToFile(IncompleteHeader,
        *(Fixture.Settings.SaveDirectory / TEXT("r.-1.0.mca"))))) return false;

    FVoxelPyramidStore Store(Fixture.Settings, Fixture.Settings.SaveDirectory, true);
    Store.Begin([] { return false; }, 1);
    uint64 Stamp = 0;
    bool bGeometry = true, bOpaque = true;
    const FTileKey Healthy{FIntVector(0, 0, 0), 0};
    const FTileKey Absent{FIntVector(-17, 0, 0), 0};
    TestTrue(TEXT("A cold region defers in the first verified cache sweep"),
        Store.QueryStreamBrick(Healthy, Stamp, bGeometry, bOpaque, false) == EPyramidBrickLookup::NeedsBake);
    TestTrue(TEXT("Actual absence resolves without fabricating geometry"),
        Store.QueryStreamBrick(Absent, Stamp, bGeometry, bOpaque, false) == EPyramidBrickLookup::Ready && !bGeometry);
    TestEqual(TEXT("The verified sweep does not inflate Anvil columns"), Store.GetStats().McaDecompressions, 0);
    TestTrue(TEXT("The healthy region has an authoritative stamp"),
        Store.GetBrickStamp(Healthy, Stamp, bGeometry, bOpaque));
    const uint64 BakedStamp = Stamp;
    TestTrue(TEXT("A verified warm page carries the same stamp as the baking path"),
        Store.QueryStreamBrick(Healthy, Stamp, bGeometry, bOpaque, false) == EPyramidBrickLookup::Ready
            && Stamp == BakedStamp);
    const int32 Decompressions = Store.GetStats().McaDecompressions;
    TestFalse(TEXT("Faulted region cannot supply a usable stamp"),
        Store.GetBrickStamp({FIntVector(-1, 0, 0), 0}, Stamp, bGeometry, bOpaque));
    for (int32 Index = 0; Index < 16; ++Index)
        TestFalse(TEXT("Same active failure is deferred until retry"), Store.GetBrickStamp(
            {FIntVector(-1 - Index, 0, 0), 0}, Stamp, bGeometry, bOpaque));
    TestTrue(TEXT("Multiple dependent page attempts reuse the single region backoff"),
        Store.GetStats().StreamingRegionBackoffs >= 16);

    FNativeMcaWriter Writer(Fixture.Mca);
    if (!TestTrue(TEXT("The independent region is edited through the native writer"), Writer.Change(0, true))) return false;
    const FIntPoint Batch[] = {FIntPoint(-1, 0), FIntPoint(0, 0)};
    TArray<FIntPoint> Changed, Deferred;
    bool bChangedCoverage = false;
    Store.PatchStreamingColumns(Batch, Changed, Deferred, bChangedCoverage);
    TestTrue(TEXT("Only failed-region columns remain deferred"), Deferred.Num() == 1 && Deferred[0] == Batch[0]);
    TestTrue(TEXT("Successful region immediately publishes the affected column"), Changed.Num() == 1 && Changed[0] == Batch[1]);
    TestEqual(TEXT("Only the independent edited column is inflated"), Store.GetStats().McaDecompressions - Decompressions, 1);
    TestFalse(TEXT("Editing the same available column preserves coverage"), bChangedCoverage);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPyramidMip, "MinecraftVoxelClipmap.Pyramid.MipFidelity",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FPyramidMip::RunTest(const FString&)
{
    const uint32 GrassDark = MakePyramidMaterial(24u << 24, 0, true, true);
    const uint32 GrassLight = MakePyramidMaterial((24u << 24) | (255u << 8) | MaterialOpaque, 14, true, true);
    const uint32 Water = MakePyramidMaterial(0x00be3f18 | MaterialWater, 15, false, true);
    FPyramidCell Children[8]{};
    Children[7].Solid = GrassLight;
    TestTrue(TEXT("A one-cell spire persists"), ReducePyramidCell(Children).Solid != 0);
    Children[0].Solid = GrassDark;
    const uint32 MipGrass = ReducePyramidCell(Children).Solid;
    const int32 Green = (DecodePyramidMaterial(MipGrass) >> 8) & 255;
    TestTrue(TEXT("Linear RGB average before tint quantization"), Green >= 114 && Green <= 145);
    TestEqual(TEXT("Mixed sunlight is averaged"), uint8((MipGrass >> 24) & 15), uint8(7));
    Children[7].Solid = 0;
    Children[7].Water = Water;
    const FPyramidCell Shore = ReducePyramidCell(Children);
    TestTrue(TEXT("Retains separate solid bed and water surface"), Shore.Solid && (Shore.Water & PyramidSurface));
    TestTrue(TEXT("Retains the distinct water color"), (DecodePyramidMaterial(SelectPyramidMaterial(Shore)) & 0xffffff) > 0x00800000);
    Children[7].Solid = GrassLight;
    TestFalse(TEXT("Water cannot replace a spire at the surface"), (ReducePyramidCell(Children).Water & PyramidSurface) != 0);
    Children[7] = {};
    TestEqual(TEXT("A cave with no recorded sky remains dark"), ReducePyramidCell(Children).Solid >> 24 & 15, 0u);
    AddInfo(FString::Printf(TEXT("Pyramid mip: linear_green=%d sky=%u water=0x%08x"), Green, (MipGrass >> 24) & 15, Shore.Water));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPyramidLocalRefresh, "MinecraftVoxelClipmap.Pyramid.LocalRefreshAndWarmSnapshot",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FPyramidLocalRefresh::RunTest(const FString&)
{
    FFixture Fixture(TEXT("local"));
    if (!TestTrue(TEXT("Wrote Anvil fixture"), Fixture.WriteRegion(8))) return false;
    const FBuildResult Cold = BuildFixture(Fixture);
    if (!TestTrue(TEXT("Cold full layout"), Cold.Error.IsEmpty() && !Cold.Tiles.IsEmpty())) return false;
    const FBuildResult Hot = BuildFixture(Fixture);
    TestTrue(TEXT("Packed derivative restored"), Hot.bLayoutCacheHit);
    TestEqual(TEXT("No hot MCA inflation"), Hot.Stats.Source.McaDecompressions, 0);
    TestEqual(TEXT("Same uploaded payload"), Hot.Stats.BufferBytes, Cold.Stats.BufferBytes);
    FVoxelPyramidStore Store(Fixture.Settings, Fixture.Settings.SaveDirectory);
    const FString Snapshot = Store.GetDirectory() / TEXT("packed.32.100.16.0.vglod");
    TArray<uint8> Broken;
    if (!TestTrue(TEXT("Read the packed derivative"), FFileHelper::LoadFileToArray(Broken, *Snapshot) && !Broken.IsEmpty())) return false;
    Broken.Last() ^= 0x40;
    if (!TestTrue(TEXT("Damage the packed derivative"), FFileHelper::SaveArrayToFile(Broken, *Snapshot))) return false;
    const FBuildResult Recovered = BuildFixture(Fixture);
    TestTrue(TEXT("Damaged layout fell back to brick meshing"), !Recovered.bLayoutCacheHit && Recovered.Error.IsEmpty());
    TestEqual(TEXT("Damaged layout fallback had no MCA decomp"), Recovered.Stats.Source.McaDecompressions, 0);
    const FTileKey Edited{FIntVector::ZeroValue, 0};
    const FTileMesh* Before = Cold.Tiles.FindByPredicate([&](const FTileMesh& Tile) { return Tile.Key == Edited; });
    if (!TestNotNull(TEXT("Initial mesh for edited tile"), Before)) return false;
    FNativeMcaWriter Writer(Fixture.Mca);
    if (!TestTrue(TEXT("Modify a sector without changing either 4 KiB table"), Writer.Change(0, false))) return false;
    const FBuildResult Changed = BuildFixture(Fixture, {FIntPoint::ZeroValue});
    TestTrue(TEXT("Locally remeshed the edit"), Changed.bLocalRefresh && !Changed.bNeedsFullBuild && Changed.Error.IsEmpty());
    TestEqual(TEXT("Forced same-header edit reads one MCA column"), Changed.Stats.Source.McaDecompressions, 1);
    TestTrue(TEXT("Only a bounded mesh neighborhood participated"), Changed.RefreshedTiles.Num() > 0
        && Changed.RefreshedTiles.Num() < Cold.Stats.TileCount);
    const FTileMesh* After = Changed.Tiles.FindByPredicate([&](const FTileMesh& Tile) { return Tile.Key == Edited; });
    TestTrue(TEXT("Edited tile was replaced with a new mesh"), After && Before->MeshHash != After->MeshHash);
    const FBuildResult Restart = BuildFixture(Fixture);
    TestTrue(TEXT("Old derived mesh rejected after forced edit"), !Restart.bLayoutCacheHit && Restart.Error.IsEmpty());
    TestEqual(TEXT("Rebuild uses regional mip directly"), Restart.Stats.Source.McaDecompressions, 0);
    AddInfo(FString::Printf(TEXT("Pyramid work scope: full_candidates=%d local_candidates=%d warm_snapshot=%d changed_decompressions=%d fixture=%s"),
        Cold.Stats.TileCount, Changed.RefreshedTiles.Num(), Hot.bLayoutCacheHit, Changed.Stats.Source.McaDecompressions, *Fixture.Root));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPyramidOccludedBoundary, "MinecraftVoxelClipmap.Pyramid.OccludedBoundary",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FPyramidOccludedBoundary::RunTest(const FString&)
{
    FFixture Fixture(TEXT("occluded-boundary"));
    Fixture.Settings.DimensionHeight = 96;
    if (!TestTrue(TEXT("Wrote a 96-cubed opaque cube"), Fixture.WriteSolidCube())) return false;
    FVoxelPyramidStore Store(Fixture.Settings, Fixture.Settings.SaveDirectory);
    FNativeMcaWriter Writer(Fixture.Mca);
    FPyramidBrick Brick;
    FString Error;
    const FTileKey Center{FIntVector(1, 1, 1), 0};
    const auto Read = [&]
    {
        Store.Begin([] { return false; }, 4);
        TestTrue(TEXT("Read center 32-cubed brick"), Store.ReadBrick(Center, Brick, Error));
        return Store.End();
    };
    const FString Cache = Store.GetDirectory() / TEXT("r.0.0.vgpyr");
    constexpr int32 CentralEntry = 9300 + (16 * 16 + 16 + 1) * 32;
    const auto Inspect = [&](uint8& Kind, uint32& Payload)
    {
        TArray<uint8> File;
        if (!FFileHelper::LoadFileToArray(File, *Cache) || File.Num() < CentralEntry + 32) return false;
        Kind = File[CentralEntry + 28];
        FMemory::Memcpy(&Payload, File.GetData() + CentralEntry + 8, sizeof(Payload));
        return true;
    };
    TestEqual(TEXT("Cold cube decoded"), Read().McaDecompressions, 36);
    uint8 Kind = 0;
    uint32 Payload = 0;
    if (!TestTrue(TEXT("Inspect the enclosed brick directory"), Inspect(Kind, Payload))) return false;
    TestEqual(TEXT("An enclosed uniform brick is OccludedSolid"), Kind, uint8(2));
    TestEqual(TEXT("OccludedSolid has a zero-byte payload"), Payload, 0u);
    TestTrue(TEXT("Retains uniform solid occupancy"), Brick.bAllOpaque && Brick.At(0).Solid != 0);
    const uint32 Stone = Brick.At(0).Solid;

    if (!TestTrue(TEXT("Replace one concealed column with another material"), Writer.Change(66, true, 6))) return false;
    TestEqual(TEXT("Only that column decompressed"), Read().McaDecompressions, 1);
    if (!TestTrue(TEXT("Inspect hidden nonuniform brick"), Inspect(Kind, Payload))) return false;
    TestEqual(TEXT("Arbitrary concealed material remains in the palette"), Kind, uint8(3));
    TestTrue(TEXT("Nonuniform concealment retains a compressed record"), Payload > 0 && Brick.bAllOpaque && Brick.At(0).Solid != Stone);
    const uint32 HiddenGold = Brick.At(0).Solid;
    const uint32 HiddenPayload = Payload;

    if (!TestTrue(TEXT("Excavate the neighboring column without rewrites to the hidden column"),
        Writer.Change(65, true, 6, "minecraft:air"))) return false;
    TestEqual(TEXT("Only the excavated column decompressed"), Read().McaDecompressions, 1);
    TestEqual(TEXT("The revealed unchanged gold boundary remains exact"), Brick.At(0).Solid, HiddenGold);
    const FBuildResult Exposed = BuildFixture(Fixture);
    const FTileMesh* Revealed = Exposed.Tiles.FindByPredicate([&](const FTileMesh& Tile) { return Tile.Key == Center; });
    const uint16 ExpectedId = GetPackedClipmapMaterialId(DecodePyramidMaterial(HiddenGold), false);
    TestTrue(TEXT("Meshing uses gold on the exposed face"),
        Revealed && Revealed->Packed->Quads.ContainsByPredicate([ExpectedId](const FPackedClipmapQuad& Quad)
        {
            return Quad.GetFace() == EFace::NegativeX && Quad.GetPosition().X == 0 && Quad.GetMaterialId() == ExpectedId;
        }));
    AddInfo(FString::Printf(TEXT("Occluded brick fixture: uniform_payload=0 mixed_payload=%u unchanged_boundary=0x%08x path=%s"),
        HiddenPayload, HiddenGold, *Fixture.Root));
    return true;
}

namespace
{
class FPyramidCacheSwitch final : public IAutomationLatentCommand
{
public:
    FPyramidCacheSwitch(FAutomationTestBase& InTest, AVoxelClipmapActor& InActor,
        ACameraActor& InCamera, IConsoleVariable& InCache)
        : Test(InTest), Actor(InActor), Camera(InCamera), Cache(InCache), Previous(InCache.GetInt())
    {
        Cache.Set(0, ECVF_SetByConsole);
    }

    bool Update() override
    {
        if (FPlatformTime::Seconds() - Started >= 45.0)
        {
            Test.AddError(TEXT("Timed out waiting for the storage A/B switch."));
            return Finish();
        }
        const FStreamingStatus Streaming = Actor.GetStreamingStatus();
        const FLodLayoutStatus Layout = Actor.GetLodLayoutStatus();
        if (Phase == 0 && Streaming.CommittedLayouts == 1)
        {
            Test.TestFalse(TEXT("MCA reader committed with storage A"), Layout.CommittedBuild.bPyramidCache);
            Backend = Layout.CommittedBuild.Backend;
            Actor.SetLayoutLocked(true);
            Cache.Set(1, ECVF_SetByConsole);
            UnlockAt = GFrameCounter + 15;
            Phase = 1;
        }
        else if (Phase == 1 && GFrameCounter >= UnlockAt)
        {
            Test.TestTrue(TEXT("An active layout lock keeps storage A"),
                Streaming.CommittedLayouts == 1 && !Layout.CommittedBuild.bPyramidCache && Layout.bLayoutLocked);
            Actor.SetLayoutLocked(false);
            Phase = 2;
        }
        else if (Phase == 2 && Streaming.CommittedLayouts >= 2)
        {
            Test.TestTrue(TEXT("Pyramid reader committed with storage B"),
                Layout.CommittedBuild.bPyramidCache && Layout.Source.PyramidRegionsBuilt > 0);
            Test.TestTrue(TEXT("Storage switch kept the same renderer"), Layout.CommittedBuild.Backend == Backend);
            Cache.Set(0, ECVF_SetByConsole);
            Phase = 3;
        }
        else if (Phase == 3 && Streaming.CommittedLayouts >= 3)
        {
            Test.TestTrue(TEXT("Switched back to MCA with the same renderer"),
                !Layout.CommittedBuild.bPyramidCache && Layout.Source.PyramidRegions == 0
                    && Layout.CommittedBuild.Backend == Backend);
            return Finish();
        }
        return false;
    }

private:
    bool Finish()
    {
        Cache.Set(Previous, ECVF_SetByConsole);
        Actor.Destroy();
        Camera.Destroy();
        return true;
    }

    FAutomationTestBase& Test;
    AVoxelClipmapActor& Actor;
    ACameraActor& Camera;
    IConsoleVariable& Cache;
    const int32 Previous;
    const double Started = FPlatformTime::Seconds();
    uint64 UnlockAt = 0;
    int32 Phase = 0;
    EClipmapBackend Backend = EClipmapBackend::Legacy;
};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPyramidSwitchTest, "MinecraftVoxelClipmap.StorageSwitch",
    EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FPyramidSwitchTest::RunTest(const FString&)
{
    UWorld* World = nullptr;
    for (const FWorldContext& Context : GEngine->GetWorldContexts())
        if (Context.WorldType == EWorldType::Game) { World = Context.World(); break; }
    APlayerController* Player = World ? World->GetFirstPlayerController() : nullptr;
    IConsoleVariable* Cache = IConsoleManager::Get().FindConsoleVariable(TEXT("r.VoxGlint.Clipmap.PyramidCache"));
    if (!TestTrue(TEXT("Standalone game has a local player and the storage switch"), Player && Cache)) return false;
    FFixture Fixture(TEXT("storage-switch"));
    if (!TestTrue(TEXT("Wrote actual Anvil input"), Fixture.WriteRegion(8))) return false;
    FAnvilSourceSettings Settings = Fixture.Settings;
    Settings.Dimension = TEXT("minecraft:overworld");
    Settings.DimensionHeight = MaxBlockY - MinBlockY;
    Settings.DimensionMinY = MinBlockY;
    AVoxelClipmapActor* Actor = World->SpawnActor<AVoxelClipmapActor>();
    ACameraActor* Camera = World->SpawnActor<ACameraActor>(FVector(400, -400, 3200), FRotator(-40, 0, 0));
    if (!TestTrue(TEXT("Spawned the storage switch actors"), Actor && Camera)) return false;
    Player->SetViewTarget(Camera);
    Actor->CameraTarget = Camera;
    Actor->SetRenderRadius(32);
    Actor->SetVoxelSource(MakeAnvilClipmapSource(MoveTemp(Settings), false));
    FAutomationTestFramework::Get().EnqueueLatentCommand(MakeShared<FPyramidCacheSwitch>(*this, *Actor, *Camera, *Cache));
    return true;
}

namespace
{
class FIncrementalSwitch final : public IAutomationLatentCommand
{
public:
    FIncrementalSwitch(FAutomationTestBase& InTest, AVoxelClipmapActor& InActor, ACameraActor& InCamera,
        IConsoleVariable& InMode)
        : Test(InTest), Actor(InActor), Camera(InCamera), Mode(InMode), Original(InMode.GetInt())
    {
        Mode.Set(0, ECVF_SetByConsole);
    }

    bool Update() override
    {
        if (FPlatformTime::Seconds() - Start > 90)
        {
            Test.AddError(TEXT("Timed out during incremental streaming A/B and lock verification."));
            return Finish();
        }
        const auto Streaming = Actor.GetStreamingStatus();
        const auto Layout = Actor.GetLodLayoutStatus();
        if (Phase == 0 && Streaming.CommittedLayouts >= 1)
        {
            Test.TestFalse(TEXT("The complete-layout path committed first"), Layout.bIncrementalStreaming);
            Mode.Set(1, ECVF_SetByConsole);
            Phase = 1;
        }
        else if (Phase == 1 && Streaming.CommittedLayouts >= 2)
        {
            Test.TestTrue(TEXT("Incremental path committed its real packed layout"), Layout.bIncrementalStreaming
                && Layout.bIncrementalFinalReady && Layout.ReadyFinalPages == Layout.FinalPages && Layout.FinalPages > 0);
            Actor.SetLayoutLocked(true);
            Mode.Set(0, ECVF_SetByConsole);
            Unlock = GFrameCounter + 15;
            Phase = 2;
        }
        else if (Phase == 2 && GFrameCounter >= Unlock)
        {
            Test.TestTrue(TEXT("A locked layout defers the switch"), Layout.bLayoutLocked && Layout.bIncrementalStreaming
                && Streaming.CommittedLayouts == 2);
            Actor.SetLayoutLocked(false);
            Phase = 3;
        }
        else if (Phase == 3 && Streaming.CommittedLayouts >= 3)
        {
            Test.TestFalse(TEXT("Returning to the complete-layout path succeeds"), Layout.bIncrementalStreaming);
            Test.TestTrue(TEXT("The packed renderer remained selected"), Layout.CommittedBuild.Backend == EClipmapBackend::PackedArena);
            return Finish();
        }
        return false;
    }

private:
    bool Finish()
    {
        Mode.Set(Original, ECVF_SetByConsole);
        Actor.Destroy();
        Camera.Destroy();
        return true;
    }
    FAutomationTestBase& Test;
    AVoxelClipmapActor& Actor;
    ACameraActor& Camera;
    IConsoleVariable& Mode;
    const int32 Original;
    const double Start = FPlatformTime::Seconds();
    uint64 Unlock = 0;
    int32 Phase = 0;
};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPyramidIncrementalSwitchTest, "MinecraftVoxelClipmap.IncrementalSwitch",
    EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FPyramidIncrementalSwitchTest::RunTest(const FString&)
{
    UWorld* World = nullptr;
    for (const FWorldContext& Context : GEngine->GetWorldContexts())
        if (Context.WorldType == EWorldType::Game) { World = Context.World(); break; }
    APlayerController* Player = World ? World->GetFirstPlayerController() : nullptr;
    IConsoleVariable* Mode = IConsoleManager::Get().FindConsoleVariable(TEXT("r.VoxGlint.Clipmap.IncrementalStreaming"));
    if (!TestTrue(TEXT("Standalone game has a local player and the streaming switch"), Player && Mode)) return false;
    FFixture Fixture(TEXT("incremental-switch"));
    if (!TestTrue(TEXT("Wrote actual Anvil input"), Fixture.WriteRegion(8))) return false;
    FAnvilSourceSettings Settings = Fixture.Settings;
    Settings.Dimension = TEXT("minecraft:overworld");
    Settings.DimensionHeight = MaxBlockY - MinBlockY;
    Settings.DimensionMinY = MinBlockY;
    AVoxelClipmapActor* Actor = World->SpawnActor<AVoxelClipmapActor>();
    ACameraActor* Camera = World->SpawnActor<ACameraActor>(FVector(400, -400, 3200), FRotator(-40, 0, 0));
    if (!TestTrue(TEXT("Spawned the streaming switch actors"), Actor && Camera)) return false;
    Player->SetViewTarget(Camera);
    Actor->CameraTarget = Camera;
    Actor->SetRenderRadius(32);
    Actor->SetVoxelSource(MakeAnvilClipmapSource(MoveTemp(Settings), false), 71);
    FAutomationTestFramework::Get().EnqueueLatentCommand(MakeShared<FIncrementalSwitch>(*this, *Actor, *Camera, *Mode));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FClipmapRegionRefreshTest, "MinecraftVoxelClipmap.Pyramid.LiveColumnRefresh",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FClipmapRegionRefreshTest::RunTest(const FString&)
{
    using namespace MinecraftAnvil;
    const FFixture Fixture(TEXT("live-column-refresh"));
    if (!TestTrue(TEXT("Wrote a populated region"), Fixture.WriteRegion(64))) return false;
    auto Reader = OpenColumnRegionReader(Fixture.Settings.SaveDirectory, FIntPoint::ZeroValue, 0, 32, false);
    Reader->PrefetchForBulkRead();
    const auto Initial = Reader->GetHeader();
    FNativeMcaWriter Writer(Fixture.Mca);
    if (!TestTrue(TEXT("Same location and second, new payload"), Writer.Change(5, false, 1, "example:rock"))) return false;
    TBitArray<> Changed;
    if (!TestTrue(TEXT("Refreshed a buffered reader"), Reader->RefreshBufferedColumns(Changed))) return false;
    TestTrue(TEXT("Header alone cannot detect this edit"), Initial == Reader->GetHeader());
    TestTrue(TEXT("Only the rewritten sector changed"), Changed.CountSetBits() == 1 && Changed[5]);
    TestTrue(TEXT("A second pass uses the new snapshot"), Reader->RefreshBufferedColumns(Changed) && !Changed.Contains(true));

    FVoxelPyramidStore Store(Fixture.Settings, Fixture.Settings.SaveDirectory, true);
    auto Registry = FDynamicMaterialRegistry::Open(Store.GetDirectory());
    Registry->BeginScene();
    FDynamicMaterialRegistry::SetActive(Registry);
    ON_SCOPE_EXIT { FDynamicMaterialRegistry::SetActive(nullptr); };
    Store.Begin([] { return false; }, 1);
    const FTileKey Key{FIntVector(2, 0, 0), 0};
    const auto Prepare = [&] { return Store.PrepareStreamRegionBatch(MakeArrayView(&Key, 1), 1).Num() == 1; };
    if (!TestTrue(TEXT("Read all 64 columns"), Prepare() && Store.GetStats().McaDecompressions == 64)) return false;
    FBlockMaterial Red;
    Red.LinearRGBA = FLinearColor::Red;
    Registry->ApplyBlock(TEXT("example:unrelated"), Red);
    TestTrue(TEXT("Unrelated material does not reparse a cold-built region"),
        Prepare() && Store.GetStats().McaDecompressions == 64);
    Registry->ApplyBlock(TEXT("example:rock"), Red);
    Registry->TakeAffectedColumns();
    TestTrue(TEXT("A consumed notification still refreshes the observed column"),
        Prepare() && Store.GetStats().McaDecompressions == 65);
    FPyramidBrick Brick;
    TestTrue(TEXT("Edited column uses its new material"),
        Store.ReadPreparedStreamBrick(Key, Brick) == EPyramidBrickLookup::Ready
        && (DecodePyramidMaterial(Brick.At(16).Solid) & 0xffffffu) == 0xffu);
    Store.End();
    return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FClipmapSourceCoverageTest, "MinecraftVoxelClipmap.Pyramid.StreamingCoverageDelta",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FClipmapSourceCoverageTest::RunTest(const FString&)
{
    const FFixture Fixture(TEXT("streaming-coverage-delta"));
    if (!TestTrue(TEXT("Wrote four columns"), Fixture.WriteRegion(4))) return false;
    FVoxelPyramidStore Store(Fixture.Settings, Fixture.Settings.SaveDirectory, true);
    Store.Begin([] { return false; }, 1);
    const auto Count = [&]
    {
        int32 Available = 0;
        Store.VisitStreamingColumns(FIntRect(0, 0, 5, 1), [&](FIntPoint, bool bPresent) { Available += bPresent; });
        return Available;
    };
    TestEqual(TEXT("The coverage scan precedes the cold bake"), Count(), 4);
    TArray<FIntPoint> Changed, Deferred;
    bool bCoverageChanged = false;
    Store.PatchStreamingColumns(TArray<FIntPoint>{FIntPoint(1, 0)}, Changed, Deferred, bCoverageChanged);
    TestTrue(TEXT("A new cache does not add new terrain"), Deferred.IsEmpty() && !bCoverageChanged);
    if (!TestTrue(TEXT("Saved one more column"), Fixture.WriteRegion(5))) return false;
    Store.PatchStreamingColumns(TArray<FIntPoint>{FIntPoint(4, 0)}, Changed, Deferred, bCoverageChanged);
    TestTrue(TEXT("A real first save invalidates the coverage mask"), Deferred.IsEmpty() && bCoverageChanged);
    TestEqual(TEXT("Rescan sees the new column"), Count(), 5);
    Store.End();
    return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FClipmapRegionConcurrentSaveTest, "MinecraftVoxelClipmap.Pyramid.SaveDuringBulkRead",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FClipmapRegionConcurrentSaveTest::RunTest(const FString&)
{
    const FFixture Fixture(TEXT("save-during-bulk-read"));
    if (!TestTrue(TEXT("Populated 16 stacks"), Fixture.WriteRegion(64))) return false;
    FNativeMcaWriter Writer(Fixture.Mca);
    FVoxelPyramidStore Store(Fixture.Settings, Fixture.Settings.SaveDirectory, true);
    // Trigger a real save from a cancellation checkpoint after the first
    // stack has been read. One region, one lane, no timing-dependent sleeps.
    int32 Checkpoints = 0;
    bool bSaved = false;
    Store.Begin([&]
    {
        if (Store.GetStreamingRegionScratchBytes() && ++Checkpoints == 8)
            bSaved = Writer.Change(0, true, 1, "minecraft:air");
        return false;
    }, 1);
    const FTileKey Key{FIntVector::ZeroValue, 0};
    const auto Ready = Store.PrepareStreamRegionBatch(MakeArrayView(&Key, 1), 1);
    TestTrue(TEXT("A save landed while the snapshot was in use"), bSaved);
    TestTrue(TEXT("Same bake can publish the new revision"), Ready.Contains(FIntPoint::ZeroValue));
    TestEqual(TEXT("Only one 2x2 stack re-read"), Store.GetStats().McaDecompressions, 64 + 4);
    FPyramidBrick Brick;
    if (TestTrue(TEXT("Read the published revision"),
        Store.ReadPreparedStreamBrick(Key, Brick) == EPyramidBrickLookup::Ready))
    {
        // Known air carries light metadata. Only decode colors for present solids.
        TestEqual(TEXT("New air retains the saved block-light flag"), Brick.At(0).Solid, PyramidKnownAirBlock);
        TestEqual(TEXT("Air has no drawable material"), SelectPyramidMaterial(Brick.At(0)), 0u);
        TestTrue(TEXT("Neighboring stone remains opaque"), (Brick.At(16).Solid & PyramidOpaque) != 0);
        TestEqual(TEXT("Neighboring stone matches the unchanged row"),
            SelectPyramidMaterial(Brick.At(16)), SelectPyramidMaterial(Brick.At(16 * TileEdge)));
    }
    Store.End();
    return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FClipmapRegionBatchTest, "MinecraftVoxelClipmap.P1C1.ColdRegionBatchOnce",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FClipmapRegionBatchTest::RunTest(const FString&)
{
    const FFixture Fixture(TEXT("cold-region-once"));
    if (!TestTrue(TEXT("Wrote one populated MCA region"), Fixture.WriteRegion(ChunkColumns))) return false;
    FVoxelPyramidStore Store(Fixture.Settings, Fixture.Settings.SaveDirectory, true);
    Store.Begin([] { return false; }, 2);
    const FTileKey Requests[] = {
        {FIntVector(0, 0, 0), 0}, {FIntVector(1, 0, 4), 0}, {FIntVector(5, 0, 3), 1},
        {FIntVector(3, 0, 2), 2}, {FIntVector(1, 0, 1), 3}, {FIntVector(0, 0, 0), 4}
    };
    int64 Scratch = -1;
    TestTrue(TEXT("No region is opened for data when the scratch budget cannot admit it"),
        Store.PrepareStreamRegionBatch(Requests, 2, 0, &Scratch).IsEmpty() && Scratch == 0);
    FPyramidBrick Brick;
    TestTrue(TEXT("A page read only signals its cold region dependency"),
        Store.ReadPreparedStreamBrick(Requests[0], Brick) == EPyramidBrickLookup::NeedsBake);
    const auto Prepared = Store.PrepareStreamRegionBatch(Requests, 2, MAX_int64, &Scratch);
    TestTrue(TEXT("All page requests publish one physical region with accounted workspace"),
        Prepared.Num() == 1 && Prepared[0] == FIntPoint(0, 0) && Scratch > 0);
    for (const FTileKey& Key : Requests)
    {
        uint64 Stamp = 0;
        bool bGeometry = false, bOpaque = false;
        TestTrue(TEXT("Waiting bricks obtain the published pyramid"),
            Store.QueryStreamBrick(Key, Stamp, bGeometry, bOpaque, false) == EPyramidBrickLookup::Ready
            && Stamp != 0 && bGeometry
            && Store.ReadPreparedStreamBrick(Key, Brick) == EPyramidBrickLookup::Ready);
    }
    TestTrue(TEXT("The completed region is reused without reserving scratch"),
        Store.PrepareStreamRegionBatch(Requests, 2, MAX_int64, &Scratch) == Prepared && Scratch == 0);
    const FSourceStats Stats = Store.End();
    TestEqual(TEXT("Requests for all mips use one physical MCA reader"), Stats.PyramidColdRegionReaders, 1);
    TestEqual(TEXT("Each populated column decompressed once"), Stats.McaDecompressions, ChunkColumns);
    TestEqual(TEXT("Exactly one complete region generation published"), Stats.PyramidRegionsBuilt, 1);
    TestTrue(TEXT("All five levels baked and workspace accounted"), Stats.PyramidBricksBaked >= 341
        && Stats.PyramidRegionScratchPeak > 0);
    return true;
}

namespace
{
class FClipmapLiveIncrementalCheck final : public IAutomationLatentCommand
{
public:
    FClipmapLiveIncrementalCheck(FAutomationTestBase& InTest, UWorld& InWorld, AVoxelClipmapActor& InActor,
        ACameraActor& InCamera, const FString& InMca, bool bInEdit)
        : Test(InTest), World(InWorld), Actor(InActor), Camera(InCamera), Mca(InMca), bEdit(bInEdit) {}

    bool Update() override
    {
        if (Steps > 0 && !bEdit)
        {
            Camera.SetActorLocation(FVector(400.0, -400.0 - Steps * 400.0, 4200.0));
            const TMap<FIntPoint, bool> Delta{{FIntPoint(Steps % 7, 0), (Steps & 1) != 0}};
            Actor.ApplyLoadedChunkChanges(Delta);
        }
        Actor.Tick(1.0f / 60.0f);
        const auto Status = Actor.GetStreamingStatus();
        const auto Layout = Actor.GetLodLayoutStatus();
        if (FPlatformTime::Seconds() - Start >= 45.0)
        {
            Test.AddError(FString::Printf(TEXT("Production streaming did not reach the required state: ")
                TEXT("coarse=%d/%d final=%d/%d tiles=%d in_flight=%d"),
                Layout.ReadyCoarsePages, Layout.CoarsePages, Layout.ReadyFinalPages, Layout.FinalPages,
                Status.VisibleTiles, Status.StagedTiles));
            return Finish();
        }
        if (Steps == 0)
        {
            if (!Layout.bIncrementalFinalReady || !Status.VisibleTiles || Layout.Packed.RingProxyCreated < LevelCount)
                return false;
            Initial = Layout;
            InitialRefreshes = Status.CommittedRefreshes;
            ++Steps;
            if (!bEdit) return false;
            FNativeMcaWriter Writer(Mca);
            if (!Test.TestTrue(TEXT("Flushed a real replacement MCA column"), Writer.Change(0, true))) return Finish();
            const FIntPoint Column(0, 0);
            Actor.QueueSavedColumns(MakeArrayView(&Column, 1));
            return false;
        }
        if (bEdit)
        {
            Test.TestTrue(TEXT("The previous layout remains visible while a replacement is in flight"),
                Status.VisibleTiles > 0);
            Test.TestEqual(TEXT("Dirty save never decrements resident coarse pages"),
                Layout.ReadyCoarsePages, Initial.ReadyCoarsePages);
            bSawUpload |= Status.StagedTiles > 0;
            if (Status.bSavedTerrainPending || Status.CommittedRefreshes <= InitialRefreshes) return false;
            Test.TestTrue(TEXT("Observed a real staged replacement before the fence receipt"), bSawUpload);
            Test.TestTrue(TEXT("Replacement published new Arena data"),
                Layout.LastRefreshUploadBytes > 0 && Layout.StreamUploadedBytes > Initial.StreamUploadedBytes);
            Test.TestTrue(TEXT("Edit completion follows the RenderThread slot receipt for the active plan"),
                Layout.StreamSlotApplied > Initial.StreamSlotApplied && Layout.StreamSlotApplied == Layout.StreamSlotIssued
                && Layout.StreamSlotPlan == Initial.StreamSlotPlan && Layout.StreamSlotRenderFrame >= Initial.StreamSlotRenderFrame);
        }
        else
        {
            if (++Steps < 60) return false;
            Test.TestEqual(TEXT("No new scene proxy during flight, replanning and mask changes"),
                Layout.Packed.RingProxyCreated, Initial.Packed.RingProxyCreated);
            Test.TestEqual(TEXT("No proxy destroyed while the same world was active"),
                Layout.Packed.RingProxyDestroyed, Initial.Packed.RingProxyDestroyed);
            Test.TestEqual(TEXT("GT scheduler never exceeded the 0.5 ms slice during movement"),
                Layout.ScheduleOverruns, Initial.ScheduleOverruns);
        }
        return Finish();
    }

private:
    bool Finish()
    {
        Actor.SetVoxelSource(nullptr);
        World.DestroyWorld(false);
        return true;
    }

    FAutomationTestBase& Test;
    UWorld& World;
    AVoxelClipmapActor& Actor;
    ACameraActor& Camera;
    FString Mca;
    FLodLayoutStatus Initial;
    int32 Steps = 0, InitialRefreshes = 0;
    const bool bEdit;
    bool bSawUpload = false;
    const double Start = FPlatformTime::Seconds();
};

bool StartClipmapLiveCheck(FAutomationTestBase& Test, const TCHAR* Name, bool bEdit)
{
    if (!Test.TestTrue(TEXT("Requires the D3D12 SM6 device for actual Arena uploads and scene proxies"),
        !GUsingNullRHI && GMaxRHIShaderPlatform == SP_PCD3D_SM6)) return false;
    const FFixture Fixture(Name);
    if (!Test.TestTrue(TEXT("Wrote compressed Anvil test terrain"), Fixture.WriteRegion(16))) return false;
    UWorld* World = UWorld::CreateWorld(EWorldType::Game, false);
    AVoxelClipmapActor* Actor = World->SpawnActor<AVoxelClipmapActor>();
    ACameraActor* Camera = World->SpawnActor<ACameraActor>(FVector(400, -400, 4200), FRotator(-30, 0, 0));
    if (!Test.TestTrue(TEXT("Created the production actor in an isolated runtime scene"), Actor && Camera && World->Scene))
    {
        World->DestroyWorld(false);
        return false;
    }
    Actor->CameraTarget = Camera;
    Actor->EnableLoadedChunkMask();
    Actor->SetRenderRadius(32);
    Actor->SetVoxelSource(MakeAnvilClipmapSource(Fixture.Settings, false), 31);
    FAutomationTestFramework::Get().EnqueueLatentCommand(
        MakeShared<FClipmapLiveIncrementalCheck>(Test, *World, *Actor, *Camera, Fixture.Mca, bEdit));
    return true;
}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FClipmapDirtyFenceLiveTest, "MinecraftVoxelClipmap.P1C1.DirtyPageFencePreservesVisibility",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FClipmapDirtyFenceLiveTest::RunTest(const FString&)
{
    return StartClipmapLiveCheck(*this, TEXT("dirty-fence-live"), true);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FClipmapPersistentRingLiveTest, "MinecraftVoxelClipmap.P1C1.PersistentRingFlightTimeslice",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FClipmapPersistentRingLiveTest::RunTest(const FString&)
{
    return StartClipmapLiveCheck(*this, TEXT("persistent-ring-live"), false);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPyramidBlockLightTest, "MinecraftVoxelClipmap.Pyramid.BlockLightAndDirectionalMip",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FPyramidBlockLightTest::RunTest(const FString&)
{
    static_assert(sizeof(FPyramidCell) == 8);

    // Write a real compressed Anvil chunk with BlockLight in an air section and a water section.
    FFixture Fixture(TEXT("blocklight-v5"));
    Fixture.Settings.DimensionHeight = 48;
    TArray<uint8> Nbt;
    Tag(Nbt, 10, "");
    Tag(Nbt, 3, "DataVersion");
    Put32(Nbt, 4903);
    Tag(Nbt, 3, "xPos");
    Put32(Nbt, 0);
    Tag(Nbt, 3, "zPos");
    Put32(Nbt, 0);
    Tag(Nbt, 9, "sections");
    Nbt.Add(10);
    Put32(Nbt, 3);

    const auto WriteSection = [&](int8 SecY, const ANSICHAR* BlockName, const uint8* BlockLightNibbles)
    {
        Tag(Nbt, 1, "Y");
        Nbt.Add(uint8(SecY));
        Tag(Nbt, 10, "block_states");
        Tag(Nbt, 9, "palette");
        Nbt.Add(10);
        Put32(Nbt, 1);
        Tag(Nbt, 8, "Name");
        String(Nbt, BlockName);
        Nbt.AddZeroed(2); // End palette compound + End block_states
        if (BlockLightNibbles)
        {
            Tag(Nbt, 7, "BlockLight");
            Put32(Nbt, 2048);
            Nbt.Append(BlockLightNibbles, 2048);
        }
        Nbt.Add(0); // End section
    };

    TArray<uint8> AirLight;
    AirLight.SetNumZeroed(2048);
    // Light west half (X < 8) to 14, keep east half (X >= 8) dark (0).
    for (int32 Y = 0; Y < 16; ++Y)
        for (int32 Z = 0; Z < 16; ++Z)
            for (int32 X = 0; X < 8; ++X)
            {
                const int32 Idx = Y * 256 + Z * 16 + X;
                AirLight[Idx / 2] |= uint8(14u << ((Idx & 1) * 4));
            }
    TArray<uint8> WaterLight;
    WaterLight.Init(uint8(11u | (11u << 4)), 2048);

    WriteSection(0, "minecraft:stone", nullptr);
    WriteSection(1, "minecraft:air", AirLight.GetData());
    WriteSection(2, "minecraft:water", WaterLight.GetData());
    Nbt.Add(0); // End root

    TArray<uint8> Compressed;
    Compressed.SetNumUninitialized(FCompression::CompressMemoryBound(NAME_Zlib, Nbt.Num()));
    int32 CompBytes = Compressed.Num();
    if (!TestTrue(TEXT("Compressed synthetic BlockLight NBT"),
        FCompression::CompressMemory(NAME_Zlib, Compressed.GetData(), CompBytes, Nbt.GetData(), Nbt.Num()))) return false;
    const int32 SectorCount = FMath::DivideAndRoundUp(CompBytes + 5, Sector);
    TArray<uint8> Region;
    Region.SetNumZeroed((2 + SectorCount) * Sector);
    Put32(Region.GetData(), (2u << 8) | uint32(SectorCount));
    Put32(Region.GetData() + Sector, 1);
    Put32(Region.GetData() + 2 * Sector, uint32(CompBytes + 1));
    Region[2 * Sector + 4] = 2;
    FMemory::Memcpy(Region.GetData() + 2 * Sector + 5, Compressed.GetData(), CompBytes);
    if (!TestTrue(TEXT("Wrote BlockLight Anvil region"), FFileHelper::SaveArrayToFile(Region, *Fixture.Mca))) return false;

    FVoxelPyramidStore Store(Fixture.Settings, Fixture.Settings.SaveDirectory);
    FPyramidBrick Brick0, Brick1;
    FString Error;
    const auto ReadBoth = [&]
    {
        Store.Begin([] { return false; }, 1);
        const bool bOk0 = Store.ReadBrick({FIntVector(0, 0, 0), 0}, Brick0, Error);
        const bool bOk1 = Store.ReadBrick({FIntVector(0, 1, 0), 0}, Brick1, Error);
        Store.VisitColumns(FIntRect(0, 0, 1, 1), [](FIntPoint) {});
        const FSourceStats Stats = Store.End();
        return bOk0 && bOk1 && Stats.SkippedChunks == 0;
    };
    if (!TestTrue(TEXT("Cold Pyramid v5 bake succeeded"), ReadBoth())) return false;
    if (!TestTrue(TEXT("Hot Pyramid v5 readback succeeded"), ReadBoth())) return false;

    const auto AtCell = [](const FPyramidBrick& B, int32 X, int32 Y, int32 Z)
    {
        return B.At((Y * TileEdge + Z) * TileEdge + X);
    };
    TestEqual(TEXT("Opaque stone stores zero neighbor BlockLight"), GetPyramidLight(AtCell(Brick0, 2, 4, 2)) & 15u, 0u);
    TestEqual(TEXT("Lit air cell roundtrips BlockLight=14"), GetPyramidLight(AtCell(Brick0, 3, 20, 4)) & 15u, 14u);
    TestEqual(TEXT("Dark air cell roundtrips BlockLight=0"), GetPyramidLight(AtCell(Brick0, 12, 20, 4)) & 15u, 0u);
    TestEqual(TEXT("Lit water cell roundtrips BlockLight=11"), GetPyramidLight(AtCell(Brick1, 5, 4, 5)) & 15u, 11u);

    // Verify LOD 1+ directional 6-face retained BlockLight: lit +Y air over opaque stone retains +Y without bleeding to -Y.
    FPyramidCell WallChildren[8]{};
    const uint32 Stone = MakePyramidMaterial(0x1f808080 | MaterialOpaque, 0, false, true);
    for (int32 I = 0; I < 4; ++I) WallChildren[I] = {Stone, 0}; // Bottom (Y=0) opaque stone
    for (int32 I = 4; I < 8; ++I) WallChildren[I] = {PyramidKnownAirBlock, 14u}; // Top (Y=1) lit street air
    const FPyramidCell ReducedFloor = ReducePyramidCell(WallChildren);
    const uint32 FloorLight = GetPyramidLight(ReducedFloor);
    TestEqual(TEXT("Coarse solid retains +Y street BlockLight=14"), (FloorLight >> (4 + 2 * 4)) & 15u, 14u);
    TestEqual(TEXT("Coarse solid blocks downward bleed to -Y (0)"), (FloorLight >> (4 + 3 * 4)) & 15u, 0u);

    // Verify pure-air cubic energy reduction ignores unknown neighbors while counting known dark air.
    FPyramidCell AirChildren[8]{};
    for (int32 I = 0; I < 4; ++I) AirChildren[I] = {PyramidKnownAirBlock, 14u};
    for (int32 I = 4; I < 6; ++I) AirChildren[I] = {PyramidKnownAirBlock, 0u};
    // Children 6..7 remain unknown {}. Mean cubic energy = (4 * 14^3) / 6 = 1829.3 -> level 12 (12^3=1728).
    const FPyramidCell ReducedAir = ReducePyramidCell(AirChildren);
    TestEqual(TEXT("Cubic-mean air mip preserves energy without unknown dilution"), GetPyramidLight(ReducedAir) & 15u, 12u);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPyramidNonSeaLevelWaterTest, "MinecraftVoxelClipmap.Pyramid.NonSeaLevelWaterSurfaceAndBed",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FPyramidNonSeaLevelWaterTest::RunTest(const FString&)
{
    constexpr int32 BedTop = 64, WaterTop = 70;
    constexpr float Surface = WaterTop + 0.875f;
    FFixture Fixture(TEXT("non-sea-level-water"));
    Fixture.Settings.Dimension = TEXT("minecraft:overworld");
    Fixture.Settings.DimensionHeight = 96;
    TArray<uint8> Region;
    Region.SetNumZeroed(4 * Sector);
    for (int32 ChunkX : {3, 4})
    {
        TArray<uint8> Nbt;
        Tag(Nbt, 10, "");
        Tag(Nbt, 3, "DataVersion");
        Put32(Nbt, 4903);
        Tag(Nbt, 3, "xPos");
        Put32(Nbt, ChunkX);
        Tag(Nbt, 3, "zPos");
        Put32(Nbt, 0);
        Tag(Nbt, 9, "sections");
        Nbt.Add(10);
        Put32(Nbt, 2);
        Tag(Nbt, 1, "Y");
        Nbt.Add(3);
        Tag(Nbt, 10, "block_states");
        Tag(Nbt, 9, "palette");
        Nbt.Add(10);
        Put32(Nbt, 1);
        Tag(Nbt, 8, "Name");
        String(Nbt, "minecraft:stone");
        Nbt.AddZeroed(3);
        Tag(Nbt, 1, "Y");
        Nbt.Add(4);
        Tag(Nbt, 10, "block_states");
        Tag(Nbt, 9, "palette");
        Nbt.Add(10);
        Put32(Nbt, 2);
        Tag(Nbt, 8, "Name");
        String(Nbt, "minecraft:air");
        Nbt.Add(0);
        Tag(Nbt, 8, "Name");
        String(Nbt, "minecraft:water");
        Tag(Nbt, 10, "Properties");
        Tag(Nbt, 8, "level");
        String(Nbt, "0");
        Nbt.AddZeroed(2);
        Tag(Nbt, 12, "data");
        Put32(Nbt, 256);
        for (int32 Y = 0; Y < 16; ++Y) for (int32 Z = 0; Z < 16; ++Z)
        {
            const int32 Top = WaterTop - int32(ChunkX == 4 && Z >= 8);
            const uint32 HalfRow = BedTop + Y <= Top ? 0x11111111u : 0u;
            Put32(Nbt, HalfRow);
            Put32(Nbt, HalfRow);
        }
        Nbt.AddZeroed(3);
        const int32 DataSector = ChunkX - 1;
        if (!TestTrue(TEXT("Compress an actual Anvil water and stone column"),
            CompressSector(Nbt, Region.GetData() + DataSector * Sector))) return false;
        Put32(Region.GetData() + 4 * ChunkX, (uint32(DataSector) << 8) | 1u);
        Put32(Region.GetData() + Sector + 4 * ChunkX, 1);
    }
    if (!TestTrue(TEXT("Write the Anvil lake"), FFileHelper::SaveArrayToFile(Region, *Fixture.Mca))) return false;

    FVoxelPyramidStore Store(Fixture.Settings, Fixture.Settings.SaveDirectory);
    FString Error;
    const auto Read = [&](FWorkingTile& Tile, FTileKey Key, bool bPacked, FBuildStats& Stats, bool bShade = true)
    {
        FPyramidBrick Brick;
        if (!TestTrue(FString::Printf(TEXT("Read Anvil Pyramid LOD%d"), Key.Lod), Store.ReadBrick(Key, Brick, Error)))
            return false;
        Tile.Key = Key;
        const int32 Span = TileEdge * Key.GetVoxelSize();
        Tile.Origin = Key.Coordinate * Span;
        const FIntPoint Min(Tile.Origin.X, Tile.Origin.Z);
        DecodePyramidBrick(Brick, Tile, FIntRect(Min, Min + FIntPoint(Span)), bShade, bPacked, Stats);
        return true;
    };
    const TAtomic<bool> Stop{false};
    for (uint8 Lod : {uint8(0), uint8(1), uint8(2), uint8(4), uint8(6)})
    {
        const int32 Step = 1 << Lod, Span = TileEdge * Step;
        const bool bPacked = Lod < LevelCount;
        const FTileKey SurfaceKey{FIntVector(48 / Span, WaterTop / Span, 0), Lod};
        const FTileKey BedKey{FIntVector(48 / Span, (BedTop - 1) / Span, 0), Lod};
        FLayout Layout;
        Layout.MinY = 0;
        Layout.Height = Fixture.Settings.DimensionHeight;
        Layout.bUseSaveWaterSurfaces = true;
        Layout.Tiles.SetNum(SurfaceKey == BedKey ? 1 : 2);
        FBuildResult Result;
        Result.Settings.Backend = bPacked ? EClipmapBackend::PackedArena : EClipmapBackend::Legacy;
        FBuildMemoryTracker Memory{Result};
        FMeshScratch Scratch;
        Store.Begin([] { return false; }, 1);
        const bool bRead = Read(Layout.Tiles[0], SurfaceKey, bPacked, Result.Stats)
            && (Layout.Tiles.Num() == 1 || Read(Layout.Tiles[1], BedKey, bPacked, Result.Stats));
        Store.VisitColumns(FIntRect(3, 0, 5, 1), [](FIntPoint) {});
        const FSourceStats IO = Store.End();
        if (!bRead) return false;
        TestEqual(TEXT("A second detail uses the persisted pyramid"),
            IO.McaDecompressions, Lod == 0 ? 2 : 0);
        const FWorkingTile& SourceTile = Layout.Tiles[0];
        const FIntVector SurfaceCell = (FIntVector(48, WaterTop, 0) - SourceTile.Origin) / Step;
        TestEqual(TEXT("The water mip retains the original integer surface"), SourceTile.GetWaterTopDrop(SurfaceCell),
            uint8(SourceTile.Origin.Y + (SurfaceCell.Y + 1) * Step - WaterTop - 1));
        Layout.FindStreamTile = [&](const FIntVector& World) -> const FWorkingTile*
        {
            return Layout.Tiles.FindByPredicate([&](const FWorkingTile& Candidate)
            {
                const FIntVector Local = World - Candidate.Origin;
                return Local.GetMin() >= 0 && Local.GetMax() < Span;
            });
        };
        for (FWorkingTile& Tile : Layout.Tiles)
        {
            if (!TestTrue(TEXT("Mesh the saved elevation"), MeshTile(Layout, Tile, Scratch, Memory))) return false;
        }
        if (!TestTrue(TEXT("Build legacy or Packed mesh buffers"), BuildMeshes(Layout, Memory, {Stop, {}}))) return false;
        bool bWaterSurface = false, bBedSurface = false, bWetSideFromBed = false, bWaterBelowBed = false;
        for (const FTileMesh& Tile : Result.Tiles)
        {
            if (bPacked)
            {
                for (const FPackedClipmapBrick& Brick : Tile.Packed->Bricks)
                {
                    const int32 BrickStep = FMath::Abs(Brick.Gpu.SignedVoxelSize);
                    const bool bWater = Brick.Channel == EChannel::Water;
                    for (int32 I = 0; I < Brick.QuadCount; ++I)
                    {
                        const FPackedClipmapQuad& Quad = Tile.Packed->Quads[Brick.FirstQuad + I];
                        const int32 Nominal = Brick.Gpu.BrickWorldOrigin.Y + Quad.GetPosition().Y * BrickStep;
                        if (Quad.GetFace() == EFace::PositiveY)
                        {
                            bWaterSurface |= bWater && Nominal + BrickStep
                                + SavedWaterOffsetBlocks(GetPackedSavedWaterTopDrop(Quad), 0) == Surface;
                            bBedSurface |= !bWater && Nominal + BrickStep == BedTop;
                        }
                        else if (bWater && Quad.GetFace() != EFace::NegativeY)
                        {
                            const float LowY = Nominal + SavedWaterOffsetBlocks(0, GetPackedSavedWaterBottomRise(Quad));
                            bWetSideFromBed |= LowY == BedTop;
                            bWaterBelowBed |= LowY < BedTop;
                        }
                    }
                }
            }
            else
            {
                for (const FMeshBuffers* Buffer : {&Tile.Water, &Tile.Solid})
                {
                    for (int32 I = 0; I < Buffer->VertexWords.Num(); I += 2)
                    {
                        const uint32 Word = Buffer->VertexWords[I];
                        const float Y = Tile.Origin.Y + Step * (DecodePositionInHalfVoxels(Word).Y * 0.5f
                            + DecodeLegacySavedWaterOffset(Word, Buffer->VertexWords[I + 1]));
                        const EFace Face = EFace((Word >> 18) & 7u);
                        const bool bWater = Buffer == &Tile.Water;
                        bWaterSurface |= bWater && Face == EFace::PositiveY && Y == Surface;
                        bBedSurface |= !bWater && Face == EFace::PositiveY && Y == BedTop;
                        bWetSideFromBed |= bWater && Face != EFace::PositiveY && Face != EFace::NegativeY && Y == BedTop;
                        bWaterBelowBed |= bWater && Y < BedTop;
                    }
                }
            }
        }
        TestTrue(TEXT("Saved water renders at 70 7/8 at every detail"), bWaterSurface);
        TestTrue(TEXT("The solid bed keeps its real Y=64 top"), bBedSurface);
        TestTrue(TEXT("Water side reaches the bed with no 1/8 gap"), bWetSideFromBed);
        TestFalse(TEXT("No water geometry shifted below the bed"), bWaterBelowBed);
    }

    FLayout Seam;
    Seam.MinY = 0;
    Seam.Height = Fixture.Settings.DimensionHeight;
    Seam.bUseSaveWaterSurfaces = true;
    Seam.Tiles.SetNum(3);
    FBuildResult Result;
    Result.Settings.Backend = EClipmapBackend::PackedArena;
    Store.Begin([] { return false; }, 1);
    const bool bReadSeam = Read(Seam.Tiles[0], {FIntVector(0, 1, 0), 1}, true, Result.Stats)
        && Read(Seam.Tiles[1], {FIntVector(2, 2, 0), 0}, true, Result.Stats, false);
    Store.End();
    if (!bReadSeam) return false;
    Seam.Tiles[2].Key = {FIntVector(2, 2, 1), 0};
    Seam.Tiles[2].Origin = FIntVector(64, 64, 32);
    Seam.FindStreamTile = [&](const FIntVector& World) -> const FWorkingTile*
    {
        return Seam.Tiles.FindByPredicate([&](const FWorkingTile& Candidate)
        {
            const FIntVector Local = World - Candidate.Origin;
            return Local.GetMin() >= 0 && Local.GetMax() < TileEdge * Candidate.Key.GetVoxelSize();
        });
    };
    FBuildMemoryTracker Memory{Result};
    FMeshScratch Scratch;
    if (!TestTrue(TEXT("Mesh a coarse tile against finer read-only neighbors"), MeshTile(Seam, Seam.Tiles[0], Scratch, Memory))
        || !TestEqual(TEXT("Coarse seam produced one Packed tile"), Result.Tiles.Num(), 1)) return false;
    const FPackedTileMesh& Packed = *Result.Tiles[0].Packed;
    TArray<FVector2f> HeightIntervals;
    bool bEqualHeightWall = false;
    for (const FPackedClipmapBrick& Brick : Packed.Bricks)
    {
        if (Brick.Channel != EChannel::Water) continue;
        const int32 Step = -Brick.Gpu.SignedVoxelSize;
        for (int32 I = 0; I < Brick.QuadCount; ++I)
        {
            const FPackedClipmapQuad& Quad = Packed.Quads[Brick.FirstQuad + I];
            const FIntVector Position = Brick.Gpu.BrickWorldOrigin + Quad.GetPosition() * Step;
            if (Quad.GetFace() != EFace::PositiveX || Position.X + Step != 64) continue;
            const int32 EndZ = Position.Z + Quad.GetSpanV() * Step;
            bEqualHeightWall |= Position.Z <= 4 && EndZ > 4;
            if (Position.Z <= 12 && EndZ > 12)
            {
                HeightIntervals.Emplace(
                    Position.Y + SavedWaterOffsetBlocks(0, GetPackedSavedWaterBottomRise(Quad)),
                    Position.Y + Quad.GetSpanU() * Step + SavedWaterOffsetBlocks(GetPackedSavedWaterTopDrop(Quad), 0));
            }
        }
    }
    TestFalse(TEXT("No internal water wall where the two LODs have the same real surface"), bEqualHeightWall);
    HeightIntervals.Sort([](FVector2f A, FVector2f B) { return A.X < B.X; });
    if (!TestTrue(TEXT("A real one-block drop emits only the exposed side"), !HeightIntervals.IsEmpty())) return false;
    TestEqual(TEXT("Seam wall starts at the lower 14/16 water surface"), HeightIntervals[0].X, Surface - 1.0f);
    TestEqual(TEXT("Seam wall ends at the higher 14/16 water surface"), HeightIntervals.Last().Y, Surface);
    for (int32 I = 1; I < HeightIntervals.Num(); ++I)
        TestEqual(TEXT("Adjacent pieces of the seam wall are contiguous and do not overlap"),
            HeightIntervals[I - 1].Y, HeightIntervals[I].X);
    return true;
}
}
#endif
