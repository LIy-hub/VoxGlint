#include "VoxelPyramidStore.h"

#if WITH_DEV_AUTOMATION_TESTS && PLATFORM_WINDOWS
#include "AnvilDynamicMaterials.h"
#include "ClipmapBuild.h"
#include "ClipmapPackedData.h"
#include "Compression/lz4.h"
#include "Misc/Crc.h"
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

bool MakeSector(FIntPoint Chunk, const ANSICHAR* Material, uint8* Output, int32 Sections = 1,
    const ANSICHAR* Generation = nullptr, bool bStringPalette = false, bool bDarkSky = false)
{
    TArray<uint8> Nbt;
    Tag(Nbt, 10, "");
    Tag(Nbt, 3, "DataVersion");
    Put32(Nbt, 4903);
    Tag(Nbt, 3, "xPos");
    Put32(Nbt, Chunk.X);
    Tag(Nbt, 3, "zPos");
    Put32(Nbt, Chunk.Y);
    if (Generation)
    {
        Tag(Nbt, 8, "Status");
        String(Nbt, Generation);
    }
    Tag(Nbt, 9, "sections");
    Nbt.Add(10);
    Put32(Nbt, Sections);
    for (int32 Y = 0; Y < Sections; ++Y)
    {
        Tag(Nbt, 1, "Y");
        Nbt.Add(uint8(Y));
        if (bDarkSky)
        {
            Tag(Nbt, 7, "SkyLight");
            Put32(Nbt, 2048);
            Nbt.AddZeroed(2048);
        }
        Tag(Nbt, 10, "block_states");
        Tag(Nbt, 9, "palette");
        Nbt.Add(bStringPalette ? 8 : 10);
        Put32(Nbt, 1);
        if (!bStringPalette) Tag(Nbt, 8, "Name");
        String(Nbt, Material);
        Nbt.AddZeroed(bStringPalette ? 2 : 3);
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

namespace
{
// A complete interior 64^3 parent, a partial 0x33 log, and a distant
// non-log palette brick. Keep sector numbers compatible with FNativeMcaWriter.
bool WriteLogRegion(const FFixture& Fixture)
{
    TArray<uint8> Region;
    Region.SetNumZeroed(102 * Sector);
    const auto Allocate = [&](int32 At)
    {
        Put32(Region.GetData() + 4 * At, ((At + 2) << 8) | 1);
        Put32(Region.GetData() + Sector + 4 * At, 1);
        return Region.GetData() + (At + 2) * Sector;
    };
    for (int32 Z = 0; Z < 4; ++Z)
        for (int32 X = 0; X < 4; ++X)
            if (!MakeSector(FIntPoint(X, Z), "minecraft:jungle_log", Allocate(Z * 32 + X), 9)) return false;
    if (!MakeSector(FIntPoint(8, 0), "minecraft:stone", Allocate(8))) return false;
    TArray<uint8> Nbt;
    Tag(Nbt, 10, "");
    Tag(Nbt, 3, "DataVersion");
    Put32(Nbt, 4903);
    Tag(Nbt, 3, "xPos");
    Put32(Nbt, 4);
    Tag(Nbt, 3, "zPos");
    Put32(Nbt, 0);
    Tag(Nbt, 9, "sections");
    Nbt.Add(10);
    Put32(Nbt, 1);
    Tag(Nbt, 1, "Y");
    Nbt.Add(0);
    Tag(Nbt, 10, "block_states");
    Tag(Nbt, 9, "palette");
    Nbt.Add(10);
    Put32(Nbt, 2);
    for (const ANSICHAR* Name : {"minecraft:air", "minecraft:jungle_log"})
    {
        Tag(Nbt, 8, "Name");
        String(Nbt, Name);
        Nbt.Add(0);
    }
    Tag(Nbt, 12, "data");
    Put32(Nbt, 256);
    for (int32 Row = 0; Row < 256; ++Row)
    {
        const uint32 Half = (Row & 1) ? 0 : 0x11111111u;
        Put32(Nbt, Half);
        Put32(Nbt, Half);
    }
    Nbt.AddZeroed(3);
    return CompressSector(Nbt, Allocate(4)) && FFileHelper::SaveArrayToFile(Region, *Fixture.Mca);
}

// Independent v10 fixture writer for this 144-high world only. Remove the
// new opaque tag from L1 palettes and uniform cells, then rebuild the exact
// packed offsets and checksums. The v11 reader has no test-only bypass.
struct FLogMigrationFile
{
    static constexpr int32 Header = 9300, Entry = 32, HeaderCRC = 8220, Levels = 8224, Generation = 8264;
    static constexpr int32 DirectoryCRC = 8272;
    template<typename T>
    static T Load(const TArray<uint8>& Bytes, int32 At)
    {
        T Value;
        FMemory::Memcpy(&Value, Bytes.GetData() + At, sizeof(T));
        return Value;
    }
    template<typename T>
    static void Store(TArray<uint8>& Bytes, int32 At, T Value)
    {
        FMemory::Memcpy(Bytes.GetData() + At, &Value, sizeof(T));
    }
    static void Seal(TArray<uint8>& File)
    {
        const int32 End = int32(Load<uint64>(File, Levels + 32)) + Entry;
        Store(File, DirectoryCRC, FCrc::MemCrc32(File.GetData() + Header, End - Header));
        Store(File, HeaderCRC, 0u);
        Store(File, HeaderCRC, FCrc::MemCrc32(File.GetData(), Header));
    }
    static bool Legacy(const TArray<uint8>& Current, TArray<uint8>& File, bool bOldSparseTop = false)
    {
        if (Current.Num() < Header || Load<uint32>(Current, 8) != 11) return false;
        const int32 Start = int32(Load<uint64>(Current, Levels + 8));
        const int32 Stop = int32(Load<uint64>(Current, Levels + 16));
        const int32 End = int32(Load<uint64>(Current, Levels + 32)) + Entry;
        if (Start < Header || Stop <= Start || End < Stop || End > Current.Num()) return false;
        File.Reset();
        File.Append(Current.GetData(), End);
        Store(File, 8, 10u);
        const auto Strip = [](TArray<uint8>& Data, int32 At)
        {
            const FPyramidCell Cell = Load<FPyramidCell>(Data, At);
            if (GetPyramidLogShape(Cell)) Store(Data, At, FPyramidCell{Cell.Solid & ~PyramidLeafShape, 0});
        };
        int32 Copied = End;
        for (int32 At = Header; At < End; At += Entry)
        {
            const int32 Size = int32(Load<uint32>(Current, At + 8));
            const bool bL1 = At >= Start && At < Stop;
            if (!Size)
            {
                if (bL1) Strip(File, At + 20);
                continue;
            }
            if (Load<uint64>(Current, At) != uint64(Copied) || Size <= 0 || Size > Current.Num() - Copied) return false;
            const uint8* Payload = Current.GetData() + Copied;
            Store(File, At, uint64(File.Num()));
            Copied += Size;
            const bool bTop = bOldSparseTop && At == End - Entry;
            if (!bL1 && !bTop)
            {
                File.Append(Payload, Size);
                continue;
            }
            TArray<uint8> Raw;
            Raw.SetNumUninitialized(int32(Load<uint32>(Current, At + 12)));
            if (LZ4_decompress_safe(reinterpret_cast<const char*>(Payload), reinterpret_cast<char*>(Raw.GetData()),
                Size, Raw.Num()) != Raw.Num() || Raw.Num() < 2) return false;
            const int32 Count = Load<uint16>(Raw, 0);
            if (Count * 8 + 2 > Raw.Num()) return false;
            if (bTop)
            {
                // Reproduce the real legacy L4 half-brick. The entire east
                // side is outside generated terrain, left all-zero by an
                // older incremental reduction instead of default sky.
                const int32 Indices = 2 + Count * 8;
                if (Count >= 256 || Raw.Num() != Indices + PyramidCellCount) return false;
                Raw.InsertZeroed(Indices, 8);
                Store(Raw, 0, uint16(Count + 1));
                for (int32 I = 0; I < PyramidCellCount; ++I)
                {
                    if ((I % TileEdge) < TileEdge / 2) continue;
                    uint8& Slot = Raw[Indices + 8 + I];
                    if (Slot >= Count || Load<FPyramidCell>(Raw, 2 + 8 * Slot) != FPyramidCell{PyramidKnownAirSky | (15u << 24), 0})
                        return false;
                    Slot = uint8(Count);
                }
                Store(File, At + 12, uint32(Raw.Num()));
            }
            else for (int32 I = 0; I < Count; ++I) Strip(Raw, 2 + 8 * I);
            Store(File, At + 16, FCrc::MemCrc32(Raw.GetData(), Raw.Num()));
            const int32 Capacity = LZ4_compressBound(Raw.Num());
            const int32 Begin = File.AddUninitialized(Capacity);
            const int32 Written = LZ4_compress_default(reinterpret_cast<const char*>(Raw.GetData()),
                reinterpret_cast<char*>(File.GetData() + Begin), Raw.Num(), Capacity);
            if (Written <= 0) return false;
            File.SetNum(Begin + Written);
            Store(File, At + 8, uint32(Written));
        }
        if (Copied != Current.Num()) return false; // no material registry for this fixture
        Seal(File);
        return true;
    }
};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPyramidV10Migration, "MinecraftVoxelClipmap.Pyramid.V10LogMigration",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FPyramidV10Migration::RunTest(const FString&)
{
    using Disk = FLogMigrationFile;
    FFixture Fixture(TEXT("v10-upgrade"));
    Fixture.Settings.Dimension = TEXT("minecraft:overworld");
    Fixture.Settings.DimensionHeight = 144;
    if (!TestTrue(TEXT("Built sparse and uniform log columns"), WriteLogRegion(Fixture))) return false;

    FVoxelPyramidStore Store(Fixture.Settings, Fixture.Settings.SaveDirectory, true);
    const FString Cache = Store.GetDirectory() / TEXT("r.0.0.vgpyr");
    const FTileKey Whole{FIntVector(0, 1, 0), 1}, Partial{FIntVector(1, 0, 0), 1};
    const FTileKey Remote{FIntVector(4, 0, 0), 0};
    const FTileKey Keys[] = {Whole, Partial, Remote};
    const auto Prepare = [&] { return Store.PrepareStreamRegionBatch(Keys, 1).Num() == 1; };
    const auto Validate = [&]
    {
        FPyramidBrick Brick;
        return Store.ReadPreparedStreamBrick(Whole, Brick) == EPyramidBrickLookup::Ready
            && Brick.Cells.IsEmpty() && GetPyramidLogShape(Brick.Uniform) == 255
            && Store.ReadPreparedStreamBrick(Partial, Brick) == EPyramidBrickLookup::Ready
            && !Brick.Cells.IsEmpty() && GetPyramidLogShape(Brick.At(0)) == 0x33;
    };
    Store.Begin([] { return false; }, 1);
    if (!TestTrue(TEXT("Cold v11 contains both uniform and partial log masks"), Prepare() && Validate())) return false;
    TestEqual(TEXT("Initial 18 columns decoded"), Store.End().McaDecompressions, 18);
    TArray<uint8> Current, Legacy, Loaded;
    if (!TestTrue(TEXT("Construct v10 without shape payloads"),
        FFileHelper::LoadFileToArray(Current, *Cache) && Disk::Legacy(Current, Legacy))) return false;
    const auto Reset = [&] { return FFileHelper::SaveArrayToFile(Legacy, *Cache); };
    if (!TestTrue(TEXT("Saved v10"), Reset())) return false;

    Store.Begin([] { return false; }, 1);
    int64 Reserved = -1;
    FPyramidBrick Brick;
    uint64 Stamp = 0;
    bool bGeometry = false, bOpaque = false;
    TestTrue(TEXT("Old data cannot pass a cache probe, even for bootstrap or direct read"),
        Store.QueryStreamBrick(Whole, Stamp, bGeometry, bOpaque, false, true) == EPyramidBrickLookup::NeedsBake
        && Store.ReadPreparedStreamBrick(Whole, Brick) == EPyramidBrickLookup::NeedsBake
        && Store.PrepareStreamRegionBatch(Keys, 1, 0, &Reserved).IsEmpty() && Reserved == 0);
    {
        auto Old = IPlatformFile::GetPlatformPhysical().OpenRead(*Cache, IPlatformFile::EOpenReadFlags::AllowDelete);
        if (!TestTrue(TEXT("Concurrent handle to v10"), Old.HasValue())) return false;
        if (!TestTrue(TEXT("Prepare a v10 region without dirty stacks"), Prepare())) return false;
        if (!TestTrue(TEXT("Both L1 forms upgrade without dirty stacks"), Validate())) return false;
        if (!TestTrue(TEXT("The absent L0 octant keeps the cold sky value in partial L1"),
            Store.ReadPreparedStreamBrick(Partial, Brick) == EPyramidBrickLookup::Ready
            && Brick.At(16) == FPyramidCell{PyramidKnownAirSky | (15u << 24), 0})) return false;
        Loaded.SetNumUninitialized(Legacy.Num());
        TestTrue(TEXT("Existing reader sees every byte of the old generation"),
            Old.GetValue()->Read(Loaded.GetData(), Loaded.Num()) && Loaded == Legacy);
        TestTrue(TEXT("New reader sees a fresh v11 generation"), FFileHelper::LoadFileToArray(Loaded, *Cache)
            && Loaded.Num() == Current.Num() && Disk::Load<uint32>(Loaded, 8) == 11
            && Disk::Load<uint64>(Loaded, Disk::Generation) != Disk::Load<uint64>(Legacy, Disk::Generation));
    }
    if (Loaded.Num() != Current.Num()) return false;
    Disk::Store(Loaded, Disk::Generation, Disk::Load<uint64>(Current, Disk::Generation));
    Disk::Seal(Loaded);
    TestTrue(TEXT("Migrated bytes including every higher mip match a clean build"), Loaded == Current);
    TestTrue(TEXT("Second pass is warm without workspace"), Store.PrepareStreamRegionBatch(Keys, 1, 0, &Reserved).Num() == 1
        && Reserved == 0 && Store.GetStats().McaDecompressions == 0);
    const FSourceStats Upgraded = Store.End();
    TestTrue(TEXT("One region patch, no MCA inflate or unrelated upper mips"),
        Upgraded.PyramidRegionsPatched == 1 && Upgraded.PyramidRegionsBuilt == 0 && Upgraded.PyramidBricksBaked == 4);
    Store.Begin([] { return false; }, 1);
    TestTrue(TEXT("Warm restart uses v11 immediately"), Store.QueryStreamBrick(Partial, Stamp, bGeometry, bOpaque, false)
        == EPyramidBrickLookup::Ready && Validate());
    TestEqual(TEXT("Warm restart does not regenerate L1"), Store.End().PyramidBricksBaked, 0);

    {
        TArray<uint8> OldSparse;
        if (!TestTrue(TEXT("Recreate an unlit legacy half of L4 above omitted stacks"),
            Disk::Legacy(Current, OldSparse, true) && FFileHelper::SaveArrayToFile(OldSparse, *Cache))) return false;
        Store.Begin([] { return false; }, 1);
        if (!TestTrue(TEXT("Upgrade wood and historical sky together"), Prepare() && Validate())) return false;
        const FSourceStats Repair = Store.End();
        TestTrue(TEXT("Repair exactly one extra L4 parent without re-inflating MCA"),
            Repair.PyramidRegionsPatched == 1 && !Repair.McaDecompressions && Repair.PyramidBricksBaked == 5);
        if (!TestTrue(TEXT("Recovered sparse top generation"),
            FFileHelper::LoadFileToArray(Loaded, *Cache) && Loaded.Num() == Current.Num())) return false;
        Disk::Store(Loaded, Disk::Generation, Disk::Load<uint64>(Current, Disk::Generation));
        Disk::Seal(Loaded);
        TestTrue(TEXT("Legacy sky repair agrees byte-for-byte with a clean generation"), Loaded == Current);
    }
    {
        if (!TestTrue(TEXT("Restore the legacy cache for a four-column update"), Reset())) return false;
        Store.Begin([] { return false; }, 1);
        TArray<FIntPoint> Full = {FIntPoint(0, 0), FIntPoint(1, 0), FIntPoint(0, 1), FIntPoint(1, 1)};
        TArray<FIntPoint> Delta, Pending;
        bool bCoverageChanged = false;
        Store.PatchStreamingColumns(Full, Delta, Pending, bCoverageChanged);
        if (!TestTrue(TEXT("Complete dirty stack still preserves both masks"), Pending.IsEmpty() && Delta.Num() == 4
            && Validate())) return false;
        TestEqual(TEXT("Exactly four dirty columns inflated"), Store.End().McaDecompressions, 4);
        if (!TestTrue(TEXT("Read the result of a full-stack rewrite"),
            FFileHelper::LoadFileToArray(Loaded, *Cache) && Loaded.Num() == Current.Num())) return false;
        Disk::Store(Loaded, Disk::Generation, Disk::Load<uint64>(Current, Disk::Generation));
        Disk::Seal(Loaded);
        TestTrue(TEXT("Full-stack overwrite retains all levels including final partial-height padding"), Loaded == Current);
    }

    for (const bool bIllegalTag : {false, true})
    {
        TArray<uint8> Invalid = bIllegalTag ? Current : Legacy;
        if (bIllegalTag)
        {
            Disk::Store(Invalid, 8, 10u); // v11-only opaque tag, valid v10 header CRC.
            Disk::Seal(Invalid);
        }
        else
        {
            const int32 At = Disk::Header + 4 * Disk::Entry;
            const int32 Offset = int32(Disk::Load<uint64>(Invalid, At));
            if (!TestTrue(TEXT("Unrequested distant stone has a palette"), Offset > Disk::Header && Invalid.IsValidIndex(Offset))) return false;
            Invalid[Offset] ^= 0x55;
        }
        if (!TestTrue(TEXT("Saved invalid v10"), FFileHelper::SaveArrayToFile(Invalid, *Cache))) return false;
        Store.Begin([] { return false; }, 1);
        TestTrue(TEXT("Reject a v11 shape under v10 or a corrupt unused L0"), Prepare() && Validate());
        TestEqual(TEXT("Legacy corruption requires complete source rebuild"), Store.End().McaDecompressions, 18);
    }
    {
        // A structurally valid changed tint is incompatible with reusing L2.
        TArray<uint8> Invalid = Legacy;
        const int32 Uniform = int32(Disk::Load<uint64>(Legacy, Disk::Levels + 8)) + 64 * Disk::Entry + 20;
        Invalid[Uniform + 1] ^= 0x10;
        Disk::Seal(Invalid);
        if (!TestTrue(TEXT("Saved internally inconsistent L1"), FFileHelper::SaveArrayToFile(Invalid, *Cache))) return false;
        FVoxelPyramidStore Blocking(Fixture.Settings, Fixture.Settings.SaveDirectory);
        Blocking.Begin([] { return false; }, 1);
        FString Error;
        TestTrue(TEXT("Refuse to mix old L2 with incompatible new L1"),
            !Blocking.ReadBrick(Whole, Brick, Error) && FFileHelper::LoadFileToArray(Loaded, *Cache) && Loaded == Invalid);
        TestTrue(TEXT("Next read rebuilds every affected level from source"),
            Blocking.ReadBrick(Whole, Brick, Error) && GetPyramidLogShape(Brick.At(0)) == 255);
        TestEqual(TEXT("Inconsistent hierarchy not patched incrementally"), Blocking.End().McaDecompressions, 18);
    }

    // Intervene at the actual temporary write, independent of wall-clock timing.
    enum class EIntervention { Cancel, Save, Biome, Replace, Deny };
    auto& Files = IPlatformFile::GetPlatformPhysical();
    const FString Directory = Store.GetDirectory();
    for (const auto Intervention : {EIntervention::Cancel, EIntervention::Save, EIntervention::Biome,
        EIntervention::Replace, EIntervention::Deny})
    {
        if (!TestTrue(TEXT("Restored old generation"), Reset() && WriteLogRegion(Fixture))) return false;
        using namespace MinecraftAnvil;
        auto Registry = FDynamicMaterialRegistry::Open(Directory);
        if (Intervention == EIntervention::Biome)
        {
            Registry->BeginScene();
            FDynamicMaterialRegistry::SetActive(Registry);
        }
        ON_SCOPE_EXIT { if (Intervention == EIntervention::Biome) FDynamicMaterialRegistry::SetActive(nullptr); };
        ON_SCOPE_EXIT
        {
            if (Intervention == EIntervention::Deny) Files.SetReadOnly(*Cache, false);
        };
        if (Intervention == EIntervention::Deny)
        {
            if (!TestTrue(TEXT("Denied cache replacement"), Files.SetReadOnly(*Cache, true))) return false;
            AddExpectedMessagePlain(TEXT("Pyramid cache I/O failure stage=replace"), ELogVerbosity::Warning);
        }
        bool bIntervened = false, bOk = true;
        Store.Begin([&]
        {
            if (bIntervened || !Store.GetStats().PyramidBricksBaked) return false;
            TArray<FString> Staged;
            Files.FindFiles(Staged, *Directory, TEXT(".tmp"));
            if (Staged.IsEmpty()) return false;
            bIntervened = true;
            if (Intervention == EIntervention::Cancel) return true;
            if (Intervention == EIntervention::Save)
            {
                FNativeMcaWriter Writer(Fixture.Mca);
                bOk = Writer.Change(8, true);
            }
            if (Intervention == EIntervention::Biome)
            {
                const FBiomeColors Colors{FLinearColor::Green, FLinearColor::Blue, FLinearColor::Red};
                Registry->ApplyBiome(TEXT("example:forest"), Colors);
            }
            if (Intervention == EIntervention::Replace)
            {
                const FString Alternate = Cache + TEXT(".other");
                bOk = FFileHelper::SaveArrayToFile(Current, *Alternate) && ReplaceCacheFile(Alternate, Cache);
            }
            return false;
        }, 1);
        FString Error;
        TestFalse(TEXT("A superseded or cancelled upgrade never publishes"), Store.ReadBrick(Whole, Brick, Error));
        const FSourceStats Result = Store.End();
        TestTrue(TEXT("Intervention really happened"), bIntervened && bOk);
        TestEqual(TEXT("Only physical replacement failure counts as I/O error"),
            Result.CacheWriteFailures, int32(Intervention == EIntervention::Deny));
        TestTrue(TEXT("Only an independent publisher may advance the cache"),
            FFileHelper::LoadFileToArray(Loaded, *Cache)
            && Loaded == (Intervention == EIntervention::Replace ? Current : Legacy));
        TArray<FString> Leftovers;
        Files.FindFiles(Leftovers, *Directory, TEXT(".tmp"));
        TestTrue(TEXT("No incomplete generation remains"), Leftovers.IsEmpty());
    }

    if (!TestTrue(TEXT("Restored old generation for forced patch"), Reset() && WriteLogRegion(Fixture))) return false;
    FNativeMcaWriter Writer(Fixture.Mca);
    if (!TestTrue(TEXT("Same-slot same-second source edit"), Writer.Change(8, false, 1, "minecraft:air"))) return false;
    Store.Begin([] { return false; }, 1);
    TArray<FIntPoint> Changed, Deferred;
    bool bCoverage = false;
    Store.PatchStreamingColumns(TArray<FIntPoint>{FIntPoint(8, 0)}, Changed, Deferred, bCoverage);
    TestTrue(TEXT("Upgrade preserves a forced dirty column and adds unrelated L1 masks"),
        Deferred.IsEmpty() && Changed.Num() == 1 && Changed.Contains(FIntPoint(8, 0)) && Validate()
        && Store.ReadPreparedStreamBrick(Remote, Brick) == EPyramidBrickLookup::Ready
        && !SelectPyramidMaterial(Brick.At(0)));
    TestEqual(TEXT("Only the forced column decompressed"), Store.End().McaDecompressions, 1);
    return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPyramidSparseSkyPatch, "MinecraftVoxelClipmap.Pyramid.SparseSkyPatch",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FPyramidSparseSkyPatch::RunTest(const FString&)
{
    using Disk = FLogMigrationFile;
    for (const bool bSky : {false, true})
    {
        FFixture Fixture(TEXT("sparse-sky-patch"));
        if (bSky) Fixture.Settings.Dimension = TEXT("minecraft:overworld");
        // A genuinely generated sky-zero column in an otherwise sparse
        // region, then one new 16x16 column in a previously absent stack.
        const auto WriteSparse = [&](bool bAdd) -> bool
        {
            TArray<uint8> Data;
            Data.SetNumZeroed((bAdd ? 4 : 3) * Sector);
            Put32(Data.GetData(), (2u << 8) | 1);
            Put32(Data.GetData() + Sector, 1);
            if (!MakeSector(FIntPoint(0, 0), "minecraft:air", Data.GetData() + 2 * Sector, 2, "minecraft:full", false, true))
                return false;
            if (bAdd)
            {
                Put32(Data.GetData() + 8, (3u << 8) | 1);
                Put32(Data.GetData() + Sector + 8, 2);
                if (!MakeSector(FIntPoint(2, 0), "minecraft:stone", Data.GetData() + 3 * Sector, 2)) return false;
            }
            return FFileHelper::SaveArrayToFile(Data, *Fixture.Mca);
        };
        if (!TestTrue(TEXT("Created a sparse region with dark air"), WriteSparse(false))) return false;
        FVoxelPyramidStore Live(Fixture.Settings, Fixture.Settings.SaveDirectory, true);
        const FTileKey Dark{FIntVector(0, 0, 0), 0}, Added{FIntVector(1, 0, 0), 0};
        const FTileKey Keys[] = {Dark, Added};
        const FPyramidCell Empty = bSky ? FPyramidCell{PyramidKnownAirSky | (15u << 24), 0} : FPyramidCell{};
        const FPyramidCell DarkCell{PyramidKnownAirBlock | (bSky ? PyramidKnownAirSky : 0u), 0};
        FPyramidBrick Brick;
        Live.Begin([] { return false; }, 1);
        if (!TestTrue(TEXT("Prepare the original dark column"), Live.PrepareStreamRegionBatch(Keys, 1).Num() == 1
            && Live.ReadPreparedStreamBrick(Dark, Brick) == EPyramidBrickLookup::Ready
            && Brick.At(0) == DarkCell && Brick.At(16) == Empty)) return false;
        if (!TestTrue(TEXT("Added a single column to an absent stack"), WriteSparse(true))) return false;
        TArray<FIntPoint> Changed, Deferred;
        bool bCoverageChanged = false;
        Live.PatchStreamingColumns(TArray<FIntPoint>{FIntPoint(2, 0)}, Changed, Deferred, bCoverageChanged);
        if (!TestTrue(TEXT("Only one source column changed"), Deferred.IsEmpty() && bCoverageChanged
            && Changed.Num() == 1 && Changed.Contains(FIntPoint(2, 0)))) return false;
        if (!TestTrue(TEXT("New terrain retains the other three unused quarters and old dark air"),
            Live.ReadPreparedStreamBrick(Added, Brick) == EPyramidBrickLookup::Ready
            && SelectPyramidMaterial(Brick.At(0)) && Brick.At(16) == Empty
            && Brick.At(16 * 32) == Empty && Brick.At(16 * 32 + 16) == Empty
            && Live.ReadPreparedStreamBrick(Dark, Brick) == EPyramidBrickLookup::Ready && Brick.At(0) == DarkCell)) return false;
        TestEqual(TEXT("Initial and new columns were decoded once each"), Live.End().McaDecompressions, 2);
        Fixture.Settings.PyramidDirectory /= TEXT("fresh");
        FVoxelPyramidStore Fresh(Fixture.Settings, Fixture.Settings.SaveDirectory, true);
        Fresh.Begin([] { return false; }, 1);
        if (!TestTrue(TEXT("Independent cold build with both columns"), Fresh.PrepareStreamRegionBatch(Keys, 1).Num() == 1))
            return false;
        TestEqual(TEXT("Cold build did not reuse the live cache"), Fresh.End().McaDecompressions, 2);
        TArray<uint8> A, B;
        if (!TestTrue(TEXT("Read both independent generations"),
            FFileHelper::LoadFileToArray(A, *(Live.GetDirectory() / TEXT("r.0.0.vgpyr")))
            && FFileHelper::LoadFileToArray(B, *(Fresh.GetDirectory() / TEXT("r.0.0.vgpyr")))
            && A.Num() >= Disk::Header && A.Num() == B.Num())) return false;
        Disk::Store(A, Disk::Generation, Disk::Load<uint64>(B, Disk::Generation));
        Disk::Seal(A);
        TestTrue(TEXT("Every sparse L0-L4 byte matches a fresh build after generation normalization"), A == B);
    }
    return !HasAnyErrors();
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

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPyramidLogShapeTest, "MinecraftVoxelClipmap.Pyramid.LogShape",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FPyramidLogShapeTest::RunTest(const FString&)
{
    const auto Visual = [this](const ANSICHAR* Name, bool bLeaf = false)
    {
        const int32 Id = MinecraftAnvil::FindCanonicalBlockVisualIndex(FAnsiStringView(Name));
        TestTrue(TEXT("Canonical fixture is available"), Id != INDEX_NONE);
        return FPyramidCell{MakePyramidCanonicalMaterial(uint16(Id), 0x8c7, 12, !bLeaf, true),
            bLeaf ? PyramidDryLeafMask : 0u};
    };
    const FPyramidCell Log = Visual("minecraft:jungle_log");
    const FPyramidCell Leaf = Visual("minecraft:jungle_leaves", true);
    FPyramidCell Children[8]{};
    for (int32 Mask = 1; Mask <= 255; ++Mask)
    {
        for (int32 I = 0; I < 8; ++I) Children[I] = (Mask & (1 << I)) ? Log : FPyramidCell{};
        const FPyramidCell Reduced = ReducePyramidCell(Children);
        if (GetPyramidLogShape(Reduced) != Mask || GetPyramidLeafOctants(Reduced)
            || GetPyramidLight(Reduced) || SelectPyramidMaterial(Reduced) != Log.Solid)
        {
            AddError(FString::Printf(TEXT("Vertical log mask %d changed occupancy, light or material"), Mask));
            return false;
        }
    }
    const auto Shape = [&](uint8 Mask, FPyramidCell Other = {})
    {
        for (int32 I = 0; I < 8; ++I) Children[I] = (Mask & (1 << I)) ? Log : FPyramidCell{};
        Children[2] = Other;
        return ReducePyramidCell(Children);
    };
    const FPyramidCell Strip = Shape(0x33);
    const FPyramidCell Contact = Shape(0x33, Leaf);
    TestEqual(TEXT("Only wood is recorded where a leaf shares the end cell"), GetPyramidLogShape(Contact), uint16(0x133));
    FPyramidCell Lit = Strip;
    SetPyramidLight(Lit, 0x0abcdef0);
    TestTrue(TEXT("All six face lights replace the detail"), GetPyramidLight(Lit) == 0x0abcdef0 && !GetPyramidLogShape(Lit));
    const FPyramidCell Light = Shape(0x33, {PyramidKnownAirBlock, 9});
    TestTrue(TEXT("An illuminated air child disables shrinking"), !GetPyramidLogShape(Light) && GetPyramidLight(Light));
    const FPyramidCell Wet = Shape(0x33, {0, MakePyramidMaterial(MaterialWater | 0x00be3f18, 15, false, true)});
    TestTrue(TEXT("Water retains its own word"), !GetPyramidLogShape(Wet) && (Wet.Water & PyramidPresent));
    for (const auto& Other : {Visual("minecraft:jungle_log[axis=x]"), Visual("minecraft:jungle_log[axis=z]"),
        Visual("minecraft:stripped_jungle_log"), Visual("minecraft:jungle_wood"), Visual("minecraft:jungle_planks")})
    {
        for (auto& Child : Children) Child = Other;
        TestTrue(TEXT("Only vertical unstripped log states receive detail"), ReducePyramidCell(Children) == Other);
    }
    FPyramidCell Plain[8]{}, Tagged[8]{};
    for (int32 Mask = 0; Mask <= 255; ++Mask)
    {
        for (int32 I = 0; I < 8; ++I)
        {
            const bool bWood = (Mask & (1 << I)) != 0;
            const FPyramidCell Other = I & 1 ? Leaf : (I & 2 ? Wet : Light);
            Plain[I] = bWood ? Log : Other;
            Tagged[I] = bWood ? (I & 1 ? Strip : Contact) : Other;
        }
        const FPyramidCell A = ReducePyramidCell(Plain, 2);
        const FPyramidCell B = ReducePyramidCell(Tagged, 2);
        if (!(A == B) || GetPyramidLogShape(B))
        {
            AddError(FString::Printf(TEXT("Wood changed the L2 words at mask %d"), Mask));
            return false;
        }
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPyramidCanopy, "MinecraftVoxelClipmap.Pyramid.CanopyCoverage",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FPyramidCanopy::RunTest(const FString&)
{
    const auto Visual = [this](const ANSICHAR* Name, bool bOpaque, uint16 Tint = 0xfff)
    {
        const int32 Id = MinecraftAnvil::FindCanonicalBlockVisualIndex(FAnsiStringView(Name));
        TestTrue(TEXT("Canonical fixture has a visual ID"), Id != INDEX_NONE);
        return MakePyramidCanonicalMaterial(uint16(Id), Tint, 12, bOpaque, true);
    };
    const FPyramidCell Leaf{Visual("minecraft:oak_leaves", false, 0x4c7), PyramidDryLeafMask};
    FPyramidCell Lit = Leaf;
    SetPyramidLight(Lit, 0x0abcdefe);
    TestEqual(TEXT("All 28 dry light bits round-trip"), GetPyramidLight(Lit), 0x0abcdefeu);
    TestEqual(TEXT("Light does not clear leaf volume"), GetPyramidLeafCoverage(Lit), 7u);
    TestEqual(TEXT("Leaf volume alone is dark"), GetPyramidLight(Leaf), 0u);
    FPyramidCell Children[8]{};
    for (int32 I = 0; I < 8; ++I)
    {
        Children[I] = Leaf;
        const FPyramidCell Air = ReducePyramidCell(Children);
        TestFalse(TEXT("An isolated leaf cannot fill an octant"), bool(SelectPyramidMaterial(Air)));
        TestEqual(TEXT("Culling retains measured sky"), GetPyramidNeighborSky(Air), uint8(12));
        Children[I] = {};
    }
    Children[0] = Children[4] = Leaf;
    TestFalse(TEXT("A vertical strand cannot make a thick column"), bool(SelectPyramidMaterial(ReducePyramidCell(Children))));
    Children[4] = {};
    Children[1] = Leaf;
    TestFalse(TEXT("A low sparse fringe does not raise the canopy"), bool(SelectPyramidMaterial(ReducePyramidCell(Children))));
    Children[0] = Children[1] = {};
    Children[4] = Children[5] = Leaf;
    const FPyramidCell Fringe = ReducePyramidCell(Children);
    TestEqual(TEXT("A high fringe keeps the original biome tint and visual"), SelectPyramidMaterial(Fringe), Leaf.Solid);
    TestEqual(TEXT("Only the two occupied upper octants are saved"), GetPyramidLeafOctants(Fringe), uint8(0x30));
    TestEqual(TEXT("Canopy geometry cannot act as block light"), GetPyramidLight(Fringe), 0u);
    FPyramidCell Repeated[8];
    for (auto& Child : Repeated) Child = Fringe;
    TestEqual(TEXT("Eight equal partial cells fill the parent footprint"),
        GetPyramidLeafOctants(ReducePyramidCell(Repeated, 2)), uint8(255));
    FPyramidCell Illuminated = Fringe;
    SetPyramidLight(Illuminated, 0x01234567);
    TestEqual(TEXT("Lighting supersedes the optional contour"), GetPyramidLeafOctants(Illuminated), uint8(255));
    TestEqual(TEXT("Retained face lighting wins losslessly"), GetPyramidLight(Illuminated), 0x01234567u);
    TestEqual(TEXT("Two eighths become two sevenths of stored volume"), GetPyramidLeafCoverage(Fringe), 2u);
    Children[4] = Fringe;
    Children[5] = {};
    TestFalse(TEXT("Retained fringe never promotes itself to full volume"), bool(SelectPyramidMaterial(ReducePyramidCell(Children, 2))));
    Children[5] = Children[6] = Children[7] = Fringe;
    const FPyramidCell Thin = ReducePyramidCell(Children, 2);
    TestEqual(TEXT("A broad upper crown survives another mip"), GetPyramidLeafCoverage(Thin), 1u);
    FPyramidCell Coarse[8]{};
    Coarse[4] = Thin;
    Coarse[5] = Thin;
    const FPyramidCell High = ReducePyramidCell(Coarse, 4);
    TestEqual(TEXT("Adjacent 4-block clusters keep the 8-block crown"), SelectPyramidMaterial(High), Leaf.Solid);
    TestEqual(TEXT("Thin 8-block crown retains a leaf tag"), GetPyramidLeafCoverage(High), 1u);
    Coarse[4] = High;
    Coarse[5] = {};
    TestFalse(TEXT("A single weak cluster cannot expand again"), bool(SelectPyramidMaterial(ReducePyramidCell(Coarse, 8))));
    Coarse[4] = Fringe;
    Coarse[0] = {Visual("minecraft:oak_log[axis=x]", true), 0};
    Coarse[1] = {Visual("minecraft:oak_log", true), 0};
    TestEqual(TEXT("Horizontal branches support the upper crown instead of becoming bare log pillars"),
        SelectPyramidMaterial(ReducePyramidCell(Coarse, 2)), Leaf.Solid);
    TestEqual(TEXT("Both supporting branches remain in the occupancy byte"),
        GetPyramidLeafOctants(ReducePyramidCell(Coarse, 2)), uint8(0x13));
    Coarse[0] = {Visual("minecraft:oak_planks", true), 0};
    TestEqual(TEXT("A roof never receives canopy coverage"), GetPyramidLeafCoverage(ReducePyramidCell(Coarse, 2)), 0u);
    Coarse[0] = Coarse[1] = {};
    Coarse[4] = Leaf;
    TestEqual(TEXT("A complete upper 2-block cluster is more than one leaf"),
        GetPyramidLeafCoverage(ReducePyramidCell(Coarse, 2)), 1u);
    for (auto& Child : Children) Child = Leaf;
    TestTrue(TEXT("Uniform crown remains unchanged"), ReducePyramidCell(Children) == Leaf);
    Children[0] = {Visual("minecraft:oak_log", true), 0};
    TestEqual(TEXT("An enclosed trunk cannot turn leaves opaque"), ReducePyramidCell(Children).Solid, Leaf.Solid);
    for (const uint32 Material : {Visual("minecraft:grass_block", true, 0x4b3), Visual("minecraft:glass", false),
        Visual("minecraft:glowstone", true), Visual("minecraft:oak_planks", true), Visual("minecraft:stripped_oak_log", true)})
    {
        Children[0] = {Material, 0};
        const FPyramidCell Mixed = ReducePyramidCell(Children);
        TestEqual(TEXT("Foliage does not replace a non-trunk material"), Mixed.Solid, Material);
        TestEqual(TEXT("Non-leaf material cannot inherit leaf volume"), GetPyramidLeafCoverage(Mixed), 0u);
    }
    const uint32 Water = MakePyramidMaterial(MaterialWater | MaterialEmissive | 0x005b3718, 14, false, true);
    Children[0] = {0, Water};
    SetPyramidLight(Children[0], 13);
    TestEqual(TEXT("Wet light does not overlap leaf volume"), GetPyramidLeafCoverage(Children[0]), 0u);
    TestEqual(TEXT("Wet light retains the high bit"), GetPyramidLight(Children[0]), 13u);
    const FPyramidCell Wet = ReducePyramidCell(Children);
    TestEqual(TEXT("Leaves do not erase a wet surface"), SelectPyramidMaterial(Wet), DecodePyramidWaterWord(Water));
    TestEqual(TEXT("Water elevation survives a canopy merge"), GetPyramidWaterTopDrop(Wet), uint8(1));
    TestEqual(TEXT("Wet and leaf metadata never alias"), GetPyramidLeafCoverage(Wet), 0u);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPyramidColumnIdentity, "MinecraftVoxelClipmap.Pyramid.CanopyAndProtochunkRoundtrip",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FPyramidColumnIdentity::RunTest(const FString&)
{
    FFixture Fixture(TEXT("column-identity"));
    Fixture.Settings.Dimension = TEXT("minecraft:overworld");
    struct FColumnFixture { const ANSICHAR* Name; const ANSICHAR* Generation; };
    constexpr FColumnFixture Columns[] = {
        {"minecraft:air", "minecraft:biomes"}, {"minecraft:air", "structure_references"},
        {"minecraft:air", "minecraft:full"}, {"minecraft:air", nullptr},
        {"minecraft:water", "minecraft:biomes"}, {"minecraft:stone", "minecraft:noise"},
        {"minecraft:cherry_leaves", "minecraft:full"}, {"minecraft:oak_leaves", "minecraft:full"},
        {"minecraft:grass_block", "minecraft:full"}, {"minecraft:air", "mod:unknown"}
    };
    TArray<uint8> Region;
    constexpr int32 Count = UE_ARRAY_COUNT(Columns);
    Region.SetNumZeroed((Count + 2) * Sector);
    for (int32 I = 0; I < Count; ++I)
    {
        Put32(Region.GetData() + 4 * I, ((I + 2) << 8) | 1);
        Put32(Region.GetData() + Sector + 4 * I, 1);
        if (!MakeSector(FIntPoint(I, 0), Columns[I].Name, Region.GetData() + (I + 2) * Sector,
            1, Columns[I].Generation, (I & 1) != 0)) return false;
    }
    if (!TestTrue(TEXT("Wrote foliage and generation fixture"), FFileHelper::SaveArrayToFile(Region, *Fixture.Mca))) return false;
    FVoxelPyramidStore Store(Fixture.Settings, Fixture.Settings.SaveDirectory, true);
    const FIntRect Bounds(0, 0, Count, 1);
    const auto CountPresent = [&]
    {
        int32 Present = 0;
        Store.VisitStreamingColumns(Bounds, [&](FIntPoint, bool bAvailable) { Present += bAvailable; });
        return Present;
    };
    for (int32 Pass = 0; Pass < 2; ++Pass)
    {
        Store.Begin([] { return false; }, 2);
        TestEqual(TEXT("Anvil coverage still includes all saved columns"), CountPresent(), Count);
        TestEqual(TEXT("A cold header alone proves nothing; hot cache retains protochunk status"),
            Store.HasKnownEmptyColumn(FIntPoint(0, 0)), Pass != 0);
        FPyramidBrick Brick;
        FString Error;
        // Columns 6 and 7 share LOD0 brick 3. At LOD1 they occupy offsets 16 and 24 in brick 1.
        if (!TestTrue(TEXT("Read baked leaf mip"), Store.ReadBrick({FIntVector(1, 0, 0), 1}, Brick, Error))) return false;
        TestEqual(TEXT("Untinted cherry leaves survive the disk cache"), GetPyramidLeafCoverage(Brick.At(16)), 7u);
        TestEqual(TEXT("String-palette oak leaves survive the disk cache"), GetPyramidLeafCoverage(Brick.At(24)), 7u);
        if (!TestTrue(TEXT("Read grass mip"), Store.ReadBrick({FIntVector(2, 0, 0), 1}, Brick, Error))) return false;
        TestTrue(TEXT("Biome-tinted grass remains solid ground"), (Brick.At(0).Solid & PyramidOpaque)
            && GetPyramidLeafCoverage(Brick.At(0)) == 0);
        for (int32 I = 0; I <= Count; ++I)
            TestEqual(TEXT("Only verified empty protochunks are excluded from the saved edge"),
                Store.HasKnownEmptyColumn(FIntPoint(I, 0)), I < 2);
        TestEqual(TEXT("Warm read must not re-inflate the region"), Store.GetStats().McaDecompressions, Pass ? 0 : Count);
        if (Pass)
        {
            FNativeMcaWriter Writer(Fixture.Mca);
            if (!TestTrue(TEXT("Generate terrain in a protochunk"), Writer.Change(0, true))) return false;
            bool bCoverageChanged = false;
            TArray<FIntPoint> Changed, Deferred;
            const FIntPoint Requested[] = {FIntPoint(0, 0)};
            Store.PatchStreamingColumns(Requested, Changed, Deferred, bCoverageChanged);
            TestTrue(TEXT("Terrain generation changes edge coverage without changing MCA column presence"),
                bCoverageChanged && Deferred.IsEmpty() && !Store.HasKnownEmptyColumn(Requested[0]));
            TestTrue(TEXT("Untouched neighboring protochunk survives the patch"), Store.HasKnownEmptyColumn(FIntPoint(1, 0)));
        }
        Store.End();
    }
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

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FClipmapStreamBrickDeltaTest, "MinecraftVoxelClipmap.Pyramid.StreamBrickDelta",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FClipmapStreamBrickDeltaTest::RunTest(const FString&)
{
    const FFixture Fixture(TEXT("stream-brick-delta"));
    FVoxelPyramidStore Store(Fixture.Settings, Fixture.Settings.SaveDirectory, true);
    Store.Begin([] { return false; }, 1);
    const FTileKey Edited{FIntVector::ZeroValue, 0};
    const FTileKey Parent{FIntVector::ZeroValue, 1};
    const FTileKey Neighbor{FIntVector(1, 0, 0), 0};
    const auto Observe = [&](FTileKey Key)
    {
        uint64 Stamp = 0;
        bool bGeometry = false, bOpaque = false;
        return Store.QueryStreamBrick(Key, Stamp, bGeometry, bOpaque, false) == EPyramidBrickLookup::Ready;
    };
    TArray<FTileKey> Delta;
    const auto Patch = [&]
    {
        TArray<FIntPoint> Changed, Deferred;
        bool bCoverageChanged = false;
        Store.PatchStreamingColumns(TArray<FIntPoint>{FIntPoint::ZeroValue}, Changed, Deferred, bCoverageChanged);
        Delta.Reset();
        Store.TakeStreamBrickChanges(Delta);
        return Deferred.IsEmpty();
    };
    TestTrue(TEXT("An unseen save cannot open a distant archive"),
        !Store.FindDeferredStreamSaves(FIntPoint(1000, -1000)) && Store.GetStats().PyramidRegions == 0);
    if (!TestTrue(TEXT("Missing source is a known empty observation"), Observe(Edited))) return false;
    auto* PendingSaves = Store.FindDeferredStreamSaves(FIntPoint::ZeroValue);
    if (!TestTrue(TEXT("A visited empty region retains late save notifications"), PendingSaves != nullptr)) return false;
    PendingSaves->Init(false, ChunkColumns);
    (*PendingSaves)[0] = true;
    if (!TestTrue(TEXT("A first save invalidates the observed empty brick"),
        Fixture.WriteRegion(8) && Patch() && Delta.Num() == 1 && Delta.Contains(Edited))) return false;
    if (!TestTrue(TEXT("Query both levels and a neighbor"), Observe(Edited) && Observe(Parent) && Observe(Neighbor))) return false;
    FNativeMcaWriter Writer(Fixture.Mca);
    TestTrue(TEXT("A timestamp alone leaves every mesh valid"), Writer.TouchTimestamp(0) && Patch() && Delta.IsEmpty());
    TestTrue(TEXT("Same timestamp, different payload invalidates both sampled levels, not shifted offsets"),
        Writer.Change(0, false, 1, "minecraft:air") && Patch() && Delta.Num() == 2
        && Delta.Contains(Edited) && Delta.Contains(Parent) && !Delta.Contains(Neighbor));
    Delta.Reset();
    Store.TakeStreamBrickChanges(Delta);
    TestTrue(TEXT("The same change is drained once"), Delta.IsEmpty());
    TestTrue(TEXT("Only the game thread can consume late saves, never a region bake"),
        Store.FindDeferredStreamSaves(FIntPoint::ZeroValue) == PendingSaves && (*PendingSaves)[0]);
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

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPyramidRepeatedSaveTest, "MinecraftVoxelClipmap.Pyramid.RepeatedSaveParents",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FPyramidRepeatedSaveTest::RunTest(const FString&)
{
    using Disk = FLogMigrationFile;
    FFixture Fixture(TEXT("repeated-save"));
    Fixture.Settings.DimensionHeight = 48;
    if (!TestTrue(TEXT("Sixteen full base stacks, partial top"), Fixture.WriteRegion(64))) return false;
    FVoxelPyramidStore Store(Fixture.Settings, Fixture.Settings.SaveDirectory, true);
    const FString Directory = Store.GetDirectory();
    const FString Cache = Directory / TEXT("r.0.0.vgpyr");
    const FTileKey Keys[] = {{FIntVector::ZeroValue, 0}};
    const auto Patch = [&](int32 Count)
    {
        TArray<FIntPoint> Dirty, Changed, Deferred;
        for (int32 I = 0; I < Count; ++I) Dirty.Add(FIntPoint(I % 32, I / 32));
        bool bCoverage = false;
        Store.PatchStreamingColumns(Dirty, Changed, Deferred, bCoverage);
        return !bCoverage && Deferred.IsEmpty() && Changed == Dirty;
    };
    Store.Begin([] { return false; }, 1);
    if (!TestTrue(TEXT("Built the reference generation"), Store.PrepareStreamRegionBatch(Keys, 1).Num() == 1)) return false;
    Store.End();
    TArray<uint8> Initial, Changed;
    if (!TestTrue(TEXT("Snapshot reference"), FFileHelper::LoadFileToArray(Initial, *Cache)
        && Initial.Num() > Disk::Header)) return false;
    {
        FNativeMcaWriter Writer(Fixture.Mca);
        if (!TestTrue(TEXT("Only a timestamp changed"), Writer.TouchTimestamp(0))) return false;
    }
    Store.Begin([] { return false; }, 1);
    if (!TestTrue(TEXT("A duplicate save is still acknowledged"), Patch(1))) return false;
    const FSourceStats Same = Store.End();
    TestTrue(TEXT("Re-encoded the base stack and published metadata without reducing its four parents"),
        Same.PyramidBricksBaked == 2 && Same.McaDecompressions == 1 && Same.PyramidRegionsPatched == 1
        && Same.CacheBytes == Initial.Num());
    const auto MatchesReference = [&](const TArray<uint8>& Bytes)
    {
        return Bytes.Num() == Initial.Num() && Disk::Load<uint64>(Bytes, Disk::Generation)
            == Disk::Load<uint64>(Initial, Disk::Generation)
            && FMemory::Memcmp(Bytes.GetData() + Disk::Levels, Initial.GetData() + Disk::Levels,
                Bytes.Num() - Disk::Levels) == 0;
    };
    if (!TestTrue(TEXT("Fresh MCA header, identical generation, directory and payload"),
        FFileHelper::LoadFileToArray(Changed, *Cache) && Changed != Initial && MatchesReference(Changed))) return false;

    // The initial pass can reuse every parent. A -> B -> A during two
    // writes must remove even the temporary B parents before publication.
    TSet<FString> Attempts;
    bool bSaved = true;
    Store.Begin([&]
    {
        if (!Store.GetStats().PyramidBricksBaked) return false;
        TArray<FString> Staged;
        IPlatformFile::GetPlatformPhysical().FindFiles(Staged, *Directory, TEXT(".tmp"));
        if (Staged.IsEmpty() || Attempts.Contains(Staged[0])) return false;
        Attempts.Add(Staged[0]);
        if (Attempts.Num() <= 2)
        {
            FNativeMcaWriter Writer(Fixture.Mca);
            bSaved &= Writer.Change(0, false, 1, Attempts.Num() == 1 ? "minecraft:air" : "minecraft:stone");
        }
        return false;
    }, 1);
    if (!TestTrue(TEXT("Two in-flight saves converge without losing a notification"),
        Patch(64) && Attempts.Num() == 3 && bSaved)) return false;
    const FSourceStats Refreshed = Store.End();
    TestTrue(TEXT("Only two real refreshes propagated and all source records were verified"),
        Refreshed.McaDecompressions == 72 && Refreshed.PyramidBricksBaked == 44);
    TestTrue(TEXT("Returning to A eliminates B from every level"), FFileHelper::LoadFileToArray(Changed, *Cache)
        && MatchesReference(Changed));

    // A corrupt retained ancestor cannot be certified by matching L0.
    const int32 L1 = int32(Disk::Load<uint64>(Initial, Disk::Levels + 8));
    const int32 Byte = int32(Disk::Load<uint64>(Initial, L1));
    if (!TestTrue(TEXT("First L1 is a compressed palette"), Byte > Disk::Header && Changed.IsValidIndex(Byte))) return false;
    Changed[Byte] ^= 0x80;
    if (!TestTrue(TEXT("Wrote isolated corrupt parent"), FFileHelper::SaveArrayToFile(Changed, *Cache))) return false;
    Store.Begin([] { return false; }, 1);
    if (!TestTrue(TEXT("Repair a failed ancestor and its chain"), Patch(1))) return false;
    TestEqual(TEXT("Both L0 bricks and all four parents recomputed"), Store.End().PyramidBricksBaked, 6);
    if (!TestTrue(TEXT("No damaged payload retained"), FFileHelper::LoadFileToArray(Changed, *Cache)
        && MatchesReference(Changed))) return false;

    const int32 BaseByte = int32(Disk::Load<uint64>(Changed, Disk::Header));
    if (!TestTrue(TEXT("Base is not a uniform brick"), BaseByte > Disk::Header && Changed.IsValidIndex(BaseByte))) return false;
    Changed[BaseByte] ^= 0x80;
    if (!TestTrue(TEXT("Wrote isolated corrupt L0"), FFileHelper::SaveArrayToFile(Changed, *Cache))) return false;
    Store.Begin([] { return false; }, 1);
    TArray<FIntPoint> DirtyChanges, DeferredSaves;
    bool bCoverageChanged = false;
    Store.PatchStreamingColumns(TArray<FIntPoint>{FIntPoint::ZeroValue}, DirtyChanges, DeferredSaves, bCoverageChanged);
    TestTrue(TEXT("A failed base read defers the forced edit"), DirtyChanges.IsEmpty()
        && DeferredSaves.Num() == 1 && DeferredSaves[0] == FIntPoint::ZeroValue && !Store.GetStats().PyramidRegionsPatched);
    Store.End();
    TArray<uint8> OnDisk;
    TestTrue(TEXT("Invalid input was not republished"), FFileHelper::LoadFileToArray(OnDisk, *Cache) && OnDisk == Changed);
    Store.Begin([] { return false; }, 1);
    FPyramidBrick Repaired;
    FString Error;
    TestTrue(TEXT("Normal brick recovery still rebuilds the source"), Store.ReadBrick(Keys[0], Repaired, Error)
        && Store.GetStats().PyramidRegionsBuilt == 1 && SelectPyramidMaterial(Repaired.At(0)));
    Store.End();
    return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPyramidExactCellSaveTest, "MinecraftVoxelClipmap.Pyramid.ExactCellSave",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FPyramidExactCellSaveTest::RunTest(const FString&)
{
    FFixture Fixture(TEXT("exact-cell-save"));
    Fixture.Settings.Dimension = TEXT("minecraft:overworld");
    Fixture.Settings.DimensionHeight = 48;
    FVoxelPyramidStore Store(Fixture.Settings, Fixture.Settings.SaveDirectory, true);
    const auto Write = [&](const ANSICHAR* Material, uint32 Bits, uint8 Light)
    {
        TArray<uint8> Data, Nbt;
        Data.SetNumZeroed(3 * Sector);
        Put32(Data.GetData(), (2u << 8) | 1);
        Put32(Data.GetData() + Sector, 1);
        Tag(Nbt, 10, "");
        Tag(Nbt, 3, "DataVersion");
        Put32(Nbt, 4903);
        Tag(Nbt, 3, "xPos");
        Put32(Nbt, 0);
        Tag(Nbt, 3, "zPos");
        Put32(Nbt, 0);
        Tag(Nbt, 9, "sections");
        Nbt.Add(10);
        Put32(Nbt, 1);
        Tag(Nbt, 1, "Y");
        Nbt.Add(0);
        Tag(Nbt, 7, "BlockLight");
        Put32(Nbt, 2048);
        Nbt.Add(Light);
        Nbt.AddZeroed(2047);
        Tag(Nbt, 10, "block_states");
        Tag(Nbt, 9, "palette");
        Nbt.Add(10);
        Put32(Nbt, 2);
        for (const ANSICHAR* Key : {"minecraft:air", Material})
        {
            Tag(Nbt, 8, "Name");
            String(Nbt, Key);
            Nbt.Add(0);
        }
        Tag(Nbt, 12, "data");
        Put32(Nbt, 256);
        Put32(Nbt, 0);
        Put32(Nbt, Bits);
        Nbt.AddZeroed(255 * 8 + 3);
        return CompressSector(Nbt, Data.GetData() + 2 * Sector) && FFileHelper::SaveArrayToFile(Data, *Fixture.Mca);
    };
    const FTileKey Tile{FIntVector::ZeroValue, 0};
    const auto Patch = [&](int32 Expected)
    {
        const int32 Before = Store.GetStats().PyramidBricksBaked;
        TArray<FIntPoint> Changed, Deferred;
        bool bCoverage = false;
        Store.PatchStreamingColumns(TArray<FIntPoint>{FIntPoint::ZeroValue}, Changed, Deferred, bCoverage);
        return Changed.Num() == 1 && Deferred.IsEmpty() && !bCoverage
            && Store.GetStats().PyramidBricksBaked - Before == Expected;
    };
    if (!TestTrue(TEXT("Initial air"), Write("minecraft:water", 0, 0))) return false;
    Store.Begin([] { return false; }, 1);
    if (!TestTrue(TEXT("Prepared sparse base"), Store.PrepareStreamRegionBatch(MakeArrayView(&Tile, 1), 1).Num() == 1)) return false;
    FPyramidBrick Brick;
    TestTrue(TEXT("One changed light nibble invalidates all ancestors"),
        Write("minecraft:water", 0, 14) && Patch(6)
        && Store.ReadPreparedStreamBrick(Tile, Brick) == EPyramidBrickLookup::Ready && (GetPyramidLight(Brick.At(0)) & 15u) == 14u);
    TestTrue(TEXT("An identical light read still verifies the forced source"), Patch(2));
    TestTrue(TEXT("One water voxel is not identical to air"), Write("minecraft:water", 1, 14) && Patch(6)
        && Store.ReadPreparedStreamBrick(Tile, Brick) == EPyramidBrickLookup::Ready && (Brick.At(0).Water & PyramidPresent));
    TestTrue(TEXT("Water light alone also changes the exact words"), Write("minecraft:water", 1, 2) && Patch(6));
    TestTrue(TEXT("Two leaf voxels then one, both via same-sector overwrites"),
        Write("minecraft:oak_leaves", 0x11, 0) && Patch(6)
        && Write("minecraft:oak_leaves", 1, 0) && Patch(6) && Patch(2));
    Store.End();
    using namespace MinecraftAnvil;
    auto Registry = FDynamicMaterialRegistry::Open(Store.GetDirectory());
    Registry->BeginScene();
    FDynamicMaterialRegistry::SetActive(Registry);
    ON_SCOPE_EXIT { FDynamicMaterialRegistry::SetActive(nullptr); };
    Store.Begin([] { return false; }, 1);
    TestTrue(TEXT("No reuse while importing a different scene"), Patch(6));
    Registry->ApplyBiome(TEXT("example:map"), FBiomeColors{FLinearColor::Red, FLinearColor::Blue, FLinearColor::Green});
    TestTrue(TEXT("Different material fingerprint prevents reuse even for unchanged base words"), Patch(6));
    Store.End();
    return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPyramidPublicationTest, "MinecraftVoxelClipmap.Pyramid.PublicationOutcomes",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FPyramidPublicationTest::RunTest(const FString&)
{
    const FTileKey Key{FIntVector::ZeroValue, 0};
    FPyramidBrick Brick;
    FString Error;
    for (const bool bCancel : {true, false})
    {
        const FFixture Fixture(bCancel ? TEXT("cancel-write") : TEXT("churn-write"));
        if (!TestTrue(TEXT("Populated enough stacks for a buffered snapshot"), Fixture.WriteRegion(64))) return false;
        FVoxelPyramidStore Store(Fixture.Settings, Fixture.Settings.SaveDirectory, true);
        const FString Directory = Store.GetDirectory();
        auto& Files = IPlatformFile::GetPlatformPhysical();
        TSet<FString> Attempts;
        bool bEditsSucceeded = true;
        // Intervene once per actual temporary file. No sleeps or dependency
        // on how often cancellation is checked during decoding or mip builds.
        Store.Begin([&]
        {
            if (!Files.DirectoryExists(*Directory)) return false;
            TArray<FString> Staged;
            Files.FindFiles(Staged, *Directory, TEXT(".tmp"));
            if (Staged.IsEmpty() || Attempts.Contains(Staged[0])) return false;
            Attempts.Add(Staged[0]);
            if (bCancel) return true;
            FNativeMcaWriter Writer(Fixture.Mca);
            bEditsSucceeded &= Attempts.Num() == 2 ? Writer.TouchTimestamp(0) : Writer.Change(0, true);
            return false;
        }, 1);
        TestFalse(TEXT("Incomplete snapshot not published"), Store.ReadBrick(Key, Brick, Error));
        TestEqual(TEXT("Cancellation stops immediately; a changing snapshot gets two retries"), Attempts.Num(), bCancel ? 1 : 3);
        TestTrue(TEXT("All intervening saves succeeded"), bEditsSucceeded);
        TestEqual(TEXT("Cancellation and snapshot churn are not disk failures"), Store.End().CacheWriteFailures, 0);
        TArray<FString> Leftovers;
        Files.FindFiles(Leftovers, *Directory, TEXT(".tmp"));
        TestTrue(TEXT("Unpublished generation removed"), Leftovers.IsEmpty() && !Files.FileExists(*(Directory / TEXT("r.0.0.vgpyr"))));
    }
    const FFixture Blocked(TEXT("blocked-cache-directory"));
    if (!TestTrue(TEXT("Prepared real file obstructing the target directory"), Blocked.WriteRegion(1)
        && FFileHelper::SaveStringToFile(TEXT("blocked"), *Blocked.Settings.PyramidDirectory))) return false;
    FVoxelPyramidStore Store(Blocked.Settings, Blocked.Settings.SaveDirectory, true);
    AddExpectedMessagePlain(TEXT("Pyramid cache I/O failure stage=create_directory"), ELogVerbosity::Warning);
    Store.Begin([] { return false; }, 1);
    TestFalse(TEXT("Cannot publish a cache under a regular file"), Store.ReadBrick(Key, Brick, Error));
    TestEqual(TEXT("Actual I/O failure counted once"), Store.End().CacheWriteFailures, 1);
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
