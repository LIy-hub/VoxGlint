#include "ClipmapExternalLod.h"
#include "ClipmapWordRef.h"
#include "ClipmapExternalLodData.h"
#include "ClipmapExternalLodCoverageRuntime.h"
#include "AnvilDynamicMaterials.h"
#include "ClipmapStreamScheduler.h"
#include "CoreGlobals.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformMemory.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "Misc/ScopeExit.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "RenderingThread.h"
#include <atomic>

DEFINE_LOG_CATEGORY_STATIC(LogExternalLodStream, Log, All);

namespace MinecraftVoxelClipmap
{
static_assert(ExternalLodMappingBytes == 17'826'048);

const TCHAR* ExternalLodSourceName(EExternalLodSource Source)
{
    switch (Source)
    {
    case EExternalLodSource::Voxy: return TEXT("Voxy");
    case EExternalLodSource::DistantHorizons: return TEXT("DistantHorizons");
    default: return TEXT("Builtin");
    }
}

const TCHAR* ExternalLodStagingStopName(EExternalLodStagingStop Reason)
{
    switch (Reason)
    {
    case EExternalLodStagingStop::RawPageCapacity: return TEXT("RawPageCapacity");
    case EExternalLodStagingStop::TransactionCpuCapacity: return TEXT("TransactionCpuCapacity");
    case EExternalLodStagingStop::SharedCpuStaging: return TEXT("SharedCpuStaging");
    case EExternalLodStagingStop::BootstrapCpuCapacity: return TEXT("BootstrapCpuCapacity");
    case EExternalLodStagingStop::ArenaCapacity: return TEXT("ArenaCapacity");
    case EExternalLodStagingStop::MaterialsChanged: return TEXT("MaterialsChanged");
    case EExternalLodStagingStop::ConsumerCancelled: return TEXT("ConsumerCancelled");
    case EExternalLodStagingStop::VoxyTextureStaging: return TEXT("VoxyTextureStaging");
    case EExternalLodStagingStop::VoxyModelCatalogCapacity: return TEXT("VoxyModelCatalogCapacity");
    default: return TEXT("None");
    }
}

namespace
{
constexpr int64 NativePageBudget = 192ll * 1024 * 1024;
constexpr int64 NativeDictionaryBudget = 24ll * 1024 * 1024;
constexpr int64 VoxyModelCatalogBudget = 32ll * 1024 * 1024;
constexpr int64 VoxyTextureStagingBudget = 64ll * 1024 * 1024;
constexpr int32 VoxyTexturesPerOffer = 128;
constexpr int32 NativeChangesPerBatch = 2 * ExternalLodSlotCount;
constexpr uint8 DhVisiblePriorityMaxDetail = 1;

TAutoConsoleVariable<FString> CVarWatchDhPage(TEXT("mcue.Lod.External.WatchDhPage"), TEXT(""),
    TEXT("Trace a DH native page with detail:x:y:z. Set at launch with -ClipmapWatchDhPage=. Empty disables tracing."));

TOptional<FExternalLodKey> ParseWatchedDhPage(const FString& Value)
{
    if (Value.IsEmpty()) return {};
    TArray<FString> Fields;
    Value.ParseIntoArray(Fields, TEXT(":"), false);
    FIntVector Origin = FIntVector::ZeroValue;
    int32 Detail = 0;
    if (Fields.Num() != 4 || !LexTryParseString(Detail, *Fields[0]) || Detail < 0 || Detail >= ExternalLodDetailCount
        || !LexTryParseString(Origin.X, *Fields[1]) || !LexTryParseString(Origin.Y, *Fields[2])
        || !LexTryParseString(Origin.Z, *Fields[3])) return {};
    return FExternalLodKey{Origin, uint8(Detail)};
}

TOptional<FExternalLodKey> GetWatchedDhPage()
{
    [[maybe_unused]] static const bool bReadLaunchOption = []
    {
        FString Value;
        if (!FParse::Value(FCommandLine::Get(), TEXT("ClipmapWatchDhPage="), Value)) return false;
        if (!ParseWatchedDhPage(Value))
        {
            UE_LOG(LogExternalLodStream, Warning, TEXT("Invalid -ClipmapWatchDhPage value. Expected detail:x:y:z."));
            return false;
        }
        CVarWatchDhPage.AsVariable()->Set(*Value, ECVF_SetByCommandline);
        return true;
    }();
    return ParseWatchedDhPage(CVarWatchDhPage.GetValueOnGameThread());
}

struct alignas(64) FExternalShmHeader
{
    uint32 Magic, Version;
    uint64 Nonce;
    uint32 HeaderBytes, SlotBytes, SlotCount, Reserved;
    uint8 Padding1[32];
    uint64 Published;
    uint8 Padding2[56];
    uint64 Consumed, ViewerStatus, VoxyRawSpace;
    uint8 Padding3[104];
};
static_assert(sizeof(FExternalShmHeader) == ExternalLodHeaderBytes);
static_assert(offsetof(FExternalShmHeader, Published) == 64);
static_assert(offsetof(FExternalShmHeader, Consumed) == 128);
static_assert(offsetof(FExternalShmHeader, ViewerStatus) == 136);
static_assert(offsetof(FExternalShmHeader, VoxyRawSpace) == 144);
static_assert(FClipmapWordRef::is_always_lock_free);

bool Intersects(const FIntVector& A, const FIntVector& Am, const FIntVector& B, const FIntVector& Bm)
{
    return A.X < Bm.X && Am.X > B.X && A.Y < Bm.Y && Am.Y > B.Y && A.Z < Bm.Z && Am.Z > B.Z;
}

int32 FloorToMultiple(int32 Point, int32 Step)
{
    return (Point & ~(Step - 1));
}

struct FNativePageStore
{
    TMap<FIntVector, FExternalLodPage> Pages[ExternalLodDetailCount];

    void Reset()
    {
        for (auto& Level : Pages) Level.Reset();
    }

    const FExternalLodPage* Find(const FExternalLodKey& Key) const { return Pages[Key.Detail].Find(Key.Origin); }

    void GatherRenderable(const FExternalLodConfig& Config, FIntVector Min, FIntVector Max,
        TArray<const FExternalLodPage*>& Result) const
    {
        const bool bVoxy = Config.Source == EExternalLodSource::Voxy;
        const int32 Limit = UsesDistantHorizonsRootGuard(Config)
            ? DistantHorizonsRootDetail(Config.Radius) : ExternalLodDetailCount;
        for (int32 Detail = 0; Detail < Limit; ++Detail)
        {
            const auto& Level = Pages[Detail];
            if (Level.IsEmpty()) continue;
            const int32 Step = (bVoxy ? 32 : 8) << Detail;
            const int32 X0 = FloorToMultiple(Min.X, Step), X1 = FloorToMultiple(Max.X - 1, Step);
            const int32 Z0 = FloorToMultiple(Min.Z, Step), Z1 = FloorToMultiple(Max.Z - 1, Step);
            const int32 Y0 = bVoxy ? FloorToMultiple(Min.Y, Step) : Config.World.MinY;
            const int32 Y1 = bVoxy ? FloorToMultiple(Max.Y - 1, Step) : Config.World.MinY;
            const int64 Lookups = int64((X1 - X0) / Step + 1) * ((Z1 - Z0) / Step + 1) * ((Y1 - Y0) / Step + 1);
            if (Lookups > Level.Num())
            {
                for (const auto& Pair : Level)
                {
                    if (Intersects(Min, Max, Pair.Key, Pair.Value.Max())) Result.Add(&Pair.Value);
                }
                continue;
            }
            for (int32 Y = Y0; Y <= Y1; Y += Step)
                for (int32 Z = Z0; Z <= Z1; Z += Step)
                    for (int32 X = X0; X <= X1; X += Step)
                        if (const auto* Page = Level.Find(FIntVector(X, Y, Z))) Result.Add(Page);
        }
    }
};

using MinecraftAnvil::EMaterialAvailability;
using MinecraftAnvil::ETint;
using MinecraftAnvil::FDynamicMaterialRegistry;

// Cache each lookup for this read pass. Dictionary IDs only have meaning in the current epoch.
struct FExternalMaterialLookups
{
    FDynamicMaterialRegistry* Registry;
    const FExternalLodDictionary& Dictionary;
    const uint64 AvailabilityRevision;
    TSet<uint64>& ReportedMaterials;
    const FExternalLodConfig& Config;

    struct FBlock
    {
        EMaterialAvailability Availability = EMaterialAvailability::Waiting;
        ETint Tint = ETint::None;
    };
    TMap<uint32, FBlock> Blocks;
    TMap<uint32, EMaterialAvailability> Biomes;

    void ReportUnavailable(const FExternalLodPage& Page, uint32 Id, bool bBiome, const FString& Key)
    {
        const uint64 Entry = uint64(Id) | (uint64(bBiome) << 32);
        if (ReportedMaterials.Num() >= 16 || ReportedMaterials.Contains(Entry)) return;
        ReportedMaterials.Add(Entry);
        UE_LOG(LogExternalLodStream, Display, TEXT("External LOD cannot prepare %s '%s' for page %s detail %u"),
            bBiome ? TEXT("biome") : TEXT("block"), *Key, *Page.Key.Origin.ToString(), uint32(Page.Key.Detail));
    }

    EMaterialAvailability CheckMaterials(const FExternalLodPage& Page)
    {
        EMaterialAvailability Result = EMaterialAvailability::Ready;
        for (const auto& Key : Page.MaterialKeys)
        {
            if (Config.bVoxyModels && Key.Block) continue;
            if (!Registry) return EMaterialAvailability::Waiting;
            if (Key.Block)
            {
                auto* Block = Blocks.Find(Key.Block);
                if (!Block)
                {
                    Block = &Blocks.Add(Key.Block);
                    const FString& Name = Dictionary.Blocks.FindChecked(Key.Block);
                    Block->Availability = Registry->RequireExternalBlock(Name, Block->Tint);
                    if (Block->Availability == EMaterialAvailability::Unavailable) ReportUnavailable(Page, Key.Block, false, Name);
                }
                Result = FMath::Max(Result, Block->Availability);
                if (Block->Availability != EMaterialAvailability::Ready
                    || (Block->Tint != ETint::Grass && Block->Tint != ETint::Foliage && Block->Tint != ETint::Water)) continue;
            }
            if (!Key.Biome)
            {
                Result = EMaterialAvailability::Unavailable;
                ReportUnavailable(Page, 0, true, TEXT("unspecified by source"));
                continue;
            }
            const auto* Biome = Biomes.Find(Key.Biome);
            if (!Biome)
            {
                const FString& Name = Dictionary.Biomes.FindChecked(Key.Biome);
                Biome = &Biomes.Add(Key.Biome, Registry->RequireExternalBiome(Name));
                if (*Biome == EMaterialAvailability::Unavailable) ReportUnavailable(Page, Key.Biome, true, Name);
            }
            Result = FMath::Max(Result, *Biome);
        }
        return Result;
    }

