#include "AnvilDynamicMaterials.h"
#include "AnvilClipmapSource.h"
#include "BridgeWire.h"
#include "VoxelClipmapActor.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "BridgeEndShellLod.h"
#include "BridgeLodContract.h"
#include "Components/DirectionalLightComponent.h"
#include "HAL/FileManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/Compression.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"

#if PLATFORM_WINDOWS
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeExternalCaptureCoverageTest, "MinecraftUEViewer.Clipmap.ExternalCaptureCoverage",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBridgeExternalCaptureCoverageTest::RunTest(const FString&)
{
    using namespace MinecraftVoxelClipmap;
    FLodContractSnapshot State;
    State.WorldEpoch = 7;
    State.Requested = {512, 100, 16};
    auto& External = State.External;
    External.WorldSerial = State.WorldEpoch;
    External.Source = External.CommittedSource = EExternalLodSource::DistantHorizons;
    External.Epoch = External.CommittedEpoch = 11;
    External.AppliedRevision = 34;
    auto& Coverage = External.Coverage;
    Coverage.State = EExternalLodCoverageState::Measured;
    Coverage.WorldSerial = State.WorldEpoch;
    Coverage.Epoch = External.Epoch;
    Coverage.PageRevision = External.AppliedRevision;
    Coverage.RenderFrame = 100;
    Coverage.NearMaskRevision = 2;
    Coverage.Publication = Coverage.AppliedPublication = 50;
    Coverage.RadiusChunks = 512;
    Coverage.MaxVoxel = 16;
    Coverage.CircleTo256 = {500, 8000, 480, 7680, 500, 8000, 500, 8000};
    Coverage.CircleBeyond256 = {1000, 16000, 1000, 16000, 1000, 16000, 1000, 16000};
    TestTrue(TEXT("A complete current publication qualifies"), *ExternalLodCaptureCoverageBlock(State) == 0);

    Coverage.State = EExternalLodCoverageState::CapacityExceeded;
    TestEqual(TEXT("A current coverage counter capacity error has its own diagnosis"),
        FString(ExternalLodCaptureCoverageBlock(State)), FString(TEXT("ExternalLodCoverageCapacityExceeded")));
    Coverage.State = EExternalLodCoverageState::Measured;

    --Coverage.CircleBeyond256.KnownVolumeAtDetail;
    TestEqual(TEXT("Coarse pixels do not meet a finer request"), FString(ExternalLodCaptureCoverageBlock(State)),
        FString(TEXT("ExternalLodCoverageTooCoarse")));
    --Coverage.CircleBeyond256.KnownVolume;
    TestEqual(TEXT("A single unknown vertical cell prevents readiness"), FString(ExternalLodCaptureCoverageBlock(State)),
        FString(TEXT("ExternalLodCoverageIncomplete")));
    ++Coverage.AppliedPublication;
    TestEqual(TEXT("Coverage from a different render receipt is stale"), FString(ExternalLodCaptureCoverageBlock(State)),
        FString(TEXT("ExternalLodCoverageUnverified")));
    --Coverage.AppliedPublication;
    State.Requested.Radius = 256;
    TestEqual(TEXT("A different requested radius requires its own measurement"), FString(ExternalLodCaptureCoverageBlock(State)),
        FString(TEXT("ExternalLodCoverageQualityMismatch")));
    return !HasAnyErrors();
}
#endif

