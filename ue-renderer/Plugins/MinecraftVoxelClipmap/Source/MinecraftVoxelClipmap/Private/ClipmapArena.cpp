#include "ClipmapArena.h"

#include "Algo/BinarySearch.h"
#include "Containers/ResourceArray.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "RHICommandList.h"
#include "RenderingThread.h"

namespace MinecraftVoxelClipmap
{
namespace
{
constexpr uint32 SlabLimit = 256 * 1024 * 1024;
static_assert(SlabLimit / sizeof(uint32) == (1u << 26));
static_assert(ClipmapArenaPageBytes % (4 * sizeof(FPackedClipmapQuad)) == 0);
// The light side channel indexes a byte within a group of four quad entries.
static_assert(ClipmapExternalArenaGeometryAlignment % (4 * sizeof(FPackedClipmapQuad)) == 0);
static_assert(ClipmapArenaPageBytes % ClipmapExternalArenaGeometryAlignment == 0);
constexpr uint32 SharedIndexBytes = ClipmapQuadsPerDraw * UE_ARRAY_COUNT(ClipmapQuadIndices) * sizeof(uint32);
constexpr uint32 MaterialBytes = ClipmapMaterialCount * sizeof(FPackedClipmapMaterialGpu);
constexpr uint32 Ring0FaceLutCount = 512;
constexpr uint32 Ring0FaceLutBytes = Ring0FaceLutCount * sizeof(FClipmapRing0FaceLutGpu);
constexpr auto ReadAccess = ERHIAccess::SRVGraphicsNonPixel;
#if WITH_DEV_AUTOMATION_TESTS
TAtomic<int32> GLivePackedArenas{0};
#endif

FShaderResourceViewRHIRef MakeStructuredView(FRHICommandListBase& RHICmdList, FRHIBuffer* Buffer)
{
    return RHICmdList.CreateShaderResourceView(Buffer,
        FRHIViewDesc::CreateBufferSRV().SetType(FRHIViewDesc::EBufferType::Structured));
}

FPackedClipmapMaterialGpu PackVisualProps(const MinecraftAnvil::FCanonicalBlockVisualProps& Props)
{
    const uint32 Flags = (Props.bVegetation ? PackedVegetation : 0u) | (Props.bEmissive ? PackedEmissive : 0u);
    return {Props.LinearAlbedoRGB8, uint32(Props.Roughness) | ((Props.bVegetation ? 18u : 9u) << 8) | (Flags << 16)};
}
}

FClipmapArenaFreeList::FClipmapArenaFreeList(uint32 InCapacity)
    : Capacity(InCapacity), FreeSize(InCapacity), LargestFreeUpperBound(InCapacity)
{
    if (Capacity) Ranges.Add({0, Capacity});
}

bool FClipmapArenaFreeList::Allocate(uint32 Size, FClipmapArenaRange& Out)
{
    check(Size != 0);
    if (Size > FreeSize || Size > LargestFreeUpperBound) return false;
    uint32 LargestSeen = 0;
    for (int32 Index = 0; Index < Ranges.Num(); ++Index)
    {
        FClipmapArenaRange& Range = Ranges[Index];
        if (Range.Size < Size)
        {
            LargestSeen = FMath::Max(LargestSeen, Range.Size);
            continue;
        }
        // An allocation can shrink the largest range, but the old size remains an upper bound.
        bLargestFreeNeedsScan |= Range.Size == LargestFreeUpperBound;
        Out = {Range.Start, Size};
        Range.Start += Size;
        Range.Size -= Size;
        FreeSize -= Size;
        if (!Range.Size) Ranges.RemoveAt(Index, EAllowShrinking::No);
        return true;
    }
    LargestFreeUpperBound = LargestSeen;
    bLargestFreeNeedsScan = false;
    return false;
}

void FClipmapArenaFreeList::Free(FClipmapArenaRange Range)
{
    check(Range.Size && Range.Start <= Capacity && Range.Size <= Capacity - Range.Start);
    FreeSize += Range.Size;
    const int32 Next = Algo::LowerBoundBy(Ranges, Range.Start, &FClipmapArenaRange::Start);
    check(Next == Ranges.Num() || Range.Start + Range.Size <= Ranges[Next].Start);
    check(Next == 0 || Ranges[Next - 1].Start + Ranges[Next - 1].Size <= Range.Start);
    if (Next < Ranges.Num() && Range.Start + Range.Size == Ranges[Next].Start)
    {
        Range.Size += Ranges[Next].Size;
        Ranges.RemoveAt(Next, EAllowShrinking::No);
    }
    if (Next > 0 && Ranges[Next - 1].Start + Ranges[Next - 1].Size == Range.Start)
    {
        Range.Size += Ranges[Next - 1].Size;
        Ranges[Next - 1].Size = Range.Size;
    }
    else
    {
        Ranges.Insert(Range, Next);
    }
    // A merge at least as large as the previous bound is now the exact largest range.
    if (Range.Size >= LargestFreeUpperBound)
    {
        LargestFreeUpperBound = Range.Size;
        bLargestFreeNeedsScan = false;
    }
}

uint32 FClipmapArenaFreeList::GetLargestFree() const
{
    if (bLargestFreeNeedsScan)
    {
        LargestFreeUpperBound = 0;
        for (FClipmapArenaRange Range : Ranges) LargestFreeUpperBound = FMath::Max(LargestFreeUpperBound, Range.Size);
        bLargestFreeNeedsScan = false;
    }
    return LargestFreeUpperBound;
}

struct FClipmapArenaSlab
{
    explicit FClipmapArenaSlab(uint32 Bytes) : Ranges(Bytes) {}

