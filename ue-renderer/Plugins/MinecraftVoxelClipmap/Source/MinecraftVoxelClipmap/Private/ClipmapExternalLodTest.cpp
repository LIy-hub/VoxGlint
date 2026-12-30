#include "ClipmapExternalLodData.h"
#include "ClipmapWordRef.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "AnvilDynamicMaterials.h"
#include "ClipmapExternalLodCoverageRuntime.h"
#include "ClipmapExternalLodRenderer.h"
#include "DynamicRHI.h"
#include "Engine/World.h"
#include "HAL/PlatformMemory.h"
#include "MaterialDomain.h"
#include "Materials/Material.h"
#include "Misc/AutomationTest.h"
#include "SceneInterface.h"
#include "VoxelClipmapActor.h"
#include <atomic>

namespace MinecraftVoxelClipmap
{
namespace
{
template <typename T> void Write(TArray<uint8>& Bytes, T Value)
{
    const auto* Raw = reinterpret_cast<const uint8*>(&Value);
    Bytes.Append(Raw, sizeof(T));
}

TArray<uint8> Header(EExternalLodRecord Kind, EExternalLodSource Source, uint8 Detail, uint32 Epoch,
    uint64 Revision, FIntVector Origin, uint16 Width, uint16 Height, uint16 Count = 0, uint32 Aux = 0)
{
    TArray<uint8> Out;
    Write(Out, uint32(0));
    Write(Out, uint8(Kind));
    Write(Out, uint8(Source));
    Write(Out, Detail);
    Write(Out, uint8(0));
    Write(Out, uint32(15));
    Write(Out, Epoch);
    Write(Out, Revision);
    Write(Out, Origin.X);
    Write(Out, Origin.Y);
    Write(Out, Origin.Z);
    Write(Out, Width);
    Write(Out, Width);
    Write(Out, Height);
    Write(Out, Count);
    Write(Out, Aux);
    check(Out.Num() == ExternalLodRecordHeaderBytes);
    return Out;
}

void SetUsed(TArray<uint8>& Bytes)
{
    const uint32 Used = Bytes.Num();
    FMemory::Memcpy(Bytes.GetData(), &Used, sizeof(Used));
}

FExternalLodConfig TestConfig(EExternalLodSource Source)
{
    return {{TEXT("minecraft:overworld"), 15, -64, 384}, 3, Source, 256};
}

FExternalLodPage VoxyPage(FIntVector Origin, uint8 Lod)
{
    FExternalLodPage Page;
    Page.Key = {Origin, Lod};
    Page.Width = Page.Depth = 32;
    Page.Height = 32 << Lod;
    Page.Columns.Init({0, ExternalLodMissingColumn}, 32 * 32);
    return Page;
}

void AddColumn(FExternalLodPage& Page, int32 Index, std::initializer_list<FExternalLodSpan> Spans)
{
    Page.Columns[Index] = {Page.Spans.Num(), uint16(Spans.size())};
    for (const auto& Span : Spans) Page.Spans.Add(Span);
    ++Page.Covered;
}

template <typename Visitor>
void VisitNativeQuads(const FExternalLodMesh& Mesh, Visitor&& Visit)
{
    for (const auto& Piece : Mesh.Pieces)
        for (const auto& Brick : Piece.Bricks)
            for (int32 Face = 0; Face < Brick.QuadCount; ++Face)
            {
                FPackedClipmapQuad Wide[ExternalLodQuadStride];
                Visit(ReadExternalLodQuad(Piece, Brick, Face, Wide));
            }
}

#if PLATFORM_WINDOWS
class FExternalLeaseCheck final : public IAutomationLatentCommand
{
public:
    FExternalLeaseCheck(FAutomationTestBase& InTest, FGuid Id, FPlatformMemory::FSharedMemoryRegion* InRegion)
        : Test(InTest), Region(InRegion), Reader(MakeShared<FExternalLodStream, ESPMode::ThreadSafe>(Id, Nonce)),
          Started(FPlatformTime::Seconds())
    {
        auto* Bytes = static_cast<uint8*>(Region->GetAddress());
        FMemory::Memzero(Bytes, ExternalLodHeaderBytes);
        uint32 Fields[] = {ExternalLodShmMagic, ExternalLodShmVersion, uint32(Nonce & MAX_uint32), uint32(Nonce >> 32),
            ExternalLodHeaderBytes, ExternalLodSlotBytes, ExternalLodSlotCount, 0};
        FMemory::Memcpy(Bytes, Fields, sizeof(Fields));
        auto Begin = Header(EExternalLodRecord::Configure, EExternalLodSource::Voxy, 0, 3, 0, FIntVector(0, -64, 0), 0, 384, 0, 256);
        Write(Begin, uint16(19));
        Write(Begin, uint16(0));
        const ANSICHAR Dimension[] = "minecraft:overworld";
        Begin.Append(reinterpret_cast<const uint8*>(Dimension), UE_ARRAY_COUNT(Dimension) - 1);
        SetUsed(Begin);
        FMemory::Memcpy(Bytes + ExternalLodHeaderBytes, Begin.GetData(), Begin.Num());
        for (uint32 Index = 1; Index < ExternalLodSlotCount; ++Index)
        {
            const bool bUpsert = Index >= 2 && Index <= 4;
            auto Record = Header(bUpsert ? EExternalLodRecord::Upsert : EExternalLodRecord::Remove,
                EExternalLodSource::Voxy, 0, Index == 1 ? 2 : 3, Index, FIntVector(bUpsert ? 0 : 32, -64, 0), 32, 32);
            if (bUpsert)
            {
                const int32 EmptyColumns = Index == 4 ? 2 : 1;
                for (int32 Column = 0; Column < 32 * 32; ++Column)
                    Write(Record, Column < EmptyColumns ? uint16(0) : ExternalLodMissingColumn);
            }
            SetUsed(Record);
            FMemory::Memcpy(Bytes + ExternalLodHeaderBytes + Index * ExternalLodSlotBytes, Record.GetData(), Record.Num());
        }
        Word(64).store(ExternalLodSlotCount, std::memory_order_release);
    }

    ~FExternalLeaseCheck() override
    {
        Reader->Stop();
        FPlatformMemory::UnmapNamedSharedMemoryRegion(Region);
    }

    bool Update() override
    {
        if (FPlatformTime::Seconds() - Started > 10.0)
        {
            Test.AddError(TEXT("External LOD lease read did not finish before its deadline."));
            return true;
        }
        auto World = TestConfig(EExternalLodSource::Voxy).World;
        World.Serial -= !bWorldSeen;
        Reader->Pump(World, FVector::ZeroVector, FQuat::Identity, nullptr);
        const auto Status = Reader->GetStatus();
        if (!bWorldSeen)
        {
            if (Status.QueueDepth != ExternalLodSlotCount) return false;
            Test.TestEqual(TEXT("SHM cannot consume a world ahead of the TCP World barrier"), Word(128).load(), uint64(0));
            Test.TestTrue(TEXT("Saturation appears in backpressure telemetry"), Status.FullQueuePolls > 0);
            bWorldSeen = true;
            return false;
        }
        if (Status.ConsumedRecords != ExternalLodSlotCount) return false;
        const uint64 Viewer = Word(136).load(std::memory_order_acquire);
        if (PressureStep == 1)
        {
            if (!(Viewer & ExternalLodMemoryPressure))
            {
                Reader->ReportArenaPressure(Reader->GetConfig(), true);
                return false;
            }
            Test.TestEqual(TEXT("Arena pressure tags the candidate without claiming a drawable layout"),
                Viewer, (uint64(3) << 32) | ExternalLodMemoryPressure | ExternalLodMapped);
            PressureStep = 2;
        }
        if (PressureStep == 2)
        {
            auto Stale = Reader->GetConfig();
            --Stale.Epoch;
            Reader->ReportArenaPressure(Stale, true);
            if (Viewer & ExternalLodMemoryPressure) return false;
            Test.TestEqual(TEXT("Stale arena pressure cannot pin the new epoch"), Viewer, ExternalLodMapped);
            return true;
        }
        Test.TestEqual(TEXT("Both valid and stale records release their ring slots"), Word(128).load(), uint64(ExternalLodSlotCount));
        Test.TestEqual(TEXT("Earlier epoch must not mutate the current store"), Status.StaleRecords, int64(1));
        Test.TestEqual(TEXT("No valid full record was rejected"), Status.RejectedRecords, int64(0));
        Test.TestEqual(TEXT("An identical native republish only advances the revision"), Status.DuplicatePages, int64(1));
        Test.TestEqual(TEXT("A changed column invalidates the page"), Status.CoveredSamples, int64(2));
        Test.TestEqual(TEXT("Mapping gets its epoch from Configure"), Reader->GetConfig().Epoch, 3u);
        Test.TestEqual(TEXT("SHM status publishes mapped before any GPU handoff"), Word(136).load(), ExternalLodMapped);
        Reader->ReportArenaPressure(Reader->GetConfig(), true);
        PressureStep = 1;
        return false;
    }

private:
    FClipmapWordRef Word(int32 Offset)
    {
        return FClipmapWordRef(*reinterpret_cast<uint64*>(static_cast<uint8*>(Region->GetAddress()) + Offset));
    }

    static constexpr uint64 Nonce = 0x7e852cec57aa98d4ull;
    FAutomationTestBase& Test;
    FPlatformMemory::FSharedMemoryRegion* const Region;
    TSharedRef<FExternalLodStream, ESPMode::ThreadSafe> Reader;
    double Started;
    int32 PressureStep = 0;
    bool bWorldSeen = false;
};


class FExternalAdmissionCheck final : public IAutomationLatentCommand
{
public:
    FExternalAdmissionCheck(FAutomationTestBase& InTest, const FGuid& Id, FPlatformMemory::FSharedMemoryRegion* InRegion)
        : Test(InTest), Region(InRegion), Reader(MakeShared<FExternalLodStream, ESPMode::ThreadSafe>(Id, Nonce)),
          Registry(MakeShared<MinecraftAnvil::FDynamicMaterialRegistry, ESPMode::ThreadSafe>())
    {
        const uint32 Fields[] = {ExternalLodShmMagic, ExternalLodShmVersion, uint32(Nonce & MAX_uint32), uint32(Nonce >> 32),
            ExternalLodHeaderBytes, ExternalLodSlotBytes, ExternalLodSlotCount, 0};
        FMemory::Memzero(Region->GetAddress(), ExternalLodHeaderBytes);
        FMemory::Memcpy(Region->GetAddress(), Fields, sizeof(Fields));
        Registry->BeginScene();
        Registry->ApplyBlock(TEXT("minecraft:stone"), MinecraftAnvil::FBlockMaterial{});
        FExternalLodDictionary Dictionary;
        Dictionary.Blocks.Add(1, TEXT("minecraft:stone"));
        FExternalLodPage Sample;
        Sample.Key = FineKey(0);
        Sample.Width = Sample.Depth = 8;
        Sample.Height = 384;
        Sample.Columns.Init({0, ExternalLodMissingColumn}, 64);
        AddColumn(Sample, 0, {{2, 3, 1, 0, 15, 1, 0}});
        const FExternalLodPage* Pages[] = {&Sample};
        const auto Mesh = BuildExternalLodPage(TestConfig(Source), Sample, MakeArrayView(Pages), Dictionary, &Registry.Get());
        const int64 OnePage = sizeof(FExternalLodMesh) + Mesh.GetAllocatedSize();
        Limit = OnePage * 2 + OnePage / 4;
        Reader->SetStagingLimitForTest(Limit);
        Configure(Source, 3);
        auto Keys = Header(EExternalLodRecord::Dictionary, Source, 0, 3, ++Revision, FIntVector::ZeroValue, 0, 0, 1);
        Write(Keys, 1u);
        Write(Keys, uint8(0));
        Write(Keys, uint8(0));
        Write(Keys, uint16(15));
        Keys.Append(reinterpret_cast<const uint8*>("minecraft:stone"), 15);
        Publish(MoveTemp(Keys));
        for (int32 Index = 0; Index < FineCount; ++Index) Page(FineKey(Index), true);
        while (Published < ExternalLodSlotCount) Remove({FIntVector(248, -64, 0), 0});
    }

    ~FExternalAdmissionCheck() override
    {
        Reader->Stop();
        FPlatformMemory::UnmapNamedSharedMemoryRegion(Region);
    }

    bool Update() override
    {
        const double Now = FPlatformTime::Seconds();
        if (Now - Started > 12.0)
        {
            const auto S = Reader->GetStatus();
            Test.AddError(FString::Printf(TEXT("Bounded admission timed out at phase %d (revision %llu, ready %d, blocked %d, dirty %d)."),
                Step, S.Revision, S.QueuedPageChanges, S.BlockedPageChanges, S.PendingPages));
            return true;
        }
        const FIntPoint MaterialColumn(0, 0);
        const auto Invalidated = MakeArrayView(&MaterialColumn, bQueueMaterialRepair ? 1 : 0);
        Reader->Pump(TestConfig(Source).World, FVector::ZeroVector, FQuat::Identity, Registry, Invalidated);
        bQueueMaterialRepair = false;
        const auto Status = Reader->GetStatus();
        if (auto Batch = Reader->TakeReady())
        {
            Test.TestTrue(TEXT("Every worker publication fits the fixed mesh budget"), Batch->ReservedMeshBytes <= Limit);
            for (const auto& Mesh : Batch->Meshes)
                Test.TestFalse(TEXT("An over-budget coarse change cannot enter a partial publication"), Mesh.Key == Coarse);
            using EOutcome = FExternalLodBatchFeedback::EState;
            if (Step == 3 || Step == 4) Batch->Resolve(EOutcome::BootstrapCpuCapacity);
            else if (Step == 7) Batch->Resolve(EOutcome::ArenaCapacity, ClipmapArenaPageBytes, 0, 5, {ClipmapArenaPageBytes, 2});
            else if (Step == 10) Held = MoveTemp(Batch);
            else
            {
                for (const auto& Mesh : Batch->Meshes)
                {
                    if (Mesh.SolidFaces > 0) Accepted.Add(Mesh.Key);
                    if (Step == 6 && Mesh.Key == FineKey(0)) bMaterialRepairResumed = true;
                }
                Batch->Resolve(EOutcome::Accepted);
            }
        }

        if (Step == 0 && Accepted.Num() == FineCount && !Status.PendingPages && !Status.QueuedPageChanges)
        {
            Test.TestTrue(TEXT("A saturated ring made forward progress by rolling back and splitting complete changes"),
                Status.StagingRollbacks > 0 && Status.MeshBatches > 1);
            Test.TestEqual(TEXT("Withheld admission drained all initial leases"), Word(128).load(), Published);
            Test.TestEqual(TEXT("All initial fine pages survived bounded retries"), Status.Pages, FineCount);
            Page(Coarse, false);
            Page(Independent, true);
            ++Step;
        }
        else if (Step == 1 && Status.BlockedPageChanges == 1 && Accepted.Contains(Independent) && !Status.PendingPages)
        {
            Test.TestEqual(TEXT("The single coarse closure reports CPU transaction capacity"),
                Status.StagingStop, EExternalLodStagingStop::TransactionCpuCapacity);
            Test.TestTrue(TEXT("The failing output exceeded its recorded budget"),
                Status.StagingRequiredBytes > Limit && Status.StagingAvailableBytes == Limit);
            Test.TestTrue(TEXT("The measurement records the entire dependency closure"),
                Status.StagingDependencyPages >= FineCount + 1);
            Test.TestEqual(TEXT("The coarse update rolled back and unrelated geometry advanced"), Status.Pages, FineCount + 1);
            IdleStarted = Now;
            MeshesAtIdle = Status.MeshPagesBuilt;
            ++Step;
        }
        else if (Step == 2 && Now - IdleStarted >= 0.35)
        {
            Test.TestEqual(TEXT("There is no periodic rebuild of an unchanged oversized closure"), Status.MeshPagesBuilt, MeshesAtIdle);
            Page(BootstrapRetry, true);
            ++Step;
        }
        else if (Step == 3 && Status.BlockedPageChanges == 2 && !Status.PendingPages)
        {
            bQueueMaterialRepair = true;
            ++Step;
        }
        else if (Step == 4 && Status.BlockedPageChanges == 3 && !Status.PendingPages)
        {
            Test.TestEqual(TEXT("Hidden bootstrap capacity blocks the page without changing the accepted store"), Status.Pages, FineCount + 1);
            Reader->PublishCommit(15, 3, EExternalLodSource::Voxy);
            IdleStarted = Now;
            MeshesAtIdle = Status.MeshPagesBuilt;
            ++Step;
        }
        else if (Step == 5 && Now - IdleStarted >= 0.08)
        {
            Test.TestEqual(TEXT("A drawable receipt from another source cannot unblock the candidate"), Status.MeshPagesBuilt, MeshesAtIdle);
            Reader->PublishCommit(15, 3, Source);
            ++Step;
        }
        else if (Step == 6 && Status.BlockedPageChanges == 1 && Accepted.Contains(BootstrapRetry) && !Status.PendingPages)
        {
            Test.TestTrue(TEXT("A matching drawable receipt requeues the material repair too"), bMaterialRepairResumed);
            Test.TestEqual(TEXT("The same blocked source page succeeds after bootstrap without retransmission"), Status.Pages, FineCount + 2);
            Test.TestEqual(TEXT("Resumption did not consume another source record"), Word(128).load(), Published);
            Page(ArenaRetry, true);
            ++Step;
        }
        else if (Step == 7 && Status.BlockedPageChanges == 2 && !Status.PendingPages)
        {
            Reader->ReportArenaSpaceFreed(15, 3, Source, 5, {2 * ClipmapArenaPageBytes, 3});
            IdleStarted = Now;
            MeshesAtIdle = Status.MeshPagesBuilt;
            ++Step;
        }
        else if (Step == 8 && Now - IdleStarted >= 0.08)
        {
            Test.TestEqual(TEXT("Arena failure is not retried on an already observed release"), Status.MeshPagesBuilt, MeshesAtIdle);
            Reader->ReportArenaSpaceFreed(15, 3, Source, 6, {2 * ClipmapArenaPageBytes, 1});
            IdleStarted = Now;
            ++Step;
        }
        else if (Step == 9 && ArenaReleaseCheck < 3 && Now - IdleStarted >= 0.08)
        {
            const TCHAR* Blocked[] = {TEXT("Enough geometry cannot make up for a short brick range"),
                TEXT("Enough bricks cannot make up for a short geometry range"),
                TEXT("Fitting ranges from an earlier epoch do not wake this change")};
            const FExternalLodArenaSpace Available[] = {{ClipmapArenaPageBytes - ClipmapExternalArenaGeometryAlignment, 3},
                {ClipmapArenaPageBytes, 2}, {ClipmapArenaPageBytes, 2}};
            Test.TestEqual(Blocked[ArenaReleaseCheck], Status.MeshPagesBuilt, MeshesAtIdle);
            Reader->ReportArenaSpaceFreed(15, ArenaReleaseCheck == 1 ? 2 : 3, Source,
                7 + ArenaReleaseCheck, Available[ArenaReleaseCheck]);
            ++ArenaReleaseCheck;
            IdleStarted = Now;
        }
        else if (Step == 9 && ArenaReleaseCheck == 3 && Accepted.Contains(ArenaRetry) && !Status.PendingPages)
        {
            Test.TestEqual(TEXT("New arena space resumes the same page without a wire republish"), Status.Pages, FineCount + 3);
            Test.TestEqual(TEXT("Arena recovery leaves only the genuinely oversized closure blocked"), Status.BlockedPageChanges, 1);
            Test.TestEqual(TEXT("Arena recovery released no additional wire slot"), Word(128).load(), Published);
            Remove(Independent);
            ++Step;
        }
        else if (Step == 10 && Held)
        {
            // Keep the previous transaction unresolved. A Configure at the last
            // slot must cancel it without waiting for its upload feedback.
            for (uint32 Index = 1; Index < ExternalLodSlotCount; ++Index) Remove({FIntVector(248, -64, 0), 0});
            Configure(EExternalLodSource::Builtin, 4);
            ++Step;
        }
        else if (Step == 11 && Reader->GetConfig().Epoch == 4 && Word(128).load() == Published)
        {
            Test.TestEqual(TEXT("A valid Configure behind a full ring releases the obsolete epoch leases"),
                Reader->GetConfig().Source, EExternalLodSource::Builtin);
            Test.TestEqual(TEXT("Blocked mutations are invalidated with the old epoch"), Status.BlockedPageChanges, 0);
            Test.TestEqual(TEXT("Pending GPU feedback did not hold the old native page store"), Status.Pages, 0);
            Test.TestEqual(TEXT("Configure resets the raw page peak for the new epoch"), Status.PeakRawPageBytes, int64(0));
            return true;
        }
        return false;
    }

private:
    static FExternalLodKey FineKey(int32 Index)
    {
        return {FIntVector((Index % 4) * 16, -64, (Index / 4) * 16), 0};
    }

    FClipmapWordRef Word(int32 Offset)
    {
        return FClipmapWordRef(*reinterpret_cast<uint64*>(static_cast<uint8*>(Region->GetAddress()) + Offset));
    }

    void Publish(TArray<uint8>&& Record)
    {
        check(Published - Word(128).load(std::memory_order_acquire) < ExternalLodSlotCount);
        SetUsed(Record);
        auto* Bytes = static_cast<uint8*>(Region->GetAddress());
        const uint64 Slot = Published & (ExternalLodSlotCount - 1);
        FMemory::Memcpy(Bytes + ExternalLodHeaderBytes + Slot * ExternalLodSlotBytes, Record.GetData(), Record.Num());
        Word(64).store(++Published, std::memory_order_release);
    }

    void Configure(EExternalLodSource NewSource, uint32 Epoch)
    {
        auto Begin = Header(EExternalLodRecord::Configure, NewSource, 0, Epoch, 0, FIntVector(0, -64, 0), 0, 384,
            0, NewSource == EExternalLodSource::Builtin ? 0 : 256);
        Write(Begin, uint16(19));
        Write(Begin, uint16(0));
        Begin.Append(reinterpret_cast<const uint8*>("minecraft:overworld"), 19);
        Publish(MoveTemp(Begin));
    }

    void Page(const FExternalLodKey& Key, bool bSolid)
    {
        auto Record = Header(EExternalLodRecord::Upsert, Source, Key.Detail, 3, ++Revision, Key.Origin, 8, 384);
        Write(Record, uint16(bSolid ? 1 : 0));
        if (bSolid) Write(Record, FExternalLodSpan{2, 3, 1, 0, 15, 1, 0});
        for (int32 Index = 1; Index < 64; ++Index) Write(Record, bSolid ? ExternalLodMissingColumn : uint16(0));
        Publish(MoveTemp(Record));
    }

    void Remove(const FExternalLodKey& Key)
    {
        Publish(Header(EExternalLodRecord::Remove, Source, Key.Detail, 3, ++Revision, Key.Origin, 8, 384));
    }