namespace
{
bool WriteWaterloggedFixture(const FString& Directory)
{
    constexpr int32 Sector = 4096;
    TArray<uint8> Region;
    Region.SetNumZeroed(4 * Sector);
    const auto Put32 = [](uint8* Bytes, uint32 Value)
    {
        for (int32 I = 0; I < 4; ++I) Bytes[I] = uint8(Value >> (24 - 8 * I));
    };
    for (int32 X = 0; X < 2; ++X)
    {
        TArray<uint8> Nbt;
        const auto String = [&Nbt](const ANSICHAR* Text)
        {
            const int32 Length = FCStringAnsi::Strlen(Text);
            Nbt.Add(0);
            Nbt.Add(uint8(Length));
            Nbt.Append(reinterpret_cast<const uint8*>(Text), Length);
        };
        const auto Tag = [&](uint8 Type, const ANSICHAR* Name) { Nbt.Add(Type); String(Name); };
        const auto Int = [&](uint32 Value)
        {
            const int32 Offset = Nbt.AddUninitialized(4);
            Put32(Nbt.GetData() + Offset, Value);
        };
        Tag(10, "");
        Tag(3, "DataVersion"); Int(4903);
        Tag(3, "xPos"); Int(X);
        Tag(3, "zPos"); Int(0);
        Tag(9, "sections"); Nbt.Add(10); Int(1);
        Tag(1, "Y"); Nbt.Add(0);
        Tag(10, "block_states");
        Tag(9, "palette"); Nbt.Add(10); Int(1);
        Tag(8, "Name"); String("mod:rock");
        Tag(10, "Properties");
        Tag(8, "waterlogged"); String(X == 0 ? "false" : "true");
        Nbt.AddZeroed(3); // Properties, block palette entry, block_states.
        Tag(10, "biomes");
        Tag(9, "palette"); Nbt.Add(8); Int(1);
        String("minecraft:plains");
        Nbt.AddZeroed(3); // Biomes, section, root.

        Put32(Region.GetData() + 4 * X, ((X + 2) << 8) | 1);
        Put32(Region.GetData() + Sector + 4 * X, 1);
        uint8* Body = Region.GetData() + (X + 2) * Sector;
        int32 CompressedBytes = Sector - 5;
        if (!FCompression::CompressMemory(NAME_Zlib, Body + 5, CompressedBytes, Nbt.GetData(), Nbt.Num())) return false;
        Put32(Body, CompressedBytes + 1);
        Body[4] = 2; // Zlib Anvil payload so McaDecompressions tracks real column decoding.
    }
    return IFileManager::Get().MakeDirectory(*Directory, true)
        && FFileHelper::SaveArrayToFile(Region, *(Directory / TEXT("r.0.0.mca")));
}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeClipmapMaterialQueryTest, "MinecraftUEViewer.Clipmap.MaterialQueryWire",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBridgeClipmapMaterialQueryTest::RunTest(const FString&)
{
    using namespace BridgeWire;
    using namespace MinecraftAnvil;
    const FString Key = FDynamicMaterialRegistry::NormalizeBlockKey("mod:rock", true, false);
    const FString Missing = TEXT("mod:missing");
    const FString Biome = TEXT("mod:grove");
    TestEqual(TEXT("Retains lit"), Key, FString(TEXT("mod:rock[lit=true]")));
    TestEqual(TEXT("Retains snowy"), FDynamicMaterialRegistry::NormalizeBlockKey("mod:rock", false, true),
        FString(TEXT("mod:rock[snowy=true]")));
    TestEqual(TEXT("Stable order for both flags"), FDynamicMaterialRegistry::NormalizeBlockKey("mod:rock", true, true),
        FString(TEXT("mod:rock[lit=true,snowy=true]")));
    TestEqual(TEXT("No false properties"), FDynamicMaterialRegistry::NormalizeBlockKey("mod:rock", false, false),
        FString(TEXT("mod:rock")));
    TestEqual(TEXT("Stable order includes waterlogging"), FDynamicMaterialRegistry::NormalizeBlockKey("mod:rock", true, true, true),
        FString(TEXT("mod:rock[lit=true,snowy=true,waterlogged=true]")));

    FClipmapMaterialQuery Query{17, 19, {Key, Missing}, {Biome}};
    auto QueryFrame = EncodeClipmapMaterialQuery(Query);
    if (!TestTrue(TEXT("Query encodes"), QueryFrame.Num() > 5)) return false;
    FClipmapMaterialQuery ReadQuery;
    TestTrue(TEXT("Query round trip"),
        DecodeClipmapMaterialQuery({QueryFrame.GetData() + 5}, QueryFrame.Num() - 5, ReadQuery)
        && QueryFrame == EncodeClipmapMaterialQuery(ReadQuery));
    TestFalse(TEXT("Query rejects truncation"),
        DecodeClipmapMaterialQuery({QueryFrame.GetData() + 5}, QueryFrame.Num() - 6, ReadQuery));
    QueryFrame[13] = MaxClipmapQueryBlocks + 1;
    TestFalse(TEXT("Query rejects excess block count"),
        DecodeClipmapMaterialQuery({QueryFrame.GetData() + 5}, QueryFrame.Num() - 5, ReadQuery));
    Query.Blocks.Init(FString::ChrN(MaxClipmapKeyBytes, TEXT('x')), MaxClipmapQueryBlocks);
    TestTrue(TEXT("Query rejects aggregate byte overflow"), EncodeClipmapMaterialQuery(Query).IsEmpty());

    const FColor RGBA(18, 52, 86, 120);
    FClipmapMaterialReply Reply{17, 19, {{Key, 1, RGBA, 230, 64, 0, 2}, {Missing}},
        {{Biome, 1, FColor(19, 20, 21), FColor(41, 42, 43), FColor(61, 62, 63)}}};
    auto ReplyFrame = EncodeClipmapMaterialReply(Reply);
    if (!TestTrue(TEXT("Reply encodes"), ReplyFrame.Num() > 5)) return false;
    FClipmapMaterialReply ReadReply;
    if (TestTrue(TEXT("Reply round trip"),
        DecodeClipmapMaterialReply({ReplyFrame.GetData() + 5}, ReplyFrame.Num() - 5, ReadReply)
        && ReplyFrame == EncodeClipmapMaterialReply(ReadReply)))
    {
        TestEqual(TEXT("Reply RGBA channel order"), ReadReply.Blocks[0].Color, RGBA);
        TestEqual(TEXT("NotFound status"), int32(ReadReply.Blocks[1].Status), 0);
    }
    TestFalse(TEXT("Reply rejects truncation"),
        DecodeClipmapMaterialReply({ReplyFrame.GetData() + 5}, ReplyFrame.Num() - 6, ReadReply));
    ReplyFrame[13] = 0xff;
    TestFalse(TEXT("Reply rejects excess count"),
        DecodeClipmapMaterialReply({ReplyFrame.GetData() + 5}, ReplyFrame.Num() - 5, ReadReply));
    Reply.Blocks.Reset();
    Reply.Biomes.Init({FString::ChrN(MaxClipmapKeyBytes, TEXT('x')), 1}, MaxClipmapReplyBiomes);
    TestTrue(TEXT("Reply rejects aggregate byte overflow"), EncodeClipmapMaterialReply(Reply).IsEmpty());

    const auto Registry = MakeShared<FDynamicMaterialRegistry, ESPMode::ThreadSafe>();
    FBlockMaterial Material;
    const FIntPoint First(-3, 5), Second(4, -7);
    TestFalse(TEXT("Unknown block initially misses"), Registry->FindBlock(Key, First, Material));
    Registry->FindBlock(Key, First, Material);
    Registry->FindBlock(Key, Second, Material);
    Registry->FindBlock(Missing, First, Material);
    FBiomeColors Colors;
    Registry->FindBiome(Biome, Second, Colors);
    auto Pending = Registry->TakePendingQueries(128, 128);
    TestTrue(TEXT("Queries deduplicate by key and kind"), Pending.Blocks.Num() == 2 && Pending.Biomes.Num() == 1);
    TestTrue(TEXT("In-flight keys do not repeat"), Registry->TakePendingQueries(128, 128).IsEmpty());
    Registry->RetryQueries(Pending);
    Pending = Registry->TakePendingQueries(128, 128);
    TestTrue(TEXT("Backpressure requeues both kinds"), Pending.Blocks.Num() == 2 && Pending.Biomes.Num() == 1);
    Registry->ApplyBlock(Missing, {});
    Registry->FindBlock(Missing, Second, Material);
    TestTrue(TEXT("Negative cache prevents repeated query"), Registry->TakePendingQueries(128, 128).IsEmpty());

    const uint64 StaticHash = MinecraftVoxelClipmap::GetStaticPyramidMaterialLutHash();
    const int32 VanillaCount = GetCanonicalBlockVisualCount();
    Material.LinearRGBA = FLinearColor(0.5f, 0.3f, 0.1f);
    Registry->ApplyBlock(Key, Material);
    TestEqual(TEXT("Requires Msg 49 texture before assigning"), Registry->FindVisualIndex(Key), INDEX_NONE);
    Registry->SetTextureKeys(TSet<FString>{Key});
    TestEqual(TEXT("First dynamic slot follows vanilla slots"), Registry->FindVisualIndex(Key), VanillaCount);
    Registry->SetTextureKeys(TSet<FString>{Key}, {{Key, FLinearColor(1.0f, 0.6f, 0.2f)}});
    FBlockMaterial Textured;
    TestTrue(TEXT("Fixed tint is recovered through the existing texture tint channel"),
        Registry->FindBlock(Key, First, Textured) && Textured.TextureTint.Equals(FLinearColor(0.5f, 0.5f, 0.5f)));
    const FBiomeColors Grove{FLinearColor::Green, FLinearColor::Yellow, FLinearColor::Blue};
    Registry->ApplyBiome(Biome, Grove);
    const TArray<FIntPoint> Changed = Registry->TakeAffectedColumns();
    TestTrue(TEXT("Rebake queue is column-exact and deduplicated"),
        Changed.Num() == 2 && Changed.Contains(First) && Changed.Contains(Second));
    TestEqual(TEXT("Static hash survives a live slot"), MinecraftVoxelClipmap::GetStaticPyramidMaterialLutHash(), StaticHash);

    const FString Path = FPaths::ConvertRelativePathToFull(FPaths::ProjectIntermediateDir()) / TEXT("CodexTemp") /
        FString::Printf(TEXT("dynamic-materials-%s.bin"), *FGuid::NewGuid().ToString(EGuidFormats::Digits));
    ON_SCOPE_EXIT { IFileManager::Get().Delete(*Path); };
    const auto Reopened = MakeShared<FDynamicMaterialRegistry, ESPMode::ThreadSafe>();
    if (!TestTrue(TEXT("Write cache atomically"), Registry->SaveToFile(Path))) return false;
    if (!TestTrue(TEXT("Read cache with CRC validation"), Reopened->LoadFromFile(Path))) return false;
    Reopened->SetTextureKeys(TSet<FString>{Key});
    TestEqual(TEXT("Disk round trip preserves slot"), Reopened->FindVisualIndex(Key), VanillaCount);
    FBlockMaterial Reloaded;
    TestTrue(TEXT("Disk round trip preserves material"),
        Reopened->FindBlock(Key, First, Reloaded) && Reloaded.LinearRGBA == Material.LinearRGBA);
    TestTrue(TEXT("Disk round trip preserves biome"), Reopened->FindBiome(Biome, Second, Colors) && Colors == Grove);
    TArray<uint8> Bytes;
    if (TestTrue(TEXT("Read binary fixture"), FFileHelper::LoadFileToArray(Bytes, *Path) && !Bytes.IsEmpty()))
    {
        Bytes.Last() ^= 0xff;
        TestTrue(TEXT("Rejects corrupt cache atomically"),
            FFileHelper::SaveArrayToFile(Bytes, *Path) && !Reopened->LoadFromFile(Path)
            && Reopened->FindVisualIndex(Key) == VanillaCount);
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeClipmapMaterialOverflowTest, "MinecraftUEViewer.Clipmap.MaterialOverflow",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBridgeClipmapMaterialOverflowTest::RunTest(const FString&)
{
    using namespace MinecraftAnvil;
    const auto Registry = MakeShared<FDynamicMaterialRegistry, ESPMode::ThreadSafe>();
    const FString Key(TEXT("mod:overflow"));
    FBlockMaterial Material;
    for (int32 Index = 0; Index < 600; ++Index)
    {
        const int32 X = Index % 32;
        const int32 Z = Index / 32;
        Registry->FindBlock(Key, FIntPoint(Index < 512 ? X : X - 32, Z - 32), Material);
    }
    Registry->FindBlock(Key, FIntPoint(0, -32), Material);
    Registry->ApplyBlock(Key, Material);
    const auto Columns = Registry->TakeAffectedColumns();
    TestEqual(TEXT("Exact columns stay bounded"), Columns.Num(), 512);
    for (int32 Index = 0; Index < 512; ++Index)
        if (!Columns.Contains(FIntPoint(Index % 32, Index / 32 - 32))) AddError(TEXT("Missing precisely tracked column"));
    const auto Regions = Registry->TakeAffectedRegions();
    TestTrue(TEXT("Only the negative-coordinate region with overflow is dirty"),
        Regions.Num() == 1 && Regions[0] == FIntPoint(-1, -1));
    TestTrue(TEXT("Both dirty queues drain"), Registry->TakeAffectedRegions().IsEmpty() && Registry->TakeAffectedColumns().IsEmpty());
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeClipmapMaterialFingerprintTest, "MinecraftUEViewer.Clipmap.MaterialFingerprint",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBridgeClipmapMaterialFingerprintTest::RunTest(const FString&)
{
    using namespace MinecraftAnvil;
    using namespace MinecraftVoxelClipmap;
    const FString Root = FPaths::ConvertRelativePathToFull(
        FPaths::ProjectIntermediateDir() / TEXT("CodexTemp/MaterialTests") / FGuid::NewGuid().ToString());
    ON_SCOPE_EXIT
    {
        FDynamicMaterialRegistry::SetActive(nullptr);
        IFileManager::Get().DeleteDirectory(*Root, false, true);
    };
    FAnvilSourceSettings Settings;
    Settings.SaveDirectory = Root / TEXT("region");
    Settings.PyramidDirectory = Root / TEXT("pyramid");
    Settings.DimensionMinY = 0;
    Settings.DimensionHeight = 16;
    if (!TestTrue(TEXT("Write wet and dry Anvil columns"), WriteWaterloggedFixture(Settings.SaveDirectory))) return false;
    const FString Directory = GetPyramidCacheDirectory(Settings, Settings.SaveDirectory);
    const FString Dry = FDynamicMaterialRegistry::NormalizeBlockKey("mod:rock", false, false);
    const FString Wet = FDynamicMaterialRegistry::NormalizeBlockKey("mod:rock", false, false, true);
    TestEqual(TEXT("Separated wet key"), Wet, FString(TEXT("mod:rock[waterlogged=true]")));
    const FString Plains(TEXT("minecraft:plains"));
    const auto Color = [](uint8 R, uint8 G, uint8 B) { return FLinearColor::FromSRGBColor(FColor(R, G, B)); };
    const FBiomeColors Colors{Color(0x91, 0xbd, 0x59), Color(0x77, 0xab, 0x2f), Color(0x3f, 0x76, 0xe4)};
    FBlockMaterial DryMaterial, WetMaterial;
    DryMaterial.LinearRGBA = FLinearColor::Red;
    WetMaterial.LinearRGBA = FLinearColor::Green;
    const auto Bake = [&]()
    {
        const auto Source = MakeAnvilClipmapSource(Settings, false);
        Source->SetPyramidCacheEnabled(true);
        FString Error;
        if (!TestTrue(TEXT("Begin pyramid read"), Source->BeginBuild([] { return false; }, Error))) return FSourceStats{};
        FPyramidBrick Brick;
        auto* Pyramid = Source->GetPyramidSource();
        TestTrue(TEXT("Read the fixture through the pyramid store"), Pyramid
            && Pyramid->ReadBrick({FIntVector::ZeroValue, 0}, Brick, Error));
        const auto Stats = Source->EndBuild();
        TestEqual(TEXT("Pyramid cache writes succeed"), Stats.CacheWriteFailures, 0);
        return Stats;
    };
    const auto CheckWaterlogging = [&](TSharedPtr<FDynamicMaterialRegistry, ESPMode::ThreadSafe> Registry)
    {
        auto Reader = OpenColumnRegionReader(Settings.SaveDirectory, FIntPoint::ZeroValue, 0, 16, false, Registry);
        TArray<FSurfaceVoxel> Voxels;
        TArray<FColumnVisualInfo> Visuals;
        int32 Decompressions = 0;
        for (int32 X = 0; X < 2; ++X)
        {
            if (!TestTrue(TEXT("Decode an Anvil column"), Reader->ReadColumn(FIntPoint(X, 0), Voxels,
                Decompressions, nullptr, &Visuals) == EChunkStatus::Loaded && !Voxels.IsEmpty() && !Visuals.IsEmpty())) return;
            TestEqual(TEXT("Only the wet state emits water"), (Voxels[0].Flags & FSurfaceVoxel::Water) != 0, X == 1);
            TestEqual(TEXT("Only the dry state occludes"), (Voxels[0].Flags & FSurfaceVoxel::Opaque) != 0, X == 0);
            if (X == 1) TestEqual(TEXT("Water has no solid texture slot"), Visuals[0].VisualIndex, FColumnVisualInfo::InvalidIndex);
            if (Registry)
                TestTrue(TEXT("Dry and wet variants resolve independently"), X == 0 ? Voxels[0].Red > Voxels[0].Green
                    : Voxels[0].Green > Voxels[0].Red);
        }
    };
    CheckWaterlogging(nullptr);
    {
        FDynamicMaterialRegistry Serial, Batch;
        Serial.BeginScene();
        Batch.BeginScene();
        const auto Compare = [&](TArray<FDynamicMaterialRegistry::FBlockUpdate> Blocks,
                                 TArray<FDynamicMaterialRegistry::FBiomeUpdate> Biomes)
        {
            for (const auto& Block : Blocks) Serial.ApplyBlock(Block.Key, Block.Material);
            for (const auto& Biome : Biomes) Serial.ApplyBiome(Biome.Key, Biome.Colors);
            Batch.ApplyReply(Blocks, Biomes);
            TestEqual(TEXT("Reply scene fingerprint"), Batch.GetSceneStamp(), Serial.GetSceneStamp());
            TestEqual(TEXT("Reply biome fingerprint"), Batch.GetFingerprints().Biomes, Serial.GetFingerprints().Biomes);
            TestEqual(TEXT("Reply visual revision"), Batch.GetVisualRevision(), Serial.GetVisualRevision());
            TestEqual(TEXT("Reply availability"), Batch.GetMaterialAvailabilityRevision(), Serial.GetMaterialAvailabilityRevision());
            TestEqual(TEXT("Reply retains visual indices"), Batch.FindVisualIndex(Dry), Serial.FindVisualIndex(Dry));
        };
        Compare({{Dry, DryMaterial}, {Wet, WetMaterial}}, {{Plains, Colors}});
        Compare({{Dry, DryMaterial}, {Wet, WetMaterial}}, {{Plains, Colors}});
        Compare({{Dry, {}}, {Wet, {}}}, {{Plains, {}}});
        Compare({{Wet, WetMaterial}, {Dry, DryMaterial}}, {{Plains, Colors}});
    }
    uint64 Stamp = 0;
    {
        const auto Registry = FDynamicMaterialRegistry::Open(Directory);
        Registry->BeginScene();
        Registry->ApplyBiome(Plains, Colors);
        Registry->ApplyBlock(Dry, DryMaterial);
        Registry->ApplyBlock(Wet, WetMaterial);
        Registry->SetTextureKeys({Dry, Wet}, {{Dry, FLinearColor::Red}, {Wet, FLinearColor::Green}});
        CheckWaterlogging(Registry);
        Stamp = Registry->GetSceneStamp();
        FDynamicMaterialRegistry::SetActive(Registry);
        TestTrue(TEXT("First pyramid read bakes Anvil columns"), Bake().McaDecompressions > 0);
        if (!TestTrue(TEXT("Persist fingerprint inputs"), Registry->SaveToFile(Directory / TEXT("dynamic-materials.bin")))) return false;
        FDynamicMaterialRegistry::SetActive(nullptr);
    }
    const auto Registry = FDynamicMaterialRegistry::Open(Directory);
    TestEqual(TEXT("Second Open restores the same fingerprint"), Registry->GetSceneStamp(), Stamp);
    Registry->BeginScene();
    Registry->ApplyBiome(Plains, Colors);
    TestEqual(TEXT("Identical scene and biome push keep the fingerprint"), Registry->GetSceneStamp(), Stamp);
    FDynamicMaterialRegistry::SetActive(Registry);
    TestEqual(TEXT("Identical materials reuse the disk pyramid"), Bake().McaDecompressions, 0);
    DryMaterial.LinearRGBA = FLinearColor::Blue;
    Registry->ApplyBlock(Dry, DryMaterial);
    const uint64 BlockStamp = Registry->GetSceneStamp();
    TestTrue(TEXT("Changed block invalidates the cache"), BlockStamp != Stamp && Bake().McaDecompressions > 0);
    Registry->ApplyBiome(Plains, {FBiomeColors{FLinearColor::Red, Colors.Foliage, Colors.Water}});
    TestTrue(TEXT("A biome palette change revalidates even formerly static-colored columns"),
        Registry->GetSceneStamp() != BlockStamp && Bake().McaDecompressions > 0);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeClipmapEndKeyLightingTest, "MinecraftUEViewer.Clipmap.EndKeyLighting",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FBridgeClipmapEndKeyLightingTest::RunTest(const FString& Parameters)
{
    auto* Light = NewObject<UDirectionalLightComponent>();
    Light->SetMobility(EComponentMobility::Movable);
    Light->SetRelativeRotation(FRotator(0.0, 90.0, 0.0));
    Light->SetAtmosphereSunLight(false);
    constexpr float Illuminance = 41.25f;
    const FColor EncodedTint(220, 137, 65);
    Light->SetIntensity(Illuminance);
    Light->SetLightFColor(EncodedTint);

    const auto Key = FBridgeEndShellLod::ReadKeyLighting(*Light);
    const FLinearColor& Packed = Key.DirectionAndIlluminance;
    TestTrue(TEXT("Material direction points toward the key"), FVector(Packed.R, Packed.G, Packed.B).Equals(FVector(0, -1, 0), 1.0e-5));
    TestEqual(TEXT("The key preserves directional illuminance in lux"), Packed.A, Illuminance);
    TestTrue(TEXT("The key uses linear color"), Key.Color.Equals(FLinearColor::FromSRGBColor(EncodedTint), 1.0e-5f));
    return !HasAnyErrors();
}
#endif