    EMaterialAvailability CheckVoxyModels(const FExternalLodPage& Page) const
    {
        if (!Config.bVoxyModels) return EMaterialAvailability::Ready;
        EMaterialAvailability Result = EMaterialAvailability::Ready;
        for (const auto& Key : Page.MaterialKeys)
        {
            if (!Key.Block) continue;
            const auto* Model = Dictionary.Voxy.FindBlock(Key.Block);
            if (Model && (*Model)->UsesBiomeLut() && !Key.Biome) return EMaterialAvailability::Unavailable;
            if (!Model || (*Model)->Rgba || ((*Model)->UsesBiomeLut() && !Dictionary.Voxy.FindTint((*Model)->Id, Key.Biome)))
                Result = EMaterialAvailability::Waiting;
        }
        return Result;
    }
};
}

struct FExternalLodStream::FState
{
    struct FCommitSnapshot
    {
        uint32 Serial = 0, Epoch = 0;
        EExternalLodSource Source = EExternalLodSource::Builtin;
    };

    struct FArenaReleaseSnapshot
    {
        FCommitSnapshot Commit;
        uint64 Sequence = 0;
        FExternalLodArenaSpace Available;
    };

    struct FVoxyTextureReceipt
    {
        uint32 WorldSerial = 0, Epoch = 0;
        TSet<uint16> Slots;
    };

    FState(FGuid InId, uint64 InNonce, bool bInAllowVoxyModels) : Id(InId), Nonce(InNonce), bAllowVoxyModels(bInAllowVoxyModels) {}
    ~FState()
    {
        if (Header)
        {
            FClipmapWordRef(Header->VoxyRawSpace).store(0, std::memory_order_release);
            FClipmapWordRef(Header->ViewerStatus).store(0, std::memory_order_release);
        }
        if (Region) FPlatformMemory::UnmapNamedSharedMemoryRegion(Region);
    }

    bool Map()
    {
        if (!Region && !Status.bStreamError)
        {
            const FString Name = Id.ToString(EGuidFormats::DigitsWithHyphensInBraces);
            using EAccess = FPlatformMemory::ESharedMemoryAccess;
            Region = FPlatformMemory::MapNamedSharedMemoryRegion(Name, false, EAccess::Read | EAccess::Write, ExternalLodMappingBytes);
            if (Region)
            {
                std::atomic_thread_fence(std::memory_order_acquire);
                auto* Candidate = static_cast<FExternalShmHeader*>(Region->GetAddress());
                if (Candidate && Candidate->Magic == ExternalLodShmMagic && Candidate->Version == ExternalLodShmVersion
                    && Candidate->Nonce == Nonce && Candidate->HeaderBytes == ExternalLodHeaderBytes
                    && Candidate->SlotBytes == ExternalLodSlotBytes && Candidate->SlotCount == ExternalLodSlotCount && !Candidate->Reserved)
                {
                    Header = Candidate;
                    Read = FClipmapWordRef(Candidate->Consumed).load(std::memory_order_acquire);
                    Status.bMapped = true;
                    WriteStatus();
                }
            }
            if (!Header) Status.bStreamError = true;
        }
        return Header != nullptr;
    }

    void WriteVoxyRawSpace()
    {
        // V1 extension in previously zeroed padding. Publish before releasing
        // each lease and again after transaction receipts release undo bytes.
        const int64 Free = FMath::Max<int64>(0, PageStorageLimit - RawBytes());
        const uint64 Feedback = Config.Source == EExternalLodSource::Voxy && Config.Epoch
            ? (uint64(Config.Epoch) << 32) | uint32(Free) : 0;
        FClipmapWordRef(Header->VoxyRawSpace).store(Feedback, std::memory_order_release);
    }

    void WriteStatus()
    {
        if (!Header) return;
        WriteVoxyRawSpace();
        const FCommitSnapshot Commit = WorkerCommit;
        uint64 Flags = ExternalLodMapped;
        Status.PublishedOwnershipEpoch = 0;
        Status.PublishedOwnershipSource = EExternalLodSource::Builtin;
        if (Commit.Serial == Config.World.Serial && Commit.Epoch && Commit.Source != EExternalLodSource::Builtin)
        {
            Flags |= uint64(Commit.Epoch) << 32;
            Flags |= 1ull << uint8(Commit.Source);
            Status.PublishedOwnershipEpoch = Commit.Epoch;
            Status.PublishedOwnershipSource = Commit.Source;
        }
        // The high word always belongs to the drawable owner when there is one. During the first
        // bootstrap it may identify a blocked candidate, without granting it either ownership bit.
        if (!Status.bStreamError && !bStop.Load() && RequestedWorldSerial.Load() == Config.World.Serial
            && Config.Epoch && Config.Source != EExternalLodSource::Builtin
            && (!Status.PublishedOwnershipEpoch || IsCurrentCommit(Commit))
            && (Status.bMemoryPressure || IsCurrentCommit(WorkerArenaPressure)))
        {
            Flags |= (uint64(Config.Epoch) << 32) | ExternalLodMemoryPressure;
        }
        if (Status.bStreamError) Flags |= ExternalLodStreamError;
        FClipmapWordRef(Header->ViewerStatus).store(Flags, std::memory_order_release);
    }

    void ResetPages()
    {
        Store.Reset();
        PendingMaterials.Reset();
        ReadyMaterials.Reset();
        ReadyChanges.Reset();
        BlockedChanges.Reset();
        BlockedRemovals.Reset();
        LastBlockedScan.Reset();
        MaterialColumns.Reset();
        BlockedMaterialColumns.Reset();
        Transaction = {};
        WorkerReady.Reset();
        WorkerVoxyUploads.Reset();
        ReportedMaterials.Reset();
        LastMaterialAvailability = MAX_uint64;
        LastVoxyModelAvailability = MAX_uint64;
        Dictionary = {};
        DictionaryBytes = 0;
        VoxyModelCatalogBytes = 0;
        VoxyModelAvailability = 0;
        NextVoxyTextureSlot = 0;
        VoxyBlockedSlot.Reset();
        VoxyBlockedBytes = 0;
        RawPageWait.Reset();
        EarlyRemovalSlots = 0;
        Dirty.Reset();
        MeshWindow.Reset();
        DhAdmissionView.Reset();
        MutationLimit = NativeChangesPerBatch;
        QueuedBytes = UndoBytes = 0;
        InstalledRevision = 0;
        Status.Pages = 0;
        Status.SuppressedDhPages = 0;
        Status.PageBytes = 0;
        Status.PageStoreByDetail = {};
#if !UE_BUILD_SHIPPING
        VoxyPacking = {};
#endif
        Status.RawPageBytes = Status.PeakRawPageBytes = 0;
        Status.PendingMaterialBytes = 0;
        Status.WaitingMaterialPages = Status.UnavailableMaterialPages = 0;
        Status.WaitingVoxyModelPages = Status.UnavailableVoxyModelPages = 0;
        Status.VoxyModels = Status.VoxyTexturesReady = 0;
        Status.PendingVoxyTextureBytes = 0;
        Status.CoveredSamples = Status.EmptySamples = Status.MissingSamples = 0;
        Status.WaterSpans = Status.WaterbedSpans = 0;
        Status.Revision = 0;
        Status.PendingPages = 0;
        Status.StagingStop = EExternalLodStagingStop::None;
        Status.StagingRequiredBytes = Status.StagingAvailableBytes = 0;
        Status.StagingDependencyPages = 0;
        Status.bMemoryPressure = false;
    }

    void SetWorld(const FExternalLodWorld& World)
    {
        if (World == Config.World) return;
        ResetPages();
        Config = {World};
        Status.Source = EExternalLodSource::Builtin;
        Status.WorldSerial = World.Serial;
        Status.Epoch = 0;
        bConfigChanged = true;
    }

    void Count(const FExternalLodPage& Page, int32 Sign)
    {
        const int64 Bytes = Sign * Page.GetBytes();
        auto& Detail = Status.PageStoreByDetail[Page.Key.Detail];
        Detail.Pages += Sign;
        Detail.Bytes += Bytes;
        Status.Pages += Sign;
        Status.PageBytes += Bytes;
        Status.CoveredSamples += Sign * Page.Covered;
        Status.EmptySamples += Sign * Page.Empty;
        Status.MissingSamples += Sign * Page.Missing;
        Status.WaterSpans += Sign * Page.Water;
        Status.WaterbedSpans += Sign * Page.Waterbed;
#if !UE_BUILD_SHIPPING
        // Count follows both admission and rollback. Only compare the payload of
        // the same packed pages in the worker store, excluding queues and undo.
        if (bTraceVoxyPacking && Config.Source == EExternalLodSource::Voxy && !Page.PackedColumns.IsEmpty())
        {
            using namespace VoxyColumnPacking;
            const auto* Data = Page.PackedColumns.GetData();
            const int32 Stride = Data[StrideOffset];
            VoxyPacking.Index16 += Sign * (Stride == 2);
            VoxyPacking.Index24 += Sign * (Stride == 3);
            VoxyPacking.Direct64 += Sign * (Stride == 8);
            VoxyPacking.DirectPayload += Sign * (SpanOffset + 8 * Load<uint16>(Data + EndOffset));
            VoxyPacking.Allocated += Sign * int64(Page.PackedColumns.GetAllocatedSize());
        }
#endif
    }

    struct FPageChange
    {
        uint64 Revision = 0;
        TOptional<FExternalLodPage> Upsert;
        // A Remove carries no page payload. At most one is kept per resident page.
        int64 GetBytes() const { return Upsert ? Upsert->GetBytes() : 0; }
    };

    struct FBlockedStaging
    {
        EExternalLodStagingStop Reason = EExternalLodStagingStop::None;
        int64 RequiredBytes = 0;
        uint64 ArenaReleaseSequence = 0;
        FExternalLodArenaSpace ArenaRequired;
    };

    struct FBlockedChange
    {
        FPageChange Change;
        FBlockedStaging BlockedBy;
    };

    struct FBlockedCapacity
    {
        int64 SharedBytes;
        FExternalLodArenaSpace ArenaAvailable;
        uint64 ArenaReleaseSequence;
        bool bDrawable;

        bool CanResume(const FBlockedStaging& Blocked) const
        {
            switch (Blocked.Reason)
            {
            case EExternalLodStagingStop::SharedCpuStaging:
                return SharedBytes >= Blocked.RequiredBytes;
            case EExternalLodStagingStop::BootstrapCpuCapacity:
                return bDrawable;
            case EExternalLodStagingStop::ArenaCapacity:
                // A new published release can make the failed piece fit. The next batch still
                // allocates every piece in order, including the ones staged before that failure.
                return ArenaReleaseSequence > Blocked.ArenaReleaseSequence && ArenaAvailable.CanFit(Blocked.ArenaRequired);
            default:
                return false;
            }
        }