    static constexpr EExternalLodSource Source = EExternalLodSource::DistantHorizons;
    static constexpr uint64 Nonce = 0x45b6e8a44681c0e7ull;
    static constexpr int32 FineCount = 12;
    const FExternalLodKey Coarse{FIntVector(0, -64, 0), 3}, Independent{FIntVector(128, -64, 0), 0};
    const FExternalLodKey BootstrapRetry{FIntVector(160, -64, 0), 0}, ArenaRetry{FIntVector(192, -64, 0), 0};
    FAutomationTestBase& Test;
    FPlatformMemory::FSharedMemoryRegion* const Region;
    TSharedRef<FExternalLodStream, ESPMode::ThreadSafe> Reader;
    TSharedRef<MinecraftAnvil::FDynamicMaterialRegistry, ESPMode::ThreadSafe> Registry;
    TSharedPtr<FExternalLodRenderBatch, ESPMode::ThreadSafe> Held;
    TSet<FExternalLodKey> Accepted;
    const double Started = FPlatformTime::Seconds();
    double IdleStarted = 0.0;
    uint64 Published = 0, Revision = 0;
    int64 Limit = 0, MeshesAtIdle = 0;
    int32 Step = 0;
    int32 ArenaReleaseCheck = 0;
    bool bQueueMaterialRepair = false, bMaterialRepairResumed = false;
};

class FExternalRollbackBackpressureCheck final : public IAutomationLatentCommand
{
public:
    FExternalRollbackBackpressureCheck(FAutomationTestBase& InTest, const FGuid& Id,
        FPlatformMemory::FSharedMemoryRegion* InRegion, EExternalLodSource InSource, bool bInIndexed)
        : Test(InTest), Region(InRegion), Reader(MakeShared<FExternalLodStream, ESPMode::ThreadSafe>(Id, Nonce)),
          Source(InSource), bIndexed(bInIndexed), World(TestConfig(Source).World)
    {
        const uint32 Fields[] = {ExternalLodShmMagic, ExternalLodShmVersion, uint32(Nonce & MAX_uint32), uint32(Nonce >> 32),
            ExternalLodHeaderBytes, ExternalLodSlotBytes, ExternalLodSlotCount, 0};
        FMemory::Memzero(Region->GetAddress(), ExternalLodHeaderBytes);
        FMemory::Memcpy(Region->GetAddress(), Fields, sizeof(Fields));
        auto Sample = PageRecord(EExternalLodRecord::Upsert, Key(-2), 1);
        SetUsed(Sample);
        FExternalLodDecoded Decoded;
        const bool bDecoded = DecodeExternalLodRecord(Sample, TestConfig(Source), {}, Decoded);
        Test.TestTrue(TEXT("Decoded the raw page budget fixture"), bDecoded);
        if (Source == EExternalLodSource::DistantHorizons) Decoded.Page.CompactDistantHorizons();
        else Decoded.Page.CompactVoxy();
        if (bIndexed)
            Test.TestTrue(TEXT("Lossless rollback exercises two-byte Voxy references"),
                !Decoded.Page.PackedColumns.IsEmpty() && Decoded.Page.PackedColumns[VoxyColumnPacking::StrideOffset] == 2);
        PageStorageLimit = (UpsertCount + 2) * Decoded.Page.GetBytes();
        Reader->SetPageStorageLimitForTest(PageStorageLimit);
        Configure();
        PublishPage(EExternalLodRecord::Upsert, Key(-2));
        PublishPage(EExternalLodRecord::Upsert, Key(-1));
    }

    ~FExternalRollbackBackpressureCheck() override
    {
        Reader->Stop();
        FPlatformMemory::UnmapNamedSharedMemoryRegion(Region);
    }

    bool Update() override
    {
        const double Now = FPlatformTime::Seconds();
        if (!Started) Started = Now;
        Reader->Pump(World, FVector::ZeroVector, FQuat::Identity, nullptr);
        const auto Status = Reader->GetStatus();
        if (Status.RejectedRecords || Status.bStreamError || Now - Started > 45.0)
        {
            Test.AddError(FString::Printf(TEXT("%s rollback pressure failed at phase %d (pages %d, blocked %d, revision %llu, "
                "rejected %lld, consumed/published %llu/%llu)."), ExternalLodSourceName(Source), int32(Step), Status.Pages,
                Status.BlockedPageChanges, Status.Revision, Status.RejectedRecords, Consumed(), Published));
            return true;
        }
        Test.TestTrue(TEXT("Resident and queued raw page bytes stay inside the fixture budget"),
            Status.PageBytes + Status.QueuedPageBytes <= PageStorageLimit);
        if (auto Batch = Reader->TakeReady())
        {
            using EOutcome = FExternalLodBatchFeedback::EState;
            if (Step == EStep::Accumulate || Step == EStep::BlockRemove || Step == EStep::BlockOldWorld)
                Batch->Resolve(EOutcome::ArenaCapacity, ClipmapArenaPageBytes, 0, ArenaReleaseSequence, {ClipmapArenaPageBytes, 2});
            else
            {
                if (Step == EStep::RelieveRawPressure)
                {
                    Test.TestEqual(TEXT("An independent Remove can publish while the raw head still owns its lease"),
                        Consumed(), RawHead);
                    Test.TestTrue(TEXT("The independent Remove is the only change ahead of the raw head"),
                        Batch->Meshes.Num() == 1 && Batch->Meshes[0].Key == Key(-1)
                            && !Batch->Meshes[0].Coverage && Batch->Revision == Revision);
                }
                for (const auto& Mesh : Batch->Meshes)
                {
                    if (Mesh.Coverage) Live.Add(Mesh.Key);
                    else Live.Remove(Mesh.Key);
                }
                Test.TestTrue(TEXT("Accepted batches keep a monotone revision within the epoch"), Batch->Revision >= AcceptedRevision);
                AcceptedRevision = Batch->Revision;
                Batch->Resolve(EOutcome::Accepted);
            }
        }

        const bool bDrained = !Status.PendingPages && !Status.QueuedPageChanges && Consumed() == Published;
        switch (Step)
        {
        case EStep::Seed:
            if (bDrained && Live.Num() == 2)
            {
                const uint64 Feedback = Source == EExternalLodSource::Voxy
                    ? (uint64(Epoch) << 32) | uint32(PageStorageLimit - Status.RawPageBytes) : 0;
                Test.TestEqual(TEXT("Voxy feedback charges admitted pages, DH leaves the extension clear"),
                    Word(144).load(std::memory_order_acquire), Feedback);
                Reader->PublishCommit(World.Serial, Epoch, Source);
                Step = EStep::Accumulate;
            }
            break;
        case EStep::Accumulate:
            while (Sent < UpsertCount && Published - Consumed() < ExternalLodSlotCount)
                PublishPage(EExternalLodRecord::Upsert, Key(Sent++));
            if (bDrained && Status.BlockedPageChanges == UpsertCount)
            {
                PublishPage(EExternalLodRecord::Remove, Key(-2));
                Step = EStep::BlockRemove;
            }
            break;
        case EStep::BlockRemove:
            if (bDrained && Status.BlockedPageChanges == UpsertCount + 1)
            {
                Test.TestEqual(TEXT("All rolled-back upserts fit the byte budget"), Status.PageBytes + Status.QueuedPageBytes, PageStorageLimit);
                Test.TestEqual(TEXT("The raw budget reports the fixture override"), Status.RawPageBudgetBytes, PageStorageLimit);
                Test.TestEqual(TEXT("Raw page bytes include arena-blocked changes"), Status.RawPageBytes, PageStorageLimit);
                Test.TestEqual(TEXT("Zero raw capacity retains its Voxy generation"),
                    Word(144).load(std::memory_order_acquire), Source == EExternalLodSource::Voxy ? uint64(Epoch) << 32 : uint64(0));
                Test.TestEqual(TEXT("The raw high-water mark includes newly queued pages"), Status.PeakRawPageBytes, PageStorageLimit);
                Test.TestEqual(TEXT("The detail ledger counts the two pages still in the store"), Status.PageStoreByDetail[0].Pages, 2);
                Test.TestEqual(TEXT("The detail ledger excludes queued bytes from its page store total"),
                    Status.PageStoreByDetail[0].Bytes, Status.PageBytes);
                Test.TestEqual(TEXT("A spilled Remove still preserves the old publication while it is blocked"), Live.Num(), 2);
                RawHead = Published;
                PublishPage(EExternalLodRecord::Upsert, Key(UpsertCount));
                PublishPage(EExternalLodRecord::Remove, Key(UpsertCount));
                FillRing(ExternalLodSlotCount - 1);
                Step = EStep::WaitRawPressure;
            }
            break;
        case EStep::WaitRawPressure:
            if (Status.StagingStop == EExternalLodStagingStop::RawPageCapacity && Status.QueueDepth == ExternalLodSlotCount - 1)
            {
                Test.TestEqual(TEXT("An over-budget Upsert has not been acknowledged"), Consumed(), RawHead);
                if (!WaitStarted)
                {
                    WaitStarted = Now;
                    CapacityFailuresAtWait = Status.StagingCapacityFailures;
                }
                else if (Now - WaitStarted >= 0.08)
                {
                    Test.TestTrue(TEXT("The raw head applies upstream backpressure"), Status.bMemoryPressure);
                    Test.TestEqual(TEXT("Raw memory pressure keeps the committed owner and epoch"), Word(136).load(),
                        (uint64(Epoch) << 32) | ExternalLodMapped | (uint64(1) << uint8(Source)) | ExternalLodMemoryPressure);
                    Test.TestEqual(TEXT("An unchanged raw head does not retry decoding every poll"),
                        Status.StagingCapacityFailures, CapacityFailuresAtWait);
                    PublishPage(EExternalLodRecord::Remove, Key(-1));
                    Step = EStep::RelieveRawPressure;
                }
            }
            break;
        case EStep::RelieveRawPressure:
            if (bDrained && !Live.Contains(Key(-1)))
            {
                Test.TestFalse(TEXT("Processing a later Remove did not resurrect an earlier same-key Upsert"), Live.Contains(Key(UpsertCount)));
                PublishPage(EExternalLodRecord::Upsert, Key(UpsertCount));
                Reader->ReportArenaSpaceFreed(World.Serial, Epoch, Source, ++ArenaReleaseSequence, {2 * ClipmapArenaPageBytes, 2});
                Step = EStep::RecoverArena;
            }
            break;
        case EStep::RecoverArena:
            if (bDrained && !Status.BlockedPageChanges && Live.Num() == UpsertCount + 1)
            {
                Test.TestFalse(TEXT("The Remove blocked after more than 128 changes survives its retry"), Live.Contains(Key(-2)));
                for (int32 Index = 0; Index <= UpsertCount; ++Index)
                    Test.TestTrue(TEXT("Each source Upsert is eventually published"), Live.Contains(Key(Index)));
                PublishPage(EExternalLodRecord::Upsert, Key(UpsertCount + 1));
                Step = EStep::BlockOldWorld;
            }
            break;
        case EStep::BlockOldWorld:
            if (bDrained && Status.BlockedPageChanges == 1)
            {
                PublishPage(EExternalLodRecord::Upsert, Key(UpsertCount + 2));
                FillRing(ExternalLodSlotCount);
                Step = EStep::ResetWorld;
            }
            break;
        case EStep::ResetWorld:
            if (Status.StagingStop == EExternalLodStagingStop::RawPageCapacity && Status.QueueDepth == ExternalLodSlotCount)
            {
                ++World.Serial;
                ++Epoch;
                Revision = AcceptedRevision = 0;
                Live.Reset();
                Step = EStep::DrainOldWorld;
            }
            break;
        case EStep::DrainOldWorld:
            if (Status.WorldSerial == World.Serial && bDrained)
            {
                Test.TestEqual(TEXT("World switch releases a full ring of stale records"), Status.StaleRecords, int64(ExternalLodSlotCount));
                Test.TestEqual(TEXT("World switch clears blocked page payloads"), Status.BlockedPageChanges, 0);
                Test.TestEqual(TEXT("World switch clears retained native page bytes"), Status.PageBytes + Status.QueuedPageBytes, int64(0));
                Test.TestEqual(TEXT("World switch clears the raw working set and high-water mark"),
                    Status.RawPageBytes + Status.PeakRawPageBytes, int64(0));
                Test.TestTrue(TEXT("World switch clears per-detail page accounting"), Status.PageStoreByDetail[0] == FExternalLodPageUsage{});
                Test.TestFalse(TEXT("World switch clears raw admission pressure"), Status.bMemoryPressure);
                Test.TestEqual(TEXT("World switch clears ownership and shared pressure"), Word(136).load(), ExternalLodMapped);
                Test.TestEqual(TEXT("World switch clears old raw capacity"), Word(144).load(), uint64(0));
                Configure();
                PublishPage(EExternalLodRecord::Upsert, Key(UpsertCount + 1));
                Step = EStep::NewWorld;
            }
            break;
        case EStep::NewWorld:
            if (bDrained && Live.Contains(Key(UpsertCount + 1)))
            {
                Test.TestEqual(TEXT("A key blocked in the old world can publish in the new world"), Status.Pages, 1);
                return true;
            }
            break;
        }
        return false;
    }

private:
    enum class EStep : uint8
    {
        Seed, Accumulate, BlockRemove, WaitRawPressure, RelieveRawPressure, RecoverArena, BlockOldWorld, ResetWorld, DrainOldWorld, NewWorld
    };

    int32 Edge() const { return Source == EExternalLodSource::Voxy ? 32 : 8; }
    FExternalLodKey Key(int32 Index) const { return {FIntVector(Edge() * 3 * Index, World.MinY, 0), 0}; }

    FClipmapWordRef Word(int32 Offset) const
    {
        return FClipmapWordRef(*reinterpret_cast<uint64*>(static_cast<uint8*>(Region->GetAddress()) + Offset));
    }

    uint64 Consumed() const { return Word(128).load(std::memory_order_acquire); }

    void Publish(TArray<uint8>&& Record)
    {
        check(Published - Consumed() < ExternalLodSlotCount);
        FMemory::Memcpy(Record.GetData() + 8, &World.Serial, sizeof(World.Serial));
        SetUsed(Record);
        auto* Bytes = static_cast<uint8*>(Region->GetAddress());
        const uint64 Slot = Published & (ExternalLodSlotCount - 1);
        FMemory::Memcpy(Bytes + ExternalLodHeaderBytes + Slot * ExternalLodSlotBytes, Record.GetData(), Record.Num());
        Word(64).store(++Published, std::memory_order_release);
    }

    void Configure()
    {
        auto Begin = Header(EExternalLodRecord::Configure, Source, 0, Epoch, 0, FIntVector(0, World.MinY, 0), 0, World.Height, 0, 256);
        Write(Begin, uint16(19));
        Write(Begin, uint16(0));
        Begin.Append(reinterpret_cast<const uint8*>("minecraft:overworld"), 19);
        Publish(MoveTemp(Begin));
    }

    TArray<uint8> PageRecord(EExternalLodRecord Kind, const FExternalLodKey& PageKey, uint64 WireRevision) const
    {
        auto Record = Header(Kind, Source, PageKey.Detail, Epoch, WireRevision, PageKey.Origin, Edge(),
            Source == EExternalLodSource::Voxy ? Edge() : World.Height);
        if (Kind == EExternalLodRecord::Upsert)
        {
            // Exercise nonempty palettes without introducing material dependencies.
            const int32 Known = bIndexed ? 8 : 1;
            const uint16 Samples = bIndexed ? 32 : 0;
            for (int32 Index = 0; Index < Known; ++Index)
            {
                Write(Record, Samples);
                for (uint16 Y = 0; Y < Samples; ++Y)
                    Write(Record, FExternalLodSpan{Y, uint16(Y + 1), 0, 0, uint8(Y & 15), 0, 0});
            }
            for (int32 Index = Known; Index < Edge() * Edge(); ++Index) Write(Record, ExternalLodMissingColumn);
        }
        return Record;
    }

    void PublishPage(EExternalLodRecord Kind, const FExternalLodKey& PageKey) { Publish(PageRecord(Kind, PageKey, ++Revision)); }

    void FillRing(uint32 Depth)
    {
        while (Published - Consumed() < Depth) PublishPage(EExternalLodRecord::Remove, Key(UpsertCount + 10));
    }

    static constexpr uint64 Nonce = 0x61898712fda25c03ull;
    static constexpr int32 UpsertCount = 132;
    FAutomationTestBase& Test;
    FPlatformMemory::FSharedMemoryRegion* const Region;
    TSharedRef<FExternalLodStream, ESPMode::ThreadSafe> Reader;
    const EExternalLodSource Source;
    const bool bIndexed;
    FExternalLodWorld World;
    TSet<FExternalLodKey> Live;
    EStep Step = EStep::Seed;
    uint32 Epoch = 3;
    int32 Sent = 0;
    uint64 Published = 0, Revision = 0, AcceptedRevision = 0, RawHead = 0, ArenaReleaseSequence = 0;
    int64 PageStorageLimit = 0, CapacityFailuresAtWait = 0;
    double Started = 0.0, WaitStarted = 0.0;
};


class FExternalVisibleAdmissionCheck final : public IAutomationLatentCommand
{
public:
    FExternalVisibleAdmissionCheck(FAutomationTestBase& InTest, const FGuid& Id,
        FPlatformMemory::FSharedMemoryRegion* InRegion, EExternalLodSource InSource, bool bInCommitted, bool bInRemoveBarrier)
        : Test(InTest), Region(InRegion), Reader(MakeShared<FExternalLodStream, ESPMode::ThreadSafe>(Id, Nonce)),
          Source(InSource), Visible{FIntVector(InSource == EExternalLodSource::Voxy ? 224 : 240, -64, 96), 0},
          bCommitted(bInCommitted), bRemoveBarrier(bInRemoveBarrier)
    {
        const uint32 Fields[] = {ExternalLodShmMagic, ExternalLodShmVersion, uint32(Nonce & MAX_uint32), uint32(Nonce >> 32),
            ExternalLodHeaderBytes, ExternalLodSlotBytes, ExternalLodSlotCount, 0};
        FMemory::Memzero(Region->GetAddress(), ExternalLodHeaderBytes);
        FMemory::Memcpy(Region->GetAddress(), Fields, sizeof(Fields));
        Registry->BeginScene();
        Registry->ApplyBlock(TEXT("minecraft:stone"), MinecraftAnvil::FBlockMaterial{});

        FExternalLodDictionary Dictionary;
        Dictionary.Blocks.Add(1, TEXT("minecraft:stone"));
        FExternalLodPage Sample;
        Sample.Key = Seed;
        Sample.Width = Sample.Depth = Edge();
        Sample.Height = Height();
        Sample.Columns.Init({0, ExternalLodMissingColumn}, Edge() * Edge());
        AddColumn(Sample, 0, {{2, 3, 1, 0, 15, 1, 0}});
        const FExternalLodPage* Neighbors[] = {&Sample};
        const auto Mesh = BuildExternalLodPage(TestConfig(Source), Sample, MakeArrayView(Neighbors), Dictionary, &Registry.Get());
        const int64 OnePage = sizeof(FExternalLodMesh) + Mesh.GetAllocatedSize();
        Reader->SetStagingLimitForTest(OnePage * 2 + OnePage / 4);

        auto Begin = Header(EExternalLodRecord::Configure, Source, 0, 3, 0, FIntVector(0, -64, 0), 0, 384, 0, 512);
        Write(Begin, uint16(19));
        Write(Begin, uint16(0));
        Begin.Append(reinterpret_cast<const uint8*>("minecraft:overworld"), 19);
        Publish(MoveTemp(Begin));
        auto Keys = Header(EExternalLodRecord::Dictionary, Source, 0, 3, ++Revision, FIntVector::ZeroValue, 0, 0, 1);
        Write(Keys, 1u);
        Write(Keys, uint8(0));
        Write(Keys, uint8(0));
        Write(Keys, uint16(15));
        Keys.Append(reinterpret_cast<const uint8*>("minecraft:stone"), 15);
        Publish(MoveTemp(Keys));
        Page(Seed);
    }

    ~FExternalVisibleAdmissionCheck() override
    {
        Reader->Stop();
        FPlatformMemory::UnmapNamedSharedMemoryRegion(Region);
    }

    bool Update() override
    {
        if (FPlatformTime::Seconds() - Started > 12.0)
        {
            Test.AddError(FString::Printf(TEXT("Visible admission did not drain %s (phase %d, accepted %d)."),
                ExternalLodSourceName(Source), Step, Accepted.Num()));
            return true;
        }
        const bool bPreferVisible = Source == EExternalLodSource::DistantHorizons && bCommitted && !bRemoveBarrier;
        // Once the SHM wave is decoded, turn around before the smaller transaction retries.
        const bool bTurned = bPreferVisible && Step >= 2 && Word(128).load() == Published;
        const FQuat View(FVector::UpVector, bTurned ? UE_HALF_PI : -UE_HALF_PI);
        Reader->Pump(TestConfig(Source).World, FVector(64.5, 93.62, -22.5), View, Registry);
        const auto Status = Reader->GetStatus();
        if (auto Batch = Reader->TakeReady())
        {
            using EOutcome = FExternalLodBatchFeedback::EState;
            if (Step == 0)
            {
                Test.TestTrue(TEXT("The seed page is established before the constrained batch"),
                    Batch->Meshes.Num() == 1 && Batch->Meshes[0].Key == Seed && Batch->Meshes[0].SolidFaces > 0);
                Batch->Resolve(EOutcome::Accepted);
                if (bCommitted) Reader->PublishCommit(15, 3, Source);
                ++Step;
                return false;
            }
            if (Step == 2)
            {
                const auto Has = [&Batch](const FExternalLodKey& Key)
                {
                    return Batch->Meshes.ContainsByPredicate([&Key](const FExternalLodMesh& Mesh) { return Mesh.Key == Key; });
                };
                Test.AddInfo(FString::Printf(TEXT("First accepted %s transaction committed=%d removeBarrier=%d oldest=%d second=%d visible=%d wireHigh=%llu"),
                    ExternalLodSourceName(Source), bCommitted, bRemoveBarrier, Has(Oldest), Has(Second), Has(Visible), Batch->Revision));
                Test.TestTrue(TEXT("The full batch rolls back before admitting exactly two independent pages"),
                    Status.StagingRollbacks > 0 && Batch->Meshes.Num() == 2);
                Test.TestTrue(TEXT("Every split transaction admits the oldest ready mutation first"), Has(Oldest));
                Test.TestEqual(TEXT("An eligible DH view page wins the second slot even after the camera turns during rollback"),
                    Has(Visible), bPreferVisible);
                Test.TestEqual(TEXT("Arrival order wins the second slot across Remove, Voxy and bootstrap boundaries"),
                    Has(Second), !bPreferVisible);
                if (bPreferVisible) Test.TestTrue(TEXT("The retry runs after the camera turn"), bTurned);
                ++Step;
            }
            for (const auto& Mesh : Batch->Meshes)
            {
                if (Mesh.Key == Seed) bRemovedSeed |= Mesh.SolidFaces == 0;
                if (!Mesh.SolidFaces) continue;
                Test.TestFalse(TEXT("A source page is accepted only once"), Accepted.Contains(Mesh.Key));
                Accepted.Add(Mesh.Key);
                if (Mesh.Key == Visible)
                {
                    FPackedClipmapQuad Wide[ExternalLodQuadStride];
                    const auto* Quad = !Mesh.Pieces.IsEmpty() && !Mesh.Pieces[0].Bricks.IsEmpty()
                        ? ReadExternalLodQuad(Mesh.Pieces[0], Mesh.Pieces[0].Bricks[0], 0, Wide) : nullptr;
                    Test.TestTrue(TEXT("The newest full payload survives admission and rollback"),
                        Quad && ((Quad[3].Word1 >> 3) & 255u) == 0xceu);
                }
            }
            Batch->Resolve(EOutcome::Accepted);
        }
        if (Step == 1 && (!bCommitted || Word(136).load() >> 32 == 3))
        {
            // Present a complete wave to the worker. Publishing each slot can
            // make the test race the first admission before the batch exists.
            Page(Oldest, 15, false);
            Page(Second, 15, false);
            if (bRemoveBarrier)
                Publish(Header(EExternalLodRecord::Remove, Source, 0, 3, ++Revision, Seed.Origin, Edge(), Height()), false);
            Page(Visible, 15, false);
            Page(Fourth, 15, false);
            Page(Visible, 0xce);
            ++Step;
        }
        if (Accepted.Num() < 4 || Status.PendingPages || Status.QueuedPageChanges || Word(128).load() != Published) return false;
        Test.TestTrue(TEXT("All four distinct keys survive across the accepted transactions"),
            Accepted.Contains(Oldest) && Accepted.Contains(Second) && Accepted.Contains(Visible) && Accepted.Contains(Fourth));
        Test.TestEqual(TEXT("The known Remove still drains normally"), bRemovedSeed, bRemoveBarrier);
        Test.TestEqual(TEXT("The final source store contains exactly the live pages"), Status.Pages, bRemoveBarrier ? 4 : 5);
        Test.TestEqual(TEXT("Visibility ordering consumes every valid source record"), Status.RejectedRecords, int64(0));
        return true;
    }

private:
    uint16 Edge() const { return Source == EExternalLodSource::Voxy ? 32 : 8; }
    uint16 Height() const { return Source == EExternalLodSource::Voxy ? 32 : 384; }