    void InitResources(FRHICommandListImmediate& RHICmdList, uint32 Bytes)
    {
        Buffer = RHICmdList.CreateBuffer(FRHIBufferCreateDesc::CreateStructured(TEXT("Clipmap.QuadArena"),
            Bytes, sizeof(FPackedClipmapQuad)).AddUsage(BUF_Static | BUF_ShaderResource).SetInitialState(ReadAccess));
        View = MakeStructuredView(RHICmdList, Buffer);
    }

    FClipmapArenaFreeList Ranges; // Game thread.
    FBufferRHIRef Buffer; // Render thread.
    FShaderResourceViewRHIRef View;
};

FClipmapArenaUpload::FClipmapArenaUpload(const FClipmapArenaAllocation& InAllocation, FPackedTileMesh&& Mesh)
    : Allocation(InAllocation), Quads(MoveTemp(Mesh.Quads)), BlockLightWords(MoveTemp(Mesh.BlockLightWords))
{
    const uint32 QuadBase = Allocation.QuadBytes.Start / sizeof(FPackedClipmapQuad);
    const uint32 LightBase = (Allocation.QuadBytes.Start + Quads.Num() * sizeof(FPackedClipmapQuad)) / sizeof(uint32);
    for (const FPackedClipmapBrick& Brick : Mesh.Bricks)
    {
        FPackedClipmapBrickGpu& Gpu = Bricks.Add_GetRef(Brick.Gpu);
        if (IsClipmapNativeBrick(Gpu.SignedVoxelSize))
        {
            check(Brick.LightWordOffset == INDEX_NONE);
            continue;
        }
        uint32 Delta = 0;
        if (Brick.LightWordOffset != INDEX_NONE)
        {
            check(Brick.Channel == EChannel::Solid && Brick.LightWordOffset >= 0
                && Brick.LightWordOffset + GetClipmapBlockLightWordCount(Brick.FirstQuad, Brick.QuadCount) <= BlockLightWords.Num());
            Delta = LightBase + Brick.LightWordOffset - (QuadBase + Brick.FirstQuad) / 4;
        }
        Gpu.SignedVoxelSize = int32(PackClipmapBrickStepAndLight(Brick.Gpu.SignedVoxelSize, Delta, Brick.bWaterReceiver));
    }
}

FClipmapArena::FClipmapArena(int64 InBudget, int32 InSubBrickLimit, uint32 MetadataCapacity, ERHIFeatureLevel::Type FeatureLevel,
    EGeometryLayout InLayout)
    : BudgetBytes(InBudget), SubBrickLimit(InSubBrickLimit), GeometryLayout(InLayout),
      BrickRanges(MetadataCapacity), VertexFactory(FeatureLevel)
{
#if WITH_DEV_AUTOMATION_TESTS
    ++GLivePackedArenas;
#endif
}

FClipmapArena::~FClipmapArena()
{
#if WITH_DEV_AUTOMATION_TESTS
    --GLivePackedArenas;
#endif
}

FClipmapArena::FPtr FClipmapArena::Create(int64 Budget, int32 Limit, ERHIFeatureLevel::Type FeatureLevel, EGeometryLayout Layout)
{
    check(IsInGameThread() && Limit > 0 && Limit <= 65536);
    const int64 Available = Budget - SharedIndexBytes - MaterialBytes - Ring0FaceLutBytes;
    if (Available < ClipmapArenaPageBytes + int64(sizeof(FPackedClipmapBrickGpu)))
    {
        return {};
    }
    // Full active + staged capacity at normal budgets. With tiny overrides reserve
    // space for geometry as well, and let actual metadata allocations enforce fit.
    const uint32 MetadataCapacity = uint32(FMath::Min<int64>(2 * Limit, (Available - ClipmapArenaPageBytes) / 4
        / int64(sizeof(FPackedClipmapBrickGpu))));
    if (!MetadataCapacity) return {};
    FPtr Arena = MakeShareable(new FClipmapArena(Budget, Limit, MetadataCapacity, FeatureLevel, Layout), [](FClipmapArena* Value)
    {
        ENQUEUE_RENDER_COMMAND(ReleaseClipmapArena)([Value](FRHICommandListImmediate&)
        {
            Value->ReleaseResources();
            delete Value;
        });
    });
    ENQUEUE_RENDER_COMMAND(InitClipmapArena)([Arena](FRHICommandListImmediate& RHICmdList)
    {
        Arena->InitResources(RHICmdList);
    });
    FClipmapArenaSlab* Initial = Arena->AddSlab(ClipmapArenaPageBytes);
    check(Initial);
    return Arena;
}

bool FClipmapArena::Matches(int64 Budget, int32 Limit, EGeometryLayout Layout) const
{
    return BudgetBytes == Budget && SubBrickLimit == Limit && GeometryLayout == Layout;
}

uint32 FClipmapArena::GetUnreservedSlabBytes() const
{
    return AlignDown(uint32(FMath::Clamp<int64>(BudgetBytes - GetReservedBytes(), 0, SlabLimit)), ClipmapArenaPageBytes);
}

FClipmapArenaSlab* FClipmapArena::AddSlab(uint32 NeededBytes)
{
    const uint32 Bytes = GetUnreservedSlabBytes();
    if (Bytes < NeededBytes) return nullptr;
    FClipmapArenaSlab* Slab = Slabs.Add_GetRef(MakeUnique<FClipmapArenaSlab>(Bytes)).Get();
    SlabBytes += Bytes;
    ENQUEUE_RENDER_COMMAND(InitClipmapQuadSlab)(
        [KeepAlive = AsShared(), Slab, Bytes](FRHICommandListImmediate& RHICmdList)
        {
            Slab->InitResources(RHICmdList, Bytes);
        });
    return Slab;
}

int64 FClipmapArena::GetAlignedGeometryBytes(const FPackedTileMesh& Mesh) const
{
    const uint32 Alignment = GeometryLayout == EGeometryLayout::ExternalLod
        ? ClipmapExternalArenaGeometryAlignment : ClipmapArenaPageBytes;
    return Align(Mesh.GetGeometryBytes(), Alignment);
}

bool FClipmapArena::Allocate(const FPackedTileMesh& Mesh, FClipmapArenaAllocation& Out)
{
    check(IsInGameThread() && !Mesh.Quads.IsEmpty() && !Mesh.Bricks.IsEmpty());
    // The light tail rides in the same allocation as geometry, so partial
    // allocation, upload completion and GPU retirement share one lifetime.
    if (Mesh.GetGpuBytes() > ClipmapStagingSlotBytes) return false;
    const uint32 Bytes = uint32(GetAlignedGeometryBytes(Mesh));
    if (!BrickRanges.Allocate(Mesh.Bricks.Num(), Out.BrickIndices)) return false;
    for (const auto& Slab : Slabs)
    {
        if (Slab->Ranges.Allocate(Bytes, Out.QuadBytes))
        {
            Out.Slab = Slab.Get();
            return true;
        }
    }
    Out.Slab = AddSlab(Bytes);
    if (Out.Slab)
    {
        const bool bAllocated = Out.Slab->Ranges.Allocate(Bytes, Out.QuadBytes);
        check(bAllocated);
        return true;
    }
    BrickRanges.Free(Out.BrickIndices);
    Out = {};
    return false;
}

void FClipmapArena::FreeUnsubmitted(const FClipmapArenaAllocation& Allocation)
{
    check(IsInGameThread());
    Allocation.Slab->Ranges.Free(Allocation.QuadBytes);
    BrickRanges.Free(Allocation.BrickIndices);
}

void FClipmapArena::Retire(TArray<FClipmapArenaAllocation>&& Allocations, ERetirementSource Source)
{
    check(IsInGameThread());
    if (Allocations.IsEmpty()) return;
    const TSharedRef<FRetirement, ESPMode::ThreadSafe> Signal = MakeShared<FRetirement, ESPMode::ThreadSafe>();
    Retired.Add({MoveTemp(Allocations), Signal, Source});
    ENQUEUE_RENDER_COMMAND(RetireClipmapArenaRanges)(
        [Arena = AsShared(), Signal](FRHICommandListImmediate& RHICmdList)
        {
            Signal->Fence = RHICreateGPUFence(TEXT("Clipmap.ArenaRetire"));
            RHICmdList.WriteGPUFence(Signal->Fence);
            Arena->RetireFences.Add(Signal);
        });
}

bool FClipmapArena::Pump()
{
    check(IsInGameThread());
    bool bPublishedRangeReleased = false;
    for (int32 Index = Retired.Num() - 1; Index >= 0; --Index)
    {
        const FRetiredRanges& Ranges = Retired[Index];
        if (!Ranges.Signal->bComplete.Load()) continue;
        for (const FClipmapArenaAllocation& Allocation : Ranges.Allocations)
        {
            FreeUnsubmitted(Allocation);
        }
        bPublishedRangeReleased |= Ranges.Source == ERetirementSource::Published;
        Retired.RemoveAtSwap(Index, EAllowShrinking::No);
    }
    if ((!Retired.IsEmpty() || GetOutstandingStagingBytes()) && !bPollQueued.Exchange(true))
    {
        ENQUEUE_RENDER_COMMAND(PollClipmapArena)(
            [Arena = AsShared()](FRHICommandListImmediate&) { Arena->PollFences_RenderThread(); });
    }
    return bPublishedRangeReleased;
}

int32 FClipmapArena::FindAvailableStagingSlot(uint32 PendingReceipts) const
{
    check(IsInGameThread());
    for (int32 Index = 0; Index < ClipmapStagingSlots; ++Index)
    {
        const int32 Slot = (StagingCursor + Index) % ClipmapStagingSlots;
        if (!(PendingReceipts & (1u << Slot)) && !Staging[Slot].Bytes.Load()) return Slot;
    }
    return INDEX_NONE;
}

void FClipmapArena::QueueUploads(int32 Slot, TArray<FClipmapArenaUpload>&& Uploads, uint32 Bytes)
{
    check(IsInGameThread() && !Staging[Slot].Bytes.Load() && Bytes && Bytes <= ClipmapStagingSlotBytes);
    Staging[Slot].Bytes.Store(Bytes);
    StagingCursor = (Slot + 1) % ClipmapStagingSlots;
    PeakStagingBytes = FMath::Max(PeakStagingBytes, GetOutstandingStagingBytes());
    int64 QueuedCpuBytes = Uploads.GetAllocatedSize();
    for (const auto& Upload : Uploads)
        QueuedCpuBytes += int64(Upload.Quads.GetAllocatedSize()) + Upload.BlockLightWords.GetAllocatedSize();
    Staging[Slot].QueuedCpuBytes.Store(QueuedCpuBytes);
    ENQUEUE_RENDER_COMMAND(UploadClipmapArenaRanges)(
        [Arena = AsShared(), Slot, Uploads = MoveTemp(Uploads), Bytes](FRHICommandListImmediate& RHICmdList)
        {
            Arena->CopyUploads(RHICmdList, Slot, Uploads, Bytes);
            Arena->Staging[Slot].QueuedCpuBytes.Store(0);
        });
}

int64 FClipmapArena::GetSharedGeometryBytes() const
{
    return SharedIndexBytes + MaterialBytes + Ring0FaceLutBytes;
}

int64 FClipmapArena::GetUsedBytes() const
{
    int64 Bytes = int64(BrickRanges.GetCapacity() - BrickRanges.GetFreeSize()) * sizeof(FPackedClipmapBrickGpu);
    for (const auto& Slab : Slabs) Bytes += Slab->Ranges.GetCapacity() - Slab->Ranges.GetFreeSize();
    return Bytes + GetSharedGeometryBytes();
}

int64 FClipmapArena::GetReservedBytes() const
{
    return SlabBytes + int64(BrickRanges.GetCapacity()) * sizeof(FPackedClipmapBrickGpu)
        + GetSharedGeometryBytes();
}

int32 FClipmapArena::GetRetiringTiles() const
{
    int32 Tiles = 0;
    for (const FRetiredRanges& Group : Retired) Tiles += Group.Allocations.Num();
    return Tiles;
}

int64 FClipmapArena::GetQueuedCpuBytes() const
{
    int64 Result = 0;
    for (const FStagingSlot& Slot : Staging) Result += Slot.QueuedCpuBytes.Load();
    return Result;
}

int64 FClipmapArena::GetOutstandingStagingBytes() const
{
    int64 Bytes = 0;
    for (const FStagingSlot& Slot : Staging) Bytes += Slot.Bytes.Load();
    return Bytes;
}

FClipmapArena::FFreeGeometry FClipmapArena::GetFreeGeometry() const
{
    FFreeGeometry Free;
    for (const auto& Slab : Slabs)
    {
        Free.Bytes += Slab->Ranges.GetFreeSize();
        Free.LargestRangeBytes = FMath::Max(Free.LargestRangeBytes, Slab->Ranges.GetLargestFree());
    }
    return Free;
}

uint32 FClipmapArena::GetLargestAllocatableGeometryBytes() const
{
    uint32 Largest = GetUnreservedSlabBytes();
    for (const auto& Slab : Slabs) Largest = FMath::Max(Largest, Slab->Ranges.GetLargestFree());
    return Largest;
}

double FClipmapArena::GetFragmentation() const
{
    const FFreeGeometry Free = GetFreeGeometry();
    return Free.Bytes ? 1.0 - double(Free.LargestRangeBytes) / double(Free.Bytes) : 0.0;
}

FClipmapQuadDraw FClipmapArena::GetDrawData(const FClipmapArenaAllocation& Allocation, FIntVector Origin,
    int32 LocalBrick) const
{
    FRHIShaderResourceView* SlabView = Allocation.Slab->View.GetReference();
    return {SlabView, BrickView.GetReference(), MaterialView.GetReference(),
        Ring0FaceLutView.GetReference(), SlabView,
        FIntVector4(Origin.X, Origin.Y, Origin.Z, Allocation.BrickIndices.Start + LocalBrick),
        nullptr, 0u};
}

void FClipmapArena::UpdateRing0FaceLut(TArray<FClipmapRing0FaceLutGpu> Entries)
{
    check(IsInGameThread());
    if (Entries.Num() > int32(Ring0FaceLutCount))
    {
        Entries.SetNum(int32(Ring0FaceLutCount));
    }
    else if (Entries.Num() < int32(Ring0FaceLutCount))
    {
        const int32 OldNum = Entries.Num();
        Entries.SetNum(int32(Ring0FaceLutCount));
        for (int32 Index = OldNum; Index < int32(Ring0FaceLutCount); ++Index)
        {
            Entries[Index] = FClipmapRing0FaceLutGpu{};
        }
    }
    ENQUEUE_RENDER_COMMAND(UpdateClipmapRing0FaceLut)(
        [Arena = AsShared(), Data = MoveTemp(Entries)](FRHICommandListImmediate& RHICmdList)
        {
            Arena->UploadRing0FaceLut_RenderThread(RHICmdList, Data);
        });
}

void FClipmapArena::UpdateMaterialLut(TConstArrayView<MinecraftAnvil::FCanonicalBlockVisualProps> DynamicProps)
{
    check(IsInGameThread());
    const uint32 Start = CanonicalVisualIdBase + uint32(MinecraftAnvil::GetCanonicalBlockVisualCount());
    TArray<FPackedClipmapMaterialGpu> Entries;
    Entries.Reserve(CanonicalVisualIdEnd - Start);
    for (uint32 Id = Start; Id < CanonicalVisualIdEnd; ++Id)
    {
        const int32 Slot = int32(Id - Start);
        Entries.Add(PackVisualProps(DynamicProps.IsValidIndex(Slot)
            ? DynamicProps[Slot] : MinecraftAnvil::FCanonicalBlockVisualProps{}));
    }
    if (Entries.IsEmpty()) return;
    ENQUEUE_RENDER_COMMAND(UpdateClipmapMaterialLut)(
        [Arena = AsShared(), Start, Data = MoveTemp(Entries)](FRHICommandListImmediate& RHICmdList)
        {
            if (!Arena->MaterialBuffer) return;
            const uint32 Bytes = Data.Num() * sizeof(FPackedClipmapMaterialGpu);
            FBufferRHIRef Upload = RHICmdList.CreateBuffer(
                FRHIBufferCreateDesc::CreateVertex(TEXT("Clipmap.MaterialLutUpload"), Bytes)
                    .AddUsage(BUF_Dynamic | BUF_SourceCopy).SetInitialState(ERHIAccess::CopySrc));
            void* Mapped = RHICmdList.LockBuffer(Upload, 0, Bytes, RLM_WriteOnly);
            FMemory::Memcpy(Mapped, Data.GetData(), Bytes);
            RHICmdList.UnlockBuffer(Upload);
            RHICmdList.Transition(FRHITransitionInfo(Arena->MaterialBuffer, ReadAccess, ERHIAccess::CopyDest));
            RHICmdList.CopyBufferRegion(Arena->MaterialBuffer, Start * sizeof(FPackedClipmapMaterialGpu), Upload, 0, Bytes);
            RHICmdList.Transition(FRHITransitionInfo(Arena->MaterialBuffer, ERHIAccess::CopyDest, ReadAccess));
        });
}

void FClipmapArena::InitResources(FRHICommandListImmediate& RHICmdList)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_InitArena);
    BrickBuffer = RHICmdList.CreateBuffer(FRHIBufferCreateDesc::CreateStructured(TEXT("Clipmap.BrickMetadata"),
        BrickRanges.GetCapacity() * sizeof(FPackedClipmapBrickGpu), sizeof(FPackedClipmapBrickGpu))
        .AddUsage(BUF_Static | BUF_ShaderResource).SetInitialState(ReadAccess));
    BrickView = MakeStructuredView(RHICmdList, BrickBuffer);
    StagingBuffer = RHICmdList.CreateBuffer(FRHIBufferCreateDesc::CreateVertex(TEXT("Clipmap.Staging"), ClipmapStagingBytes)
        .AddUsage(BUF_Dynamic | BUF_SourceCopy).SetInitialState(ERHIAccess::CopySrc));

    TArray<FPackedClipmapMaterialGpu> Materials;
    Materials.Reserve(ClipmapMaterialCount);
    for (uint32 Id = 0; Id < ClipmapMaterialCount; ++Id)
        Materials.Add(IsCanonicalVisualMaterialId(Id) ? PackVisualProps(
            MinecraftAnvil::GetStaticCanonicalBlockVisualProps(int32(Id - CanonicalVisualIdBase))) : GetPackedClipmapMaterial(Id));
    FResourceArrayUploadArrayView LutUpload(Materials);
    MaterialBuffer = RHICmdList.CreateBuffer(FRHIBufferCreateDesc::CreateStructured(TEXT("Clipmap.MaterialLut"),
        uint32(LutUpload.SizeInBytes), sizeof(FPackedClipmapMaterialGpu)).AddUsage(BUF_Static | BUF_ShaderResource)
        .SetInitActionResourceArray(&LutUpload).SetInitialState(ReadAccess));
    MaterialView = MakeStructuredView(RHICmdList, MaterialBuffer);

    TArray<FClipmapRing0FaceLutGpu> DefaultRing0Lut;
    DefaultRing0Lut.SetNum(int32(Ring0FaceLutCount));
    FResourceArrayUploadArrayView Ring0LutUpload(DefaultRing0Lut);
    Ring0FaceLutBuffer = RHICmdList.CreateBuffer(FRHIBufferCreateDesc::CreateStructured(TEXT("Clipmap.Ring0FaceLut"),
        uint32(Ring0LutUpload.SizeInBytes), sizeof(FClipmapRing0FaceLutGpu)).AddUsage(BUF_Static | BUF_ShaderResource)
        .SetInitActionResourceArray(&Ring0LutUpload).SetInitialState(ReadAccess));
    Ring0FaceLutView = MakeStructuredView(RHICmdList, Ring0FaceLutBuffer);

    TArray<uint32> Indices;
    Indices.Reserve(ClipmapQuadsPerDraw * UE_ARRAY_COUNT(ClipmapQuadIndices));
    for (uint32 Quad = 0; Quad < ClipmapQuadsPerDraw; ++Quad)
    {
        for (uint16 Corner : ClipmapQuadIndices) Indices.Add(Quad * 4 + Corner);
    }
    FResourceArrayUploadArrayView IndexUpload(Indices);
    IndexBuffer.InitResource(RHICmdList);
    IndexBuffer.IndexBufferRHI = RHICmdList.CreateBuffer(FRHIBufferCreateDesc::CreateIndex(TEXT("Clipmap.SharedQuadIndices"),
        uint32(IndexUpload.SizeInBytes), sizeof(uint32)).AddUsage(BUF_Static).SetInitActionResourceArray(&IndexUpload)
        .DetermineInitialState());
    VertexFactory.InitResource(RHICmdList);
}