        bool operator==(const FBlockedCapacity&) const = default;
    };

    struct FRawPageWait
    {
        FExternalLodKey Key;
        uint64 Revision, MaterialAvailability, ModelAvailability;
        int64 ObservedBytes;
        uint64 ScannedPublished = 0;
    };

    struct FPageUndo
    {
        FExternalLodKey Key;
        uint64 Revision = 0;
        TOptional<FExternalLodPage> Previous;
    };

    struct FTransaction
    {
        TSharedPtr<FExternalLodBatchFeedback, ESPMode::ThreadSafe> Feedback;
        TArray<FPageUndo, TInlineAllocator<NativeChangesPerBatch>> Pages;
        TArray<FIntPoint, TInlineAllocator<NativeChangesPerBatch>> Columns;
        uint64 Revision = 0;
        int32 NumChanges() const { return Pages.Num() + Columns.Num(); }
    };

    int64 RawBytes() const { return Status.PageBytes + Status.PendingMaterialBytes + QueuedBytes + UndoBytes; }

    bool HasPendingMemoryPressure() const
    {
        return !BlockedChanges.IsEmpty() || !BlockedMaterialColumns.IsEmpty() || RawPageWait.IsSet()
            || VoxyBlockedSlot.IsSet() || Status.StagingStop == EExternalLodStagingStop::VoxyModelCatalogCapacity;
    }

    void NoteStagingStop(EExternalLodStagingStop Reason, int64 Required, int64 Available)
    {
        Status.StagingStop = Reason;
        Status.StagingRequiredBytes = Required;
        Status.StagingAvailableBytes = Available;
        Status.StagingDependencyPages = Dirty.Num();
        if (Reason == EExternalLodStagingStop::RawPageCapacity || Reason == EExternalLodStagingStop::TransactionCpuCapacity
            || Reason == EExternalLodStagingStop::SharedCpuStaging || Reason == EExternalLodStagingStop::BootstrapCpuCapacity
            || Reason == EExternalLodStagingStop::ArenaCapacity || Reason == EExternalLodStagingStop::VoxyTextureStaging
            || Reason == EExternalLodStagingStop::VoxyModelCatalogCapacity)
        {
            ++Status.StagingCapacityFailures;
            Status.bMemoryPressure = true;
        }
    }

    struct FPendingMaterialPage
    {
        FExternalLodPage Page;
        EMaterialAvailability Materials, VoxyModels;

        bool IsReady() const { return Materials == EMaterialAvailability::Ready && VoxyModels == EMaterialAvailability::Ready; }

        int64 GetBytes() const { return Page.GetBytes() + sizeof(*this) - sizeof(Page); }
    };

    void CountPendingMaterial(const FPendingMaterialPage& Pending, int32 Sign)
    {
        Status.PendingMaterialBytes += Sign * Pending.GetBytes();
        if (Pending.Materials == EMaterialAvailability::Waiting) Status.WaitingMaterialPages += Sign;
        if (Pending.Materials == EMaterialAvailability::Unavailable) Status.UnavailableMaterialPages += Sign;
        if (Pending.VoxyModels == EMaterialAvailability::Waiting) Status.WaitingVoxyModelPages += Sign;
        if (Pending.VoxyModels == EMaterialAvailability::Unavailable) Status.UnavailableVoxyModelPages += Sign;
    }

    int64 QueuedBytesFor(const FExternalLodKey& Key) const
    {
        if (const auto* Pending = PendingMaterials.Find(Key)) return Pending->GetBytes();
        if (const auto* Ready = ReadyChanges.Find(Key)) return Ready->GetBytes();
        if (const auto* Blocked = BlockedChanges.Find(Key)) return Blocked->Change.GetBytes();
        return 0;
    }

    void DiscardQueued(const FExternalLodKey& Key)
    {
        if (const auto* Ready = ReadyChanges.Find(Key)) QueuedBytes -= Ready->GetBytes();
        ReadyChanges.Remove(Key);
        if (const auto* Blocked = BlockedChanges.Find(Key)) QueuedBytes -= Blocked->Change.GetBytes();
        BlockedChanges.Remove(Key);
        BlockedRemovals.Remove(Key);
        if (const auto* Pending = PendingMaterials.Find(Key))
        {
            CountPendingMaterial(*Pending, -1);
            PendingMaterials.Remove(Key);
            ReadyMaterials.Remove(Key);
        }
    }

    void EnqueueChange(const FExternalLodKey& Key, FPageChange&& Change)
    {
        check(!ReadyChanges.Contains(Key));
        TraceDhPage(Key, Change.Revision, TEXT("ready"));
        QueuedBytes += Change.GetBytes();
        ReadyChanges.Add(Key, MoveTemp(Change));
    }

    bool IsWatchedDhPage(const FExternalLodKey& Key) const
    {
        return Config.Source == EExternalLodSource::DistantHorizons && WatchedDhPage && Key == *WatchedDhPage;
    }

    void TraceDhPage(const FExternalLodKey& Key, uint64 Revision, const TCHAR* Stage, int32 Order = INDEX_NONE) const
    {
        if (!IsWatchedDhPage(Key)) return;
        UE_LOG(LogExternalLodStream, Display,
            TEXT("DH page watch stage=%s world=%u epoch=%u revision=%llu detail=%u origin=%d:%d:%d order=%d"),
            Stage, Config.World.Serial, Config.Epoch, Revision, Key.Detail, Key.Origin.X, Key.Origin.Y, Key.Origin.Z, Order);
    }

    void SetSuppressedDhPage(const FExternalLodKey& Key, FExternalLodPage* Replacement)
    {
        check(!IsRenderableExternalLodDetail(Config, Key.Detail));
        auto& Level = Store.Pages[Key.Detail];
        if (const auto* Previous = Level.Find(Key.Origin))
        {
            Count(*Previous, -1);
            --Status.SuppressedDhPages;
            Level.Remove(Key.Origin);
        }
        if (Replacement)
        {
            Count(*Replacement, 1);
            ++Status.SuppressedDhPages;
            Level.Add(Key.Origin, MoveTemp(*Replacement));
        }
    }

    bool TryApplyUpsert(FExternalLodPage&& Page, FExternalMaterialLookups& Lookups)
    {
        // Keep one representation through ready, material-wait, rollback and
        // the resident store. Each queue charges the same allocated capacity.
        if (Config.Source == EExternalLodSource::DistantHorizons) Page.CompactDistantHorizons();
        else if (Config.Source == EExternalLodSource::Voxy) Page.CompactVoxy();
        const FExternalLodKey Key = Page.Key;
        if (auto* Blocked = BlockedChanges.Find(Key); Blocked && Blocked->Change.Upsert
            && Blocked->Change.Upsert->HasSameContents(Page))
        {
            Blocked->Change.Revision = Blocked->Change.Upsert->Revision = Page.Revision;
            ++Status.DuplicatePages;
            return true;
        }
        if (auto* Ready = ReadyChanges.Find(Key); Ready && Ready->Upsert && Ready->Upsert->HasSameContents(Page))
        {
            Ready->Revision = Ready->Upsert->Revision = Page.Revision;
            ++Status.DuplicatePages;
            return true;
        }
        const auto* Current = Store.Find(Key);
        if (Current && Current->HasSameContents(Page))
        {
            DiscardQueued(Key);
            ++Status.DuplicatePages;
            return true;
        }

        const bool bRenderable = IsRenderableExternalLodDetail(Config, Key.Detail);
        const auto Materials = bRenderable ? Lookups.CheckMaterials(Page) : EMaterialAvailability::Ready;
        const auto VoxyModels = bRenderable ? Lookups.CheckVoxyModels(Page) : EMaterialAvailability::Ready;
        const bool bAssetsReady = Materials == EMaterialAvailability::Ready && VoxyModels == EMaterialAvailability::Ready;
        const int64 Required = Page.GetBytes() + (bAssetsReady
            ? 0 : sizeof(FPendingMaterialPage) - sizeof(FExternalLodPage));
        const int64 ReplacedBytes = !bRenderable && Current ? Current->GetBytes() : 0;
        const int64 Bytes = RawBytes();
        const int64 Available = PageStorageLimit - Bytes + QueuedBytesFor(Key) + ReplacedBytes;
        if (Required > Available)
        {
            NoteStagingStop(EExternalLodStagingStop::RawPageCapacity, Required, Available);
            RawPageWait = FRawPageWait{Key, Page.Revision, Lookups.AvailabilityRevision, VoxyModelAvailability, Bytes};
            return false;
        }
        DiscardQueued(Key);
        if (!bRenderable)
        {
            // Preserve decoded native data without creating material, mesh, or coverage dependencies.
            SetSuppressedDhPage(Key, &Page);
            return true;
        }

        if (bAssetsReady)
        {
            Page.Coverage = MakeExternalLodCoverageSnapshot(Page);
            const uint64 Revision = Page.Revision;
            EnqueueChange(Key, {Revision, MoveTemp(Page)});
        }
        else
        {
            FPendingMaterialPage Pending{MoveTemp(Page), Materials, VoxyModels};
            CountPendingMaterial(Pending, 1);
            PendingMaterials.Add(Key, MoveTemp(Pending));
        }
        return true;
    }

    void RequestRemove(const FExternalLodKey& Key, uint64 Revision)
    {
        if (auto* Blocked = BlockedChanges.Find(Key); Blocked && !Blocked->Change.Upsert)
        {
            Blocked->Change.Revision = Revision;
            return;
        }
        DiscardQueued(Key);
        if (!IsRenderableExternalLodDetail(Config, Key.Detail)) SetSuppressedDhPage(Key, nullptr);
        else if (Store.Find(Key)) EnqueueChange(Key, {Revision, {}});
    }

    void AdmitPreparedPages(FExternalMaterialLookups& Lookups)
    {
        if (PendingMaterials.IsEmpty()) return;
        const uint64 AvailabilityRevision = Lookups.AvailabilityRevision;
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_AdmitPreparedExternalPages);
        if (AvailabilityRevision != LastMaterialAvailability || VoxyModelAvailability != LastVoxyModelAvailability)
        {
            LastMaterialAvailability = AvailabilityRevision;
            LastVoxyModelAvailability = VoxyModelAvailability;
            ReadyMaterials.Reset();
            for (auto& Pair : PendingMaterials)
            {
                if (bStop.Load()) return;
                auto& Pending = Pair.Value;
                const auto Materials = Lookups.CheckMaterials(Pending.Page);
                const auto VoxyModels = Lookups.CheckVoxyModels(Pending.Page);
                if (Materials != Pending.Materials || VoxyModels != Pending.VoxyModels)
                {
                    CountPendingMaterial(Pending, -1);
                    Pending.Materials = Materials;
                    Pending.VoxyModels = VoxyModels;
                    CountPendingMaterial(Pending, 1);
                }
                if (Pending.IsReady()) ReadyMaterials.Add(Pair.Key);
            }
        }
        for (auto It = ReadyMaterials.CreateIterator(); It && ReadyChanges.Num() < NativeChangesPerBatch; ++It)
        {
            const auto Key = *It;
            auto& Pending = PendingMaterials.FindChecked(Key);
            CountPendingMaterial(Pending, -1);
            Pending.Page.Coverage = MakeExternalLodCoverageSnapshot(Pending.Page);
            const uint64 Revision = Pending.Page.Revision;
            EnqueueChange(Key, {Revision, MoveTemp(Pending.Page)});
            PendingMaterials.Remove(Key);
            It.RemoveCurrent();
        }
    }