    FClipmapWordRef Word(int32 Offset)
    {
        return FClipmapWordRef(*reinterpret_cast<uint64*>(static_cast<uint8*>(Region->GetAddress()) + Offset));
    }

    void Publish(TArray<uint8>&& Record, bool bAnnounce = true)
    {
        check(Published - Word(128).load(std::memory_order_acquire) < ExternalLodSlotCount);
        SetUsed(Record);
        auto* Bytes = static_cast<uint8*>(Region->GetAddress());
        const uint64 Slot = Published & (ExternalLodSlotCount - 1);
        FMemory::Memcpy(Bytes + ExternalLodHeaderBytes + Slot * ExternalLodSlotBytes, Record.GetData(), Record.Num());
        ++Published;
        if (bAnnounce) Word(64).store(Published, std::memory_order_release);
    }

    void Page(const FExternalLodKey& Key, uint8 Light = 15, bool bAnnounce = true)
    {
        auto Record = Header(EExternalLodRecord::Upsert, Source, Key.Detail, 3, ++Revision, Key.Origin, Edge(), Height());
        Write(Record, uint16(1));
        Write(Record, FExternalLodSpan{2, 3, 1, 0, Light, 1, 0});
        for (int32 Column = 1; Column < Edge() * Edge(); ++Column) Write(Record, ExternalLodMissingColumn);
        Publish(MoveTemp(Record), bAnnounce);
    }

    static constexpr uint64 Nonce = 0x8439e0ac649f1132ull;
    FAutomationTestBase& Test;
    FPlatformMemory::FSharedMemoryRegion* const Region;
    const TSharedRef<FExternalLodStream, ESPMode::ThreadSafe> Reader;
    const TSharedRef<MinecraftAnvil::FDynamicMaterialRegistry, ESPMode::ThreadSafe> Registry =
        MakeShared<MinecraftAnvil::FDynamicMaterialRegistry, ESPMode::ThreadSafe>();
    const EExternalLodSource Source;
    const FExternalLodKey Seed{FIntVector(-224, -64, -32), 0}, Oldest{FIntVector(-160, -64, -32), 0},
        Second{FIntVector(-96, -64, -32), 0}, Fourth{FIntVector(-288, -64, -32), 0}, Visible;
    const bool bCommitted, bRemoveBarrier;
    double Started = FPlatformTime::Seconds();
    uint64 Published = 0, Revision = 0;
    TSet<FExternalLodKey> Accepted;
    int32 Step = 0;
    bool bRemovedSeed = false;
};


class FExternalDhRootGuardCheck final : public IAutomationLatentCommand
{
public:
    FExternalDhRootGuardCheck(FAutomationTestBase& InTest, const FGuid& Id, FPlatformMemory::FSharedMemoryRegion* InRegion)
        : Test(InTest), Region(InRegion), Reader(MakeShared<FExternalLodStream, ESPMode::ThreadSafe>(Id, Nonce)),
          Registry(MakeShared<MinecraftAnvil::FDynamicMaterialRegistry, ESPMode::ThreadSafe>())
    {
        const uint32 Fields[] = {ExternalLodShmMagic, ExternalLodShmVersion, uint32(Nonce & MAX_uint32), uint32(Nonce >> 32),
            ExternalLodHeaderBytes, ExternalLodSlotBytes, ExternalLodSlotCount, 0};
        FMemory::Memzero(Region->GetAddress(), ExternalLodHeaderBytes);
        FMemory::Memcpy(Region->GetAddress(), Fields, sizeof(Fields));
        Registry->BeginScene();
        Registry->ApplyBlock(TEXT("minecraft:stone"), MinecraftAnvil::FBlockMaterial{});
        Configure(3, 512);
        // The real fixture's Y=150 platform and upper decorations occupy one d8 column.
        // The exposed native root must neither resolve these materials nor reach the renderer.
        for (int32 Repeat = 0; Repeat < 2; ++Repeat)
            Upsert(Root, 0, {{214, 215, 2, 0, 15, 1, 0}, {215, 216, 3, 0, 15, 1, 0}, {216, 217, 4, 0, 15, 1, 0}});
    }

    ~FExternalDhRootGuardCheck() override
    {
        Reader->Stop();
        FPlatformMemory::UnmapNamedSharedMemoryRegion(Region);
    }

    bool Update() override
    {
        if (FPlatformTime::Seconds() - Started > 10.0)
        {
            Test.AddError(FString::Printf(TEXT("DH root rendering check timed out at phase %d."), Step));
            return true;
        }
        Reader->Pump(TestConfig(Source).World, FVector::ZeroVector, FQuat::Identity, Registry);
        const auto Status = Reader->GetStatus();
        auto Batch = Reader->TakeReady();
        if (Step == 0 && Status.Revision >= 3)
        {
            Test.TestEqual(TEXT("The native source still stores its root page"), Status.Pages, 1);
            Test.TestEqual(TEXT("The received root is excluded from renderable coverage"), Status.SuppressedDhPages, 1);
            Test.TestEqual(TEXT("A suppressed root is charged to its actual detail"), Status.PageStoreByDetail[Root.Detail].Pages, 1);
            Test.TestEqual(TEXT("The root detail accounts for all stored native bytes"), Status.PageStoreByDetail[Root.Detail].Bytes, Status.PageBytes);
            Test.TestEqual(TEXT("Identical raw root updates are coalesced"), Status.DuplicatePages, int64(1));
            Test.TestEqual(TEXT("Root-only data builds no meshes"), Status.MeshPagesBuilt, int64(0));
            Test.TestFalse(TEXT("Root-only data cannot supply a drawing or coverage batch"), Batch.IsValid());
            Test.TestTrue(TEXT("A suppressed root does not request unneeded materials"), Registry->TakePendingQueries(8, 8).Blocks.IsEmpty());
            Upsert(Adjacent, 7, {{214, 215, 1, 0, 15, 1, 0}});
            Upsert(Fallback, 0, {{214, 215, 1, 0, 15, 1, 0}});
            ++Step;
        }
        else if (Step == 1 && Batch)
        {
            for (const auto& Mesh : Batch->Meshes)
            {
                Test.TestTrue(TEXT("Published geometry and coverage exclude the DH root"), Mesh.Key != Root && Mesh.Coverage.IsValid());
                if (Mesh.Key == Adjacent) bFineBoundary = HasFace(Mesh, EFace::PositiveX, 8);
                if (Mesh.Key == Fallback) bValidFallback = HasFace(Mesh, EFace::NegativeY, 128);
            }
            Batch->Resolve(FExternalLodBatchFeedback::EState::Accepted);
        }
        else if (Step == 1 && bFineBoundary && bValidFallback && !Status.PendingPages)
        {
            auto Remove = Header(EExternalLodRecord::Remove, Source, Root.Detail, Epoch, ++Revision, Root.Origin, 8, 384);
            Publish(MoveTemp(Remove));
            ++Step;
        }
        else if (Step == 2 && Status.Revision >= 6)
        {
            Test.TestEqual(TEXT("Removing a suppressed root releases its raw record"), Status.SuppressedDhPages, 0);
            Test.TestEqual(TEXT("The two renderable pages remain"), Status.Pages, 2);
            Test.TestTrue(TEXT("Removing the suppressed root clears its detail ledger"), Status.PageStoreByDetail[Root.Detail] == FExternalLodPageUsage{});
            Test.TestFalse(TEXT("Removing a root does not invalidate published neighbors"), Batch.IsValid());
            Configure(4, 32);
            Upsert(SmallRoot, 0, {{214, 215, 1, 0, 15, 1, 0}});
            ++Step;
        }
        else if (Step == 3 && Batch)
        {
            Test.TestEqual(TEXT("A low radius can use its requested coarse leaf"), Batch->Config.Radius, 32);
            Test.TestEqual(TEXT("The low-radius root is not suppressed"), Status.SuppressedDhPages, 0);
            Test.TestTrue(TEXT("The low-radius d4 root contributes Y=150 geometry and coverage"),
                Batch->Meshes.ContainsByPredicate([this](const auto& Mesh)
                { return Mesh.Key == SmallRoot && Mesh.Coverage.IsValid() && HasFace(Mesh, EFace::NegativeY, 16); }));
            Batch->Resolve(FExternalLodBatchFeedback::EState::Accepted);
            return true;
        }
        return false;
    }

private:
    static bool HasFace(const FExternalLodMesh& Mesh, EFace Wanted, uint32 X)
    {
        bool bFound = false;
        VisitNativeQuads(Mesh, [&](const FPackedClipmapQuad* Quad)
        {
            bFound |= EFace(Quad[3].Word1 & 7) == Wanted && Quad[1].Word0 == X
                && Quad[2].Word0 == 214u * ExternalLodWaterUnits;
        });
        return bFound;
    }

    void Publish(TArray<uint8>&& Record)
    {
        SetUsed(Record);
        auto* Bytes = static_cast<uint8*>(Region->GetAddress());
        FMemory::Memcpy(Bytes + ExternalLodHeaderBytes + (Published & (ExternalLodSlotCount - 1)) * ExternalLodSlotBytes,
            Record.GetData(), Record.Num());
        FClipmapWordRef(*reinterpret_cast<uint64*>(Bytes + 64)).store(++Published, std::memory_order_release);
    }

    void Configure(uint32 NewEpoch, uint16 Radius)
    {
        Epoch = NewEpoch;
        Revision = 0;
        auto Begin = Header(EExternalLodRecord::Configure, Source, 0, Epoch, 0, FIntVector(0, -64, 0), 0, 384, 0, Radius);
        Write(Begin, uint16(19));
        Write(Begin, uint16(0));
        Begin.Append(reinterpret_cast<const uint8*>("minecraft:overworld"), 19);
        Publish(MoveTemp(Begin));
        auto Dict = Header(EExternalLodRecord::Dictionary, Source, 0, Epoch, ++Revision, FIntVector::ZeroValue, 0, 0, 4);
        uint32 Id = 0;
        for (const ANSICHAR* Name : {"minecraft:stone", "minecraft:grass_block[snowy=false]",
            "minecraft:oak_slab[type=bottom,waterlogged=false]", "minecraft:glass"})
        {
            const uint16 Len = uint16(FCStringAnsi::Strlen(Name));
            Write(Dict, ++Id);
            Write(Dict, uint8(0));
            Write(Dict, uint8(0));
            Write(Dict, Len);
            Dict.Append(reinterpret_cast<const uint8*>(Name), Len);
        }
        Publish(MoveTemp(Dict));
    }

    void Upsert(const FExternalLodKey& Key, int32 KnownColumn, std::initializer_list<FExternalLodSpan> Spans)
    {
        auto Record = Header(EExternalLodRecord::Upsert, Source, Key.Detail, Epoch, ++Revision, Key.Origin, 8, 384);
        for (int32 Index = 0; Index < 64; ++Index)
        {
            Write(Record, Index == KnownColumn ? uint16(Spans.size()) : ExternalLodMissingColumn);
            if (Index == KnownColumn) for (const auto& Span : Spans) Write(Record, Span);
        }
        Publish(MoveTemp(Record));
    }

    static constexpr EExternalLodSource Source = EExternalLodSource::DistantHorizons;
    static constexpr uint64 Nonce = 0x65843934b3376c0aull;
    const FExternalLodKey Root{FIntVector(0, -64, 0), 8}, Adjacent{FIntVector(-8, -64, 0), 0};
    const FExternalLodKey Fallback{FIntVector(1024, -64, 0), 7}, SmallRoot{FIntVector(0, -64, 0), 4};
    FAutomationTestBase& Test;
    FPlatformMemory::FSharedMemoryRegion* const Region;
    TSharedRef<FExternalLodStream, ESPMode::ThreadSafe> Reader;
    TSharedRef<MinecraftAnvil::FDynamicMaterialRegistry, ESPMode::ThreadSafe> Registry;
    const double Started = FPlatformTime::Seconds();
    uint64 Published = 0, Revision = 0;
    uint32 Epoch = 0;
    int32 Step = 0;
    bool bFineBoundary = false, bValidFallback = false;
};

class FExternalMaterialHandoffCheck final : public IAutomationLatentCommand
{
public:
    FExternalMaterialHandoffCheck(FAutomationTestBase& InTest, const FGuid& Id, FPlatformMemory::FSharedMemoryRegion* InRegion)
        : Test(InTest), Region(InRegion), Reader(MakeShared<FExternalLodStream, ESPMode::ThreadSafe>(Id, Nonce)),
          Registry(MakeShared<MinecraftAnvil::FDynamicMaterialRegistry, ESPMode::ThreadSafe>()), Started(FPlatformTime::Seconds())
    {
        const uint32 Fields[] = {ExternalLodShmMagic, ExternalLodShmVersion, uint32(Nonce & MAX_uint32), uint32(Nonce >> 32),
            ExternalLodHeaderBytes, ExternalLodSlotBytes, ExternalLodSlotCount, 0};
        FMemory::Memzero(Region->GetAddress(), ExternalLodHeaderBytes);
        FMemory::Memcpy(Region->GetAddress(), Fields, sizeof(Fields));
        auto Begin = Header(EExternalLodRecord::Configure, Source, 0, 3, 0, FIntVector(0, -64, 0), 0, 384, 0, 256);
        PutString(Begin, "minecraft:overworld", true);
        Publish(MoveTemp(Begin));
        auto Dictionary = Header(EExternalLodRecord::Dictionary, Source, 0, 3, 1, FIntVector::ZeroValue, 0, 0, 4);
        uint32 IdForKey = 1;
        for (const ANSICHAR* Key : {"minecraft:stone", "fixture:test_block", "fixture:missing_state", "fixture:test_biome"})
        {
            const bool bBiome = IdForKey == 4;
            Write(Dictionary, bBiome ? 1u : IdForKey);
            Write(Dictionary, uint8(bBiome));
            Write(Dictionary, uint8(0));
            PutString(Dictionary, Key);
            ++IdForKey;
        }
        Publish(MoveTemp(Dictionary));
        Material.Tint = MinecraftAnvil::ETint::Grass;
        Registry->ApplyBlock(BlockKey, Material);
        Registry->BeginScene();
        Registry->ApplyBlock(TEXT("minecraft:stone"), MinecraftAnvil::FBlockMaterial{});
        PublishPage(2, Parent, 1);
        PublishPage(3, Fine, 2, 1);
        PublishPage(4, {{128, -64, 0}, 0}, 1);
    }

    ~FExternalMaterialHandoffCheck() override
    {
        Reader->Stop();
        FPlatformMemory::UnmapNamedSharedMemoryRegion(Region);
    }

    bool Update() override
    {
        if (FPlatformTime::Seconds() - Started > 10.0)
        {
            Test.AddError(FString::Printf(TEXT("Material handoff timed out at step %d."), Step));
            return true;
        }
        Reader->Pump(TestConfig(Source).World, FVector::ZeroVector, FQuat::Identity, Registry);
        const auto Status = Reader->GetStatus();
        const auto Batch = Reader->TakeReady();
        if (Batch) Batch->Resolve(FExternalLodBatchFeedback::EState::Accepted);
        const auto HasSolid = [&Batch](const FExternalLodKey& Key)
        {
            return Batch && Batch->Meshes.ContainsByPredicate([&Key](const auto& Mesh)
                { return Mesh.Key == Key && Mesh.SolidFaces > 0 && !Mesh.UnresolvedBlocks && !Mesh.UnresolvedBiomes; });
        };
        switch (Step)
        {
        case 0:
            if (!Batch || Status.Revision < 4) return false;
            Test.TestEqual(TEXT("The blocked page has already released its SHM slot"), Status.ConsumedRecords, int64(5));
            Test.TestEqual(TEXT("The stale disk material must be confirmed by this scene"), Status.WaitingMaterialPages, 1);
            Test.TestEqual(TEXT("The other two pages advance while the fine page waits"), Status.Pages, 2);
            Test.TestTrue(TEXT("Unready fine coverage does not hide the coarse page"), HasSolid(Parent));
            Test.TestFalse(TEXT("No provisional face is submitted for the fine page"), HasSolid(Fine));
            Test.TestTrue(TEXT("Only one exact block key is queried"), Registry->TakePendingQueries(8, 8).Blocks == TArray<FString>{BlockKey});
            Registry->ApplyBlock(BlockKey, Material);
            break;
        case 1:
            if (const auto Queries = Registry->TakePendingQueries(8, 8); Queries.Biomes.IsEmpty()) return false;
            else Test.TestTrue(TEXT("The confirmed grass tint requests its exact biome"), Queries.Biomes == TArray<FString>{BiomeKey});
            Test.TestEqual(TEXT("The fine page still waits after only the block reply"), Status.WaitingMaterialPages, 1);
            Registry->ApplyBiome(BiomeKey, MinecraftAnvil::FBiomeColors{FLinearColor::Green, FLinearColor::Green, FLinearColor::Blue});
            break;
        case 2:
            if (!Batch) return false;
            Test.TestTrue(TEXT("Verified fine geometry is submitted after both replies"), HasSolid(Fine));
            Test.TestEqual(TEXT("The fine page joins the admitted store"), Status.Pages, 3);
            Test.TestEqual(TEXT("Promotion releases material staging bytes"), Status.PendingMaterialBytes, int64(0));
            PublishPage(5, Fine, 3);
            break;
        case 3:
            if (Status.Revision < 5) return false;
            Test.TestEqual(TEXT("A waiting replacement preserves the previous fine page"), Status.Pages, 3);
            Test.TestEqual(TEXT("The updated fine page is held separately"), Status.WaitingMaterialPages, 1);
            Test.TestFalse(TEXT("Holding a replacement produces no removal transaction"), Batch.IsValid());
            Registry->ApplyBlock(MissingKey, {});
            break;
        case 4:
            if (Status.UnavailableMaterialPages != 1) return false;
            Test.TestEqual(TEXT("A negative result does not remove the last valid mesh"), Status.Pages, 3);
            Test.TestEqual(TEXT("A negative result is distinct from waiting"), Status.WaitingMaterialPages, 0);
            Publish(Header(EExternalLodRecord::Remove, Source, 0, 3, 6, Fine.Origin, 32, 32));
            break;
        case 5:
            if (!Batch || Status.Revision < 6) return false;
            Test.TestEqual(TEXT("Remove clears staged and admitted fine versions"), Status.Pages, 2);
            Test.TestEqual(TEXT("Remove releases retained material bytes"), Status.PendingMaterialBytes, int64(0));
            Test.TestTrue(TEXT("The coarse page is rebuilt after fine removal"), HasSolid(Parent));
            Test.TestTrue(TEXT("The GPU transaction explicitly removes the fine page"), Batch->Meshes.ContainsByPredicate(
                [this](const auto& Mesh) { return Mesh.Key == Fine && Mesh.Pieces.IsEmpty(); }));
            return true;
        default:
            checkNoEntry();
        }
        ++Step;
        return false;
    }

private:
    static void PutString(TArray<uint8>& Record, const ANSICHAR* Key, bool bConfigure = false)
    {
        const uint16 Size = uint16(FCStringAnsi::Strlen(Key));
        Write(Record, Size);
        if (bConfigure) Write(Record, uint16(0));
        Record.Append(reinterpret_cast<const uint8*>(Key), Size);
    }

    void Publish(TArray<uint8>&& Record)
    {
        SetUsed(Record);
        auto* Bytes = static_cast<uint8*>(Region->GetAddress());
        FMemory::Memcpy(Bytes + ExternalLodHeaderBytes + Published * ExternalLodSlotBytes, Record.GetData(), Record.Num());
        FClipmapWordRef(*reinterpret_cast<uint64*>(Bytes + 64)).store(++Published, std::memory_order_release);
    }

    void PublishPage(uint64 Revision, const FExternalLodKey& Key, uint32 Block, uint32 Biome = 0)
    {
        auto Record = Header(EExternalLodRecord::Upsert, Source, Key.Detail, 3, Revision, Key.Origin, 32, 32 << Key.Detail);
        Write(Record, uint16(1));
        Write(Record, FExternalLodSpan{2, 3, Block, Biome, 0x0f, 1, 0});
        for (int32 Column = 1; Column < 32 * 32; ++Column) Write(Record, ExternalLodMissingColumn);
        Publish(MoveTemp(Record));
    }

    static constexpr uint64 Nonce = 0xa492caefb7d62051ull;
    static constexpr EExternalLodSource Source = EExternalLodSource::Voxy;
    const FExternalLodKey Parent{{0, -64, 0}, 1}, Fine{{0, -64, 0}, 0};
    const FString BlockKey{TEXT("fixture:test_block")}, BiomeKey{TEXT("fixture:test_biome")}, MissingKey{TEXT("fixture:missing_state")};
    FAutomationTestBase& Test;
    FPlatformMemory::FSharedMemoryRegion* const Region;
    TSharedRef<FExternalLodStream, ESPMode::ThreadSafe> Reader;
    TSharedRef<MinecraftAnvil::FDynamicMaterialRegistry, ESPMode::ThreadSafe> Registry;
    const double Started;
    MinecraftAnvil::FBlockMaterial Material;
    uint64 Published = 0;
    int32 Step = 0;
};

class FExternalDrawableOwnershipCheck final : public IAutomationLatentCommand
{
public:
    FExternalDrawableOwnershipCheck(FAutomationTestBase& InTest, UWorld& InWorld, AVoxelClipmapActor& InActor,
        const FGuid& Id, FPlatformMemory::FSharedMemoryRegion* InRegion)
        : Test(InTest), World(InWorld), Actor(InActor), Region(InRegion),
          Reader(MakeShared<FExternalLodStream, ESPMode::ThreadSafe>(Id, Nonce)),
          Registry(MakeShared<MinecraftAnvil::FDynamicMaterialRegistry, ESPMode::ThreadSafe>())
    {
        const uint32 Fields[] = {ExternalLodShmMagic, ExternalLodShmVersion, uint32(Nonce & MAX_uint32), uint32(Nonce >> 32),
            ExternalLodHeaderBytes, ExternalLodSlotBytes, ExternalLodSlotCount, 0};
        FMemory::Memzero(Region->GetAddress(), ExternalLodHeaderBytes);
        FMemory::Memcpy(Region->GetAddress(), Fields, sizeof(Fields));
        Registry->BeginScene();
        Registry->ApplyBlock(TEXT("minecraft:stone"), MinecraftAnvil::FBlockMaterial{});
        Near.Add(FIntPoint(8, 0), MAX_uint32);
        Configure(EExternalLodSource::Voxy, 3);
        Page(1024, false);
    }

    ~FExternalDrawableOwnershipCheck() override
    {
        Renderer.Reset();
        Reader->Stop();
        FPlatformMemory::UnmapNamedSharedMemoryRegion(Region);
        World.DestroyWorld(false);
    }