void FClipmapArena::ReleaseResources()
{
    IndexBuffer.ReleaseResource();
    VertexFactory.ReleaseResource();
}

void FClipmapArena::CopyUploads(FRHICommandListImmediate& RHICmdList, int32 SlotIndex,
    const TArray<FClipmapArenaUpload>& Uploads, uint32 Bytes)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftVoxelClipmap_StagePackedQuads);
    FStagingSlot& Slot = Staging[SlotIndex];
    const uint32 Start = SlotIndex * ClipmapStagingSlotBytes;
    uint32 Offset = Start;
    // D3D12 maps this dynamic upload heap once. NoOverwrite and an explicit GPU
    // fence per slot keep it fixed-size and prevent renames or overlapping writes.
    auto* Mapped = static_cast<uint8*>(RHICmdList.LockBuffer(StagingBuffer, 0, ClipmapStagingBytes, RLM_WriteOnly_NoOverwrite));
    TArray<FRHITransitionInfo, TInlineAllocator<9>> Enter, Leave;
    const auto AddTransitions = [&Enter, &Leave](FRHIBuffer* Buffer)
    {
        Enter.Emplace(Buffer, ReadAccess, ERHIAccess::CopyDest);
        Leave.Emplace(Buffer, ERHIAccess::CopyDest, ReadAccess);
    };
    AddTransitions(BrickBuffer);
    TArray<FRHIBuffer*, TInlineAllocator<8>> Destinations;
    for (const FClipmapArenaUpload& Upload : Uploads)
    {
        FRHIBuffer* Target = Upload.Allocation.Slab->Buffer;
        if (!Destinations.Contains(Target))
        {
            Destinations.Add(Target);
            AddTransitions(Target);
        }
        const uint32 QuadBytes = Upload.Quads.Num() * sizeof(FPackedClipmapQuad);
        const uint32 MetaBytes = Upload.Bricks.Num() * sizeof(FPackedClipmapBrickGpu);
        FMemory::Memcpy(Mapped + Offset, Upload.Quads.GetData(), QuadBytes);
        Offset += QuadBytes;
        const uint32 LightBytes = Upload.BlockLightWords.Num() * sizeof(uint32);
        if (LightBytes)
        {
            FMemory::Memcpy(Mapped + Offset, Upload.BlockLightWords.GetData(), LightBytes);
            Offset += LightBytes;
        }
        FMemory::Memcpy(Mapped + Offset, Upload.Bricks.GetData(), MetaBytes);
        Offset += MetaBytes;
    }
    RHICmdList.UnlockBuffer(StagingBuffer);
    check(Offset == Start + Bytes);
    RHICmdList.Transition(Enter);
    Offset = Start;
    for (const FClipmapArenaUpload& Upload : Uploads)
    {
        const FClipmapArenaAllocation& Allocation = Upload.Allocation;
        const uint32 GeometryBytes = Upload.Quads.Num() * sizeof(FPackedClipmapQuad) + Upload.BlockLightWords.Num() * sizeof(uint32);
        const uint32 MetaBytes = Upload.Bricks.Num() * sizeof(FPackedClipmapBrickGpu);
        check(GeometryBytes <= Allocation.QuadBytes.Size);
        RHICmdList.CopyBufferRegion(Allocation.Slab->Buffer, Allocation.QuadBytes.Start, StagingBuffer, Offset, GeometryBytes);
        Offset += GeometryBytes;
        RHICmdList.CopyBufferRegion(BrickBuffer, Allocation.BrickIndices.Start * sizeof(FPackedClipmapBrickGpu),
            StagingBuffer, Offset, MetaBytes);
        Offset += MetaBytes;
    }
    RHICmdList.Transition(Leave);
    if (!Slot.Fence) Slot.Fence = RHICreateGPUFence(TEXT("Clipmap.UploadSlot"));
    RHICmdList.WriteGPUFence(Slot.Fence);
}