    static int64 VoxyPixelBytes(const FExternalLodVoxyModelCatalog& Entries)
    {
        int64 Bytes = 0;
        for (const auto& Entry : Entries.Models) Bytes += Entry.Value->Rgba->GetAllocatedSize();
        return Bytes;
    }

    void ApplyVoxyEntries(FExternalLodVoxyModelCatalog&& Entries)
    {
        const int64 MetadataBytes = int64(Entries.Models.Num()) * (sizeof(FExternalLodVoxyModel) + 64)
            + int64(Entries.Bindings.Num() + Entries.Tints.Num()) * 64;
        const int64 PixelBytes = VoxyPixelBytes(Entries);
        if (MetadataBytes > VoxyModelCatalogBudget - VoxyModelCatalogBytes || PixelBytes > VoxyTextureStagingLimit)
        {
            if (PixelBytes > VoxyTextureStagingLimit)
                NoteStagingStop(EExternalLodStagingStop::VoxyModelCatalogCapacity, PixelBytes, VoxyTextureStagingLimit);
            else NoteStagingStop(EExternalLodStagingStop::VoxyModelCatalogCapacity, MetadataBytes, VoxyModelCatalogBudget - VoxyModelCatalogBytes);
            Status.bStreamError = true;
            ++Status.RejectedRecords;
            return;
        }
        if (!MetadataBytes) return;
        VoxyModelCatalogBytes += MetadataBytes;
        Status.PendingVoxyTextureBytes += PixelBytes;
        Dictionary.Voxy.SlotToModel.Append(MoveTemp(Entries.SlotToModel));
        Dictionary.Voxy.Models.Append(MoveTemp(Entries.Models));
        Dictionary.Voxy.Bindings.Append(MoveTemp(Entries.Bindings));
        Dictionary.Voxy.Tints.Append(MoveTemp(Entries.Tints));
        Status.VoxyModels = Dictionary.Voxy.Models.Num();
        ++VoxyModelAvailability;
    }

    void OfferVoxyModelUploads()
    {
        const auto& Catalog = Dictionary.Voxy;
        if (WorkerVoxyUploads || NextVoxyTextureSlot >= Catalog.SlotToModel.Num()) return;
        auto Uploads = MakeShared<FExternalLodVoxyModelUploads, ESPMode::ThreadSafe>();
        Uploads->WorldSerial = Config.World.Serial;
        Uploads->Epoch = Config.Epoch;
        const int32 End = FMath::Min(NextVoxyTextureSlot + VoxyTexturesPerOffer, Catalog.SlotToModel.Num());
        Uploads->Models.Reserve(End - NextVoxyTextureSlot);
        for (; NextVoxyTextureSlot < End; ++NextVoxyTextureSlot)
            Uploads->Models.Add(Catalog.Models.FindChecked(Catalog.SlotToModel[NextVoxyTextureSlot]));
        WorkerVoxyUploads = MoveTemp(Uploads);
    }

    void ApplyVoxyTextureReceipt(const FVoxyTextureReceipt& Receipt)
    {
        if (Receipt.WorldSerial != Config.World.Serial || Receipt.Epoch != Config.Epoch) return;
        auto& Catalog = Dictionary.Voxy;
        for (const uint16 Slot : Receipt.Slots)
        {
            if (Slot >= NextVoxyTextureSlot) continue;
            auto& Model = Catalog.Models.FindChecked(Catalog.SlotToModel[Slot]);
            if (!Model->Rgba) continue; // Identical fence receipt echoed by a stalled frame.
            Status.PendingVoxyTextureBytes -= Model->Rgba->GetAllocatedSize();
            auto Descriptor = MakeShared<FExternalLodVoxyModel, ESPMode::ThreadSafe>(*Model);
            Descriptor->Rgba.Reset();
            Model = MoveTemp(Descriptor);
            ++Status.VoxyTexturesReady;
            ++VoxyModelAvailability;
        }
    }

    bool TryApply(FExternalLodDecoded&& Record, FExternalMaterialLookups& Lookups)
    {
        switch (Record.Kind)
        {
        case EExternalLodRecord::Configure:
            ConfigureAt = FPlatformTime::Seconds();
            ResetPages();
            Lookups.Blocks.Reset();
            Lookups.Biomes.Reset();
            Config.Source = Status.Source = Record.Source;
            LastEpoch = Config.Epoch = Status.Epoch = Record.Epoch;
            Config.Radius = int32(Record.Aux);
            Config.bFluidCorners = (Record.Flags & ExternalLodConfigureFluidCorners) != 0;
            Config.bVoxyModels = (Record.Flags & ExternalLodConfigureVoxyModels) != 0;
            Status.bStreamError = false;
            bConfigChanged = true;
            if (UsesDistantHorizonsRootGuard(Config))
            {
                UE_LOG(LogExternalLodStream, Display, TEXT("DH epoch %u radius %d retains but excludes native detail %d and coarser from rendering"),
                    Config.Epoch, Config.Radius, DistantHorizonsRootDetail(Config.Radius));
            }
            break;
        case EExternalLodRecord::Dictionary:
        {
            int64 NewBytes = 0;
            for (const auto& Pair : Record.Entries.Blocks)
                if (!Dictionary.Blocks.Contains(Pair.Key)) NewBytes += 64 + Pair.Value.GetAllocatedSize();
            for (const auto& Pair : Record.Entries.Biomes)
                if (!Dictionary.Biomes.Contains(Pair.Key)) NewBytes += 64 + Pair.Value.GetAllocatedSize();
            if (DictionaryBytes + NewBytes > NativeDictionaryBudget)
            {
                NoteStagingStop(EExternalLodStagingStop::RawPageCapacity, NewBytes, NativeDictionaryBudget - DictionaryBytes);
                ++Status.RejectedRecords;
                break;
            }
            DictionaryBytes += NewBytes;
            Dictionary.Blocks.Append(MoveTemp(Record.Entries.Blocks));
            Dictionary.Biomes.Append(MoveTemp(Record.Entries.Biomes));
            break;
        }
        case EExternalLodRecord::Upsert:
            TraceDhPage(Record.Page.Key, Record.Revision, TEXT("decoded_upsert"));
            if (!TryApplyUpsert(MoveTemp(Record.Page), Lookups)) return false;
            // A later record can release these bytes before the queue status is published.
            Status.PeakRawPageBytes = FMath::Max(Status.PeakRawPageBytes, RawBytes());
            break;
        case EExternalLodRecord::Remove:
            TraceDhPage({Record.Origin, Record.Detail}, Record.Revision, TEXT("decoded_remove"));
            RequestRemove({Record.Origin, Record.Detail}, Record.Revision);
            break;
        case EExternalLodRecord::VoxyModel:
        case EExternalLodRecord::VoxyModelBinding:
        case EExternalLodRecord::VoxyModelTint:
            ApplyVoxyEntries(MoveTemp(Record.Entries.Voxy));
            break;
        }
        Status.Revision = Record.Revision;
        return true;
    }

    TConstArrayView<uint8> SlotAt(uint64 Sequence) const
    {
        const uint8* Slots = reinterpret_cast<const uint8*>(Header) + ExternalLodHeaderBytes;
        return MakeArrayView(Slots + (Sequence & (ExternalLodSlotCount - 1)) * ExternalLodSlotBytes, ExternalLodSlotBytes);
    }

    static uint32 SlotBit(uint64 Sequence) { return 1u << (Sequence & (ExternalLodSlotCount - 1)); }

    void AdmitIndependentRemovals(uint64 Published)
    {
        check(RawPageWait);
        if (RawPageWait->ScannedPublished == Published) return;
        TArray<FExternalLodKey, TInlineAllocator<ExternalLodSlotCount>> EarlierKeys{RawPageWait->Key};
        uint64 Revision = RawPageWait->Revision;
        for (uint64 Sequence = Read + 1; Sequence < Published; ++Sequence)
        {
            if (ReadyChanges.Num() >= NativeChangesPerBatch || bStop.Load()) return;
            const auto Slot = SlotAt(Sequence);
            FExternalLodDecoded Record;
            uint32 UsedBytes = 0;
            if (!ReadExternalLodHeader(Slot, Record, UsedBytes) || Record.World != Config.World.Serial
                || Record.Epoch != Config.Epoch || Record.Source != Config.Source || Record.Revision <= Revision
                || Record.Kind == EExternalLodRecord::Configure) break;
            Revision = Record.Revision;
            if (Record.Kind != EExternalLodRecord::Upsert && Record.Kind != EExternalLodRecord::Remove) continue;
            const FExternalLodKey Key{Record.Origin, Record.Detail};
            if (EarlierKeys.Contains(Key)) continue;
            EarlierKeys.Add(Key);
            const uint32 Bit = SlotBit(Sequence);
            if (Record.Kind != EExternalLodRecord::Remove || (EarlyRemovalSlots & Bit)
                || !DecodeExternalLodRecord(Slot.Left(UsedBytes), Config, Dictionary, Record)) continue;

            // This key has no earlier unconsumed change. Release its retained page through the usual
            // transaction path while leaving the SHM lease and revision ordered at the read cursor.
            TraceDhPage(Key, Revision, TEXT("decoded_remove"));
            RequestRemove(Key, Revision);
            EarlyRemovalSlots |= Bit;
        }
        RawPageWait->ScannedPublished = Published;
    }