    bool Update() override
    {
        if (FPlatformTime::Seconds() - Started > 10.0)
        {
            Test.AddError(FString::Printf(TEXT("Drawable ownership timed out at step %d."), Step));
            return true;
        }
        const auto ConfigWorld = TestConfig(EExternalLodSource::Voxy).World;
        Reader->Pump(ConfigWorld, FVector::ZeroVector, FQuat::Identity, Registry);
        auto& Material = *UMaterial::GetDefaultMaterial(MD_Surface);
        Renderer.Tick(Actor, *Reader, Material, Material, FIntPoint::ZeroValue, 8 * 1024 * 1024, 64, 2, Near, {});
        const auto Status = Renderer.GetStatus();
        if (Status.CommittedEpoch && Status.DrawablePublicationEpoch == Status.CommittedEpoch)
            Reader->PublishCommit(ConfigWorld.Serial, Status.CommittedEpoch, Status.CommittedSource);
        const auto Ownership = Reader->GetStatus();
        switch (Step)
        {
        case 0:
            if (!Status.BootstrapWaitingForDrawable) return false;
            Test.TestEqual(TEXT("A real known-empty page remains pending"), Status.CommittedEpoch, 0u);
            Test.TestEqual(TEXT("Empty pages do not publish a SHM owner"), Ownership.PublishedOwnershipEpoch, 0u);
            Page(128, true);
            break;
        case 1:
            if (Status.BootstrapWaitingForDrawable < 2) return false;
            Test.TestEqual(TEXT("A real face fully owned by a near section cannot trigger handoff"), Status.CommittedEpoch, 0u);
            Page(1024, true);
            break;
        case 2:
            if (Status.BootstrapEpoch == 3)
            {
                bSawFirstProposal = true;
                Test.TestEqual(TEXT("The queued drawable publication is not yet committed"), Status.CommittedEpoch, 0u);
            }
            if (Status.CommittedEpoch != 3 || Ownership.PublishedOwnershipEpoch != 3) return false;
            Test.TestTrue(TEXT("Voxy obtains ownership after its real scene proxy applied the slot"), bSawFirstProposal
                && Status.DrawablePublicationEpoch == 3 && Status.DrawablePublicationRenderFrame && Status.ResidentPages > 0);
            Configure(EExternalLodSource::DistantHorizons, 4);
            Page(1152, false);
            break;
        case 3:
            if (Reader->GetConfig().Epoch != 4 || !Status.BootstrapWaitingForDrawable) return false;
            Test.TestTrue(TEXT("An empty replacement leaves the displayed Voxy source owning the world"),
                Status.CommittedEpoch == 3 && Status.CommittedSource == EExternalLodSource::Voxy
                && Status.ResidentPages > 0 && Ownership.PublishedOwnershipEpoch == 3);
            Page(1152, true);
            break;
        case 4:
            if (Status.CommittedEpoch != 4)
            {
                if (Status.BootstrapEpoch == 4 && !FirstDhPublication)
                {
                    FirstDhPublication = Status.BootstrapRevision;
                    Test.TestEqual(TEXT("The old layout remains committed while the DH receipt is in flight"), Status.CommittedEpoch, 3u);
                }
                if (Published - Word(128).load() < ExternalLodSlotCount - 1) Page(1152, true, uint8(Revision & 15u));
                return false;
            }
            Test.TestTrue(TEXT("New page traffic cannot move the fixed drawable publication"),
                FirstDhPublication && Status.DrawablePublicationRevision == FirstDhPublication && Revision > FirstDhPublication);
            break;
        case 5:
            if (Ownership.PublishedOwnershipEpoch != 4) return false;
            Test.TestTrue(TEXT("Only the acknowledged replacement becomes the SHM owner"),
                Ownership.PublishedOwnershipSource == EExternalLodSource::DistantHorizons && Status.ResidentPages > 0);
            return true;
        }
        ++Step;
        return false;
    }

private:
    FClipmapWordRef Word(int32 Offset)
    {
        return FClipmapWordRef(*reinterpret_cast<uint64*>(static_cast<uint8*>(Region->GetAddress()) + Offset));
    }

    void Publish(TArray<uint8>&& Record)
    {
        SetUsed(Record);
        auto* Bytes = static_cast<uint8*>(Region->GetAddress());
        const uint64 Slot = Published % ExternalLodSlotCount;
        FMemory::Memcpy(Bytes + ExternalLodHeaderBytes + Slot * ExternalLodSlotBytes, Record.GetData(), Record.Num());
        Word(64).store(++Published, std::memory_order_release);
    }

    void Configure(EExternalLodSource Next, uint32 NextEpoch)
    {
        Source = Next;
        Epoch = NextEpoch;
        Revision = 0;
        auto Begin = Header(EExternalLodRecord::Configure, Source, 0, Epoch, 0, FIntVector(0, -64, 0), 0, 384, 0, 256);
        const ANSICHAR Dimension[] = "minecraft:overworld";
        Write(Begin, uint16(UE_ARRAY_COUNT(Dimension) - 1));
        Write(Begin, uint16(0));
        Begin.Append(reinterpret_cast<const uint8*>(Dimension), UE_ARRAY_COUNT(Dimension) - 1);
        Publish(MoveTemp(Begin));
        auto Dictionary = Header(EExternalLodRecord::Dictionary, Source, 0, Epoch, ++Revision, FIntVector::ZeroValue, 0, 0, 1);
        const ANSICHAR Stone[] = "minecraft:stone";
        Write(Dictionary, uint32(1));
        Write(Dictionary, uint8(0));
        Write(Dictionary, uint8(0));
        Write(Dictionary, uint16(UE_ARRAY_COUNT(Stone) - 1));
        Dictionary.Append(reinterpret_cast<const uint8*>(Stone), UE_ARRAY_COUNT(Stone) - 1);
        Publish(MoveTemp(Dictionary));
    }

    void Page(int32 X, bool bSolid, uint8 Light = 15)
    {
        const bool bVoxy = Source == EExternalLodSource::Voxy;
        const uint16 Width = bVoxy ? 32 : 8;
        auto Record = Header(EExternalLodRecord::Upsert, Source, 0, Epoch, ++Revision,
            FIntVector(X, -64, 0), Width, bVoxy ? 32 : 384);
        Write(Record, uint16(bSolid ? 1 : 0));
        if (bSolid) Write(Record, FExternalLodSpan{2, 3, 1, 0, Light, 1, 0});
        for (int32 Column = 1; Column < Width * Width; ++Column) Write(Record, uint16(0));
        Publish(MoveTemp(Record));
    }