void FClipmapArena::UploadRing0FaceLut_RenderThread(FRHICommandListImmediate& RHICmdList,
    const TArray<FClipmapRing0FaceLutGpu>& Entries)
{
    check(IsInRenderingThread());
    if (!Ring0FaceLutBuffer) return;
    check(Entries.Num() == int32(Ring0FaceLutCount));
    FBufferRHIRef UploadBuffer = RHICmdList.CreateBuffer(
        FRHIBufferCreateDesc::CreateVertex(TEXT("Clipmap.Ring0FaceLutUpload"), Ring0FaceLutBytes)
            .AddUsage(BUF_Dynamic | BUF_SourceCopy)
            .SetInitialState(ERHIAccess::CopySrc));
    void* Mapped = RHICmdList.LockBuffer(UploadBuffer, 0, Ring0FaceLutBytes, RLM_WriteOnly);
    FMemory::Memcpy(Mapped, Entries.GetData(), Ring0FaceLutBytes);
    RHICmdList.UnlockBuffer(UploadBuffer);
    RHICmdList.Transition(FRHITransitionInfo(Ring0FaceLutBuffer, ReadAccess, ERHIAccess::CopyDest));
    RHICmdList.CopyBufferRegion(Ring0FaceLutBuffer, 0, UploadBuffer, 0, Ring0FaceLutBytes);
    RHICmdList.Transition(FRHITransitionInfo(Ring0FaceLutBuffer, ERHIAccess::CopyDest, ReadAccess));
}

void FClipmapArena::PollFences_RenderThread()
{
    for (FStagingSlot& Slot : Staging)
    {
        if (Slot.Fence && Slot.Fence->Poll())
        {
            Slot.Fence->Clear();
            Slot.Bytes.Store(0);
        }
    }
    for (int32 Index = RetireFences.Num() - 1; Index >= 0; --Index)
    {
        if (RetireFences[Index]->Fence->Poll())
        {
            RetireFences[Index]->bComplete.Store(true);
            RetireFences.RemoveAtSwap(Index, EAllowShrinking::No);
        }
    }
    bPollQueued.Store(false);
}

#if WITH_DEV_AUTOMATION_TESTS
int32 GetLivePackedArenaResources()
{
    return GLivePackedArenas.Load();
}
#endif
}