    bool Consume(FExternalMaterialLookups& Lookups, bool bLeadingConfigure = false)
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_ExternalLodDecode);
        const double Start = FPlatformTime::Seconds();
        const uint64 Published = FClipmapWordRef(Header->Published).load(std::memory_order_acquire);
        const uint64 Available = Published - Read;
        Status.PublishedRecords = int64(Published);
        if (Available > ExternalLodSlotCount)
        {
            Status.bStreamError = true;
            WriteStatus();
            return false;
        }
        Status.FullQueuePolls += Available == ExternalLodSlotCount;
        for (uint64 Index = 0; Index < Available && !bStop.Load(); ++Index)
        {
            if (ReadyChanges.Num() >= NativeChangesPerBatch && !(bLeadingConfigure && Index == 0)) break;
            if (RawPageWait && !(bLeadingConfigure && Index == 0) && RawBytes() >= RawPageWait->ObservedBytes
                && Lookups.AvailabilityRevision == RawPageWait->MaterialAvailability
                && VoxyModelAvailability == RawPageWait->ModelAvailability)
            {
                AdmitIndependentRemovals(Published);
                break;
            }
            const int64 VoxyTextureSpace = VoxyTextureStagingLimit - Status.PendingVoxyTextureBytes;
            if (VoxyBlockedSlot && *VoxyBlockedSlot == Read && VoxyBlockedBytes > VoxyTextureSpace) break;
            VoxyBlockedSlot.Reset();
            const auto Slot = SlotAt(Read);
            FExternalLodDecoded Record;
            uint32 UsedBytes = 0;
            if (!ReadExternalLodHeader(Slot, Record, UsedBytes))
            {
                ++Status.RejectedRecords;
                Status.bStreamError = true;
            }
            else if (Record.World != Config.World.Serial && (!Config.World.Serial || int32(Record.World - Config.World.Serial) > 0))
            {
                // World travels by TCP. A newer SHM record may become visible one frame earlier.
                break;
            }
            else if (Record.World != Config.World.Serial || !Config.World.Height
                || (Record.Kind == EExternalLodRecord::Configure ? Record.Epoch <= LastEpoch
                    : Record.Epoch != Config.Epoch || Record.Source != Config.Source || Record.Revision <= Status.Revision))
            {
                ++Status.StaleRecords;
            }
            else if ((bAllowVoxyModels || Record.Kind != EExternalLodRecord::Configure || !(Record.Flags & ExternalLodConfigureVoxyModels))
                && DecodeExternalLodRecord(Slot.Left(UsedBytes), Config, Dictionary, Record))
            {
                if (Record.Kind == EExternalLodRecord::VoxyModel)
                {
                    const int64 Needed = VoxyPixelBytes(Record.Entries.Voxy);
                    if (Needed > VoxyTextureSpace && Needed <= VoxyTextureStagingLimit)
                    {
                        VoxyBlockedSlot = Read;
                        VoxyBlockedBytes = Needed;
                        NoteStagingStop(EExternalLodStagingStop::VoxyTextureStaging, Needed, VoxyTextureSpace);
                        break;
                    }
                    if (Status.StagingStop == EExternalLodStagingStop::VoxyTextureStaging)
                    {
                        Status.StagingStop = EExternalLodStagingStop::None;
                        Status.StagingRequiredBytes = Status.StagingAvailableBytes = 0;
                        Status.bMemoryPressure = HasPendingMemoryPressure();
                    }
                }
                if (Record.Kind == EExternalLodRecord::Remove && (EarlyRemovalSlots & SlotBit(Read)))
                    Status.Revision = Record.Revision;
                else if (!TryApply(MoveTemp(Record), Lookups))
                {
                    AdmitIndependentRemovals(Published);
                    break;
                }
                Status.ReceivedBytes += UsedBytes;
            }
            else
            {
                ++Status.RejectedRecords;
                UE_CLOG(!Status.bStreamError, LogExternalLodStream, Display,
                    TEXT("External LOD record rejected kind=%u source=%s world=%u epoch=%u revision=%llu count=%u bytes=%u origin=%s detail=%u"),
                    uint32(Record.Kind), ExternalLodSourceName(Record.Source), Record.World, Record.Epoch, Record.Revision,
                    uint32(Record.Count), UsedBytes, *Record.Origin.ToString(), uint32(Record.Detail));
                Status.bStreamError = true;
            }
            EarlyRemovalSlots &= ~SlotBit(Read);
            if (RawPageWait)
            {
                RawPageWait.Reset();
                if (Status.StagingStop == EExternalLodStagingStop::RawPageCapacity)
                {
                    Status.StagingStop = EExternalLodStagingStop::None;
                    Status.StagingRequiredBytes = Status.StagingAvailableBytes = 0;
                    Status.StagingDependencyPages = 0;
                }
                Status.bMemoryPressure = HasPendingMemoryPressure();
            }
            WriteVoxyRawSpace();
            FClipmapWordRef(Header->Consumed).store(++Read, std::memory_order_release);
            ++Status.ConsumedRecords;
        }
        Status.QueueDepth = int64(Published - Read);
        if (Available) Status.DecodeMs += (FPlatformTime::Seconds() - Start) * 1000;
        return true;
    }


    TOptional<uint64> FindConfigure(uint64 Available) const
    {
        TOptional<uint64> Latest;
        uint32 Epoch = LastEpoch;
        for (uint64 Index = 0; Index < Available; ++Index)
        {
            const auto Slot = SlotAt(Read + Index);
            FExternalLodDecoded Record;
            uint32 UsedBytes = 0;
            if (!ReadExternalLodHeader(Slot, Record, UsedBytes)) continue;
            if (Record.World != Config.World.Serial && (!Config.World.Serial || int32(Record.World - Config.World.Serial) > 0)) break;
            if (Record.Kind == EExternalLodRecord::Configure && Record.World == Config.World.Serial && Record.Epoch > Epoch
                && (bAllowVoxyModels || !(Record.Flags & ExternalLodConfigureVoxyModels))
                && DecodeExternalLodRecord(Slot.Left(UsedBytes), Config, Dictionary, Record))
            {
                Latest = Read + Index;
                Epoch = Record.Epoch;
            }
        }
        return Latest;
    }

    bool AddDependencies(FIntVector Min, FIntVector Max, const FExternalLodKey* ChangedKey)
    {
        TArray<const FExternalLodPage*> Neighbors;
        Store.GatherRenderable(Config, Min, Max, Neighbors);
        if (ChangedKey && Config.Source == EExternalLodSource::Voxy)
        {
            Neighbors.RemoveAllSwap([&](const FExternalLodPage* Candidate)
            {
                return Dirty.Contains(Candidate->Key) || !VoxyPageDependency(*ChangedKey,
                    Min + FIntVector(1), Max - FIntVector(1), *Candidate,
                    [this](const FExternalLodKey& Key) { return Store.Find(Key); });
            }, EAllowShrinking::No);
        }
        int32 NewKeys = ChangedKey && !Store.Find(*ChangedKey) && !Dirty.Contains(*ChangedKey) ? 1 : 0;
        for (const auto* Neighbor : Neighbors) NewKeys += !Dirty.Contains(Neighbor->Key);
        if (Transaction.NumChanges() > 0 && Dirty.Num() + NewKeys > FExternalLodCoalescingWindow::DirtyPageLimit) return false;
        for (const auto* Neighbor : Neighbors) Dirty.Add(Neighbor->Key);
        if (ChangedKey) Dirty.Add(*ChangedKey);
        return true;
    }

    void RestrictVoxyUpdate(const FExternalLodPage& Previous, const FExternalLodPage& Next,
        FIntVector& Min, FIntVector& Max) const
    {
        // Replacing a page does not change ownership outside changed columns.
        // Keep their entire height, including implicit air and light samples.
        const int32 Step = Next.Step();
        FIntVector First = Max, Last = Min;
        for (int32 I = 0; I < Next.NumColumns(); ++I)
        {
            auto A = Previous.ReadColumn(I), B = Next.ReadColumn(I);
            bool bEqual = A.GetCount() == B.GetCount();
            while (bEqual && A.HasSpans()) bEqual = A.Next() == B.Next();
            if (bEqual) continue;
            const FIntVector Start = Next.Key.Origin + FIntVector(I % Next.Width * Step, 0, I / Next.Width * Step);
            First = First.ComponentMin(Start);
            Last = Last.ComponentMax(Start + FIntVector(Step, Next.Height, Step));
        }
        if (First.X >= Last.X || First.Z >= Last.Z) return;
        // The side of a sloping unit of water can inspect a corner on
        // the opposite cell. This is in addition to the normal face halo.
        const int32 Extra = Config.bFluidCorners && Next.Key.Detail == 0 ? 1 : 0;
        Min = Min.ComponentMax(First - FIntVector(Extra, 0, Extra));
        Max = Max.ComponentMin(Last + FIntVector(Extra, 0, Extra));
    }

    void PrioritizeDhVisibleUpserts(TArrayView<FExternalLodKey> Ordered, const FClipmapStreamView& View) const
    {
        if (!ReadyChanges.FindChecked(Ordered[0]).Upsert) return;
        static constexpr double OutsideView = TNumericLimits<double>::Max();
        FVector2D Forward(View.Direction.X, View.Direction.Z);
        if (!Forward.Normalize()) return;
        const FVector2D Right(-Forward.Y, Forward.X);
        const FVector2D Horizontal = Forward * View.TanHorizontalHalfFov;
        const FVector2D Camera(View.Position.X, View.Position.Z);

        uint64 RemoveBarrier = MAX_uint64;
        for (const auto& Key : BlockedRemovals)
            RemoveBarrier = FMath::Min(RemoveBarrier, BlockedChanges.FindChecked(Key).Change.Revision);
        if (ReadyChanges.FindChecked(Ordered[0]).Revision >= RemoveBarrier) return;

        TArray<TPair<FExternalLodKey, double>, TInlineAllocator<NativeChangesPerBatch>> Ranked;
        bool bHasVisible = false;
        // Keep the oldest ready item in the first slot. Only the upsert run before the first known Remove can advance.
        for (int32 Index = 1; Index < Ordered.Num(); ++Index)
        {
            const auto& Key = Ordered[Index];
            const auto& Change = ReadyChanges.FindChecked(Key);
            if (!Change.Upsert || Change.Revision >= RemoveBarrier) break;
            double DistanceSquared = OutsideView;
            if (Key.Detail <= DhVisiblePriorityMaxDetail && Change.Upsert->Covered)
            {
                // Native pages span the world vertically. Use their horizontal footprint for view priority.
                const FVector2D Extent(Change.Upsert->Width * Change.Upsert->Step() * 0.5,
                    Change.Upsert->Depth * Change.Upsert->Step() * 0.5);
                const FVector2D Offset = FVector2D(Key.Origin.X, Key.Origin.Z) + Extent - Camera;
                const auto IntersectsPlane = [&](FVector2D Normal)
                {
                    return FVector2D::DotProduct(Offset, Normal) + FMath::Abs(Normal.X) * Extent.X
                        + FMath::Abs(Normal.Y) * Extent.Y >= 0.0;
                };
                if (IntersectsPlane(Forward) && IntersectsPlane(Horizontal + Right) && IntersectsPlane(Horizontal - Right))
                {
                    const double X = FMath::Max(0.0, FMath::Abs(Offset.X) - Extent.X);
                    const double Z = FMath::Max(0.0, FMath::Abs(Offset.Y) - Extent.Y);
                    DistanceSquared = X * X + Z * Z;
                    bHasVisible = true;
                }
            }
            Ranked.Emplace(Key, DistanceSquared);
        }
        if (!bHasVisible) return;
        Ranked.StableSort([](const auto& A, const auto& B)
        {
            if (A.Value != OutsideView && B.Value != OutsideView && A.Key.Detail != B.Key.Detail)
                return A.Key.Detail < B.Key.Detail;
            return A.Value < B.Value;
        });
        for (int32 Index = 0; Index < Ranked.Num(); ++Index) Ordered[Index + 1] = Ranked[Index].Key;
    }

    void PrepareTransaction(const FClipmapStreamView& View)
    {
        check(Transaction.NumChanges() == 0 && Dirty.IsEmpty() && !Transaction.Feedback);
        Transaction.Revision = InstalledRevision;
        TArray<FExternalLodKey, TInlineAllocator<NativeChangesPerBatch>> Ordered;
        for (const auto& Pair : ReadyChanges) Ordered.Add(Pair.Key);
        Ordered.Sort([this](const auto& A, const auto& B)
        {
            return ReadyChanges.FindChecked(A).Revision < ReadyChanges.FindChecked(B).Revision;
        });
        if (Ordered.Num() >= 3 && Config.Source == EExternalLodSource::DistantHorizons && IsCurrentCommit(WorkerCommit))
        {
            if (!DhAdmissionView) DhAdmissionView = View;
            PrioritizeDhVisibleUpserts(MakeArrayView(Ordered), *DhAdmissionView);
        }
        int64 RawChangeBytes = 0;
        for (const auto& Key : Ordered)
        {
            if (Transaction.NumChanges() == MutationLimit) break;
            auto& Change = ReadyChanges.FindChecked(Key);
            auto& Level = Store.Pages[Key.Detail];
            auto* Previous = Level.Find(Key.Origin);
            if (!Change.Upsert && !Previous)
            {
                QueuedBytes -= Change.GetBytes();
                ReadyChanges.Remove(Key);
                continue;
            }
            const int64 OldBytes = Previous ? Previous->GetBytes() : 0;
            const int64 NewBytes = Change.GetBytes();
            if (Transaction.NumChanges() > 0 && RawChangeBytes + OldBytes + NewBytes > FExternalLodCoalescingWindow::AdditionalPageBytes)
                break;
            FIntVector Begin = Key.Origin;
            FIntVector Limit = Previous ? Previous->Max() : Change.Upsert->Max();
            if (Change.Upsert)
            {
                const FIntVector Next = Change.Upsert->Max();
                Limit = FIntVector(FMath::Max(Limit.X, Next.X), FMath::Max(Limit.Y, Next.Y), FMath::Max(Limit.Z, Next.Z));
                if (Previous && Config.Source == EExternalLodSource::Voxy)
                    RestrictVoxyUpdate(*Previous, *Change.Upsert, Begin, Limit);
            }
            if (!AddDependencies(Begin - FIntVector(1), Limit + FIntVector(1), &Key)) break;

            FPageUndo& Undo = Transaction.Pages.AddDefaulted_GetRef();
            Undo.Key = Key;
            Undo.Revision = Change.Revision;
            TraceDhPage(Key, Change.Revision, TEXT("admitted"), Transaction.Pages.Num() - 1);
            // The transaction carries the wire high-water mark. Pending gaps still publish through their own batches.
            Transaction.Revision = FMath::Max(Transaction.Revision, Change.Revision);
            if (Previous)
            {
                Count(*Previous, -1);
                Undo.Previous = MoveTemp(*Previous);
                UndoBytes += OldBytes;
                Level.Remove(Key.Origin);
            }
            QueuedBytes -= NewBytes;
            if (Change.Upsert)
            {
                Count(*Change.Upsert, 1);
                Level.Add(Key.Origin, MoveTemp(*Change.Upsert));
            }
            ReadyChanges.Remove(Key);
            RawChangeBytes += OldBytes + NewBytes;
        }

        // Atlas repairs do not change the native store, but they take the same
        // bounded transaction path because opacity can also change the seam.
        for (auto It = MaterialColumns.CreateIterator(); It && Transaction.NumChanges() < MutationLimit; ++It)
        {
            const FIntPoint Column = *It;
            const FIntVector Min(Column.X * ChunkEdge, Config.World.MinY, Column.Y * ChunkEdge);
            if (!AddDependencies(Min, Min + FIntVector(ChunkEdge, Config.World.Height, ChunkEdge), nullptr)) break;
            Transaction.Columns.Add(Column);
            It.RemoveCurrent();
        }
    }

    void FinishTransaction()
    {
        InstalledRevision = FMath::Max(InstalledRevision, Transaction.Revision);
        Transaction = {};
        UndoBytes = 0;
        Dirty.Reset();
        MutationLimit = FMath::Min(MutationLimit + 1, NativeChangesPerBatch);
        Status.bMemoryPressure = HasPendingMemoryPressure();
    }

    void RollbackTransaction(EExternalLodStagingStop Reason, int64 Required = 0, int64 Available = 0,
        uint64 ArenaReleaseSequence = 0, FExternalLodArenaSpace ArenaRequired = {})
    {
        NoteStagingStop(Reason, Required, Available);
        ++Status.StagingRollbacks;
        const int32 ChangeCount = Transaction.NumChanges();
        const bool bRetrySmaller = ChangeCount > 1;
        const FBlockedStaging BlockedBy{Reason, Required, ArenaReleaseSequence, ArenaRequired};
        if (bRetrySmaller)
        {
            MutationLimit = FMath::Max(1, ChangeCount / 2);
            ++Status.CoalesceStagingRetries;
        }
        else if (LastBlockedScan && LastBlockedScan->CanResume(BlockedBy)) LastBlockedScan.Reset();
        for (auto& Undo : Transaction.Pages)
        {
            TraceDhPage(Undo.Key, Undo.Revision, TEXT("rolled_back"));
            auto& Level = Store.Pages[Undo.Key.Detail];
            FPageChange Change{Undo.Revision, {}};
            if (auto* Proposed = Level.Find(Undo.Key.Origin))
            {
                Count(*Proposed, -1);
                Change.Upsert = MoveTemp(*Proposed);
                Level.Remove(Undo.Key.Origin);
            }
            if (Undo.Previous)
            {
                Count(*Undo.Previous, 1);
                Level.Add(Undo.Key.Origin, MoveTemp(*Undo.Previous));
            }
            if (bRetrySmaller)
            {
                EnqueueChange(Undo.Key, MoveTemp(Change));
            }
            else
            {
                // The source slot was already released. The transaction still owns its page bytes,
                // so move them back to the blocked queue without a second admission check.
                if (!Change.Upsert) BlockedRemovals.Add(Undo.Key);
                QueuedBytes += Change.GetBytes();
                BlockedChanges.Add(Undo.Key, {MoveTemp(Change), BlockedBy});
            }
        }
        for (const FIntPoint Column : Transaction.Columns)
        {
            if (bRetrySmaller) MaterialColumns.Add(Column);
            else BlockedMaterialColumns.Add(Column, BlockedBy);
        }
        Dirty.Reset();
        Transaction = {};
        UndoBytes = 0;
    }

    bool IsCurrentCommit(const FCommitSnapshot& Commit) const
    {
        return Commit.Epoch && Commit.Epoch == Config.Epoch && Commit.Serial == Config.World.Serial && Commit.Source == Config.Source;
    }

    void ResumeCapacityBlockedChanges()
    {
        if (BlockedChanges.IsEmpty() && BlockedMaterialColumns.IsEmpty()) return;
        const bool bCurrentArena = IsCurrentCommit(WorkerArenaRelease.Commit);
        const FBlockedCapacity Capacity{StagingLimit - FClipmapStreamScheduler::GetExternalStagingUsedBytes(),
            WorkerArenaRelease.Available, bCurrentArena ? WorkerArenaRelease.Sequence : 0, IsCurrentCommit(WorkerCommit)};
        if (LastBlockedScan && *LastBlockedScan == Capacity) return;
        auto It = BlockedChanges.CreateIterator();
        for (; It && ReadyChanges.Num() < NativeChangesPerBatch; ++It)
        {
            auto& Blocked = It.Value();
            if (!Capacity.CanResume(Blocked.BlockedBy)) continue;
            if (!Blocked.Change.Upsert) BlockedRemovals.Remove(It.Key());
            QueuedBytes -= Blocked.Change.GetBytes();
            EnqueueChange(It.Key(), MoveTemp(Blocked.Change));
            It.RemoveCurrent();
        }
        for (auto Column = BlockedMaterialColumns.CreateIterator(); Column; ++Column)
        {
            if (!Capacity.CanResume(Column.Value())) continue;
            MaterialColumns.Add(Column.Key());
            Column.RemoveCurrent();
        }
        // Large backlogs should not scan again each frame while capacity is unchanged.
        if (!It) LastBlockedScan = Capacity;
    }

    void WriteQueueStatus()
    {
        Status.PendingPages = Dirty.Num();
        Status.QueuedPageChanges = ReadyChanges.Num();
        Status.QueuedPageBytes = QueuedBytes;
        Status.BlockedPageChanges = BlockedChanges.Num() + BlockedMaterialColumns.Num();
        Status.RawPageBudgetBytes = PageStorageLimit;
        Status.RawPageBytes = RawBytes();
        Status.MeshStagingBytes = FClipmapStreamScheduler::GetExternalStagingUsedBytes();
#if !UE_BUILD_SHIPPING
        if (bTraceVoxyPacking && Config.Source == EExternalLodSource::Voxy && Status.Pages)
        {
            const double Now = FPlatformTime::Seconds();
            if (Now >= VoxyPacking.NextLogAt)
            {
                VoxyPacking.NextLogAt = Now + 5.0;
                const int32 Packed = VoxyPacking.Index16 + VoxyPacking.Index24 + VoxyPacking.Direct64;
                UE_LOG(LogExternalLodStream, Display,
                    TEXT("Voxy page packing epoch=%u seconds=%.3f storePages=%d index16=%d index24=%d direct64=%d raw=%d ")
                    TEXT("direct64PayloadBytes=%lld packedAllocatedBytes=%lld"),
                    Config.Epoch, Now - ConfigureAt, Status.Pages, VoxyPacking.Index16, VoxyPacking.Index24,
                    VoxyPacking.Direct64, Status.Pages - Packed, VoxyPacking.DirectPayload, VoxyPacking.Allocated);
            }
        }
#endif
        WriteStatus();
    }

    void Build(const FClipmapStreamView& View,
        const TSharedPtr<FDynamicMaterialRegistry, ESPMode::ThreadSafe>& Materials)
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_ExternalLodBuild);
        const double Start = FPlatformTime::Seconds();
        ON_SCOPE_EXIT { Status.MeshMs += (FPlatformTime::Seconds() - Start) * 1000; WriteQueueStatus(); };
        auto Batch = MakeShared<FExternalLodRenderBatch, ESPMode::ThreadSafe>();
        Batch->Config = Config;
        Batch->Revision = Transaction.Revision;
        Batch->ConfiguredAt = ConfigureAt;
        auto Reserve = [this, &Batch](int64 Bytes)
        {
            const int64 Required = Batch->ReservedMeshBytes + Bytes;
            if (Required > StagingLimit)
            {
                RollbackTransaction(EExternalLodStagingStop::TransactionCpuCapacity, Required, StagingLimit);
                return false;
            }
            if (!FClipmapStreamScheduler::ReserveExternalStaging(Bytes))
            {
                const int64 Available = StagingLimit - FClipmapStreamScheduler::GetExternalStagingUsedBytes() + Batch->ReservedMeshBytes;
                RollbackTransaction(EExternalLodStagingStop::SharedCpuStaging, Required, Available);
                return false;
            }
            Batch->ReservedMeshBytes += Bytes;
            return true;
        };
        if (!Reserve(int64(Dirty.Num()) * sizeof(FExternalLodMesh))) return;
        Batch->Meshes.Reserve(Dirty.Num());
        TSet<uint16> BatchVoxySlots;

        const bool bBootstrap = WorkerCommit.Epoch != Config.Epoch;
        TArray<TPair<FExternalLodKey, double>> Ordered;
        Ordered.Reserve(Dirty.Num());
        for (const FExternalLodKey& Key : Dirty)
        {
            const auto* Page = Store.Find(Key);
            const double Priority = Page ? ScoreClipmapPageBounds(FBox(FVector(Key.Origin), FVector(Page->Max())),
                View, bBootstrap && Key.Detail >= 2) : 20'000.0;
            Ordered.Emplace(Key, Priority);
        }
        Ordered.StableSort([](const auto& A, const auto& B) { return A.Value > B.Value; });
        for (const auto& Priority : Ordered)
        {
            if (bStop.Load() || RequestedWorldSerial.Load() != Config.World.Serial) return;
            const uint64 Available = FClipmapWordRef(Header->Published).load(std::memory_order_acquire) - Read;
            if (Available && Available <= ExternalLodSlotCount && FindConfigure(Available)) return;
            const auto Key = Priority.Key;
            const auto* Page = Store.Find(Key);
            uint64 WatchedRevision = 0;
            if (IsWatchedDhPage(Key))
            {
                WatchedRevision = Page ? Page->Revision : 0;
                if (const auto* Mutation = Transaction.Pages.FindByPredicate([&Key](const auto& Undo) { return Undo.Key == Key; }))
                    WatchedRevision = Mutation->Revision;
            }
            if (!Page)
            {
                auto& Mesh = Batch->Meshes.AddDefaulted_GetRef();
                Mesh.Key = Key;
                Mesh.WatchedRevision = WatchedRevision;
                Mesh.StagingBytes = sizeof(FExternalLodMesh);
                continue;
            }
            TArray<const FExternalLodPage*> Neighbors;
            Store.GatherRenderable(Config, Key.Origin - FIntVector(1), Page->Max() + FIntVector(1), Neighbors);
            FExternalLodMesh Mesh = BuildExternalLodPage(Config, *Page, Neighbors, Dictionary, Materials.Get(),
                StagingLimit - Batch->ReservedMeshBytes);
            ++Status.MeshPagesBuilt;
            if (Mesh.UnresolvedBlocks || Mesh.UnresolvedBiomes || Mesh.UnresolvedVoxyModels)
            {
                // A scene reset can invalidate the registry during meshing.
                RollbackTransaction(EExternalLodStagingStop::MaterialsChanged);
                return;
            }
            if (Mesh.PackedBudgetExceededBytes)
            {
                RollbackTransaction(EExternalLodStagingStop::TransactionCpuCapacity,
                    Batch->ReservedMeshBytes + Mesh.PackedBudgetExceededBytes, StagingLimit);
                return;
            }
            Mesh.Coverage = Page->Coverage;
            Mesh.WatchedRevision = WatchedRevision;
            const int64 MeshBytes = Mesh.GetAllocatedSize();
            if (!Reserve(MeshBytes)) return;
            Mesh.StagingBytes = MeshBytes + sizeof(FExternalLodMesh);
            Batch->Meshes.Add(MoveTemp(Mesh));
            if (Config.bVoxyModels)
            {
                for (const FExternalLodMaterialKey& Material : Page->MaterialKeys)
                {
                    if (!Material.Block) continue;
                    const auto& Model = *Dictionary.Voxy.FindBlock(Material.Block);
                    bool bAlreadyAdded = false;
                    BatchVoxySlots.Add(Model->GpuSlot, &bAlreadyAdded);
                    if (!bAlreadyAdded) Batch->VoxyModels.Add(Model);
                }
            }
        }

        if (Transaction.NumChanges() > 1)
        {
            ++Status.CoalescedBatches;
            Status.CoalescedRecords += Transaction.NumChanges();
        }
        Batch->Feedback = Transaction.Feedback = MakeShared<FExternalLodBatchFeedback, ESPMode::ThreadSafe>();
        ++Status.MeshBatches;
        bConfigChanged = false;
        WorkerReady = MoveTemp(Batch);
    }

    bool ReadWorld(const FExternalLodWorld& World, const FClipmapStreamView& View,
        const TArray<FIntPoint>& Invalidated, FDynamicMaterialRegistry* Materials, const FVoxyTextureReceipt& TextureReceipt)
    {
        if (!Map()) return false;
        SetWorld(World);
        ApplyVoxyTextureReceipt(TextureReceipt);
        ON_SCOPE_EXIT { OfferVoxyModelUploads(); WriteQueueStatus(); };
        for (const FIntPoint Column : Invalidated)
        {
            BlockedMaterialColumns.Remove(Column);
            MaterialColumns.Add(Column);
        }
        FExternalMaterialLookups Lookups{Materials, Dictionary, Materials ? Materials->GetMaterialAvailabilityRevision() : MAX_uint64,
            ReportedMaterials, Config};
        const uint64 Published = FClipmapWordRef(Header->Published).load(std::memory_order_acquire);
        const uint64 Available = Published - Read;
        Status.PublishedRecords = int64(Published);
        Status.QueueDepth = int64(Available);
        if (Available > ExternalLodSlotCount) return Consume(Lookups);
        if (const auto Next = FindConfigure(Available))
        {
            // A valid Configure supersedes even a VRAM/CPU-blocked old epoch.
            // Published slots preceding it are obsolete and can be released.
            Status.StaleRecords += int64(*Next - Read);
            Status.ConsumedRecords += int64(*Next - Read);
            Read = *Next;
            if (!Consume(Lookups, true)) return false;
            PrepareTransaction(View);
            return !Dirty.IsEmpty();
        }

        if (Transaction.Feedback)
        {
            using EState = FExternalLodBatchFeedback::EState;
            const auto Outcome = Transaction.Feedback->State.Load();
            if (Outcome == EState::Pending) return false;
            if (Outcome == EState::Accepted) FinishTransaction();
            else
            {
                EExternalLodStagingStop Cause = EExternalLodStagingStop::ConsumerCancelled;
                if (Outcome == EState::ArenaCapacity) Cause = EExternalLodStagingStop::ArenaCapacity;
                if (Outcome == EState::BootstrapCpuCapacity) Cause = EExternalLodStagingStop::BootstrapCpuCapacity;
                RollbackTransaction(Cause, Transaction.Feedback->RequiredBytes, Transaction.Feedback->AvailableBytes,
                    Transaction.Feedback->ArenaReleaseSequence, Transaction.Feedback->ArenaRequired);
            }
        }
        if (Transaction.NumChanges() > 0) return !Dirty.IsEmpty(); // Mesh pool declined the previous start.

        const bool bRetrying = MutationLimit < NativeChangesPerBatch && (!ReadyChanges.IsEmpty() || !MaterialColumns.IsEmpty());
        if (!bRetrying)
        {
            DhAdmissionView.Reset();
            ResumeCapacityBlockedChanges();
            AdmitPreparedPages(Lookups);
            const double Now = FPlatformTime::Seconds();
            if (MeshWindow.ShouldWait(Now, Available, false)) return false;
            const bool bWasCollecting = MeshWindow.IsOpen();
            MeshWindow.Reset();
            if (!Consume(Lookups)) return false;
            const bool bCommittedEpoch = Config.Source != EExternalLodSource::Builtin && !bConfigChanged && IsCurrentCommit(WorkerCommit);
            if (!bWasCollecting && MeshWindow.TryOpen(bCommittedEpoch, Available == ExternalLodSlotCount,
                ReadyChanges.Num(), Now)) return false;
        }
        // A split after rollback retains the original view until this ready wave drains.
        PrepareTransaction(View);
        if (Dirty.IsEmpty())
        {
            if (Transaction.NumChanges() > 0) FinishTransaction();
            bConfigChanged = false;
            return false;
        }
        return true;
    }

    const FGuid Id;
    const uint64 Nonce;
    const bool bAllowVoxyModels;
    TAtomic<bool> bWorking{false}, bStop{false};
    TAtomic<uint32> RequestedWorldSerial{0};
    FPlatformMemory::FSharedMemoryRegion* Region = nullptr;
    FExternalShmHeader* Header = nullptr;
    FNativePageStore Store;
    FExternalLodDictionary Dictionary;
    TMap<FExternalLodKey, FPendingMaterialPage> PendingMaterials;
    TSet<FExternalLodKey> ReadyMaterials;
    TMap<FExternalLodKey, FPageChange> ReadyChanges;
    TMap<FExternalLodKey, FBlockedChange> BlockedChanges;
    TSet<FExternalLodKey> BlockedRemovals;
    TOptional<FBlockedCapacity> LastBlockedScan;
    TSet<FIntPoint> MaterialColumns;
    TMap<FIntPoint, FBlockedStaging> BlockedMaterialColumns;
    FTransaction Transaction;
    TSet<uint64> ReportedMaterials;
    uint64 LastMaterialAvailability = MAX_uint64;
    uint64 LastVoxyModelAvailability = MAX_uint64, VoxyModelAvailability = 0;
    TSet<FExternalLodKey> Dirty;
    FExternalLodCoalescingWindow MeshWindow;
    TOptional<FClipmapStreamView> DhAdmissionView;
    TOptional<FExternalLodKey> WatchedDhPage;
    FExternalLodConfig Config, GameConfig;
    FExternalLodStatus Status, GameStatus;
    FCommitSnapshot WorkerCommit, GameCommit;
    FCommitSnapshot WorkerArenaPressure, GameArenaPressure;
    FArenaReleaseSnapshot WorkerArenaRelease, GameArenaRelease;
    uint32 LastEpoch = 0;
    uint64 Read = 0, InstalledRevision = 0;
    int64 DictionaryBytes = 0;
    int64 VoxyModelCatalogBytes = 0, VoxyTextureStagingLimit = VoxyTextureStagingBudget, VoxyBlockedBytes = 0;
    int32 NextVoxyTextureSlot = 0;
    TOptional<uint64> VoxyBlockedSlot;
    TOptional<FRawPageWait> RawPageWait;
    uint32 EarlyRemovalSlots = 0;
    FVoxyTextureReceipt GameVoxyTextureReceipt;
    int64 StagingLimit = FClipmapStreamScheduler::GetExternalStagingLimit();
    int64 PageStorageLimit = NativePageBudget;
    int64 QueuedBytes = 0, UndoBytes = 0;