    static constexpr uint64 Nonce = 0xa8da44b7f2e91b03ull;
    FAutomationTestBase& Test;
    UWorld& World;
    AVoxelClipmapActor& Actor;
    FPlatformMemory::FSharedMemoryRegion* const Region;
    TSharedRef<FExternalLodStream, ESPMode::ThreadSafe> Reader;
    TSharedRef<MinecraftAnvil::FDynamicMaterialRegistry, ESPMode::ThreadSafe> Registry;
    FExternalLodRenderer Renderer;
    TMap<FIntPoint, uint32> Near;
    const double Started = FPlatformTime::Seconds();
    EExternalLodSource Source = EExternalLodSource::Voxy;
    uint32 Epoch = 0;
    uint64 Revision = 0, Published = 0, FirstDhPublication = 0;
    int32 Step = 0;
    bool bSawFirstProposal = false;
};
#endif
}

#if PLATFORM_WINDOWS
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FExternalDrawableOwnershipTest, "MinecraftVoxelClipmap.ExternalLod.DrawableOwnership",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FExternalDrawableOwnershipTest::RunTest(const FString&)
{
    if (!TestTrue(TEXT("Requires D3D12 SM6 for the actual scene proxy and staging fences"),
        !GUsingNullRHI && GMaxRHIShaderPlatform == SP_PCD3D_SM6)) return false;
    UWorld* World = UWorld::CreateWorld(EWorldType::Game, false);
    AVoxelClipmapActor* Actor = World->SpawnActor<AVoxelClipmapActor>();
    if (!TestTrue(TEXT("Created the isolated clipmap scene"), Actor && World->Scene))
    {
        World->DestroyWorld(false);
        return false;
    }
    Actor->SetActorTickEnabled(false);
    const FGuid Id = FGuid::NewGuid();
    using EAccess = FPlatformMemory::ESharedMemoryAccess;
    auto* Region = FPlatformMemory::MapNamedSharedMemoryRegion(Id.ToString(EGuidFormats::DigitsWithHyphensInBraces),
        true, EAccess::Read | EAccess::Write, ExternalLodMappingBytes);
    if (!TestNotNull(TEXT("Windows ring mapping"), Region))
    {
        World->DestroyWorld(false);
        return false;
    }
    ADD_LATENT_AUTOMATION_COMMAND(FExternalDrawableOwnershipCheck(*this, *World, *Actor, Id, Region));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FExternalShmLeaseTest, "MinecraftVoxelClipmap.ExternalLod.MappingLeaseAndEpoch",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FExternalShmLeaseTest::RunTest(const FString& Parameters)
{
    const FGuid Id = FGuid::NewGuid();
    using EAccess = FPlatformMemory::ESharedMemoryAccess;
    auto* Region = FPlatformMemory::MapNamedSharedMemoryRegion(Id.ToString(EGuidFormats::DigitsWithHyphensInBraces),
        true, EAccess::Read | EAccess::Write, ExternalLodMappingBytes);
    if (!TestNotNull(TEXT("Windows ring mapping"), Region)) return false;
    ADD_LATENT_AUTOMATION_COMMAND(FExternalLeaseCheck(*this, Id, Region));
    return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FExternalBoundedAdmissionTest, "MinecraftVoxelClipmap.ExternalLod.BoundedAdmission",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FExternalBoundedAdmissionTest::RunTest(const FString&)
{
    const FGuid Id = FGuid::NewGuid();
    using EAccess = FPlatformMemory::ESharedMemoryAccess;
    auto* Region = FPlatformMemory::MapNamedSharedMemoryRegion(Id.ToString(EGuidFormats::DigitsWithHyphensInBraces),
        true, EAccess::Read | EAccess::Write, ExternalLodMappingBytes);
    if (!TestNotNull(TEXT("Windows ring mapping"), Region)) return false;
    ADD_LATENT_AUTOMATION_COMMAND(FExternalAdmissionCheck(*this, Id, Region));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FExternalRollbackBackpressureTest, "MinecraftVoxelClipmap.ExternalLod.LosslessRollbackBackpressure",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FExternalRollbackBackpressureTest::RunTest(const FString&)
{
    struct FFixture { EExternalLodSource Source; bool bIndexed; };
    for (const auto Fixture : {FFixture{EExternalLodSource::DistantHorizons, false},
        FFixture{EExternalLodSource::Voxy, false}, FFixture{EExternalLodSource::Voxy, true}})
    {
        const FGuid Id = FGuid::NewGuid();
        using EAccess = FPlatformMemory::ESharedMemoryAccess;
        auto* Region = FPlatformMemory::MapNamedSharedMemoryRegion(Id.ToString(EGuidFormats::DigitsWithHyphensInBraces),
            true, EAccess::Read | EAccess::Write, ExternalLodMappingBytes);
        if (!TestNotNull(TEXT("Windows ring mapping"), Region)) return false;
        ADD_LATENT_AUTOMATION_COMMAND(FExternalRollbackBackpressureCheck(*this, Id, Region, Fixture.Source, Fixture.bIndexed));
    }
    return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FExternalVisibleAdmissionTest, "MinecraftVoxelClipmap.ExternalLod.VisibleAdmission",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FExternalVisibleAdmissionTest::RunTest(const FString&)
{
    constexpr EExternalLodSource Dh = EExternalLodSource::DistantHorizons;
    const struct { EExternalLodSource Source; bool bCommitted, bRemoveBarrier; } Cases[] =
    {
        {Dh, true, false}, {Dh, true, true}, {Dh, false, false}, {EExternalLodSource::Voxy, true, false}
    };
    for (const auto& Case : Cases)
    {
        const FGuid Id = FGuid::NewGuid();
        using EAccess = FPlatformMemory::ESharedMemoryAccess;
        auto* Region = FPlatformMemory::MapNamedSharedMemoryRegion(Id.ToString(EGuidFormats::DigitsWithHyphensInBraces),
            true, EAccess::Read | EAccess::Write, ExternalLodMappingBytes);
        if (!TestNotNull(TEXT("Windows ring mapping"), Region)) return false;
        ADD_LATENT_AUTOMATION_COMMAND(FExternalVisibleAdmissionCheck(*this, Id, Region, Case.Source, Case.bCommitted, Case.bRemoveBarrier));
    }
    return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FExternalDhRootRenderGuardTest, "MinecraftVoxelClipmap.ExternalLod.DhRootRenderGuard",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FExternalDhRootRenderGuardTest::RunTest(const FString&)
{
    auto Config = TestConfig(EExternalLodSource::DistantHorizons);
    TestEqual(TEXT("DH root at requested radius 256"), DistantHorizonsRootDetail(256), 7);
    TestEqual(TEXT("Non-power-of-two diameter takes the lower tree level"), DistantHorizonsRootDetail(511), 7);
    TestEqual(TEXT("DH root at requested radius 512"), DistantHorizonsRootDetail(512), 8);
    TestFalse(TEXT("A d7 root is excluded at 256"), IsRenderableExternalLodDetail(Config, 7));
    TestFalse(TEXT("A d8 page above that tree is also excluded"), IsRenderableExternalLodDetail(Config, 8));
    TestTrue(TEXT("A d6 child remains available at 256"), IsRenderableExternalLodDetail(Config, 6));
    Config.Radius = 32;
    TestEqual(TEXT("The DH root at radius 32 can also be the CHUNK leaf"), DistantHorizonsRootDetail(32), 4);
    TestTrue(TEXT("The high-distance policy preserves the low-radius CHUNK leaf"), IsRenderableExternalLodDetail(Config, 4));
    Config.Source = EExternalLodSource::Voxy;
    Config.Radius = 512;
    TestTrue(TEXT("Voxy retains its own hierarchy policy"), IsRenderableExternalLodDetail(Config, 4));
    const FGuid Id = FGuid::NewGuid();
    using EAccess = FPlatformMemory::ESharedMemoryAccess;
    auto* Region = FPlatformMemory::MapNamedSharedMemoryRegion(Id.ToString(EGuidFormats::DigitsWithHyphensInBraces),
        true, EAccess::Read | EAccess::Write, ExternalLodMappingBytes);
    if (!TestNotNull(TEXT("Windows ring mapping"), Region)) return false;
    ADD_LATENT_AUTOMATION_COMMAND(FExternalDhRootGuardCheck(*this, Id, Region));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FExternalMaterialHandoffTest, "MinecraftVoxelClipmap.ExternalLod.MaterialHandoff",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FExternalMaterialHandoffTest::RunTest(const FString& Parameters)
{
    const FGuid Id = FGuid::NewGuid();
    using EAccess = FPlatformMemory::ESharedMemoryAccess;
    auto* Region = FPlatformMemory::MapNamedSharedMemoryRegion(Id.ToString(EGuidFormats::DigitsWithHyphensInBraces),
        true, EAccess::Read | EAccess::Write, ExternalLodMappingBytes);
    if (!TestNotNull(TEXT("Windows ring mapping"), Region)) return false;
    ADD_LATENT_AUTOMATION_COMMAND(FExternalMaterialHandoffCheck(*this, Id, Region));
    return true;
}
#endif

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FExternalNativeCoalescingTest, "MinecraftVoxelClipmap.ExternalLod.BoundedCoalescing",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FExternalNativeCoalescingTest::RunTest(const FString& Parameters)
{
    constexpr double Start = 30.0;
    constexpr double BeforeDeadline = Start + FExternalLodCoalescingWindow::MaxWaitSeconds * 0.9;
    FExternalLodCoalescingWindow Window;
    TestFalse(TEXT("First coverage of any epoch publishes immediately"), Window.TryOpen(false, true, 48, Start));
    TestFalse(TEXT("A sparse edit publishes immediately"), Window.TryOpen(true, false, 48, Start));
    TestFalse(TEXT("An already large atomic batch does not take more pages"),
        Window.TryOpen(true, true, FExternalLodCoalescingWindow::DirtyPageLimit, Start));
    TestTrue(TEXT("A saturated committed epoch can admit one more ring"), Window.TryOpen(true, true, 48, Start));
    TestTrue(TEXT("A partial ring waits only within the collection interval"), Window.ShouldWait(BeforeDeadline, 1, false));
    TestFalse(TEXT("A complete second ring flushes immediately"), Window.ShouldWait(BeforeDeadline, ExternalLodSlotCount, false));
    TestFalse(TEXT("Configure is never delayed by the collection interval"), Window.ShouldWait(BeforeDeadline, 1, true));
    TestFalse(TEXT("Fresh arrivals cannot extend the collection interval"), Window.TryOpen(true, true, 48, BeforeDeadline));
    TestFalse(TEXT("The absolute deadline flushes a sparse or empty second ring"),
        Window.ShouldWait(Start + FExternalLodCoalescingWindow::MaxWaitSeconds, 0, false));
    Window.Reset();
    TestFalse(TEXT("A world reset cancels collection"), Window.IsOpen());
    return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FExternalMaterialDependenciesTest, "MinecraftVoxelClipmap.ExternalLod.MaterialDependencies",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FExternalMaterialDependenciesTest::RunTest(const FString& Parameters)
{
    using namespace MinecraftAnvil;
    constexpr auto External = EMaterialDependencySource::ExternalLod;
    const auto Registry = MakeShared<FDynamicMaterialRegistry, ESPMode::ThreadSafe>();
    const auto Config = TestConfig(EExternalLodSource::Voxy);
    auto Page = VoxyPage(FIntVector(-2560, -64, 2592), 0);
    AddColumn(Page, 0, {{2, 3, 1, 2, 0x0f, 1, 0}});
    FExternalLodDictionary Dictionary;
    const FString BlockKey(TEXT("mod:external_block")), BiomeKey(TEXT("mod:external_biome"));
    Dictionary.Blocks.Add(1, BlockKey);
    Dictionary.Biomes.Add(2, BiomeKey);
    const FExternalLodPage* Neighbors[] = {&Page};
    const auto Mesh = BuildExternalLodPage(Config, Page, Neighbors, Dictionary, &Registry.Get());
    TestTrue(TEXT("The native page emits real solid faces"), Mesh.SolidFaces > 0);

    // Follow the native page's registered column with enough dependencies to put a
    // column from a separate, unsaved region into the overflow route.
    FBlockMaterial Material;
    for (int32 Index = 0; Index < 512; ++Index)
        Registry->FindBlock(BlockKey, FIntPoint(64 + Index % 32, 64 + Index / 32), Material, External);
    const FIntPoint ExternalOnly(-65, 194);
    Registry->FindBlock(BlockKey, ExternalOnly, Material, External);
    Registry->ApplyBlock(BlockKey, Material);
    Registry->ApplyBiome(BiomeKey, FBiomeColors{FLinearColor::Green, FLinearColor::Green, FLinearColor::Blue});

    TestTrue(TEXT("External material replies add no Anvil columns"), Registry->TakeAffectedColumns().IsEmpty());
    TestTrue(TEXT("External overflow adds no region to the Anvil save queue"), Registry->TakeAffectedRegions().IsEmpty());
    const auto Columns = Registry->TakeAffectedColumns(External);
    TestTrue(TEXT("The meshed native column is scheduled again"), Columns.Contains(FIntPoint(-160, 162)));
    TestTrue(TEXT("The external overflow region is scheduled again"),
        Registry->TakeAffectedRegions(External).Contains(FIntPoint(-3, 6)));

    const FString SharedKey(TEXT("mod:shared_block"));
    const FIntPoint AnvilColumn(1, 2);
    Registry->FindBlock(SharedKey, AnvilColumn, Material);
    Registry->FindBlock(SharedKey, ExternalOnly, Material, External);
    const auto Pending = Registry->TakePendingQueries(8, 8);
    TestTrue(TEXT("Identical material requests share one bridge query"), Pending.Blocks.Num() == 1 && Pending.Blocks[0] == SharedKey);
    Registry->ApplyBlock(SharedKey, Material);
    const auto AnvilColumns = Registry->TakeAffectedColumns();
    const auto ExternalColumns = Registry->TakeAffectedColumns(External);
    TestTrue(TEXT("Anvil material usage still refreshes the saved column"), AnvilColumns.Num() == 1 && AnvilColumns[0] == AnvilColumn);
    TestTrue(TEXT("The same reply refreshes the native column separately"), ExternalColumns.Num() == 1 && ExternalColumns[0] == ExternalOnly);
    return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FExternalNativeWireTest, "MinecraftVoxelClipmap.ExternalLod.StrictWire",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FExternalNativeWireTest::RunTest(const FString& Parameters)
{
    const auto Config = TestConfig(EExternalLodSource::DistantHorizons);
    FExternalLodDictionary Dict;
    Dict.Blocks.Add(17, TEXT("minecraft:oak_stairs[facing=north,half=top,shape=straight,waterlogged=true]"));
    Dict.Biomes.Add(3, TEXT("minecraft:warm_ocean"));

    auto Configure = Header(EExternalLodRecord::Configure, Config.Source, 0, 3, 0, FIntVector(0, -64, 0), 0, 384, 0, 256);
    Write(Configure, uint16(19));
    Write(Configure, uint16(0));
    const ANSICHAR Dimension[] = "minecraft:overworld";
    Configure.Append(reinterpret_cast<const uint8*>(Dimension), UE_ARRAY_COUNT(Dimension) - 1);
    SetUsed(Configure);
    FExternalLodDecoded Scene;
    TestTrue(TEXT("Exact world dimension accepted"), DecodeExternalLodRecord(Configure, Config, Dict, Scene));
    constexpr int32 RecordFlagsOffset = 7;
    Configure[RecordFlagsOffset] = ExternalLodConfigureFluidCorners;
    FExternalLodDecoded CornerScene;
    TestTrue(TEXT("External source negotiates fluid corners per epoch"), DecodeExternalLodRecord(Configure, Config, Dict, CornerScene));
    TestEqual(TEXT("The Configure flag is decoded"), CornerScene.Flags, ExternalLodConfigureFluidCorners);
    constexpr int32 SourceOffset = 5;
    Configure[SourceOffset] = uint8(EExternalLodSource::Builtin);
    FExternalLodDecoded Builtin;
    TestFalse(TEXT("Builtin cannot request external fluid corners"), DecodeExternalLodRecord(Configure, Config, Dict, Builtin));
    Configure[RecordFlagsOffset] = 0;
    Configure[SourceOffset] = uint8(Config.Source);
    Configure.Last() = 'x';
    FExternalLodDecoded WrongWorld;
    TestFalse(TEXT("Other world dimension rejected"), DecodeExternalLodRecord(Configure, Config, Dict, WrongWorld));

    auto Page = Header(EExternalLodRecord::Upsert, Config.Source, 8, 3, 2, FIntVector(-2048, -64, 0), 8, 384);
    Write(Page, uint16(3));
    Write(Page, FExternalLodSpan{65, 67, 17, 3, 0xDB, 1, 0});
    Write(Page, FExternalLodSpan{67, 72, 17, 3, 0xCE, 3, 3584});
    Write(Page, FExternalLodSpan{72, 90, 0, 3, 0x0F, 0, 0});
    Write(Page, uint16(ExternalLodMissingColumn));
    for (int32 I = 2; I < 64; ++I) Write(Page, uint16(0));
    SetUsed(Page);
    FExternalLodDecoded Accepted;
    if (!TestTrue(TEXT("Native DH page accepted"), DecodeExternalLodRecord(Page, Config, Dict, Accepted))) return false;
    TestEqual(TEXT("Native horizontal spacing is unchanged"), Accepted.Page.Step(), 256);
    TestEqual(TEXT("Water and waterlogged block state share a segment"), Accepted.Page.Spans[1].Flags, uint8(3));
    TestEqual(TEXT("Both lights are retained"), Accepted.Page.Spans[1].Light, uint8(0xCE));
    TestEqual(TEXT("The bottom did not disappear"), Accepted.Page.Waterbed, int64(1));
    TestEqual(TEXT("Known empty and missing remain distinct"), Accepted.Page.Empty, int64(62));
    TestEqual(TEXT("Explicit no coverage"), Accepted.Page.Missing, int64(1));
    auto CornerConfig = Config;
    CornerConfig.bFluidCorners = true;
    constexpr int32 FirstSpanFlags = ExternalLodRecordHeaderBytes + 2 + 13;
    Page[FirstSpanFlags] = ExternalLodCornerSolid | 1;
    FExternalLodDecoded CornerPage, LegacyPage, ConflictingFlags;
    TestFalse(TEXT("A legacy epoch rejects the additional span bit"), DecodeExternalLodRecord(Page, Config, Dict, LegacyPage));
    if (!TestTrue(TEXT("A negotiated epoch accepts the corner solidity bit"), DecodeExternalLodRecord(Page, CornerConfig, Dict, CornerPage)))
        return false;
    TestTrue(TEXT("A dry solid blocks an averaging sample"), CornerPage.Page.Spans[0].IsCornerSolid());
    Page[FirstSpanFlags + sizeof(FExternalLodSpan)] = ExternalLodCornerSolid | 3;
    TestFalse(TEXT("A water span cannot also be an excluded dry solid"), DecodeExternalLodRecord(Page, CornerConfig, Dict, ConflictingFlags));
    Page[FirstSpanFlags] = 1;
    Page[FirstSpanFlags + sizeof(FExternalLodSpan)] = 3;
    Page[ExternalLodRecordHeaderBytes + 2 + 4] = 18;
    FExternalLodDecoded MissingDict;
    TestFalse(TEXT("Undefined block reference rejected"), DecodeExternalLodRecord(Page, Config, Dict, MissingDict));
    Page.SetNum(ExternalLodRecordHeaderBytes + 5);
    FExternalLodDecoded Truncated;
    TestFalse(TEXT("Used byte count cannot read beyond the slot"), DecodeExternalLodRecord(Page, Config, Dict, Truncated));
    return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FExternalDhCompactPageTest, "MinecraftVoxelClipmap.ExternalLod.DhCompactPages",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FExternalDhCompactPageTest::RunTest(const FString&)
{
    auto Config = TestConfig(EExternalLodSource::DistantHorizons);
    Config.bFluidCorners = true;
    constexpr uint32 Bed = 0xf123fedcu, Water = 0xabcdef01u, Biome = 0x81234567u;
    FExternalLodDictionary Dict;
    Dict.Blocks.Add(Bed, TEXT("minecraft:sand"));
    Dict.Blocks.Add(Water, TEXT("minecraft:water[level=0]"));
    Dict.Biomes.Add(Biome, TEXT("minecraft:warm_ocean"));
    MinecraftAnvil::FDynamicMaterialRegistry Registry;
    Registry.BeginScene();
    Registry.ApplyBlock(TEXT("minecraft:sand"), MinecraftAnvil::FBlockMaterial{});
    Registry.ApplyBiome(TEXT("minecraft:warm_ocean"),
        MinecraftAnvil::FBiomeColors{FLinearColor::Green, FLinearColor::Green, FLinearColor::Blue});

    auto Wire = Header(EExternalLodRecord::Upsert, Config.Source, 0, 3, 2, FIntVector(-8, -64, -8), 8, 384);
    for (int32 Index = 0; Index < 64; ++Index)
    {
        if (Index == 2 || Index == 29) Write(Wire, ExternalLodMissingColumn);
        else if (Index == 1 || Index == 63) Write(Wire, uint16(0));
        else if (Index == 30)
        {
            Write(Wire, uint16(3));
            // The same block/biome pair can have distinct flags and water heights.
            Write(Wire, FExternalLodSpan{7, 133, Bed, Biome, 0xef, 1, 0});
            Write(Wire, FExternalLodSpan{135, 136, Bed, Biome, 0x08, 3, 2048});
            Write(Wire, FExternalLodSpan{137, 300, 0, Biome, 0xa2, 0, 0});
        }
        else
        {
            Write(Wire, uint16(3));
            Write(Wire, FExternalLodSpan{0, 134, Bed, Biome, 0xc6, 1 | ExternalLodCornerSolid, 0});
            Write(Wire, FExternalLodSpan{134, 136, Water, Biome, uint8(Index & 1 ? 0x2f : 0x6b), 2, 3584});
            Write(Wire, FExternalLodSpan{136, 384, 0, Biome, 0xff, 0, 0});
        }
    }
    SetUsed(Wire);
    FExternalLodDecoded Raw;
    if (!TestTrue(TEXT("Decode the native water/waterbed wire fixture"), DecodeExternalLodRecord(Wire, Config, Dict, Raw)))
        return false;
    auto Packed = Raw.Page;
    if (!TestTrue(TEXT("DH fixture uses compact storage"), Packed.CompactDistantHorizons())) return false;
    TestEqual(TEXT("Raw column allocation returned"), Packed.Columns.GetAllocatedSize(), SIZE_T(0));
    TestEqual(TEXT("Raw span allocation returned"), Packed.Spans.GetAllocatedSize(), SIZE_T(0));
    TestTrue(TEXT("Complete page reservation falls below half the raw fixture"), Packed.GetBytes() * 2 < Raw.Page.GetBytes());
    TestTrue(TEXT("Material dependencies survive unchanged"), Packed.MaterialKeys == Raw.Page.MaterialKeys);
    TestTrue(TEXT("Raw and compact pages compare semantically"), Packed.HasSameContents(Raw.Page));
    auto Repeated = Raw.Page;
    Repeated.CompactDistantHorizons();
    TestTrue(TEXT("Repeated wire data is encoded identically"), Packed.HasSameContents(Repeated));
    auto Different = Raw.Page;
    Different.Spans.Last().Light ^= 0x10;
    Different.CompactDistantHorizons();
    TestFalse(TEXT("A block-light-only change invalidates the page"), Packed.HasSameContents(Different));
    for (int32 Probe = 0; Probe < 64; ++Probe)
    {
        const int32 Index = (19 + 37 * Probe) & 63;
        auto Input = Raw.Page.ReadColumn(Index);
        auto Output = Packed.ReadColumn(Index);
        TestEqual(TEXT("Random access preserves missing, known-empty and occupied counts"), Output.GetCount(), Input.GetCount());
        while (Input.HasSpans() && Output.HasSpans())
            TestTrue(TEXT("Exact endpoints, states, biomes, two lights, and water metadata"), Output.Next() == Input.Next());
    }

    const auto Known = MakeExternalLodCoverageSnapshot(Packed);
    if (TestTrue(TEXT("Partial compact page has a coverage snapshot"), Known.IsValid()))
    {
        const auto Words = Known->View().KnownColumns;
        if (TestEqual(TEXT("DH coverage uses one word"), Words.Num(), 1))
            TestEqual(TEXT("Known air remains distinct from missing sites"), Words[0], MAX_uint64 ^ (1ull << 2) ^ (1ull << 29));
    }

    FExternalLodPage Coarse;
    Coarse.Key = {FIntVector(-16, -64, -16), 1};
    Coarse.Width = Coarse.Depth = 8;
    Coarse.Height = 384;
    Coarse.Columns.Init({0, ExternalLodMissingColumn}, 64);
    for (int32 Column = 0; Column < 64; ++Column)
        AddColumn(Coarse, Column, {{0, 134, Bed, Biome, 0x94, 1, 0}, {134, 384, 0, Biome, 0x0f, 0, 0}});
    auto CompactCoarse = Coarse;
    CompactCoarse.CompactDistantHorizons();
    const FExternalLodPage* RawNeighbors[] = {&Raw.Page, &Coarse};
    const FExternalLodPage* PackedNeighbors[] = {&Packed, &CompactCoarse};
    for (int32 Index : {0, 1})
    {
        const auto Baseline = BuildExternalLodPage(Config, *RawNeighbors[Index], RawNeighbors, Dict, &Registry);
        const auto Actual = BuildExternalLodPage(Config, *PackedNeighbors[Index], PackedNeighbors, Dict, &Registry);
        TestTrue(TEXT("Fixture exercises nonempty production geometry"), Baseline.SolidFaces > 0);
        TestEqual(TEXT("Solid output matches"), Actual.SolidFaces, Baseline.SolidFaces);
        TestEqual(TEXT("Water output matches"), Actual.WaterFaces, Baseline.WaterFaces);
        TestEqual(TEXT("Water slope output matches"), Actual.SlopedWaterFaces, Baseline.SlopedWaterFaces);
        TestEqual(TEXT("Cross-detail mesh bounds match"), Actual.WorldBounds, Baseline.WorldBounds);
        if (!TestEqual(TEXT("Same native packed parts"), Actual.Pieces.Num(), Baseline.Pieces.Num())) continue;
        for (int32 Part = 0; Part < Actual.Pieces.Num(); ++Part)
        {
            const auto& Expected = Baseline.Pieces[Part];
            const auto& Observed = Actual.Pieces[Part];
            if (TestEqual(TEXT("Native packed word count matches"), Observed.Quads.Num(), Expected.Quads.Num()))
                TestTrue(TEXT("Fine/coarse water seams and light words match exactly"),
                    FMemory::Memcmp(Observed.Quads.GetData(), Expected.Quads.GetData(), Expected.GetQuadBytes()) == 0);
        }
    }
    AddInfo(FString::Printf(TEXT("DH compact fixture: %lld -> %lld B; packed allocation %llu B"), Raw.Page.GetBytes(),
        Packed.GetBytes(), uint64(Packed.PackedColumns.GetAllocatedSize())));
    return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FExternalDhCompactLimitsTest, "MinecraftVoxelClipmap.ExternalLod.DhCompactLimits",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FExternalDhCompactLimitsTest::RunTest(const FString&)
{
    FExternalLodPage Raw;
    Raw.Width = Raw.Depth = 8;
    Raw.Height = 1024;
    for (int32 Column = 0; Column < 64; ++Column)
    {
        Raw.Columns.Add({Raw.Spans.Num(), 6});
        Raw.Spans.Add({0, 512, 1, 0xadef1234u, 0x69, 1, 0});
        for (int32 Index = 0; Index < 5; ++Index)
        {
            const uint16 Begin = uint16(512 + Index);
            Raw.Spans.Add({Begin, Index == 4 ? uint16(1024) : uint16(Begin + 1),
                uint32(Column * 5 + Index) | 0xfafe0000u, 0xadef1234u, uint8(0x80 + Column), 2, uint16(4096 - Index)});
        }
    }
    Raw.Covered = 64;
    auto Wide = Raw;
    if (!TestTrue(TEXT("Page admits more than 256 complete materials and wider span words"), Wide.CompactDistantHorizons()))
        return false;
    TestTrue(TEXT("Wide material, light and length indices round trip"), Wide.HasSameContents(Raw));
    auto Last = Wide.ReadColumn(63);
    for (int32 At = 0; At < 6; ++At)
        TestTrue(TEXT("Last column retrieves exact high material index and water height"), Last.Next() == Raw.Spans[63 * 6 + At]);

    FExternalLodPage TooWide;
    TooWide.Width = TooWide.Depth = 8;
    TooWide.Height = 1024;
    for (int32 Column = 0; Column < 64; ++Column)
    {
        TooWide.Columns.Add({TooWide.Spans.Num(), 400});
        for (int32 Index = 0; Index < 400; ++Index)
            TooWide.Spans.Add({uint16(Index * 2), uint16(Index * 2 + 1), 1, 3, 0x88, 1, 0});
    }
    TooWide.Covered = 64;
    const int64 RawAllocation = TooWide.GetBytes();
    TestFalse(TEXT("A legal wide byte stream retains its full raw representation"), TooWide.CompactDistantHorizons());
    TestEqual(TEXT("Raw fallback is still fully accounted"), TooWide.GetBytes(), RawAllocation);
    auto RawLast = TooWide.ReadColumn(63);
    for (int32 At = 0; At < 400; ++At)
        TestTrue(TEXT("Raw fallback preserves all explicitly gapped spans"), RawLast.Next() == TooWide.Spans[63 * 400 + At]);

    auto Voxy = VoxyPage(FIntVector(0, -64, 0), 0);
    AddColumn(Voxy, 0, {{1, 2, 1, 1, 0x21, 1, 0}});
    TestFalse(TEXT("Voxy geometry cannot enter the DH representation"), Voxy.CompactDistantHorizons());
    return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FExternalVoxyCompactPageTest, "MinecraftVoxelClipmap.ExternalLod.VoxyCompactPage",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FExternalVoxyCompactPageTest::RunTest(const FString&)
{
    auto Config = TestConfig(EExternalLodSource::Voxy);
    Config.bFluidCorners = Config.bVoxyModels = true;
    constexpr uint32 State = 0xfffffu, Biome = 0x7ffu, WideState = 0xf1234567u, WideBiome = 0xd1234567u;
    FExternalLodDictionary Dict;
    Dict.Blocks.Add(State, TEXT("minecraft:sand"));
    Dict.Blocks.Add(WideState, TEXT("minecraft:dirt"));
    Dict.Biomes.Add(Biome, TEXT("minecraft:warm_ocean"));
    Dict.Biomes.Add(WideBiome, TEXT("minecraft:river"));
    const auto MakeWire = [&Config](uint8 Detail, uint64 Revision, uint32 BlockKey, uint32 BiomeKey, bool bUnaligned)
    {
        const uint16 Step = uint16(1u << Detail);
        const uint16 Height = uint16(32 * Step);
        auto Wire = Header(EExternalLodRecord::Upsert, Config.Source, Detail, Config.Epoch, Revision,
            FIntVector(-Height, -Height, 0), 32, Height);
        for (int32 Index = 0; Index < 1024; ++Index)
        {
            if (Index % 17 == 2) Write(Wire, ExternalLodMissingColumn);
            else if (Index % 4) Write(Wire, uint16(0));
            else
            {
                Write(Wire, uint16(4));
                Write(Wire, FExternalLodSpan{uint16(Step + bUnaligned), uint16(5 * Step),
                    BlockKey, BiomeKey, 0xf1, 1 | ExternalLodCornerSolid, 0});
                Write(Wire, FExternalLodSpan{uint16(5 * Step), uint16(6 * Step), 0, BiomeKey, 0x08, 2, 1});
                Write(Wire, FExternalLodSpan{uint16(7 * Step), uint16(8 * Step), BlockKey, BiomeKey, 0x10, 3, 4096});
                Write(Wire, FExternalLodSpan{uint16(14 * Step), Height, 0, BiomeKey, 0xff, 0, 0});
            }
        }
        SetUsed(Wire);
        return Wire;
    };

    for (uint8 Detail = 0; Detail <= 4; ++Detail)
    {
        FExternalLodDecoded Raw, Repeated;
        const auto Wire = MakeWire(Detail, 1, State, Biome, false);
        const auto RepeatWire = MakeWire(Detail, 2, State, Biome, false);
        if (!TestTrue(TEXT("Both revisions use the existing native Voxy wire format"),
            DecodeExternalLodRecord(Wire, Config, Dict, Raw) && DecodeExternalLodRecord(RepeatWire, Config, Dict, Repeated))) return false;
        auto Packed = Raw.Page;
        if (!TestTrue(TEXT("Eligible Voxy pages release the raw arrays"), Packed.CompactVoxy()
            && Packed.Columns.GetAllocatedSize() == 0 && Packed.Spans.GetAllocatedSize() == 0)) return false;
        TestTrue(TEXT("The resident budget charges the smaller packed allocation"), Packed.GetBytes() < Raw.Page.GetBytes());
        TestTrue(TEXT("Material dependencies remain unchanged"), Packed.MaterialKeys == Raw.Page.MaterialKeys);
        TestTrue(TEXT("Packed and raw representations compare semantically"),
            Packed.HasSameContents(Raw.Page) && Raw.Page.HasSameContents(Packed));
        TestTrue(TEXT("A new wire revision of the same page packs identically"),
            Repeated.Page.Revision != Packed.Revision && Repeated.Page.CompactVoxy() && Packed.HasSameContents(Repeated.Page));
        Repeated.Page.Flags ^= 3;
        Repeated.Page.Children ^= 0xff;
        TestTrue(TEXT("Dirty provenance and child discovery alone cannot invalidate a Voxy mesh"),
            Packed.HasSameContents(Repeated.Page));
        TestFalse(TEXT("An already compacted Voxy page cannot use the DH codec"), Packed.CompactDistantHorizons());

        auto Different = Raw.Page;
        Different.Spans[0].Light ^= 0x10;
        TestTrue(TEXT("A block-light-only change survives canonical packing"),
            Different.CompactVoxy() && !Packed.HasSameContents(Different));
        Different = Raw.Page;
        Different.Spans[1].WaterTop = 4095;
        TestTrue(TEXT("A water-height-only change survives canonical packing"),
            Different.CompactVoxy() && !Packed.HasSameContents(Different));

        for (int32 Probe = 0; Probe < 1024; ++Probe)
        {
            const int32 Index = (739 + 37 * Probe) & 1023;
            const int32 Step = Packed.Step();
            const FIntVector Origin = Packed.Key.Origin;
            auto Expected = Raw.Page.ReadColumn(Index);
            auto Actual = Packed.At(Origin.X + (Index % 32) * Step + Step - 1,
                Origin.Z + (Index / 32) * Step + Step - 1);
            TestEqual(TEXT("Random lookup preserves missing, known-empty, and occupied counts"), Actual.GetCount(), Expected.GetCount());
            TestEqual(TEXT("Coverage reads the same known bit"), Packed.IsKnownColumn(Index), Expected.IsKnown());
            while (Expected.HasSpans() && Actual.HasSpans())
                TestTrue(TEXT("Endpoints, light, flags, water height, block and biome round-trip exactly"), Actual.Next() == Expected.Next());
        }
        const auto RawCoverage = MakeExternalLodCoverageSnapshot(Raw.Page);
        const auto PackedCoverage = MakeExternalLodCoverageSnapshot(Packed);
        if (!TestTrue(TEXT("Both forms retain the partial coverage snapshot"), RawCoverage && PackedCoverage)) return false;
        const auto RawKnown = RawCoverage->View().KnownColumns;
        const auto PackedKnown = PackedCoverage->View().KnownColumns;
        TestTrue(TEXT("The coverage publication sees exactly the original known-column mask"),
            RawKnown.Num() == PackedKnown.Num()
                && FMemory::Memcmp(RawKnown.GetData(), PackedKnown.GetData(), RawKnown.Num() * sizeof(uint64)) == 0);

        auto Intervals = VoxyPage(Packed.Key.Origin, Detail);
        for (int32 Begin = 0; Begin < 32; ++Begin)
        {
            for (int32 End = Begin + 1; End <= 32; ++End)
            {
                const int32 At = Intervals.Spans.Num();
                const uint8 Flags = uint8(At % 6);
                const uint16 Top = (Flags & 2) ? ((At & 1) ? 1 : ExternalLodWaterUnits) : 0;
                Intervals.Columns[At] = {At, 1};
                Intervals.Spans.Add({uint16(Begin << Detail), uint16(End << Detail), Flags ? State : 0u,
                    Biome, uint8((At & 3) << 4), Flags, Top});
            }
        }
        Intervals.Covered = Intervals.Spans.Num();
        Intervals.Missing = Intervals.NumColumns() - Intervals.Covered;
        for (int32 At = Intervals.Spans.Num(); At < Intervals.NumColumns(); ++At)
            Intervals.Columns[At].First = Intervals.Spans.Num();
        auto IndexedIntervals = Intervals;
        TestTrue(TEXT("All 528 sample intervals and legal flag combinations survive each Voxy detail level"),
            IndexedIntervals.CompactVoxy() && IndexedIntervals.PackedColumns[VoxyColumnPacking::StrideOffset] == 2
                && IndexedIntervals.HasSameContents(Intervals));

        if (Detail == 0)
        {
            auto MeshConfig = Config;
            MeshConfig.bVoxyModels = false;
            MinecraftAnvil::FDynamicMaterialRegistry Registry;
            Registry.BeginScene();
            Registry.ApplyBlock(TEXT("minecraft:sand"), MinecraftAnvil::FBlockMaterial{});
            Registry.ApplyBiome(TEXT("minecraft:warm_ocean"),
                MinecraftAnvil::FBiomeColors{FLinearColor::Green, FLinearColor::Green, FLinearColor::Blue});
            const FExternalLodPage* RawNeighbors[] = {&Raw.Page};
            const FExternalLodPage* PackedNeighbors[] = {&Packed};
            const auto Base = BuildExternalLodPage(MeshConfig, Raw.Page, RawNeighbors, Dict, &Registry);
            const auto Mesh = BuildExternalLodPage(MeshConfig, Packed, PackedNeighbors, Dict, &Registry);
            TestTrue(TEXT("This fixture builds solid and water geometry"), Base.SolidFaces > 0 && Base.WaterFaces > 0);
            TestEqual(TEXT("Water face count is unchanged"), Mesh.WaterFaces, Base.WaterFaces);
            TestEqual(TEXT("Solid face count is unchanged"), Mesh.SolidFaces, Base.SolidFaces);
            TestEqual(TEXT("World bounds are unchanged"), Mesh.WorldBounds, Base.WorldBounds);
            if (!TestEqual(TEXT("Same upload parts"), Mesh.Pieces.Num(), Base.Pieces.Num())) return false;
            for (int32 Part = 0; Part < Mesh.Pieces.Num(); ++Part)
            {
                const auto& Actual = Mesh.Pieces[Part];
                const auto& Expected = Base.Pieces[Part];
                TestTrue(TEXT("Geometry and lighting upload words are identical"),
                    Actual.Quads.Num() == Expected.Quads.Num()
                        && FMemory::Memcmp(Actual.Quads.GetData(), Expected.Quads.GetData(), Expected.GetQuadBytes()) == 0);
            }
        }
    }

    for (int32 Probe = 0; Probe < 3; ++Probe)
    {
        auto WideConfig = Config;
        WideConfig.bVoxyModels = Probe != 2;
        FExternalLodDecoded Raw;
        const auto Wire = MakeWire(4, 1, Probe == 0 ? WideState : State, Probe == 1 ? WideBiome : Biome, Probe == 2);
        if (!TestTrue(TEXT("Wide IDs and legacy misaligned spans remain legal v30 inputs"),
            DecodeExternalLodRecord(Wire, WideConfig, Dict, Raw))) return false;
        const int64 BeforeBytes = Raw.Page.GetBytes();
        const auto Before = Raw.Page;
        TestFalse(TEXT("The raw arrays stay in use when a field cannot be packed"), Raw.Page.CompactVoxy());
        TestTrue(TEXT("Raw fallback preserves exact spans, offsets and budget"),
            Raw.Page.PackedColumns.IsEmpty() && Raw.Page.HasSameContents(Before) && Raw.Page.GetBytes() == BeforeBytes);
    }

    auto Dense = VoxyPage(FIntVector(0, -512, 0), 4);
    Dense.Covered = Dense.NumColumns();
    Dense.Spans.Reserve(Dense.NumColumns() * 32);
    for (auto& Column : Dense.Columns)
    {
        Column = {Dense.Spans.Num(), 32};
        for (int32 Sample = 0; Sample < 32; ++Sample)
            Dense.Spans.Add({uint16(Sample * 16), uint16((Sample + 1) * 16), State, Biome, 0xff, 3, 4096});
    }
    auto PackedDense = Dense;
    TestTrue(TEXT("All 32,768 spans and the final column offset fit exactly"),
        PackedDense.CompactVoxy() && PackedDense.HasSameContents(Dense));

    // An odd number of records leaves the 24-bit palette deliberately unaligned.
    // The last reference in the 65-entry fixture is the first one needing bit 16.
    for (const int32 Looks : {64, 65, 321, 4095})
    {
        auto Raw = VoxyPage(FIntVector(-32, 0, -32), 0);
        Raw.Covered = Raw.NumColumns();
        for (int32 Index = 0; Index < Raw.NumColumns(); ++Index)
        {
            const uint16 Count = Index == Raw.NumColumns() - 1 ? 3 : 4;
            Raw.Columns[Index] = {Raw.Spans.Num(), Count};
            for (int32 At = 0; At < Count; ++At)
            {
                const int32 Look = Raw.Spans.Num() % Looks;
                const bool bWater = (Look & 1) != 0;
                Raw.Spans.Add({uint16(At * 8), uint16(At * 8 + 1 + (Index & 7)),
                    State - uint32(Look >> 8), Biome, uint8(Look), uint8(bWater ? 3 : 5),
                    uint16(bWater ? ExternalLodWaterUnits - Look : 0)});
            }
        }
        auto A = Raw, B = Raw;
        const int64 FixedBytes = A.GetBytes() - int64(A.Columns.GetAllocatedSize() + A.Spans.GetAllocatedSize());
        if (!TestTrue(TEXT("Each fixture compacts independently"), A.CompactVoxy() && B.CompactVoxy())) return false;
        const int32 Stride = A.PackedColumns[VoxyColumnPacking::StrideOffset];
        TestEqual(TEXT("Palette width adapts or falls back to the original 64-bit record"),
            Stride, Looks == 64 ? 2 : Looks == 4095 ? 8 : 3);
        TestTrue(TEXT("Both independent encodings and a second compact are canonical"),
            A.CompactVoxy() && A.PackedColumns == B.PackedColumns && Raw.HasSameContents(A) && B.HasSameContents(Raw));
        TestEqual(TEXT("GetBytes charges the exact retained allocation including palette and slack"),
            A.GetBytes(), FixedBytes + int64(A.PackedColumns.GetAllocatedSize()));
        TArray<uint8> Direct;
        Direct.SetNumZeroed(VoxyColumnPacking::SpanOffset + Raw.Spans.Num() * int32(sizeof(uint64)));
        TestTrue(TEXT("Typical indexed pages save at least 40 percent, an outlier pays no extra bytes"),
            Stride == 8 ? A.PackedColumns.GetAllocatedSize() == Direct.GetAllocatedSize()
                        : A.PackedColumns.GetAllocatedSize() * 5 <= Direct.GetAllocatedSize() * 3);
        AddInfo(FString::Printf(TEXT("Voxy fixture spans=%d appearances=%d stride=%d directAllocated=%llu packedAllocated=%llu"),
            Raw.Spans.Num(), Looks, Stride, uint64(Direct.GetAllocatedSize()), uint64(A.PackedColumns.GetAllocatedSize())));
    }

    for (int32 Probe = 0; Probe < 5; ++Probe)
    {
        auto Bad = Dense;
        if (Probe == 0) Bad.Columns.Last().First--;
        if (Probe == 1) Bad.Columns.Last().Count++;
        if (Probe == 2) Bad.Spans.Last().Begin = 0;
        if (Probe == 3) Bad.Spans.Last().Flags |= 8;
        if (Probe == 4) Bad.Spans.Last().WaterTop = ExternalLodWaterUnits + 1;
        const auto Before = Bad;
        const int64 BeforeBytes = Bad.GetBytes();
        TestTrue(TEXT("A late validation error cannot install a partial palette or free the original arrays"),
            !Bad.CompactVoxy() && Bad.PackedColumns.IsEmpty() && Bad.HasSameContents(Before) && Bad.GetBytes() == BeforeBytes);
    }
    return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDhSolidRangesTest, "MinecraftVoxelClipmap.ExternalLod.DhSolidRanges",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FDhSolidRangesTest::RunTest(const FString&)
{
    const FBox Bounds(FVector(-200, -300, -100), FVector(-100, -200, 0));
    FClipmapRingBrick Brick{Bounds, 0, 466, EChannel::Solid, 2, {64, 129, 229, 293, 400, 466}};
    auto Check = [&](const FVector* Eye, uint32 Expected)
    {
        uint32 Faces = 0, End = 0, Blocks = 0;
        Brick.VisitRanges(Eye, [&](uint32 From, uint32 To)
        {
            TestTrue(TEXT("Non-overlapping visible ranges stay within the brick"), From >= End && From < To && To <= Brick.NumQuads);
            End = To;
            Blocks += FMath::DivideAndRoundUp(To - From, ClipmapVisibleQuadsPerBlock);
            for (int32 I = 0; I < 6; ++I)
            {
                if (From <= (I ? Brick.FaceEnds[I - 1] : 0u) && To >= Brick.FaceEnds[I]) Faces |= 1u << I;
            }
        });
        TestEqual(TEXT("Visible faces follow the MC to UE transform"), Faces, Expected);
        TestTrue(TEXT("View filtering cannot add visible blocks"),
            Blocks <= FMath::DivideAndRoundUp(Brick.NumQuads, ClipmapVisibleQuadsPerBlock));
    };
    const FVector Above(0, -400, 100), Below(-400, 0, -200), Edge(-99.5, -300.5, 0.5);
    Check(&Above, 0x15);
    Check(&Below, 0x2a);
    Check(&Edge, 0x3f);
    Check(nullptr, 0x3f);
    Brick.FaceEnds[5] = 0;
    Check(&Above, 0x3f);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FExternalDhSolidQuadEncodingTest, "MinecraftVoxelClipmap.ExternalLod.DhSolidQuadEncoding",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FExternalDhSolidQuadEncodingTest::RunTest(const FString&)
{
    constexpr int32 Units = ExternalLodWaterUnits;
    const FPackedClipmapQuad Visual{0x117acdu | ExternalLodQuadWaterReceiver, uint32(EFace::PositiveY) | (0xdeu << 3)};
    const FIntVector Edge(128, int32(MAX_uint16) * Units, 128);
    TestTrue(TEXT("The d4 endpoint and all 16 Y bits are representable at once"),
        CanPackExternalLodDhSolid(4, FIntVector::ZeroValue, Edge, Visual));
    TestFalse(TEXT("A coarser native cell keeps its wide encoding"),
        CanPackExternalLodDhSolid(5, FIntVector::ZeroValue, Edge, Visual));
    TestFalse(TEXT("Out-of-domain X/Z keep the wide encoding"),
        CanPackExternalLodDhSolid(4, FIntVector::ZeroValue, Edge + FIntVector(1, 0, 1), Visual));
    TestFalse(TEXT("A fractional native height keeps every Q12 bit"),
        CanPackExternalLodDhSolid(4, FIntVector(0, 1, 0), Edge, Visual));
    TestFalse(TEXT("A lowered or sloped water face keeps all native words"),
        CanPackExternalLodDhSolid(4, FIntVector::ZeroValue, Edge, {Visual.Word0 | ExternalLodQuadWaterHeights, Visual.Word1}));
    TestFalse(TEXT("Even a full-height water face stays wide"),
        CanPackExternalLodDhSolid(4, FIntVector::ZeroValue, Edge, {Visual.Word0, Visual.Word1 | (1u << 31)}));
    TestFalse(TEXT("Voxy model bits cannot enter the solid encoder"),
        CanPackExternalLodDhSolid(4, FIntVector::ZeroValue, Edge, {Visual.Word0 | ExternalLodQuadVoxyModel, Visual.Word1}));

    const auto Limits = PackExternalLodDhSolidBounds(FIntVector(0, Units, 17), Edge);
    TestEqual(TEXT("The four horizontal endpoints occupy independent bytes"), Limits.Word0, 0x80801100u);
    TestEqual(TEXT("Whole-block Y endpoints occupy independent halfwords"), Limits.Word1, 0xffff0001u);

    // A mixed upload crosses the visible block boundary of 64 logical faces.
    // The two formats share a piece, hence the wide brick starts at word 130.
    FExternalLodMesh Candidate;
    Candidate.Key = {FIntVector(-128, -64, -128), 4};
    Candidate.WorldBounds = FBox(FVector(-12800, 0, -4800), FVector(0, 12800, -4700));
    auto& Part = Candidate.Pieces.AddDefaulted_GetRef();
    const FIntVector Min(0, 16 * Units, 0), Max(128, 16 * Units, 128);
    constexpr int32 SolidCount = ClipmapVisibleQuadsPerBlock + 1;
    for (int32 Index = 0; Index < SolidCount; ++Index)
    {
        Part.Quads.Add(PackExternalLodDhSolidBounds(Min, Max));
        Part.Quads.Add({Visual.Word0, Visual.Word1 | (uint32(Index) << 21)});
    }
    Part.Bricks.Add({{Candidate.Key.Origin, ClipmapNativeDhSolidBrick}, FBox3f(ForceInit), 0, SolidCount, EChannel::Solid});
    Part.Bricks.Add({{Candidate.Key.Origin, ClipmapNativeWideBrick}, FBox3f(ForceInit), Part.Quads.Num(), 1, EChannel::Water});
    Part.Quads.Add({0, 0});
    Part.Quads.Add({128, 128});
    Part.Quads.Add({17 * Units, 17 * Units});
    Part.Quads.Add({0xabcdeu, uint32(EFace::PositiveY) | (1u << 31)});
    FPackedClipmapQuad Wide[ExternalLodQuadStride];
    const auto* LastSolid = ReadExternalLodQuad(Part, Part.Bricks[0], SolidCount - 1, Wide);
    TestEqual(TEXT("Tail solid keeps its large positive extent"), LastSolid[1].Word0, 128u);
    TestEqual(TEXT("Tail solid keeps its exact Q12 section boundary"), LastSolid[2].Word0, 16u * Units);
    TestEqual(TEXT("Tail solid preserves both visual words"), LastSolid[3].Word1, Visual.Word1 | (64u << 21));
    TestEqual(TEXT("Wide brick address stays in storage words"), Part.Bricks[1].FirstQuad, 130);
    const auto* Water = ReadExternalLodQuad(Part, Part.Bricks[1], 0, Wide);
    TestEqual(TEXT("A wide face after the compact tail reads its own material word"), Water[3].Word0, 0xabcdeu);

    TMap<FIntPoint, uint32> Mask;
    const FIntRect Draw(-8, -8, 0, 0);
    for (int32 Z = -8; Z < 0; ++Z)
        for (int32 X = -8; X < 0; ++X)
            Mask.Add(FIntPoint(X, Z), 3u);
    TestFalse(TEXT("Inward selection masks compact boundary faces and wide water"), HasExternalLodDrawableFace(Candidate, Draw, Mask, -64));
    Mask.FindChecked(FIntPoint(-1, -1)) = 2u;
    TestTrue(TEXT("The open section underneath the merged compact face is drawable"), HasExternalLodDrawableFace(Candidate, Draw, Mask, -64));
    Mask.FindChecked(FIntPoint(-1, -1)) = 1u;
    TestTrue(TEXT("A visible wide face survives a fully masked compact brick"), HasExternalLodDrawableFace(Candidate, Draw, Mask, -64));

    const FClipmapArenaAllocation Allocation{nullptr, {ClipmapArenaPageBytes, ClipmapArenaPageBytes}, {8, 2}};
    FClipmapArenaUpload Upload(Allocation, FPackedTileMesh(Part));
    TestEqual(TEXT("Arena upload preserves the compact native shader marker"), Upload.Bricks[0].SignedVoxelSize, ClipmapNativeDhSolidBrick);
    TestEqual(TEXT("Arena upload preserves the wide native shader marker"), Upload.Bricks[1].SignedVoxelSize, ClipmapNativeWideBrick);

    const auto Config = TestConfig(EExternalLodSource::DistantHorizons);
    FExternalLodDictionary Dictionary;
    Dictionary.Blocks.Add(1, TEXT("minecraft:sand"));
    Dictionary.Blocks.Add(2, TEXT("minecraft:water[level=0]"));
    for (uint8 Detail : {uint8(4), uint8(5)})
    {
        FExternalLodPage Page;
        Page.Key = {FIntVector(-(8 << Detail), -64, 0), Detail};
        Page.Width = Page.Depth = 8;
        Page.Height = 384;
        Page.Columns.Init({0, ExternalLodMissingColumn}, 64);
        AddColumn(Page, 63, {{0, 134, 1, 0, 0xbd, 1, 0}, {134, 135, 2, 0, 0x57, 2, 3584}});
        const FExternalLodPage* Neighbors[] = {&Page};
        const auto Mesh = BuildExternalLodPage(Config, Page, Neighbors, Dictionary, nullptr);
        if (!TestEqual(TEXT("Two native formats share the same arena allocation"), Mesh.Pieces.Num(), 1)) continue;
        const int32 SolidStride = Detail == 4 ? ClipmapNativeDhSolidQuadWords : ClipmapNativeWideQuadWords;
        const auto& Piece = Mesh.Pieces[0];
        TestTrue(TEXT("Fixture has both native solid and water"), Mesh.SolidFaces > 0 && Mesh.WaterFaces > 0);
        TestEqual(TEXT("Mesher uses 16 bytes only for the eligible solid channel"), Piece.Quads.Num(),
            Mesh.SolidFaces * SolidStride + Mesh.WaterFaces * ClipmapNativeWideQuadWords);
        const auto Budget = Piece.GetQuadBytes() - 1;
        const auto TooSmall = BuildExternalLodPage(Config, Page, Neighbors, Dictionary, nullptr, Budget);
        TestEqual(TEXT("Staging checks the encoded bytes rather than logical face count"), TooSmall.PackedBudgetExceededBytes, Budget + 1);
    }
    return !HasAnyErrors();
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FExternalDhLeafOcclusionTest, "MinecraftVoxelClipmap.ExternalLod.DhLeafOcclusion",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FExternalDhLeafOcclusionTest::RunTest(const FString&)
{
    MinecraftAnvil::FDynamicMaterialRegistry Registry;
    Registry.BeginScene();
    MinecraftAnvil::FBlockMaterial Leaves;
    Leaves.Tint = MinecraftAnvil::ETint::Foliage;
    Leaves.bIsOpaque = false;
    Leaves.bVegetation = true;
    FExternalLodDictionary Dict;
    for (uint32 State = 2; State <= 4; ++State)
    {
        const FString Name = FString::Printf(TEXT("minecraft:birch_leaves[distance=%u,persistent=false,waterlogged=false]"), State);
        Dict.Blocks.Add(State, Name);
        Registry.ApplyBlock(Name, Leaves);
    }
    Dict.Blocks.Add(1, TEXT("minecraft:stone"));
    Dict.Blocks.Add(5, TEXT("minecraft:water[level=0]"));
    Registry.ApplyBlock(TEXT("minecraft:stone"), MinecraftAnvil::FBlockMaterial{});
    Dict.Biomes.Add(1, TEXT("minecraft:forest"));
    Dict.Biomes.Add(2, TEXT("minecraft:birch_forest"));
    const MinecraftAnvil::FBiomeColors Forest{FLinearColor::Green, FLinearColor(0.17f, 0.48f, 0.12f), FLinearColor::Blue};
    const MinecraftAnvil::FBiomeColors Birch{FLinearColor::Green, FLinearColor(0.22f, 0.55f, 0.15f), FLinearColor::Blue};
    Registry.ApplyBiome(TEXT("minecraft:forest"), Forest);
    Registry.ApplyBiome(TEXT("minecraft:birch_forest"), Birch);

    for (const auto Source : {EExternalLodSource::DistantHorizons, EExternalLodSource::Voxy})
    {
        const bool bDh = Source == EExternalLodSource::DistantHorizons;
        FExternalLodPage Page;
        Page.Key.Origin = bDh ? FIntVector(192, -64, 104) : FIntVector(192, 64, 96);
        Page.Width = Page.Depth = bDh ? 8 : 32;
        Page.Height = bDh ? 384 : 32;
        Page.Columns.Init({0, ExternalLodMissingColumn}, Page.Width * Page.Depth);
        const uint16 Lower = bDh ? 133 : 5;
        const uint16 Seam = Lower + 1;
        const uint16 Top = Lower + 2;
        const uint32 LeafZ = 110 - Page.Key.Origin.Z;
        const int32 Row = LeafZ * Page.Width;
        // These dry birch states touch at Y=70 in the DH save's columns
        // (192,110) and (193,110). Preserve distinct exterior tint and light.
        AddColumn(Page, Row, {{Lower, Seam, 3, 1, 0x00, 1, 0}, {Seam, Top, 4, 1, 0x0F, 1, 0}});
        AddColumn(Page, Row + 1, {{Lower, Seam, 2, 2, 0x42, 1, 0}, {Seam, Top, 3, 2, 0xCE, 1, 0}});
        AddColumn(Page, Row + Page.Width, {{uint16(Lower - 1), Lower, 1, 1, 0x93, 1, 0}, {Lower, Top, 5, 1, 0x71, 2, 3584}});

        const FExternalLodPage* Nearby[] = {&Page};
        const auto Mesh = BuildExternalLodPage(TestConfig(Source), Page, Nearby, Dict, &Registry);
        TestEqual(TEXT("Fixture uses prepared leaf materials"), Mesh.UnresolvedBlocks, int64(0));
        int32 InternalHorizontal = 0, InternalVertical = 0, CanopyTops = 0, WaterbedTops = 0, WaterSides = 0;
        VisitNativeQuads(Mesh, [&](const FPackedClipmapQuad* Quad)
        {
            const auto& Min = Quad[0];
            const auto& Max = Quad[1];
            const auto& Y = Quad[2];
            const auto& Visual = Quad[3];
            const EFace Face = EFace(Visual.Word1 & 7);
            const bool bWater = (Visual.Word1 >> 31) != 0;
            if (!bWater && Min.Word1 == LeafZ)
            {
                if ((Face == EFace::PositiveY || Face == EFace::NegativeY) && Y.Word0 == Seam * ExternalLodWaterUnits)
                    ++InternalHorizontal;
                if ((Face == EFace::PositiveX || Face == EFace::NegativeX) && Min.Word0 == 1)
                    ++InternalVertical;
                if (Face == EFace::PositiveY && Y.Word0 == Top * ExternalLodWaterUnits)
                {
                    ++CanopyTops;
                    const bool bForest = Min.Word0 == 0;
                    const FColor Tint = (bForest ? Forest.Foliage : Birch.Foliage).ToFColor(false);
                    const uint32 Rgb = uint32(Tint.R) | (uint32(Tint.G) << 8) | (uint32(Tint.B) << 16);
                    TestEqual(TEXT("The exterior leaf keeps its independent biome tint"), Visual.Word0 & 0xffffffu, Rgb);
                    TestEqual(TEXT("The exterior leaf keeps both light channels"), (Visual.Word1 >> 3) & 255u, bForest ? 0x0Fu : 0xCEu);
                    TestEqual(TEXT("The exterior quad occupies only its native cell"), Max.Word0 - Min.Word0, 1u);
                }
            }
            if (!bWater && Face == EFace::PositiveY && Min.Word1 == LeafZ + 1 && Y.Word0 == Lower * ExternalLodWaterUnits)
                ++WaterbedTops;
            if (bWater && Face == EFace::NegativeZ && Min.Word1 == LeafZ + 1 && Y.Word0 == Lower * ExternalLodWaterUnits)
                ++WaterSides;
        });
        TestEqual(TEXT("DH hides vertical stacks' internal surfaces and Voxy keeps its existing behavior"), InternalHorizontal, bDh ? 0 : 4);
        TestEqual(TEXT("DH hides touching leaf boxes' internal walls and Voxy keeps its existing behavior"), InternalVertical, bDh ? 0 : 4);
        TestEqual(TEXT("Both exterior canopy columns still draw"), CanopyTops, 2);
        TestEqual(TEXT("The opaque waterbed stays directly below the water"), WaterbedTops, 1);
        TestEqual(TEXT("A dry leaf does not erase the adjacent water side"), WaterSides, 1);
    }
    return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FExternalNativeWaterTest, "MinecraftVoxelClipmap.ExternalLod.WaterSurfaceAndBed",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FExternalNativeWaterTest::RunTest(const FString& Parameters)
{
    const auto Config = TestConfig(EExternalLodSource::DistantHorizons);
    FExternalLodPage Page;
    Page.Key = {FIntVector(-8, -64, 0), 0};
    Page.Width = Page.Depth = 8;
    Page.Height = 384;
    Page.Columns.Init({0, ExternalLodMissingColumn}, 64);
    for (int32 X = 0; X < 2; ++X)
        AddColumn(Page, X, {{62, 63, 1, 0, 0x95, 1, 0}, {63, 66, 2, 0, 0x5E, 2, 3584}, {66, 67, 0, 0, 0x7F, 0, 0}});
    FExternalLodDictionary Dict;
    Dict.Blocks.Add(1, TEXT("minecraft:stone"));
    Dict.Blocks.Add(2, TEXT("minecraft:water[level=0]"));
    const FExternalLodPage* Nearby[] = {&Page};
    const FExternalLodMesh Mesh = BuildExternalLodPage(Config, Page, Nearby, Dict, nullptr);
    int32 Surfaces = 0, UnderwaterGround = 0, InternalSides = 0;
    for (const auto& Piece : Mesh.Pieces)
    {
        for (const auto& Brick : Piece.Bricks)
        {
            for (int32 Face = 0; Face < Brick.QuadCount; ++Face)
            {
                FPackedClipmapQuad Wide[ExternalLodQuadStride];
                const auto* Quad = ReadExternalLodQuad(Piece, Brick, Face, Wide);
                const auto& Min = Quad[0];
                const auto& Max = Quad[1];
                const auto& Y = Quad[2];
                const uint32 Info = Quad[3].Word1;
                const EFace Direction = EFace(Info & 7);
                if (Brick.Channel == EChannel::Water && Direction == EFace::PositiveY)
                {
                    ++Surfaces;
                    TestEqual(TEXT("Surface is exactly 14/16 of upper block"), Y.Word0, 65 * 4096u + 3584u);
                    TestEqual(TEXT("Water top greedily spans both columns"), Max.Word0 - Min.Word0, 2u);
                    TestEqual(TEXT("Air receiver sky and block light intact"), int32((Info >> 3) & 255u), 0x7F);
                }
                if (Brick.Channel == EChannel::Solid && Direction == EFace::PositiveY && Y.Word0 == 63 * 4096u) ++UnderwaterGround;
                if (Brick.Channel == EChannel::Water && (Direction == EFace::PositiveX || Direction == EFace::NegativeX)
                    && Min.Word0 == 1 && Max.Word0 == 1) ++InternalSides;
            }
        }
    }
    TestEqual(TEXT("One merged water top"), Surfaces, 1);
    TestEqual(TEXT("Opaque bed stays beneath transparent water"), UnderwaterGround, 1);
    TestEqual(TEXT("Contact between two water columns has no face"), InternalSides, 0);
    return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FExternalWaterReceiverTest, "MinecraftVoxelClipmap.ExternalLod.WaterReceiver",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FExternalWaterReceiverTest::RunTest(const FString&)
{
    constexpr uint16 Bed = 14;
    constexpr uint32 SolidBlock = 1, WaterBlock = 2;
    const FExternalLodSpan Sand{Bed - 1, Bed, SolidBlock, 0, 0x4A, 1, 0};
    const FExternalLodSpan Liquid{Bed, Bed + 2, WaterBlock, 0, 0x4A, 2, 3584};
    const FExternalLodSpan Air{Bed, Bed + 1, 0, 0, 0x4A, 0, 0};
    FExternalLodDictionary Dictionary;
    Dictionary.Blocks.Add(SolidBlock, TEXT("minecraft:sand"));
    Dictionary.Blocks.Add(WaterBlock, TEXT("minecraft:water[level=0]"));
    for (const auto Source : {EExternalLodSource::Voxy, EExternalLodSource::DistantHorizons})
    {
        for (uint8 Detail : {uint8(0), uint8(1)})
        {
            FExternalLodPage Page = Source == EExternalLodSource::Voxy
                ? VoxyPage(FIntVector(0, -64, 0), Detail) : FExternalLodPage{};
            if (Source == EExternalLodSource::DistantHorizons)
            {
                Page.Key = {FIntVector(0, -64, 0), Detail};
                Page.Width = Page.Depth = 8;
                Page.Height = 384;
                Page.Columns.Init({0, ExternalLodMissingColumn}, 64);
            }
            AddColumn(Page, 0, {Sand, Liquid});
            AddColumn(Page, 1, {Sand, Liquid});
            AddColumn(Page, 2, {Sand, Air});
            AddColumn(Page, 3, {Sand, Air, {Bed + 1, Bed + 2, WaterBlock, 0, 0x4A, 2, 3584},
                {Bed + 2, Bed + 3, SolidBlock, 0, 0x4A, 1, 0}});
            const FExternalLodPage* Nearby[] = {&Page};
            const auto Mesh = BuildExternalLodPage(TestConfig(Source), Page, Nearby, Dictionary, nullptr);
            int32 WetQuadCount = 0, RoofCount = 0;
            bool FoundBed[4]{};
            VisitNativeQuads(Mesh, [&](const FPackedClipmapQuad* Quad)
            {
                const auto& Start = Quad[0];
                const auto& End = Quad[1];
                const auto& Y = Quad[2];
                const auto& Visual = Quad[3];
                const EFace Face = EFace(Visual.Word1 & 7u);
                const bool bWater = (Visual.Word1 >> 31u) != 0;
                const bool bReceiver = (Visual.Word0 & ExternalLodQuadWaterReceiver) != 0;
                if (bReceiver)
                {
                    ++WetQuadCount;
                    TestTrue(TEXT("Only the fine contiguous sand bed carries the receiver bit"), Detail == 0 && !bWater
                        && Face == EFace::PositiveY && Y.Word0 == Bed * ExternalLodWaterUnits
                        && Start.Word0 == 0 && End.Word0 == 2);
                    TestEqual(TEXT("The receiver preserves the source block and sky light"), (Visual.Word1 >> 3u) & 255u, 0x4Au);
                }
                if (!bWater && Face == EFace::PositiveY && Y.Word0 == Bed * ExternalLodWaterUnits)
                {
                    for (uint32 X = 0; X < 4; ++X)
                    {
                        if (Start.Word0 <= (X << Detail) && (X << Detail) < End.Word0)
                        {
                            FoundBed[X] = true;
                            TestEqual(TEXT("Dry and air-separated bed cells keep their own surface"), bReceiver, Detail == 0 && X < 2);
                            TestEqual(TEXT("Only coarse Voxy contact gets the additional save-edge flag"),
                                (Visual.Word0 & ExternalLodSolidWaterContact) != 0,
                                Detail != 0 && Source == EExternalLodSource::Voxy && X < 2);
                        }
                    }
                }
                if (!bWater && Face == EFace::NegativeY && Y.Word0 == (Bed + 2) * ExternalLodWaterUnits)
                {
                    ++RoofCount;
                    TestFalse(TEXT("A ceiling over a lowered water top has an air gap"), bReceiver);
                }
            });
            TestTrue(TEXT("Every solid bed remains present"), FoundBed[0] && FoundBed[1] && FoundBed[2] && FoundBed[3]);
            TestEqual(TEXT("The receiver bit participates in greedy merging"), WetQuadCount, Detail == 0 ? 1 : 0);
            TestEqual(TEXT("The air-separated ceiling remains visible"), RoofCount, 1);
        }
    }
    return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FExternalNativeWaterCornersTest, "MinecraftVoxelClipmap.ExternalLod.FlowingWaterAcrossPages",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FExternalNativeWaterCornersTest::RunTest(const FString& Parameters)
{
    constexpr uint32 Units = ExternalLodWaterUnits;
    constexpr uint32 BedTop = 12 * Units;
    constexpr uint32 SourceTop = 3584, FlowTop = 910;
    constexpr uint32 SharedHeight = 3341, OpenHeight = 455;
    FExternalLodDictionary Dict;
    Dict.Blocks.Add(1, TEXT("minecraft:stone"));
    Dict.Blocks.Add(2, TEXT("minecraft:water[level=0]"));
    Dict.Blocks.Add(3, TEXT("minecraft:water[level=6]"));

    for (const auto Source : {EExternalLodSource::Voxy, EExternalLodSource::DistantHorizons})
    {
        const bool bVoxy = Source == EExternalLodSource::Voxy;
        const int32 Width = bVoxy ? 32 : 8;
        const int32 Height = bVoxy ? 32 : 384;
        auto Config = TestConfig(Source);
        Config.bFluidCorners = true;
        FExternalLodPage West, East;
        West.Width = West.Depth = East.Width = East.Depth = Width;
        West.Height = East.Height = Height;
        West.Key.Origin = {-Width, -64, 0};
        East.Key.Origin = {0, -64, 0};
        West.Columns.SetNumUninitialized(Width * Width);
        East.Columns.SetNumUninitialized(Width * Width);
        for (int32 Z = 0; Z < Width; ++Z)
        {
            for (int32 X = 0; X < Width; ++X)
            {
                const int32 At = Z * Width + X;
                if (Z >= 1 && Z <= 3 && X == Width - 2)
                    AddColumn(West, At, {{11, 13, 1, 0, 0xF, 1 | ExternalLodCornerSolid, 0}});
                else if (Z >= 1 && Z <= 3 && X == Width - 1)
                    AddColumn(West, At, {{11, 12, 1, 0, 0xF, 1 | ExternalLodCornerSolid, 0}, {12, 13, 2, 0, 0xF, 2, SourceTop}});
                else AddColumn(West, At, {});
                if (Z >= 1 && Z <= 3 && X == 0)
                    AddColumn(East, At, {{11, 12, 1, 0, 0xF, 1 | ExternalLodCornerSolid, 0}, {12, 13, 3, 0, 0xF, 2, FlowTop}});
                else AddColumn(East, At, {});
            }
        }
        const FExternalLodPage* Nearby[] = {&West, &East};
        for (const FExternalLodPage* Page : Nearby)
        {
            const bool bWest = Page == &West;
            const auto Mesh = BuildExternalLodPage(Config, *Page, Nearby, Dict, nullptr);
            int32 CheckedTops = 0, SameHeightSides = 0, CheckedSlopedSide = 0, Beds = 0;
            VisitNativeQuads(Mesh, [&](const FPackedClipmapQuad* Quad)
            {
                const auto Min = Quad[0];
                const auto Max = Quad[1];
                const auto Y = Quad[2];
                const auto Visual = Quad[3];
                const auto Face = EFace(Visual.Word1 & 7);
                const bool bWater = (Visual.Word1 >> 31) != 0;
                const bool bShaped = (Visual.Word0 & ExternalLodQuadWaterHeights) != 0;
                const uint32 Base = (Y.Word0 >> 26) | ((Y.Word1 >> 26) << 6);
                const uint32 Corners[] = {Y.Word0 & 8191, (Y.Word0 >> 13) & 8191, Y.Word1 & 8191, (Y.Word1 >> 13) & 8191};
                if (bWater && Face == EFace::PositiveY && Min.Word1 == 2 && Max.Word1 == 3)
                {
                    ++CheckedTops;
                    TestTrue(TEXT("Mixed fluid levels emit a sloped top"), bShaped);
                    TestEqual(TEXT("Both pages retain the world block height"), Base * Units, BedTop);
                    TestEqual(TEXT("Northwest uses the shared edge or the solid-bank height"), Corners[0], bWest ? SourceTop : SharedHeight);
                    TestEqual(TEXT("Northeast uses the shared edge or the dry-bank height"), Corners[1], bWest ? SharedHeight : OpenHeight);
                    TestEqual(TEXT("Southwest is continuous along the same strip"), Corners[2], Corners[0]);
                    TestEqual(TEXT("Southeast is continuous along the same strip"), Corners[3], Corners[1]);
                }
                if (bWater && Face == (bWest ? EFace::PositiveX : EFace::NegativeX)
                    && Min.Word0 == (bWest ? uint32(Width) : 0u)) ++SameHeightSides;
                if (!bWest && bWater && Face == EFace::NegativeZ && Min.Word1 == 1 && bShaped)
                {
                    ++CheckedSlopedSide;
                    TestEqual(TEXT("Sloped side starts at the same water block"), Base * Units, BedTop);
                    TestEqual(TEXT("Side west endpoint follows the top quad"), Corners[2], 2827u);
                    TestEqual(TEXT("Side east endpoint follows the top quad"), Corners[3], 303u);
                }
                if (!bWater && Face == EFace::PositiveY && Y.Word0 == BedTop) ++Beds;
            });
            TestEqual(TEXT("One central surface quad on each native page"), CheckedTops, 1);
            TestEqual(TEXT("No internal sheet remains between source and flowing water"), SameHeightSides, 0);
            if (!bWest) TestEqual(TEXT("North water side has a matching sloped edge"), CheckedSlopedSide, 1);
            TestTrue(TEXT("Waterbed stays directly beneath the reshaped water"), Beds > 0);
        }
    }
    return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FExternalVoxyDependencyTest, "MinecraftVoxelClipmap.ExternalLod.VoxyLayerDependencies",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FExternalVoxyDependencyTest::RunTest(const FString&)
{
    auto Parent = VoxyPage(FIntVector(-128, 0, -128), 2);
    auto Child = VoxyPage(FIntVector(-96, 32, -96), 0);
    TMap<FExternalLodKey, FExternalLodPage> Pages;
    for (int32 Y = -1; Y <= 1; ++Y)
        for (int32 Z = -1; Z <= 1; ++Z)
            for (int32 X = -1; X <= 1; ++X)
            {
                auto Fine = VoxyPage(Child.Key.Origin + FIntVector(32 * X, 32 * Y, 32 * Z), 0);
                Fine.Columns.Init({0, 0}, Fine.NumColumns());
                Fine.Covered = Fine.Empty = Fine.NumColumns();
                const auto Key = Fine.Key;
                Pages.Add(Key, MoveTemp(Fine));
            }
    const auto FindPage = [&Pages](const FExternalLodKey& Key) { return Pages.Find(Key); };
    const auto NeedsChild = [&]()
    {
        return VoxyPageDependency(Parent.Key, Parent.Key.Origin, Parent.Max(), Child, FindPage);
    };
    TestFalse(TEXT("Complete children own all samples including the seam of an interior page"), NeedsChild());
    TestTrue(TEXT("Removing a child must still restore the parent underneath that child"),
        VoxyPageDependency(Child.Key, Child.Key.Origin, Child.Max(), Parent, FindPage));
    const FExternalLodKey Side{Child.Key.Origin + FIntVector(32, 0, 0), 0};
    auto& Sparse = Pages.FindChecked(Side);
    Sparse.Columns[0].Count = ExternalLodMissingColumn;
    --Sparse.Covered;
    TestTrue(TEXT("Missing samples on a neighbor cannot prove the seam is masked"), NeedsChild());
    Pages.Remove(Side);
    TestTrue(TEXT("An uncovered seam may read light or solid data from the parent"), NeedsChild());

    const auto Config = TestConfig(EExternalLodSource::Voxy);
    FExternalLodDictionary Dict;
    Dict.Blocks.Add(1, TEXT("minecraft:stone"));
    MinecraftAnvil::FDynamicMaterialRegistry Registry;
    MinecraftAnvil::FBlockMaterial Stone;
    Stone.bIsOpaque = true;
    Registry.ApplyBlock(TEXT("minecraft:stone"), Stone);
    AddColumn(Parent, 0, {{28, 32, 1, 0, 0x8D, 1, 0}, {68, 72, 1, 0, 0xFB, 1, 0}});
    auto Lower = VoxyPage(Parent.Key.Origin, 0);
    auto Upper = VoxyPage(Parent.Key.Origin + FIntVector(0, 32, 0), 0);
    for (int32 I = 0; I < Lower.NumColumns(); ++I)
    {
        AddColumn(Lower, I, {});
        if (I == 0) AddColumn(Upper, I, {{0, 1, 1, 0, 0x8D, 1, 0}});
        else AddColumn(Upper, I, {});
    }
    const auto CheckArea = [&](TConstArrayView<const FExternalLodPage*> Nearby, int32 Expected)
    {
        const auto Mesh = BuildExternalLodPage(Config, Parent, Nearby, Dict, &Registry);
        int32 LowArea = 0, HighArea = 0;
        VisitNativeQuads(Mesh, [&](const FPackedClipmapQuad* Quad)
        {
            if ((Quad[3].Word1 & 7) != uint32(EFace::PositiveY)) return;
            const int32 Area = (Quad[1].Word0 - Quad[0].Word0) * (Quad[1].Word1 - Quad[0].Word1);
            if (Quad[2].Word0 == 32 * ExternalLodWaterUnits) LowArea += Area;
            if (Quad[2].Word0 == 72 * ExternalLodWaterUnits) HighArea += Area;
        });
        TestEqual(TEXT("Visible area follows complete, sparse and removed fine sections"), LowArea, Expected);
        TestEqual(TEXT("A separate ledge in the same column retains its full area"), HighArea, 16);
    };
    const FExternalLodPage* All[] = {&Lower, &Upper, &Parent};
    CheckArea(MakeArrayView(All), 0);
    Lower.Columns[1].Count = ExternalLodMissingColumn;
    --Lower.Covered;
    CheckArea(MakeArrayView(All), 1);
    CheckArea(MakeArrayView(All).Right(2), 15);
    CheckArea(MakeArrayView(All).Right(1), 16);
    return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FExternalVoxyHierarchyTest, "MinecraftVoxelClipmap.ExternalLod.VoxyFineEmptyMasksParent",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FExternalVoxyHierarchyTest::RunTest(const FString& Parameters)
{
    const auto Config = TestConfig(EExternalLodSource::Voxy);
    auto Parent = VoxyPage(FIntVector(-64, -64, 0), 1);
    auto Child = VoxyPage(FIntVector(-64, -64, 0), 0);
    AddColumn(Parent, 0, {{6, 8, 1, 0, 0x8D, 1, 0}, {11, 14, 1, 0, 0xFB, 1, 0}});
    AddColumn(Child, 0, {});
    FExternalLodDictionary Dict;
    Dict.Blocks.Add(1, TEXT("minecraft:stone"));
    const FExternalLodPage* Nearby[] = {&Child, &Parent};
    const FExternalLodMesh Built = BuildExternalLodPage(Config, Parent, Nearby, Dict, nullptr);
    int32 LowerArea = 0, UpperArea = 0;
    for (const auto& Piece : Built.Pieces)
    {
        for (int32 At = 0; At < Piece.Quads.Num(); At += ExternalLodQuadStride)
        {
            if ((Piece.Quads[At + 3].Word1 & 7) != uint32(EFace::PositiveY)) continue;
            const auto& Min = Piece.Quads[At];
            const auto& Max = Piece.Quads[At + 1];
            const auto& Y = Piece.Quads[At + 2];
            const int32 Area = (Max.Word0 - Min.Word0) * (Max.Word1 - Min.Word1);
            if (Y.Word0 == 8 * 4096u) LowerArea += Area;
            if (Y.Word0 == 14 * 4096u) UpperArea += Area;
        }
    }
    TestEqual(TEXT("Child's known air replaces one quarter of the coarse ledge"), LowerArea, 3);
    TestEqual(TEXT("The second ledge remains above the original cavity"), UpperArea, 3);
    return !HasAnyErrors();
}

namespace
{
constexpr uint32 VoxyFixtureFullFace = 0xf0f0;

FExternalLodVoxyModel MakeVoxyModel(uint32 Id, uint32 Flags = 8)
{
    FExternalLodVoxyModel Model;
    Model.Id = Id;
    Model.FlagsA = Flags;
    Model.Metadata = ((Flags & 6u) >> 1u) * (1ull << 48);
    Model.StaticTint = Model.UsesBiomeLut() ? 0u : MAX_uint32;
    for (uint32& Face : Model.Faces) Face = VoxyFixtureFullFace;
    return Model;
}

void WriteVoxyModel(TArray<uint8>& Record, const FExternalLodVoxyModel& Model, uint8 TestRgba)
{
    Write(Record, Model.Id);
    Write(Record, Model.FlagsA);
    Write(Record, Model.Metadata);
    Write(Record, Model.StaticTint);
    for (uint32 Face : Model.Faces) Write(Record, Face);
    const int32 Start = Record.AddUninitialized(ExternalLodVoxyTextureBytes);
    FMemory::Memset(Record.GetData() + Start, TestRgba, ExternalLodVoxyTextureBytes);
}

TArray<uint8> MakeVoxyModelConfigure(uint32 Epoch)
{
    auto Record = Header(EExternalLodRecord::Configure, EExternalLodSource::Voxy, 0, Epoch, 0, {0, -64, 0}, 0, 384, 0, 256);
    Record[7] = ExternalLodConfigureVoxyModels | ExternalLodConfigureFluidCorners;
    constexpr ANSICHAR Dimension[] = "minecraft:overworld";
    Write(Record, uint16(UE_ARRAY_COUNT(Dimension) - 1));
    Write(Record, uint16(0));
    Record.Append(reinterpret_cast<const uint8*>(Dimension), UE_ARRAY_COUNT(Dimension) - 1);
    SetUsed(Record);
    return Record;
}

TArray<uint8> VoxyModelHeader(EExternalLodRecord Kind, uint64 Revision, uint16 Count = 1, uint32 Epoch = 3)
{
    return Header(Kind, EExternalLodSource::Voxy, 0, Epoch, Revision, FIntVector::ZeroValue, 0, 0, Count);
}

void WriteVoxyTestDictionaryKey(TArray<uint8>& Record, uint32 Id, uint8 Type, const ANSICHAR* Key)
{
    const int32 Length = FCStringAnsi::Strlen(Key);
    Write(Record, Id);
    Write(Record, Type);
    Write(Record, uint8(0));
    Write(Record, uint16(Length));
    Record.Append(reinterpret_cast<const uint8*>(Key), Length);
}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FExternalVoxyModelWireTest, "MinecraftVoxelClipmap.ExternalLod.VoxyModels.Wire",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FExternalVoxyModelWireTest::RunTest(const FString&)
{
    auto Config = TestConfig(EExternalLodSource::Voxy);
    FExternalLodDictionary Dict;
    Dict.Blocks.Add(13, TEXT("minecraft:oak_leaves[distance=1,persistent=false,waterlogged=false]"));
    Dict.Blocks.Add(14, TEXT("minecraft:oak_leaves[distance=2,persistent=false,waterlogged=false]"));
    Dict.Biomes.Add(9, TEXT("minecraft:plains"));
    auto Configure = MakeVoxyModelConfigure(3);
    FExternalLodDecoded ConfigDecoded, DhConfigure;
    TestTrue(TEXT("Voxy model capability is scoped to Voxy Configure"), DecodeExternalLodRecord(Configure, Config, Dict, ConfigDecoded));
    Configure[5] = uint8(EExternalLodSource::DistantHorizons);
    TestFalse(TEXT("DH cannot request Voxy model mode"), DecodeExternalLodRecord(Configure, Config, Dict, DhConfigure));

    auto ModelA = MakeVoxyModel(65536, 11);
    ModelA.Faces[4] = MAX_uint32;
    ModelA.Metadata |= 0xffull << 32;
    auto ModelB = MakeVoxyModel(13, 4);
    auto Models = VoxyModelHeader(EExternalLodRecord::VoxyModel, 2, 2);
    WriteVoxyModel(Models, ModelA, 0x23);
    WriteVoxyModel(Models, ModelB, 0x57);
    SetUsed(Models);
    FExternalLodDecoded Legacy, Parsed;
    TestFalse(TEXT("An epoch without model mode rejects texture records"), DecodeExternalLodRecord(Models, Config, Dict, Legacy));
    Config.bVoxyModels = true;
    if (!TestTrue(TEXT("Two complete Voxy models decode"), DecodeExternalLodRecord(Models, Config, Dict, Parsed))) return false;
    Dict.Voxy = MoveTemp(Parsed.Entries.Voxy);
    TestEqual(TEXT("Wire maximum model ID gets the first contiguous atlas slot"), Dict.Voxy.Models.FindChecked(65536)->GpuSlot, uint16(0));
    TestEqual(TEXT("Sparse second wire ID gets the next contiguous slot"), Dict.Voxy.Models.FindChecked(13)->GpuSlot, uint16(1));
    const auto& Pixels = Dict.Voxy.Models.FindChecked(65536)->Rgba;
    TestEqual(TEXT("Model carries all four packed mips"), Pixels->Num(), ExternalLodVoxyTextureBytes);
    TestEqual(TEXT("Last texel survives the full upload copy"), Pixels->Last(), uint8(0x23));
    FExternalLodDecoded Replay, BadReplay;
    TestTrue(TEXT("Byte-identical texture record is admitted again"), DecodeExternalLodRecord(Models, Config, Dict, Replay));
    TestTrue(TEXT("Replay does not allocate another slot"), Replay.Entries.Voxy.Models.IsEmpty());
    Models.Last() ^= 1u;
    TestFalse(TEXT("Changed bytes cannot replace an epoch-local atlas slot"), DecodeExternalLodRecord(Models, Config, Dict, BadReplay));
    FExternalLodDictionary Empty;
    FExternalLodDecoded Malformed;
    Models[ExternalLodRecordHeaderBytes + 44 + ExternalLodVoxyTextureBytes + 4] |= 0x40u;
    TestFalse(TEXT("Invalid second model rejects the whole slot"), DecodeExternalLodRecord(Models, Config, Empty, Malformed));
    TestTrue(TEXT("Valid prefix was never exposed as decoded entries"), Malformed.Entries.Voxy.Models.IsEmpty());

    auto Aliases = VoxyModelHeader(EExternalLodRecord::VoxyModelBinding, 3, 2);
    Write(Aliases, 13u); Write(Aliases, ModelA.Id);
    Write(Aliases, 14u); Write(Aliases, ModelA.Id);
    SetUsed(Aliases);
    FExternalLodDecoded Bindings;
    if (!TestTrue(TEXT("Distinct block states can share an upstream bake"), DecodeExternalLodRecord(Aliases, Config, Dict, Bindings))) return false;
    Dict.Voxy.Bindings = MoveTemp(Bindings.Entries.Voxy.Bindings);
    TestTrue(TEXT("Model aliases resolve to exactly one immutable snapshot"), *Dict.Voxy.FindBlock(13) == *Dict.Voxy.FindBlock(14));
    auto Tint = VoxyModelHeader(EExternalLodRecord::VoxyModelTint, 4);
    Write(Tint, ModelA.Id); Write(Tint, 9u); Write(Tint, 0xff619961u); SetUsed(Tint);
    FExternalLodDecoded Colors, WrongTint;
    TestTrue(TEXT("Declared native biome tint retains ARGB"), DecodeExternalLodRecord(Tint, Config, Dict, Colors));
    Dict.Voxy.Tints = MoveTemp(Colors.Entries.Voxy.Tints);
    TestEqual(TEXT("Tint lookup keeps the source ARGB"), *Dict.Voxy.FindTint(ModelA.Id, 9), 0xff619961u);
    Tint.Last() ^= 1u;
    TestFalse(TEXT("Tint retransmission cannot mutate an accepted value"), DecodeExternalLodRecord(Tint, Config, Dict, WrongTint));
    auto Waterlogged = MakeVoxyModel(23, 10);
    Waterlogged.Metadata |= 1ull << 51;
    auto WaterloggedRecord = VoxyModelHeader(EExternalLodRecord::VoxyModel, 5);
    WriteVoxyModel(WaterloggedRecord, Waterlogged, 0x65);
    SetUsed(WaterloggedRecord);
    FExternalLodDecoded WaterloggedDecoded;
    TestTrue(TEXT("Waterlogged model can inherit biome dependency without a solid tint provider"),
        DecodeExternalLodRecord(WaterloggedRecord, Config, Dict, WaterloggedDecoded));
    return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FExternalVoxyModelGeometryTest, "MinecraftVoxelClipmap.ExternalLod.VoxyModels.Geometry",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FExternalVoxyModelGeometryTest::RunTest(const FString&)
{
    auto Config = TestConfig(EExternalLodSource::Voxy);
    Config.bVoxyModels = true;
    FExternalLodDictionary Dict;
    Dict.Blocks.Add(1, TEXT("example:cutout"));
    auto Partial = MakeVoxyModel(65536, 11);
    Partial.GpuSlot = 513;
    Partial.Metadata |= (1ull << 50) | (5ull << 55);
    for (uint8 SourceFace = 0; SourceFace < 6; ++SourceFace)
    {
        Partial.Faces[SourceFace] = uint32(SourceFace + 1) | (uint32(SourceFace + 5) << 4)
            | (uint32(SourceFace + 2) << 8) | (uint32(SourceFace + 6) << 12)
            | (uint32(SourceFace + 1) << 16) | (1u << 22) | (1u << 23) | (2u << 24);
        Partial.Metadata |= uint64((SourceFace & 1u) ? 8u : 0u) << (8 * SourceFace);
    }
    Dict.Voxy.Models.Add(Partial.Id, MakeShared<FExternalLodVoxyModel, ESPMode::ThreadSafe>(Partial));
    Dict.Voxy.Bindings.Add(1, Partial.Id);
    Dict.Voxy.Tints.Add(FExternalLodVoxyModelCatalog::TintKey(Partial.Id, 1), 0xff619961u);
    auto Coarse = VoxyPage(FIntVector(-128, -128, 128), 2);
    Config.World.MinY = -128;
    constexpr int32 Index = 6 * 32 + 5;
    AddColumn(Coarse, Index, {{4, 8, 0, 0, 0xe2, 0, 0}, {8, 16, 1, 1, 0x3a, 1, 0}, {16, 20, 0, 0, 0xe2, 0, 0}});
    for (int32 Offset : {-32, -1, 1, 32}) AddColumn(Coarse, Index + Offset, {{4, 20, 0, 0, 0xe2, 0, 0}});
    const FExternalLodPage* CoarsePages[] = {&Coarse};
    const auto Shape = BuildExternalLodPage(Config, Coarse, CoarsePages, Dict, nullptr);
    TestEqual(TEXT("A two-cell RLE restores every inset source face"), Shape.SolidFaces, 12);
    TestEqual(TEXT("All geometry uses captured model resources instead of Anvil lookup"), Shape.UnresolvedVoxyModels + Shape.UnresolvedBlocks, int64(0));
    constexpr uint8 SourceOrder[] = {5, 4, 1, 0, 3, 2};
    int32 FacesSeen[6]{};
    for (const auto& Piece : Shape.Pieces)
    {
        for (const auto& Brick : Piece.Bricks) TestEqual(TEXT("Source cutout uses the Voxy masked draw group"), Brick.Channel, EChannel::VoxyMasked);
        for (int32 At = 0; At < Piece.Quads.Num(); At += ExternalLodQuadStride)
        {
            const auto* Packed = Piece.Quads.GetData() + At;
            const uint32 Info = Packed[3].Word1, Face = Info & 7u, SourceFace = SourceOrder[Face];
            const int32 Axis = Face / 2, U = Axis ? 0 : 1, V = Axis == 2 ? 1 : 2;
            FVector Min, Max;
            DecodeExternalLodVoxyBounds(Packed, Min, Max);
            const bool bUpper = Min.Y >= 12.0;
            const FVector Origin(20, bUpper ? 12.0 : 8.0, 24);
            const double Depth = double(SourceFace + 1) / 16.0;
            const double Plane = Origin[Axis] + ((Face & 1u) ? Depth : 4.0 - Depth);
            TestEqual(TEXT("Inset plane follows the matching Minecraft direction"), Min[Axis], Plane);
            TestEqual(TEXT("Min U uses inclusive source pixel bounds"), Min[U], Origin[U] + (SourceFace + 1) / 4.0);
            TestEqual(TEXT("Max U includes the last source pixel"), Max[U], Origin[U] + (SourceFace + 6) / 4.0);
            TestEqual(TEXT("Min V follows the source face swizzle"), Min[V], Origin[V] + (SourceFace + 2) / 4.0);
            TestEqual(TEXT("Max V follows the source face swizzle"), Max[V], Origin[V] + (SourceFace + 7) / 4.0);
            const bool bInternal = (Face == 2 && !bUpper) || (Face == 3 && bUpper);
            TestEqual(TEXT("Source chooses one saved light sample and clamps block emission"), (Info >> 3u) & 255u,
                (SourceFace & 1u) || bInternal ? 0x5au : 0xe2u);
            TestEqual(TEXT("GPU binds the contiguous model slot and native detail"), (Info >> 11u) & 0xffffu, 513u);
            TestEqual(TEXT("Page detail remains native"), (Info >> 28u) & 7u, 2u);
            TestEqual(TEXT("GPU descriptor retains exact face metadata"), Packed[2].Word0, Partial.Faces[SourceFace]);
            TestEqual(TEXT("Baked biome tint travels intact to the quad"), Packed[1].Word1, 0xff619961u);
            TestTrue(TEXT("Captured shade and double-sided policy survive packing"),
                (Packed[3].Word0 & (ExternalLodQuadVoxyShaded | ExternalLodQuadVoxyDoubleSided))
                == (ExternalLodQuadVoxyShaded | ExternalLodQuadVoxyDoubleSided));
            TestFalse(TEXT("A partial face retains its own unmerged cutout"), (Packed[3].Word0 & ExternalLodQuadVoxyMergedCutout) != 0u);
            ++FacesSeen[Face];
        }
    }
    for (int32 Count : FacesSeen) TestEqual(TEXT("Every direction appears once per native cell"), Count, 2);

    auto Glass = MakeVoxyModel(31, 4);
    Glass.Metadata |= 1ull << 53;
    Dict.Voxy.Models.Add(Glass.Id, MakeShared<FExternalLodVoxyModel, ESPMode::ThreadSafe>(Glass));
    Dict.Voxy.Bindings.Add(2, Glass.Id);
    Dict.Voxy.Bindings.Add(3, Glass.Id);
    auto Pair = VoxyPage(FIntVector(-32, -32, 0), 0);
    AddColumn(Pair, 0, {{9, 10, 2, 0, 0, 1, 0}});
    AddColumn(Pair, 1, {{9, 10, 3, 0, 0, 1, 0}});
    const FExternalLodPage* PairPages[] = {&Pair};
    const auto Joined = BuildExternalLodPage(Config, Pair, PairPages, Dict, nullptr);
    TestEqual(TEXT("Same-model aliases cull the shared glass sides and merge four outer full faces"), Joined.SolidFaces, 6);
    for (const auto& Piece : Joined.Pieces)
        for (const auto& Brick : Piece.Bricks) TestEqual(TEXT("Glass stays in its own translucent pass"), Brick.Channel, EChannel::VoxyTranslucent);

    auto Sand = MakeVoxyModel(32);
    Sand.GpuSlot = 44;
    Sand.Metadata = (1ull << 54) | 0x070707070707ull;
    Dict.Voxy.Models.Add(Sand.Id, MakeShared<FExternalLodVoxyModel, ESPMode::ThreadSafe>(Sand));
    Dict.Voxy.Bindings.Add(4, Sand.Id);
    Dict.Blocks.Add(4, TEXT("minecraft:sand"));
    auto Pond = VoxyPage(FIntVector(-32, -32, 0), 0);
    AddColumn(Pond, 0, {{9, 10, 4, 0, 0x36, 1, 0}, {10, 11, 5, 1, 0xa4, 2, 3584}});
    AddColumn(Pond, 1, {{9, 10, 4, 0, 0x36, 1, 0}});
    Dict.Biomes.Add(1, TEXT("minecraft:plains"));
    MinecraftAnvil::FDynamicMaterialRegistry Registry;
    Registry.ApplyBiome(TEXT("minecraft:plains"), MinecraftAnvil::FBiomeColors{FLinearColor::Green, FLinearColor::Green, FLinearColor::Blue});
    const FExternalLodPage* PondPages[] = {&Pond};
    const auto Wet = BuildExternalLodPage(Config, Pond, PondPages, Dict, &Registry);
    int32 WetBeds = 0, DryBeds = 0, WaterTops = 0, SharedBeds = 0;
    for (const auto& Piece : Wet.Pieces)
        for (int32 At = 0; At < Piece.Quads.Num(); At += ExternalLodQuadStride)
        {
            const auto* Packed = Piece.Quads.GetData() + At;
            const uint32 Flags = Packed[3].Word0, Info = Packed[3].Word1;
            const EFace Face = EFace(Info & 7u);
            if ((Flags & ExternalLodQuadVoxyModel) && Face == EFace::PositiveY)
            {
                FVector Min, Max;
                DecodeExternalLodVoxyBounds(Packed, Min, Max);
                if ((Flags & ExternalLodQuadWaterReceiver) != 0u)
                {
                    ++WetBeds;
                    TestEqual(TEXT("The submerged solid has its known canonical bed material"), Packed[2].Word1,
                        uint32(MinecraftAnvil::FindCanonicalBlockVisualIndex("minecraft:sand")));
                    TestTrue(TEXT("A submerged bed material is present"), Packed[2].Word1 != MAX_uint32);
                    TestEqual(TEXT("Bed keeps neighbor water sky and block light"), (Info >> 3u) & 255u, 0xa4u);
                    TestEqual(TEXT("Wet bed top stays at its own block height"), Min.Y, 10.0);
                    TestEqual(TEXT("Greedy merge cannot extend a wet bed onto dry sand"), Max.X, 1.0);
                }
                else ++DryBeds;
            }
            else if ((Flags & ExternalLodQuadVoxyModel) && (Face == EFace::PositiveX || Face == EFace::NegativeX))
            {
                FVector Min, Max;
                DecodeExternalLodVoxyBounds(Packed, Min, Max);
                if (Min.X == 1.0) ++SharedBeds;
            }
            else if ((Info >> 31u) && Face == EFace::PositiveY)
            {
                ++WaterTops;
                TestEqual(TEXT("Pure water keeps the shared SLW source surface at 14/16"), Packed[2].Word0,
                    10u * ExternalLodWaterUnits + 3584u);
            }
        }
    TestEqual(TEXT("One true wet receiver remains beneath the water"), WetBeds, 1);
    TestEqual(TEXT("One dry adjacent sand face remains distinct"), DryBeds, 1);
    TestEqual(TEXT("Opaque opposing faces do not leave an internal sheet"), SharedBeds, 0);
    TestEqual(TEXT("Pure water follows the existing water draw channel"), WaterTops, 1);

    auto CoarsePond = VoxyPage(FIntVector(-64, -64, 0), 1);
    AddColumn(CoarsePond, 0, {{8, 10, 4, 0, 0x36, 1, 0}, {10, 12, 5, 1, 0xa4, 2, 3584}});
    AddColumn(CoarsePond, 1, {{8, 10, 4, 0, 0x36, 1, 0}});
    const FExternalLodPage* CoarsePondPages[] = {&CoarsePond};
    const auto CoarseWet = BuildExternalLodPage(Config, CoarsePond, CoarsePondPages, Dict, &Registry);
    int32 CoarseWetBeds = 0, CoarseDryBeds = 0;
    VisitNativeQuads(CoarseWet, [&](const FPackedClipmapQuad* Quad)
    {
        const uint32 Flags = Quad[3].Word0;
        if (!(Flags & ExternalLodQuadVoxyModel) || (Quad[3].Word1 & 7u) != uint32(EFace::PositiveY)) return;
        TestFalse(TEXT("A coarse bed does not enter block-scale water lighting"), (Flags & ExternalLodQuadWaterReceiver) != 0);
        if (Flags & ExternalLodModelWaterContact) ++CoarseWetBeds;
        else ++CoarseDryBeds;
    });
    TestEqual(TEXT("Coarse model wet contact is preserved for edge fading"), CoarseWetBeds, 1);
    TestEqual(TEXT("Coarse model dry contact stays distinct"), CoarseDryBeds, 1);

    auto Wall = VoxyPage(FIntVector(-32, -32, 0), 0);
    AddColumn(Wall, 8, {{2, 30, 4, 0, 0x36, 1, 0}});
    AddColumn(Wall, 9, {{4, 20, 5, 1, 0x9d, 2, 3584}});
    const FExternalLodPage* WallPages[] = {&Wall};
    const auto WetWall = BuildExternalLodPage(Config, Wall, WallPages, Dict, &Registry);
    double SideHeight = 0.0;
    int32 WetSide = 0, FreeWaterTopSide = 0;
    for (const auto& Piece : WetWall.Pieces)
        for (int32 At = 0; At < Piece.Quads.Num(); At += ExternalLodQuadStride)
        {
            const auto* Packed = Piece.Quads.GetData() + At;
            const uint32 Flags = Packed[3].Word0, Info = Packed[3].Word1;
            if (!(Flags & ExternalLodQuadVoxyModel) || (Info & 7u) != uint32(EFace::PositiveX)) continue;
            FVector Min, Max;
            DecodeExternalLodVoxyBounds(Packed, Min, Max);
            SideHeight += Max.Y - Min.Y;
            if (Flags & ExternalLodQuadWaterReceiver)
            {
                ++WetSide;
                TestEqual(TEXT("The full-box span preserves the start of neighboring water"), Min.Y, 4.0);
                TestEqual(TEXT("Only wholly submerged block faces share the receiver"), Max.Y, 19.0);
                TestEqual(TEXT("The shared wet wall uses exactly the neighbor light"), (Info >> 3u) & 255u, 0x9du);
            }
            else if (Min.Y == 19.0 && Max.Y == 20.0) ++FreeWaterTopSide;
        }
    TestEqual(TEXT("A contiguous opaque span preserves all 28 blocks of side area"), SideHeight, 28.0);
    TestEqual(TEXT("Fully submerged side cells coalesce once"), WetSide, 1);
    TestEqual(TEXT("The partially submerged top cell keeps separate dry shading"), FreeWaterTopSide, 1);

    auto Parent = VoxyPage(FIntVector(-64, -64, 0), 1);
    auto Child = VoxyPage(FIntVector(-64, -64, 0), 0);
    AddColumn(Parent, 0, {{10, 12, 2, 0, 0, 1, 0}});
    AddColumn(Child, 0, {});
    const FExternalLodPage* CoveragePages[] = {&Child, &Parent};
    const auto Coverage = BuildExternalLodPage(Config, Parent, CoveragePages, Dict, nullptr);
    double TopArea = 0.0;
    for (const auto& Piece : Coverage.Pieces)
        for (int32 At = 0; At < Piece.Quads.Num(); At += ExternalLodQuadStride)
        {
            const auto* Packed = Piece.Quads.GetData() + At;
            if ((Packed[3].Word1 & 7u) != uint32(EFace::PositiveY)) continue;
            FVector Min, Max;
            DecodeExternalLodVoxyBounds(Packed, Min, Max);
            TopArea += (Max.X - Min.X) * (Max.Z - Min.Z);
        }
    TestEqual(TEXT("Known fine air cuts the covered quarter out of the parent's native top"), TopArea, 3.0);
    return !HasAnyErrors();
}

#if PLATFORM_WINDOWS
namespace
{
class FVoxyTextureHandoffCheck final : public IAutomationLatentCommand
{
public:
    FVoxyTextureHandoffCheck(FAutomationTestBase& InTest, FGuid Id, FPlatformMemory::FSharedMemoryRegion* InRegion)
        : Test(InTest), Region(InRegion), Reader(MakeShared<FExternalLodStream, ESPMode::ThreadSafe>(Id, Nonce, true))
    {
        Reader->SetVoxyTextureStagingLimitForTest(12'000);
        auto* Bytes = static_cast<uint8*>(Region->GetAddress());
        FMemory::Memzero(Bytes, ExternalLodHeaderBytes);
        const uint32 Fields[] = {ExternalLodShmMagic, ExternalLodShmVersion, uint32(Nonce & MAX_uint32), uint32(Nonce >> 32),
            ExternalLodHeaderBytes, ExternalLodSlotBytes, ExternalLodSlotCount, 0};
        FMemory::Memcpy(Bytes, Fields, sizeof(Fields));
        Push(MakeVoxyModelConfigure(3));
        auto Dictionary = VoxyModelHeader(EExternalLodRecord::Dictionary, 1, 2);
        WriteVoxyTestDictionaryKey(Dictionary, 1, 0, "example:tinted_solid");
        WriteVoxyTestDictionaryKey(Dictionary, 2, 1, "minecraft:plains");
        Push(Dictionary);
        auto Page = Header(EExternalLodRecord::Upsert, EExternalLodSource::Voxy, 0, 3, 2, {0, -64, 0}, 32, 32);
        Write(Page, uint16(1));
        Write(Page, FExternalLodSpan{2, 3, 1, 2, 0, 1, 0});
        for (int32 Col = 1; Col < 32 * 32; ++Col) Write(Page, uint16(0));
        Push(Page);
        PushModel(3, 3, 65536, 0x42);
        auto Binding = VoxyModelHeader(EExternalLodRecord::VoxyModelBinding, 4);
        Write(Binding, 1u); Write(Binding, 65536u); Push(Binding);
        auto Tint = VoxyModelHeader(EExternalLodRecord::VoxyModelTint, 5);
        Write(Tint, 65536u); Write(Tint, 2u); Write(Tint, 0xff337733u); Push(Tint);
        PushModel(3, 6, 2, 0x13);
    }

    ~FVoxyTextureHandoffCheck() override
    {
        Reader->Stop();
        FPlatformMemory::UnmapNamedSharedMemoryRegion(Region);
    }

    bool Update() override
    {
        const double Now = FPlatformTime::Seconds();
        if (Now - Started > 10.0)
        {
            Test.AddError(FString::Printf(TEXT("Voxy texture staging stalled in test stage %d."), Stage));
            return true;
        }
        Reader->Pump(TestConfig(EExternalLodSource::Voxy).World, FVector::ZeroVector, FQuat::Identity, nullptr);
        const auto Status = Reader->GetStatus();
        if (auto Offer = Reader->TakeVoxyModelUploads()) PendingUpload = MoveTemp(Offer);
        if (auto Batch = Reader->TakeReady())
        {
            Test.TestEqual(TEXT("No page may appear before the current atlas fence"), Stage, 2);
            Test.TestEqual(TEXT("Page geometry is real model geometry"), Batch->Meshes[0].SolidFaces, 6);
            Test.TestEqual(TEXT("Batch repeats only the model used by its page"), Batch->VoxyModels.Num(), 1);
            if (!Batch->VoxyModels.IsEmpty())
            {
                Test.TestFalse(TEXT("After the fence the catalog keeps only the descriptor and digest"), Batch->VoxyModels[0]->Rgba.IsValid());
                Test.TestEqual(TEXT("The used atlas slot did not move after dropping CPU pixels"), Batch->VoxyModels[0]->GpuSlot, uint16(0));
            }
            bReceivedMeshes = true;
            Batch->Resolve(FExternalLodBatchFeedback::EState::Accepted);
        }
        if (Stage == 0 && PendingUpload && Status.StagingStop == EExternalLodStagingStop::VoxyTextureStaging)
        {
            Test.TestEqual(TEXT("Texture intake leaves the next valid record in the SHM ring"), Word(128).load(), uint64(6));
            Test.TestFalse(TEXT("Recoverable pixel pressure does not become a stream error"), Status.bStreamError);
            Test.TestEqual(TEXT("A missing native resource is distinct from a material reply"), Status.WaitingVoxyModelPages, 1);
            Test.TestEqual(TEXT("Native solid pages do not start unrelated Anvil material requests"), Status.WaitingMaterialPages, 0);
            Test.TestTrue(TEXT("Model upload is offered before any geometry"), PendingUpload->Models.Num() == 1 && PendingUpload->Models[0]->Rgba);
            auto OldReceipt = *PendingUpload;
            --OldReceipt.Epoch;
            Reader->ReportVoxyModelTexturesUploaded(OldReceipt);
            Stage = 1;
            WrongReceiptAt = Now;
        }
        else if (Stage == 1 && Now - WrongReceiptAt >= 0.05)
        {
            Test.TestEqual(TEXT("An old epoch's texture fence changed no acknowledged model"), Status.VoxyTexturesReady, 0);
            Test.TestEqual(TEXT("The page remains queued for its own generation's texture"), Status.WaitingVoxyModelPages, 1);
            Reader->ReportVoxyModelTexturesUploaded(*PendingUpload);
            PendingUpload.Reset();
            Stage = 2;
        }
        else if (Stage == 2 && bReceivedMeshes && PendingUpload && Status.VoxyModels == 2)
        {
            Test.TestEqual(TEXT("The exact waiting page released without republishing"), Status.WaitingVoxyModelPages, 0);
            Test.TestEqual(TEXT("The unconsumed valid model automatically resumed"), PendingUpload->Models[0]->GpuSlot, uint16(1));
            Test.TestEqual(TEXT("CPU-only test leaves Fabric ownership with the source"), Word(136).load(), ExternalLodMapped);
            PushModel(3, 7, 65536, 0x42);
            PushModel(3, 8, 65536, 0x43);
            Stage = 3;
        }
        else if (Stage == 3 && Status.ConsumedRecords == Published)
        {
            Test.TestEqual(TEXT("Digest accepts exact replay after discard and rejects changed pixels"), Status.RejectedRecords, int64(1));
            Test.TestEqual(TEXT("Only two independent model descriptors remain"), Status.VoxyModels, 2);
            OutstandingOld = MoveTemp(PendingUpload);
            PushModel(3, 9, 4, 0x30);
            Push(MakeVoxyModelConfigure(4));
            PushModel(4, 1, 4, 0x4d);
            Stage = 4;
        }
        else if (Stage == 4 && PendingUpload && PendingUpload->Epoch == 4)
        {
            Test.TestEqual(TEXT("New Configure can supersede an epoch at pixel capacity"), Status.StaleRecords, int64(1));
            Test.TestEqual(TEXT("New atlas tables restart the stable slot numbering"), PendingUpload->Models[0]->GpuSlot, uint16(0));
            Test.TestEqual(TEXT("New epoch retains only its own RGBA"), PendingUpload->Models[0]->Rgba->Last(), uint8(0x4d));
            Reader->ReportVoxyModelTexturesUploaded(*OutstandingOld);
            Reader->ReportVoxyModelTexturesUploaded(*PendingUpload);
            Stage = 5;
        }
        else if (Stage == 5 && Status.VoxyTexturesReady == 1)
        {
            Test.TestEqual(TEXT("Releasing active pixel staging preserves the new model entry"), Status.VoxyModels, 1);
            Test.TestEqual(TEXT("No pixel bytes remain pending after the active fence"), Status.PendingVoxyTextureBytes, int64(0));
            return true;
        }
        return false;
    }

private:
    FClipmapWordRef Word(int32 Offset) const
    {
        return FClipmapWordRef(*reinterpret_cast<uint64*>(static_cast<uint8*>(Region->GetAddress()) + Offset));
    }

    void Push(TArray<uint8> Record)
    {
        SetUsed(Record);
        const uint64 Slot = Published & (ExternalLodSlotCount - 1);
        FMemory::Memcpy(static_cast<uint8*>(Region->GetAddress()) + ExternalLodHeaderBytes + Slot * ExternalLodSlotBytes,
            Record.GetData(), Record.Num());
        Word(64).store(++Published, std::memory_order_release);
    }

    void PushModel(uint32 Epoch, uint64 Revision, uint32 Model, uint8 Pixel)
    {
        auto Record = VoxyModelHeader(EExternalLodRecord::VoxyModel, Revision, 1, Epoch);
        WriteVoxyModel(Record, MakeVoxyModel(Model, 11), Pixel);
        Push(MoveTemp(Record));
    }

    static constexpr uint64 Nonce = 0x4c2d214565438c1full;
    FAutomationTestBase& Test;
    FPlatformMemory::FSharedMemoryRegion* Region;
    TSharedRef<FExternalLodStream, ESPMode::ThreadSafe> Reader;
    TSharedPtr<FExternalLodVoxyModelUploads, ESPMode::ThreadSafe> PendingUpload, OutstandingOld;
    int32 Stage = 0;
    uint64 Published = 0;
    double Started = FPlatformTime::Seconds(), WrongReceiptAt = 0.0;
    bool bReceivedMeshes = false;
};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxyTextureHandoffTest, "MinecraftVoxelClipmap.ExternalLod.VoxyModels.TextureHandoff",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FVoxyTextureHandoffTest::RunTest(const FString&)
{
    const FGuid Id = FGuid::NewGuid();
    const auto Access = FPlatformMemory::ESharedMemoryAccess::Read | FPlatformMemory::ESharedMemoryAccess::Write;
    auto* Region = FPlatformMemory::MapNamedSharedMemoryRegion(Id.ToString(EGuidFormats::DigitsWithHyphensInBraces), true,
        Access, ExternalLodMappingBytes);
    if (!TestNotNull(TEXT("Independent Voxy-model ring"), Region)) return false;
    ADD_LATENT_AUTOMATION_COMMAND(FVoxyTextureHandoffCheck(*this, Id, Region));
    return true;
}
#endif
}
#endif