#if !UE_BUILD_SHIPPING
    const bool bTraceVoxyPacking = FParse::Param(FCommandLine::Get(), TEXT("ClipmapVoxyPackingStats"));
    struct FVoxyPackingStats
    {
        int32 Index16 = 0, Index24 = 0, Direct64 = 0;
        int64 DirectPayload = 0, Allocated = 0;
        double NextLogAt = 0.0;
    } VoxyPacking;
#endif
    int32 MutationLimit = NativeChangesPerBatch;
    double ConfigureAt = 0.0;
    double PriorViewAt = 0.0;
    FVector PriorViewPosition = FVector::ZeroVector;
    bool bConfigChanged = false;
    TSet<FIntPoint> PendingInvalidation;
    TSharedPtr<FExternalLodRenderBatch, ESPMode::ThreadSafe> WorkerReady, GameReady;
    TSharedPtr<FExternalLodVoxyModelUploads, ESPMode::ThreadSafe> WorkerVoxyUploads, GameVoxyUploads;
};

FExternalLodStream::FExternalLodStream(FGuid Mapping, uint64 SessionNonce, bool bAllowVoxyModels)
    : State(MakePimpl<FState>(Mapping, SessionNonce, bAllowVoxyModels)) {}

FExternalLodStream::~FExternalLodStream() = default;

FExternalLodRenderBatch::~FExternalLodRenderBatch()
{
    Resolve(FExternalLodBatchFeedback::EState::Cancelled);
    FClipmapStreamScheduler::ReleaseExternalStaging(ReservedMeshBytes);
}

void FExternalLodRenderBatch::Resolve(FExternalLodBatchFeedback::EState Result, int64 RequiredBytes, int64 AvailableBytes,
    uint64 ArenaReleaseSequence, FExternalLodArenaSpace ArenaRequired)
{
    if (!Feedback || bFeedbackPosted) return;
    bFeedbackPosted = true;
    Feedback->RequiredBytes = RequiredBytes;
    Feedback->AvailableBytes = AvailableBytes;
    Feedback->ArenaReleaseSequence = ArenaReleaseSequence;
    Feedback->ArenaRequired = ArenaRequired;
    Feedback->State.Store(Result);
}

void FExternalLodRenderBatch::AcknowledgePublication()
{
    if (Config.Source == EExternalLodSource::DistantHorizons)
    {
        if (const auto Key = GetWatchedDhPage())
        {
            const auto* Mesh = Meshes.FindByPredicate([&Key](const auto& Page) { return Page.Key == *Key && Page.WatchedRevision; });
            if (Mesh)
            {
                // Commit queues slot changes before this command. Bootstrap has already received its drawable slot receipt.
                ENQUEUE_RENDER_COMMAND(ExternalLodTracePagePublication)([Key = *Key, World = Config.World.Serial, Epoch = Config.Epoch,
                    Wire = Mesh->WatchedRevision, High = Revision, Solid = Mesh->SolidFaces, Water = Mesh->WaterFaces,
                    bHasCoverage = Mesh->Coverage.IsValid()](FRHICommandListImmediate&)
                {
                    UE_LOG(LogExternalLodStream, Display, TEXT("DH page watch stage=rt_apply world=%u epoch=%u revision=%llu detail=%u "
                        "origin=%d:%d:%d wireHigh=%llu renderFrame=%u solidQuads=%d waterQuads=%d hasCoverage=%d"),
                        World, Epoch, Wire, Key.Detail, Key.Origin.X, Key.Origin.Y, Key.Origin.Z, High,
                        GFrameNumberRenderThread, Solid, Water, bHasCoverage);
                });
            }
        }
    }
    if (!Feedback || bFeedbackPosted) return;
    bFeedbackPosted = true;
    ENQUEUE_RENDER_COMMAND(ExternalLodAcknowledgePublication)([Result = Feedback](FRHICommandListImmediate&)
    {
        Result->State.Store(FExternalLodBatchFeedback::EState::Accepted);
    });
}

#if WITH_DEV_AUTOMATION_TESTS
void FExternalLodStream::SetStagingLimitForTest(int64 Bytes)
{
    check(IsInGameThread() && !State->bWorking.Load() && !State->Header);
    State->StagingLimit = FMath::Clamp<int64>(Bytes, 1, FClipmapStreamScheduler::GetExternalStagingLimit());
}

void FExternalLodStream::SetPageStorageLimitForTest(int64 Bytes)
{
    check(IsInGameThread() && !State->bWorking.Load() && !State->Header);
    State->PageStorageLimit = FMath::Clamp<int64>(Bytes, 1, NativePageBudget);
}

void FExternalLodStream::SetVoxyTextureStagingLimitForTest(int64 Bytes)
{
    check(IsInGameThread() && !State->bWorking.Load() && !State->Header);
    State->VoxyTextureStagingLimit = FMath::Clamp<int64>(Bytes, 1, VoxyTextureStagingBudget);
}
#endif

void FExternalLodStream::Pump(const FExternalLodWorld& World, const FVector& CameraPosition, const FQuat& CameraOrientation,
    TSharedPtr<MinecraftAnvil::FDynamicMaterialRegistry, ESPMode::ThreadSafe> Materials,
    TConstArrayView<FIntPoint> InvalidatedMaterials)
{
    check(IsInGameThread());
    State->RequestedWorldSerial.Store(World.Serial);
    State->PendingInvalidation.Append(InvalidatedMaterials);
    if (State->bWorking.Load() || State->bStop.Load()) return;
    State->GameStatus = State->Status;
    State->GameConfig = State->Config;
    if (State->GameReady && (State->GameReady->Config.World != World || State->GameReady->Config.Epoch != State->GameConfig.Epoch))
        State->GameReady.Reset();
    if (State->WorkerReady && (State->WorkerReady->Config.World != World || State->WorkerReady->Config.Epoch != State->GameConfig.Epoch))
        State->WorkerReady.Reset();
    if (!State->GameReady) State->GameReady = MoveTemp(State->WorkerReady);
    const auto IsCurrentTextureOffer = [&World, Epoch = State->GameConfig.Epoch](const auto& Uploads)
    {
        return Uploads->WorldSerial == World.Serial && Uploads->Epoch == Epoch;
    };
    if (State->GameVoxyUploads && !IsCurrentTextureOffer(State->GameVoxyUploads)) State->GameVoxyUploads.Reset();
    if (State->WorkerVoxyUploads && !IsCurrentTextureOffer(State->WorkerVoxyUploads)) State->WorkerVoxyUploads.Reset();
    if (!State->GameVoxyUploads) State->GameVoxyUploads = MoveTemp(State->WorkerVoxyUploads);
    State->WorkerCommit = State->GameCommit;
    // The GT renderer renews its pressure report each tick. No stale report if the renderer detaches.
    State->WorkerArenaPressure = State->GameArenaPressure;
    State->GameArenaPressure = {};
    State->WorkerArenaRelease = State->GameArenaRelease;
    FClipmapStreamView View;
    View.Position = CameraPosition;
    View.MinY = World.MinY;
    const auto ToMinecraft = [](const FVector& Axis) { return FVector(-Axis.Y, Axis.Z, Axis.X); };
    View.Direction = ToMinecraft(CameraOrientation.GetForwardVector());
    View.Right = ToMinecraft(CameraOrientation.GetRightVector());
    View.Up = ToMinecraft(CameraOrientation.GetUpVector());
    const double Now = FPlatformTime::Seconds();
    if (State->PriorViewAt > 0.0)
        View.Velocity = (CameraPosition - State->PriorViewPosition) / FMath::Max(0.001, Now - State->PriorViewAt);
    State->PriorViewAt = Now;
    State->PriorViewPosition = CameraPosition;
    State->WatchedDhPage = GetWatchedDhPage();
    State->bWorking.Store(true);
    if (!FClipmapStreamScheduler::QueueExternalRead([Self = AsShared(), World, View, Materials = MoveTemp(Materials),
        Invalidated = State->PendingInvalidation.Array(), TextureReceipt = State->GameVoxyTextureReceipt]
    {
        if (Self->State->ReadWorld(World, View, Invalidated, Materials.Get(), TextureReceipt) && FClipmapStreamScheduler::QueueExternalMesh([Self, View, Materials]
        {
            Self->State->Build(View, Materials);
            Self->State->bWorking.Store(false);
        })) return;
        Self->State->bWorking.Store(false);
    }))
    {
        State->Status.bStreamError = true;
        State->bWorking.Store(false);
        return;
    }
    State->PendingInvalidation.Reset();
    State->GameVoxyTextureReceipt = {};
}

void FExternalLodStream::PublishCommit(uint32 WorldSerial, uint32 Epoch, EExternalLodSource Source)
{
    check(IsInGameThread());
    State->GameCommit = {WorldSerial, Epoch, Source};
}

void FExternalLodStream::ReportArenaPressure(const FExternalLodConfig& Target, bool bBlocked)
{
    check(IsInGameThread());
    State->GameArenaPressure = {};
    if (bBlocked) State->GameArenaPressure = {Target.World.Serial, Target.Epoch, Target.Source};
}

void FExternalLodStream::ReportArenaSpaceFreed(uint32 WorldSerial, uint32 Epoch, EExternalLodSource Source,
    uint64 ReleaseSequence, FExternalLodArenaSpace Available)
{
    check(IsInGameThread());
    State->GameArenaRelease = {{WorldSerial, Epoch, Source}, ReleaseSequence, Available};
}

FExternalLodStatus FExternalLodStream::GetStatus() const { return State->GameStatus; }
FExternalLodConfig FExternalLodStream::GetConfig() const { return State->GameConfig; }

TSharedPtr<FExternalLodRenderBatch, ESPMode::ThreadSafe> FExternalLodStream::TakeReady()
{
    check(IsInGameThread());
    return MoveTemp(State->GameReady);
}

TSharedPtr<FExternalLodVoxyModelUploads, ESPMode::ThreadSafe> FExternalLodStream::TakeVoxyModelUploads()
{
    check(IsInGameThread());
    return MoveTemp(State->GameVoxyUploads);
}

void FExternalLodStream::ReportVoxyModelTexturesUploaded(const FExternalLodVoxyModelUploads& Uploads)
{
    check(IsInGameThread());
    if (!State->GameConfig.bVoxyModels || Uploads.WorldSerial != State->GameConfig.World.Serial
        || Uploads.Epoch != State->GameConfig.Epoch) return;
    auto& Receipt = State->GameVoxyTextureReceipt;
    Receipt.WorldSerial = Uploads.WorldSerial;
    Receipt.Epoch = Uploads.Epoch;
    for (const auto& Model : Uploads.Models) Receipt.Slots.Add(Model->GpuSlot);
}

void FExternalLodStream::Stop()
{
    check(IsInGameThread());
    State->bStop.Store(true);
}
}
