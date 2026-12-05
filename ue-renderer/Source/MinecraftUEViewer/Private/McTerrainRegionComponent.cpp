#include "McTerrainRegionComponent.h"
#include "BridgeQuality.h"

#include "Algo/AnyOf.h"
#include "CommonRenderResources.h"
#include "Engine/Engine.h"
#include "GlobalShader.h"
#include "PipelineStateCache.h"
#include "PostProcess/PostProcessMaterialInputs.h"
#include "RenderGraphUtils.h"
#include "SceneViewExtension.h"
#include "ScreenPass.h"

#include "HAL/IConsoleManager.h"
#include "McTerrainVertexFactory.h"
#include "Misc/CommandLine.h"
#include "Misc/FileHelper.h"
#include "Misc/Parse.h"
#include "Materials/Material.h"
#include "MeshBatch.h"
#include "PrimitiveSceneProxy.h"
#include "PrimitiveUniformShaderParametersBuilder.h"
#include "RayTracingGeometry.h"
#include "RenderUtils.h"
#include "SceneInterface.h"
#include "SceneManagement.h"
#include "SceneView.h"

#if RHI_RAYTRACING
#include "RayTracingInstance.h"
#endif

DEFINE_LOG_CATEGORY_STATIC(LogMinecraftTerrainRegion, Log, All);

namespace
{
    using namespace McTerrain;

    // Keep the shared index buffer's ray-traceable primitives contiguous.
    constexpr ELayer IndexLayerOrder[] = {Solid, Cutout, CutoutNoShadow, Foliage, Translucent, Vegetation, FoliageInner, Water, SmallEmitter};
    static_assert(UE_ARRAY_COUNT(IndexLayerOrder) == LayerCount);

    TAutoConsoleVariable<int32> CVarCsmCullTerrainPages(TEXT("mcue.Shadows.CsmCullTerrainPages"), 0,
        TEXT("Cull terrain pages outside CSM caster volumes when gathering shadow depth batches."),
        ECVF_RenderThreadSafe);

    const FString& RayStatisticsPath()
    {
        static const FString Path = []
        {
            FString Result;
            FParse::Value(FCommandLine::Get(), TEXT("BridgeRegionStatsFile="), Result);
            return Result;
        }();
        return Path;
    }

    TAtomic<uint64> RayBlasBuilds{0};
    TAtomic<uint64> RaySubmitted{0};
    TAtomic<uint64> RayOutOfRange{0};

    struct FQuadRange
    {
        int32 Start;
        int32 Count;
    };

    struct FSectionRange : FQuadRange
    {
        int32 FirstIndex = 0;
        FBox LocalBounds{ForceInit};
        bool bHasDarkVertices = false;
    };

    constexpr int32 VerticesPerQuad = 4;
    constexpr int32 IndicesPerQuad = 6;
    constexpr int32 TrianglesPerQuad = 2;
    constexpr int32 MinPageQuads = 512;
    constexpr int32 MaxRegularPageQuads = 8192;
    constexpr uint64 MaxComparisonBytes = 64 * 1024 * 1024;
    uint64 ComparisonBytes = 0; // Game-thread snapshots only.

    enum EStreamChange : uint8
    {
        PositionChanged = 1 << 0,
        UVChanged = 1 << 1,
        TangentChanged = 1 << 2,
        ColorChanged = 1 << 3,
        FaceDataChanged = 1 << 4,
        AllStreams = PositionChanged | UVChanged | TangentChanged | ColorChanged | FaceDataChanged
    };

    struct FRegionUpload
    {
        int32 Slot;
        TSharedPtr<const FSectionData, ESPMode::ThreadSafe> Data;
        uint8 Changed[LayerCount]{};
    };

    uint64 AllocatedBytes(const FSectionData& Data)
    {
        uint64 Bytes = sizeof(FSectionData);
        for (const FLayerData& Layer : Data.Layers)
        {
            Bytes += Layer.Positions.GetAllocatedSize() + Layer.UVs.GetAllocatedSize() +
                Layer.Tangents.GetAllocatedSize() + Layer.Colors.GetAllocatedSize() + Layer.WetFaces.GetAllocatedSize();
        }
        return Bytes;
    }

    template <typename T>
    bool SameBytes(const TArray<T>& A, const TArray<T>& B)
    {
        return A.Num() == B.Num() && (A.IsEmpty() ||
            FMemory::Memcmp(A.GetData(), B.GetData(), A.Num() * sizeof(T)) == 0);
    }

    constexpr uint32 ShoreZMask = (1u << 18) - 1;
    constexpr uint32 ShoreTimeMask = (1u << 28) - 1;
    constexpr uint32 ShoreDecayTicks = 8 * 16;

    bool IsShoreSegment(const uint32* Segment)
    {
        return Segment[0] != Segment[2] || (Segment[1] & ShoreZMask) != (Segment[3] & ShoreZMask);
    }

    uint32 ShoreRetiredAt(const uint32* Segment)
    {
        return (Segment[1] >> 18) | ((Segment[3] >> 18) << 14);
    }

    void RetainShoreHistory(const FLayerData& Previous, FLayerData& Current, uint32 Now)
    {
        if (Previous.WetFaces.IsEmpty() || !SameBytes(Previous.Positions, Current.Positions)) return;
        TArray<FIndexedFaceData> Combined;
        Combined.Reserve(FMath::Max(Previous.WetFaces.Num(), Current.WetFaces.Num()));
        int32 Next = 0;
        for (const FIndexedFaceData& Old : Previous.WetFaces)
        {
            while (Next < Current.WetFaces.Num() && Current.WetFaces[Next].Quad < Old.Quad)
            {
                Combined.Add(Current.WetFaces[Next++]);
            }
            FIndexedFaceData Face{Old.Quad, {}};
            if (Next < Current.WetFaces.Num() && Current.WetFaces[Next].Quad == Old.Quad)
            {
                Face = Current.WetFaces[Next++];
            }
            for (int32 I = 0; I < 8; I += 4)
            {
                const uint32* OldSegment = Old.Data.Words + I;
                if (!IsShoreSegment(OldSegment)) continue;
                const uint32 Before = ShoreRetiredAt(OldSegment);
                if (Before && ((Now - Before) & ShoreTimeMask) >= ShoreDecayTicks) continue;

                const uint32 A = OldSegment[1] & ShoreZMask;
                const uint32 B = OldSegment[3] & ShoreZMask;
                int32 Free = INDEX_NONE;
                bool bAlreadyWet = false;
                for (int32 J = 0; J < 8; J += 4)
                {
                    const uint32* NewSegment = Face.Data.Words + J;
                    if (!IsShoreSegment(NewSegment))
                    {
                        if (Free == INDEX_NONE) Free = J;
                    }
                    else if (NewSegment[0] == OldSegment[0] && (NewSegment[1] & ShoreZMask) == A &&
                        NewSegment[2] == OldSegment[2] && (NewSegment[3] & ShoreZMask) == B)
                    {
                        bAlreadyWet = true;
                    }
                }
                if (!bAlreadyWet && Free != INDEX_NONE)
                {
                    const uint32 Stamp = Before ? Before : FMath::Max(Now, 1u);
                    uint32* NewSegment = Face.Data.Words + Free;
                    NewSegment[0] = OldSegment[0];
                    NewSegment[1] = A | ((Stamp & ((1u << 14) - 1)) << 18);
                    NewSegment[2] = OldSegment[2];
                    NewSegment[3] = B | ((Stamp >> 14) << 18);
                }
            }
            if (IsShoreSegment(Face.Data.Words) || IsShoreSegment(Face.Data.Words + 4)) Combined.Add(Face);
        }
        for (; Next < Current.WetFaces.Num(); ++Next) Combined.Add(Current.WetFaces[Next]);
        Current.WetFaces = MoveTemp(Combined);
    }

    // Shipped terrain uses UV0 and vertex alpha for masked coverage. Light UV and RGB tint only shade it.
    bool SameCoverage(const FLayerData& Old, const FLayerData& New, uint8 Changed)
    {
        if (Changed & PositionChanged)
        {
            return false;
        }
        if ((Changed & (UVChanged | ColorChanged)) == 0)
        {
            return true;
        }
        for (int32 Index = 0; Index < New.Positions.Num(); ++Index)
        {
            if (((Changed & UVChanged) && (Old.UVs[Index].U != New.UVs[Index].U || Old.UVs[Index].V != New.UVs[Index].V)) ||
                ((Changed & ColorChanged) && Old.Colors[Index].A != New.Colors[Index].A))
            {
                return false;
            }
        }
        return true;
    }

    bool LayerInRayTracing(int32 Layer, bool bOpaqueRayFoliage)
    {
        return Layer != Water && Layer != SmallEmitter && !(bOpaqueRayFoliage && Layer == FoliageInner);
    }

    bool LayerCastsShadow(int32 Layer)
    {
        return Layer == Solid || Layer == Cutout || Layer == Foliage;
    }

    bool LayerSupportsCaveGlow(int32 Layer)
    {
        return Layer == Solid || Layer == Cutout || Layer == CutoutNoShadow || Layer == Foliage ||
            Layer == FoliageInner || Layer == Vegetation;
    }

    bool HasDarkVertices(const FLayerData& Data, int32 Layer)
    {
        return LayerSupportsCaveGlow(Layer) && Algo::AnyOf(Data.UVs, [](const FTerrainUVs& UV)
        {
            return UV.SkyLight < 2 * 4369 && ((UV.BlockLight >> 7) & 15) < 2;
        });
    }

    void IncludeMaskedFaces(FShadowAtlasCoverage& Coverage, const TArray<FTerrainUVs>& UVs)
    {
        for (int32 I = 0; I < UVs.Num(); I += VerticesPerQuad)
        {
            FIntPoint Min(UVs[I].U, UVs[I].V);
            FIntPoint Max = Min;
            for (int32 V = 1; V < VerticesPerQuad; ++V)
            {
                const FIntPoint UV(UVs[I + V].U, UVs[I + V].V);
                Min = Min.ComponentMin(UV);
                Max = Max.ComponentMax(UV);
            }
            Coverage.Include(Min, Max, FIntPoint(MAX_uint16, MAX_uint16));
        }
    }

    void UploadTerrainRange(FRHICommandListImmediate& RHICmdList, FRHIBuffer* Buffer,
        uint32 Offset, const void* Data, uint32 Bytes)
    {
        if (Bytes == 0)
        {
            return;
        }
#if PLATFORM_MAC
        // Metal's write locks replace the backing buffer and do not support a
        // nonzero destination offset. Keep the other sections in the page intact.
        FBufferRHIRef Staging = RHICmdList.CreateBuffer(
            FRHIBufferCreateDesc::CreateVertex(TEXT("MinecraftTerrain.Upload"), Bytes)
            .AddUsage(BUF_Dynamic | BUF_SourceCopy | BUF_KeepCPUAccessible).SetInitialState(ERHIAccess::CopySrc));
        void* Target = RHICmdList.LockBuffer(Staging, 0, Bytes, RLM_WriteOnly);
        FMemory::Memcpy(Target, Data, Bytes);
        RHICmdList.UnlockBuffer(Staging);
        RHICmdList.Transition(FRHITransitionInfo(Buffer, ERHIAccess::Unknown, ERHIAccess::CopyDest));
        RHICmdList.CopyBufferRegion(Buffer, Offset, Staging, 0, Bytes);
        RHICmdList.Transition(FRHITransitionInfo(Buffer, ERHIAccess::CopyDest, ERHIAccess::VertexOrIndexBuffer | ERHIAccess::SRVMask));
        RHICmdList.EnqueueLambda([Staging = MoveTemp(Staging)](FRHICommandListImmediate&) {});
#else
        void* Target = RHICmdList.LockBuffer(Buffer, Offset, Bytes, RLM_WriteOnly);
        FMemory::Memcpy(Target, Data, Bytes);
        RHICmdList.UnlockBuffer(Buffer);
#endif
    }

    class FVertexPage
    {
    public:
        FVertexPage(FRHICommandListBase& RHICmdList, ERHIFeatureLevel::Type FeatureLevel, int32 InCapacity, bool bInWater)
            : Capacity(InCapacity), VertexFactory(FeatureLevel), bWater(bInWater)
        {
            const uint32 Vertices = Capacity * VerticesPerQuad;
            const auto MakeStream = [&](FVertexBuffer& Buffer, const TCHAR* Name, uint32 Stride, EPixelFormat Format)
            {
                Buffer.InitResource(RHICmdList);
                Buffer.VertexBufferRHI = RHICmdList.CreateBuffer(
                    FRHIBufferCreateDesc::CreateVertex(Name, Vertices * Stride)
                    .AddUsage(BUF_Static | BUF_ShaderResource).DetermineInitialState());
                return RHICmdList.CreateShaderResourceView(Buffer.VertexBufferRHI,
                    FRHIViewDesc::CreateBufferSRV().SetType(FRHIViewDesc::EBufferType::Typed).SetFormat(Format));
            };
            PositionSRV = MakeStream(Positions, TEXT("MinecraftTerrain.Positions"), sizeof(FVector3f), PF_R32_FLOAT);
            EmptyFaceData = RHICmdList.CreateShaderResourceView(Positions.VertexBufferRHI,
                FRHIViewDesc::CreateBufferSRV().SetType(FRHIViewDesc::EBufferType::Typed).SetFormat(PF_R32_UINT));
            VertexFactory.BindFaceData(EmptyFaceData, 0);
            UVSRV = MakeStream(UVs, TEXT("MinecraftTerrain.UVs"), sizeof(FTerrainUVs), PF_G16R16);
            TangentSRV = MakeStream(Tangents, TEXT("MinecraftTerrain.Tangents"), sizeof(FTangents), PF_R8G8B8A8_SNORM);
            ColorSRV = MakeStream(Colors, TEXT("MinecraftTerrain.Colors"), sizeof(FColor), PF_R8G8B8A8);

            constexpr EVertexStreamUsage Manual = EVertexStreamUsage::ManualFetch;
            FLocalVertexFactory::FDataType Data;
            Data.PositionComponent = FVertexStreamComponent(&Positions, 0, sizeof(FVector3f), VET_Float3);
            Data.PositionComponentSRV = PositionSRV;
            Data.TangentBasisComponents[0] = FVertexStreamComponent(&Tangents, 0, sizeof(FTangents), VET_PackedNormal, Manual);
            Data.TangentBasisComponents[1] = FVertexStreamComponent(&Tangents, sizeof(FPackedNormal), sizeof(FTangents), VET_PackedNormal, Manual);
            Data.TangentsSRV = TangentSRV;
            Data.TextureCoordinates.Add(FVertexStreamComponent(&UVs, 0, sizeof(FTerrainUVs), VET_UShort2N, Manual));
            Data.TextureCoordinates.Add(FVertexStreamComponent(&UVs, STRUCT_OFFSET(FTerrainUVs, BlockLight),
                sizeof(FTerrainUVs), VET_UShort2N, Manual));
            Data.TextureCoordinatesSRV = UVSRV;
            Data.NumTexCoords = 2;
            Data.ColorComponent = FVertexStreamComponent(&Colors, 0, sizeof(FColor), VET_Color, Manual);
            Data.ColorComponentsSRV = ColorSRV;
            Data.ColorIndexMask = ~0u;
            VertexFactory.SetData(RHICmdList, Data);
            VertexFactory.InitResource(RHICmdList);
        }

        ~FVertexPage()
        {
            VertexFactory.ReleaseResource();
            Positions.ReleaseResource();
            UVs.ReleaseResource();
            Tangents.ReleaseResource();
            Colors.ReleaseResource();
        }

        int32 Allocate(int32 Count)
        {
            for (int32 Index = 0; Index < Free.Num(); ++Index)
            {
                FQuadRange& Range = Free[Index];
                if (Range.Count >= Count)
                {
                    const int32 Start = Range.Start;
                    Range.Start += Count;
                    Range.Count -= Count;
                    if (Range.Count == 0)
                    {
                        Free.RemoveAt(Index, EAllowShrinking::No);
                    }
                    return Start;
                }
            }
            if (Count > Capacity - HighWater)
            {
                return INDEX_NONE;
            }
            const int32 Start = HighWater;
            HighWater += Count;
            return Start;
        }

        void FreeRange(FQuadRange Range)
        {
            WetRanges.Remove(Range.Start);
            ReleaseDryFaceData();
            int32 Index = 0;
            while (Index < Free.Num() && Free[Index].Start < Range.Start)
            {
                ++Index;
            }
            if (Index > 0 && Free[Index - 1].Start + Free[Index - 1].Count == Range.Start)
            {
                --Index;
                Range.Start = Free[Index].Start;
                Range.Count += Free[Index].Count;
                Free.RemoveAt(Index, EAllowShrinking::No);
            }
            if (Index < Free.Num() && Range.Start + Range.Count == Free[Index].Start)
            {
                Range.Count += Free[Index].Count;
                Free.RemoveAt(Index, EAllowShrinking::No);
            }
            if (Range.Start + Range.Count == HighWater)
            {
                HighWater = Range.Start;
            }
            else
            {
                Free.Insert(Range, Index);
            }
        }

        void Upload(FRHICommandListImmediate& RHICmdList, int32 Start, const FLayerData& Data, uint8 Changed)
        {
            const auto UploadStream = [&](FVertexBuffer& Buffer, const auto& Values)
            {
                const uint32 Stride = Values.GetTypeSize();
                const uint32 Bytes = Values.Num() * Stride;
                UploadTerrainRange(RHICmdList, Buffer.VertexBufferRHI, Start * VerticesPerQuad * Stride,
                    Values.GetData(), Bytes);
            };
            if (Changed & PositionChanged) UploadStream(Positions, Data.Positions);
            if (Changed & UVChanged) UploadStream(UVs, Data.UVs);
            if (Changed & TangentChanged) UploadStream(Tangents, Data.Tangents);
            if (Changed & ColorChanged) UploadStream(Colors, Data.Colors);
            if ((Changed & FaceDataChanged) == 0) return;
            if (Data.WetFaces.IsEmpty()) WetRanges.Remove(Start);
            else WetRanges.Add(Start);
            ReleaseDryFaceData();
            if (WetRanges.IsEmpty()) return;

            if (!FaceBuffer)
            {
                const uint32 Bytes = Capacity * sizeof(FFaceData);
                FaceBuffer = RHICmdList.CreateBuffer(FRHIBufferCreateDesc::CreateVertex(TEXT("MinecraftTerrain.WetFaces"), Bytes)
                    .AddUsage(BUF_Static | BUF_ShaderResource).DetermineInitialState());
                void* Initial = RHICmdList.LockBuffer(FaceBuffer, 0, Bytes, RLM_WriteOnly);
                FMemory::Memzero(Initial, Bytes);
                RHICmdList.UnlockBuffer(FaceBuffer);
                FaceData = RHICmdList.CreateShaderResourceView(FaceBuffer,
                    FRHIViewDesc::CreateBufferSRV().SetType(FRHIViewDesc::EBufferType::Typed).SetFormat(PF_R32_UINT));
                VertexFactory.BindFaceData(FaceData, bWater ? 2 : 1);
            }

            const uint32 Bytes = Data.Positions.Num() / VerticesPerQuad * sizeof(FFaceData);
            if (Bytes > 0)
            {
                TArray<FFaceData> UploadFaces;
                UploadFaces.SetNumZeroed(Data.Positions.Num() / VerticesPerQuad);
                for (const FIndexedFaceData& Face : Data.WetFaces) UploadFaces[Face.Quad] = Face.Data;
                UploadTerrainRange(RHICmdList, FaceBuffer, Start * sizeof(FFaceData), UploadFaces.GetData(), Bytes);
            }
        }

        FRHIShaderResourceView* GetPositionsSRV() const { return PositionSRV.GetReference(); }
        FRHIShaderResourceView* GetUvsSRV() const { return UVSRV.GetReference(); }

        const int32 Capacity;
        int32 HighWater = 0;
        int32 FirstIndex = 0;
        int32 NumQuads = 0;
        FBox ShadowLocalBounds{ForceInit};
        TMap<int32, FSectionRange> Sections;
        FVertexBuffer Positions;
        FMcTerrainVertexFactory VertexFactory;

    private:
        void ReleaseDryFaceData()
        {
            if (WetRanges.IsEmpty() && FaceBuffer)
            {
                VertexFactory.BindFaceData(EmptyFaceData, 0);
                FaceData.SafeRelease();
                FaceBuffer.SafeRelease();
            }
        }

        const bool bWater;
        TSet<int32> WetRanges;
        FBufferRHIRef FaceBuffer;
        FShaderResourceViewRHIRef EmptyFaceData, FaceData;
        TArray<FQuadRange> Free;
        FVertexBuffer UVs;
        FVertexBuffer Tangents;
        FVertexBuffer Colors;
        FShaderResourceViewRHIRef PositionSRV, UVSRV, TangentSRV, ColorSRV;
    };
}

class FMcTerrainRegionRenderData
{
public:
    explicit FMcTerrainRegionRenderData(bool bUseOpaqueRayFoliage)
        : bOpaqueRayFoliage(bUseOpaqueRayFoliage)
    {
    }

    ~FMcTerrainRegionRenderData()
    {
        check(IsInRenderingThread());
#if RHI_RAYTRACING
        Geometry.ReleaseResource();
#endif
        IndexBuffer.ReleaseResource();
    }

    void Apply(FRHICommandListImmediate& RHICmdList, ERHIFeatureLevel::Type FeatureLevel,
        TConstArrayView<FRegionUpload> Updates, bool bInvalidateShadow)
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftTerrainUpload);
        bool bLayoutChanged = false;
        bool bShadowBoundsChanged = false;
        bool bRayLayoutChanged = false;
        bool bPositionsChanged = false;
        for (const FRegionUpload& Update : Updates)
        {
            FSlot& Slot = Slots.FindOrAdd(Update.Slot);
            for (int32 Layer = 0; Layer < LayerCount; ++Layer)
            {
                const FLayerData& Data = Update.Data->Layers[Layer];
                const int32 Count = Data.Positions.Num() / VerticesPerQuad;
                FVertexPage*& Page = Slot.Pages[Layer];
                const uint8 Changed = Update.Changed[Layer];
                if (Page)
                {
                    FSectionRange& Range = Page->Sections.FindChecked(Update.Slot);
                    if (Range.Count == Count)
                    {
                        bShadowBoundsChanged |= LayerCastsShadow(Layer) &&
                            (Range.LocalBounds.Min != Update.Data->Bounds.Min || Range.LocalBounds.Max != Update.Data->Bounds.Max);
                        Range.LocalBounds = Update.Data->Bounds;
                        if ((Changed & UVChanged) != 0)
                        {
                            Range.bHasDarkVertices = HasDarkVertices(Data, Layer);
                        }
                        Page->Upload(RHICmdList, Range.Start, Data, Changed);
                        bPositionsChanged |= IsLayerInRayTracing(Layer) && (Changed & PositionChanged) != 0;
                        continue;
                    }
                    Page->FreeRange(Range);
                    Page->Sections.Remove(Update.Slot);
                    Page = nullptr;
                    bLayoutChanged = true;
                    bRayLayoutChanged |= IsLayerInRayTracing(Layer);
                }
                if (Count > 0)
                {
                    int32 Start = INDEX_NONE;
                    for (const TUniquePtr<FVertexPage>& Candidate : Pages[Layer])
                    {
                        Start = Candidate->Allocate(Count);
                        if (Start != INDEX_NONE)
                        {
                            Page = Candidate.Get();
                            break;
                        }
                    }
                    if (!Page)
                    {
                        const int32 RegularCapacity = FMath::Clamp(MinPageQuads << FMath::Min(Pages[Layer].Num(), 4),
                            MinPageQuads, MaxRegularPageQuads);
                        const int32 Capacity = FMath::Max(RegularCapacity, int32(FMath::RoundUpToPowerOfTwo(uint32(Count))));
                        Page = Pages[Layer].Emplace_GetRef(MakeUnique<FVertexPage>(RHICmdList, FeatureLevel, Capacity, Layer == Water)).Get();
                        Start = Page->Allocate(Count);
                    }
                    Page->Sections.Add(Update.Slot, FSectionRange{{Start, Count}, 0, Update.Data->Bounds, HasDarkVertices(Data, Layer)});
                    Page->Upload(RHICmdList, Start, Data, AllStreams);
                    bLayoutChanged = true;
                    bRayLayoutChanged |= IsLayerInRayTracing(Layer);
                }
            }
            if (!Update.Data->Bounds.IsValid)
            {
                Slots.Remove(Update.Slot);
            }
        }
        if (bLayoutChanged)
        {
            RebuildIndexRanges(RHICmdList);
        }
        if (bLayoutChanged || bShadowBoundsChanged)
        {
            RefreshPageShadowBounds();
        }
        bool bRebuilt = false;
        double BuildMs = 0;
#if RHI_RAYTRACING
        if (IsRayTracingAllowed() && (bRayLayoutChanged || bPositionsChanged || !bInitializedGeometry))
        {
            const double Start = FPlatformTime::Seconds();
            RebuildRayTracingGeometry(RHICmdList);
            bInitializedGeometry = true;
            bRebuilt = true;
            BuildMs = (FPlatformTime::Seconds() - Start) * 1000.0;
        }
#endif
        static const bool bTrace = FParse::Param(FCommandLine::Get(), TEXT("BridgeRegionTrace"));
        if (bTrace)
        {
            UE_LOG(LogMinecraftTerrainRegion, Display,
                TEXT("TerrainRegion updates=%d layout=%d positions=%d shadowNotify=%d blas=%d blasCpuMs=%.3f"),
                Updates.Num(), bLayoutChanged, bPositionsChanged, bInvalidateShadow, bRebuilt, BuildMs);
        }
    }

    TArray<TUniquePtr<FVertexPage>> Pages[LayerCount];
    FIndexBuffer IndexBuffer;
    bool IsLayerInRayTracing(int32 Layer) const
    {
        return LayerInRayTracing(Layer, bOpaqueRayFoliage);
    }

#if RHI_RAYTRACING
    FRayTracingGeometry Geometry;
    bool bInitializedGeometry = false;

    void SetOpaqueRayFoliage(FRHICommandListBase& RHICmdList, bool bUseOpaqueRayFoliage)
    {
        if (bOpaqueRayFoliage == bUseOpaqueRayFoliage) return;
        bOpaqueRayFoliage = bUseOpaqueRayFoliage;
        if (bInitializedGeometry && (!Pages[Foliage].IsEmpty() || !Pages[FoliageInner].IsEmpty()))
        {
            RebuildRayTracingGeometry(RHICmdList);
        }
    }
#endif

private:
    bool bOpaqueRayFoliage;

    struct FSlot
    {
        FVertexPage* Pages[LayerCount]{};
    };

    void RefreshPageShadowBounds()
    {
        for (ELayer Layer : {Solid, Cutout, Foliage})
        {
            for (const TUniquePtr<FVertexPage>& Page : Pages[Layer])
            {
                Page->ShadowLocalBounds.Init();
                for (const auto& Section : Page->Sections)
                {
                    Page->ShadowLocalBounds += Section.Value.LocalBounds;
                }
            }
        }
    }

    void RebuildIndexRanges(FRHICommandListBase& RHICmdList)
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftTerrainIndices);
        int32 IndexCount = 0;
        for (ELayer Layer : IndexLayerOrder)
        {
            Pages[Layer].RemoveAll([](const TUniquePtr<FVertexPage>& Page) { return Page->Sections.IsEmpty(); });
            for (const TUniquePtr<FVertexPage>& Page : Pages[Layer])
            {
                Page->Sections.ValueSort([](const FSectionRange& A, const FSectionRange& B) { return A.Start < B.Start; });
                Page->FirstIndex = IndexCount;
                for (auto& Pair : Page->Sections)
                {
                    FSectionRange& Range = Pair.Value;
                    Range.FirstIndex = IndexCount;
                    IndexCount += Range.Count * IndicesPerQuad;
                }
                Page->NumQuads = (IndexCount - Page->FirstIndex) / IndicesPerQuad;
            }
        }
        if (IndexCount == 0)
        {
            IndexBuffer.IndexBufferRHI.SafeRelease();
            return;
        }
        const uint32 Bytes = IndexCount * sizeof(uint32);
        if (!IndexBuffer.IndexBufferRHI || Bytes > IndexBuffer.IndexBufferRHI->GetSize())
        {
            if (!IndexBuffer.IsInitialized())
            {
                IndexBuffer.InitResource(RHICmdList);
            }
            const uint32 Capacity = FMath::RoundUpToPowerOfTwo(FMath::Max(Bytes, 4096u));
            IndexBuffer.IndexBufferRHI = RHICmdList.CreateBuffer(
                FRHIBufferCreateDesc::CreateIndex<uint32>(TEXT("MinecraftTerrain.Indices"), Capacity / sizeof(uint32))
                .AddUsage(BUF_Static | BUF_ShaderResource).DetermineInitialState());
        }
        uint32* Indices = static_cast<uint32*>(RHICmdList.LockBuffer(IndexBuffer.IndexBufferRHI, 0, Bytes, RLM_WriteOnly));
        for (ELayer Layer : IndexLayerOrder)
        {
            for (const TUniquePtr<FVertexPage>& Page : Pages[Layer])
            {
                for (const auto& Pair : Page->Sections)
                {
                    const FSectionRange& Range = Pair.Value;
                    for (uint32 V = Range.Start * VerticesPerQuad, End = V + Range.Count * VerticesPerQuad;
                        V < End; V += VerticesPerQuad)
                    {
                        *Indices++ = V;
                        *Indices++ = V + 1;
                        *Indices++ = V + 2;
                        *Indices++ = V;
                        *Indices++ = V + 2;
                        *Indices++ = V + 3;
                    }
                }
            }
        }
        RHICmdList.UnlockBuffer(IndexBuffer.IndexBufferRHI);
    }

#if RHI_RAYTRACING
    void RebuildRayTracingGeometry(FRHICommandListBase& RHICmdList)
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftTerrainBLAS);
        Geometry.ReleaseResource();
        if (!IndexBuffer.IndexBufferRHI)
        {
            Geometry.SetInitializer(FRayTracingGeometryInitializer{});
            return;
        }
        FRayTracingGeometryInitializer Initializer;
        Initializer.DebugName = FName(TEXT("MinecraftTerrainRegion"));
        Initializer.IndexBuffer = IndexBuffer.IndexBufferRHI;
        Initializer.GeometryType = RTGT_Triangles;
        Initializer.bFastBuild = true;
        Initializer.bAllowUpdate = false;
        for (ELayer Layer : IndexLayerOrder)
        {
            if (!IsLayerInRayTracing(Layer)) continue;
            for (const TUniquePtr<FVertexPage>& Page : Pages[Layer])
            {
                FRayTracingGeometrySegment& Segment = Initializer.Segments.AddDefaulted_GetRef();
                Segment.VertexBuffer = Page->Positions.VertexBufferRHI;
                Segment.VertexBufferStride = sizeof(FVector3f);
                Segment.MaxVertices = Page->HighWater * VerticesPerQuad;
                Segment.FirstPrimitive = Page->FirstIndex / 3;
                Segment.NumPrimitives = Page->NumQuads * TrianglesPerQuad;
                // Foliage casts shadows on every section. Other layers keep their own
                // alpha and shadow hit-group behavior.
                Segment.bForceOpaque = bOpaqueRayFoliage && Layer == Foliage;
                Initializer.TotalPrimitiveCount += Segment.NumPrimitives;
            }
        }
        if (Initializer.Segments.IsEmpty())
        {
            Geometry.SetInitializer(FRayTracingGeometryInitializer{});
            return;
        }
        Geometry.SetInitializer(MoveTemp(Initializer));
        Geometry.InitResource(RHICmdList);
        if (!RayStatisticsPath().IsEmpty()) ++RayBlasBuilds;
    }
#endif

    TMap<int32, FSlot> Slots;
};

namespace
{
    class FMcTerrainSceneProxy final : public FPrimitiveSceneProxy
    {
    public:
        FMcTerrainSceneProxy(const UMcTerrainRegionComponent& Component,
            TSharedPtr<FMcTerrainRegionRenderData, ESPMode::ThreadSafe> InData, bool bUseRigidShadowCache)
            : FPrimitiveSceneProxy(&Component), Data(MoveTemp(InData)),
              MaterialRelevance(Component.GetMaterialRelevance(GetScene().GetShaderPlatform()))
        {
            const EShaderPlatform ShaderPlatform = GetScene().GetShaderPlatform();
            bool bAnimatedShadowCaster = false;
            for (int32 Layer = 0; Layer < LayerCount; ++Layer)
            {
                UMaterialInterface* Material = Component.GetMaterial(Layer);
                if (!Material) Material = UMaterial::GetDefaultMaterial(MD_Surface);
                Materials[Layer] = Material->GetRenderProxy();
                if (bUseRigidShadowCache && LayerCastsShadow(Layer))
                {
                    bAnimatedShadowCaster |= Material->IsUsingWorldPositionOffset_Concurrent(ShaderPlatform);
                }
            }
            if (bUseRigidShadowCache && !bAnimatedShadowCaster)
            {
                // The non-casting water batch uses WPO. Keep the region's shadow pages
                // cacheable and still invalidate on terrain and masked-atlas updates.
                ShadowCacheInvalidationBehavior = EShadowCacheInvalidationBehavior::Rigid;
            }
            // All raster batches share the transform and bounds of this registered region.
            EnableGPUSceneSupportFlags();
            // Positions and cutout coverage change only on bridge updates, which invalidate the
            // transform even when the bounds stay the same. WPO is handled separately by UE.
            bHasDeformableMesh = false;
PRAGMA_DISABLE_DEPRECATION_WARNINGS
            SetCanSkipRedundantTransformUpdates(false);
PRAGMA_ENABLE_DEPRECATION_WARNINGS
        }

        virtual SIZE_T GetTypeHash() const override
        {
            static int32 Unique;
            return reinterpret_cast<SIZE_T>(&Unique);
        }

        virtual uint32 GetMemoryFootprint() const override { return sizeof(*this) + GetAllocatedSize(); }

        virtual FPrimitiveViewRelevance GetViewRelevance(const FSceneView* View) const override
        {
            FPrimitiveViewRelevance Result;
            // The bridge hides loaded regions in orbit without evicting their sections.
            // A distant LOD provider can take over here while near-region visibility is off.
            Result.bDrawRelevance = IsShown(View);
            Result.bShadowRelevance = IsShadowCast(View);
            Result.bDynamicRelevance = true;
            Result.bRenderInMainPass = ShouldRenderInMainPass();
            Result.bRenderInDepthPass = ShouldRenderInDepthPass();
            Result.bRenderCustomDepth = ShouldRenderCustomDepth();
            Result.bUsesLightingChannels = GetLightingChannelMask() != GetDefaultLightingChannelMask();
            MaterialRelevance.SetPrimitiveViewRelevance(Result);
            // UE can defer opaque depth writes to the velocity pass for the whole region.
            Result.bVelocityRelevance = DrawsVelocity() && Result.bOpaque && Result.bRenderInMainPass;
            return Result;
        }

        virtual bool CanBeOccluded() const override { return !MaterialRelevance.bDisableDepthTest; }

        virtual void GetDynamicMeshElements(const TArray<const FSceneView*>& Views, const FSceneViewFamily& ViewFamily,
            uint32 VisibilityMap, FMeshElementCollector& Collector) const override
        {
            if (!Data->IndexBuffer.IndexBufferRHI)
            {
                return;
            }
            const bool bPageCulling = CVarCsmCullTerrainPages.GetValueOnRenderThread() != 0;
            for (int32 ViewIndex = 0; ViewIndex < Views.Num(); ++ViewIndex)
            {
                if (!(VisibilityMap & (1u << ViewIndex)))
                {
                    continue;
                }
                const FSceneView& View = *Views[ViewIndex];
                const FConvexVolume* ShadowFrustum = bPageCulling ? View.GetDynamicMeshElementsShadowCullFrustum() : nullptr;
                const FMatrix& RegionToWorld = GetLocalToWorld();
                const FVector DisplacementExtent(ShadowFrustum ? GetAbsMaxDisplacement() : 0.0f);
                TArray<TPair<const FVertexPage*, const FSectionRange*>, TInlineAllocator<32>> TranslucentSections;
                for (int32 Layer = 0; Layer < LayerCount; ++Layer)
                {
                    if (ShadowFrustum && !LayerCastsShadow(Layer)) continue;
                    for (const TUniquePtr<FVertexPage>& Page : Data->Pages[Layer])
                    {
                        if (ShadowFrustum && Page->ShadowLocalBounds.IsValid)
                        {
                            const FBox WorldBounds = Page->ShadowLocalBounds.TransformBy(RegionToWorld);
                            if (!ShadowFrustum->IntersectBox(WorldBounds.GetCenter(), View.GetPreShadowTranslation(),
                                WorldBounds.GetExtent() + DisplacementExtent))
                            {
                                continue;
                            }
                        }
                        if (Layer == Translucent)
                        {
                            for (const auto& Pair : Page->Sections)
                            {
                                TranslucentSections.Emplace(Page.Get(), &Pair.Value);
                            }
                            continue;
                        }
                        FMeshBatch& Batch = Collector.AllocateMesh();
                        FillBatch(Batch, *Page, Layer, Page->FirstIndex, Page->NumQuads, 0, Page->HighWater);
                        Collector.AddMesh(ViewIndex, Batch);
                    }
                }
                const FVector Origin = RegionToWorld.InverseTransformPosition(View.ViewMatrices.GetViewOrigin());
                TranslucentSections.Sort([&](const auto& A, const auto& B)
                {
                    return FVector::DistSquared(A.Value->LocalBounds.GetCenter(), Origin) >
                        FVector::DistSquared(B.Value->LocalBounds.GetCenter(), Origin);
                });
                for (const auto& Pair : TranslucentSections)
                {
                    const FSectionRange& Range = *Pair.Value;
                    FMeshBatch& Batch = Collector.AllocateMesh();
                    FillBatch(Batch, *Pair.Key, Translucent, Range.FirstIndex, Range.Count, Range.Start, Range.Start + Range.Count);
                    Collector.AddMesh(ViewIndex, Batch);
                }
            }
        }

#if RHI_RAYTRACING
        virtual bool IsRayTracingRelevant() const override { return true; }
        virtual bool HasRayTracingRepresentation() const override { return true; }

        virtual void GetDynamicRayTracingInstances(FRayTracingInstanceCollector& Collector) override
        {
            if (!Data->Geometry.IsValid())
            {
                return;
            }
            const auto& Views = Collector.GetViews();
            const int32 Range = BridgeQuality::TerrainRayRangeOnRenderThread();
            const double LimitSquared = FMath::Square(Range * 16.0 * BridgeWire::BlockSize);
            const FBox WorldBounds = GetBounds().GetBox();
            const bool bTrace = !RayStatisticsPath().IsEmpty();
            uint32 Accepted = Collector.GetVisibilityMap();
            if (Range > 0)
            {
                for (int32 ViewIndex = 0; ViewIndex < Views.Num(); ++ViewIndex)
                {
                    const uint32 ViewBit = 1u << ViewIndex;
                    if (!(Accepted & ViewBit)) continue;
                    const FVector Origin = Views[ViewIndex]->ViewMatrices.GetViewOrigin();
                    // Restrict XY distance to the region's nearest point. Geometry remains available to rasterization.
                    const double X = FMath::Max3(WorldBounds.Min.X - Origin.X, Origin.X - WorldBounds.Max.X, 0.0);
                    const double Y = FMath::Max3(WorldBounds.Min.Y - Origin.Y, Origin.Y - WorldBounds.Max.Y, 0.0);
                    if (FMath::Square(X) + FMath::Square(Y) > LimitSquared)
                    {
                        Accepted &= ~ViewBit;
                        if (bTrace) ++RayOutOfRange;
                    }
                }
            }
            if (!Accepted) return;
            auto& Uniform = Collector.AllocateOneFrameResource<FDynamicPrimitiveUniformBuffer>();
            FPrimitiveUniformShaderParametersBuilder Builder;
            BuildUniformShaderParameters(Builder);
            Uniform.Set(Collector.GetRHICommandList(), Builder);
            FRayTracingInstance Instance;
            Instance.Geometry = &Data->Geometry;
            Instance.InstanceTransforms.Add(GetLocalToWorld());
            for (ELayer Layer : IndexLayerOrder)
            {
                if (!Data->IsLayerInRayTracing(Layer)) continue;
                for (const TUniquePtr<FVertexPage>& Page : Data->Pages[Layer])
                {
                    const int32 Segment = Instance.Materials.Num();
                    FMeshBatch& Batch = Instance.Materials.AddDefaulted_GetRef();
                    FillBatch(Batch, *Page, Layer, Page->FirstIndex, Page->NumQuads, 0, Page->HighWater);
                    Batch.Elements[0].PrimitiveUniformBufferResource = &Uniform.UniformBuffer;
                    Batch.SegmentIndex = Segment;
                }
            }
            for (int32 ViewIndex = 0; ViewIndex < Views.Num(); ++ViewIndex)
            {
                if (Accepted & (1u << ViewIndex))
                {
                    Collector.AddRayTracingInstance(ViewIndex, Instance);
                    if (bTrace) ++RaySubmitted;
                }
            }
        }
#endif

    private:
        void FillBatch(FMeshBatch& Batch, const FVertexPage& Page, int32 Layer,
            int32 FirstIndex, int32 Quads, int32 FirstQuad, int32 EndQuad) const
        {
            Batch.VertexFactory = &Page.VertexFactory;
            Batch.MaterialRenderProxy = Materials[Layer];
            Batch.ReverseCulling = IsLocalToWorldDeterminantNegative();
            Batch.Type = PT_TriangleList;
            Batch.DepthPriorityGroup = SDPG_World;
            Batch.CastShadow = LayerCastsShadow(Layer);
            Batch.CastRayTracedShadow = Batch.CastShadow;
            Batch.bCanApplyViewModeOverrides = false;
            FMeshBatchElement& Element = Batch.Elements[0];
            Element.IndexBuffer = &Data->IndexBuffer;
            Element.FirstIndex = FirstIndex;
            Element.NumPrimitives = Quads * TrianglesPerQuad;
            Element.MinVertexIndex = FirstQuad * VerticesPerQuad;
            Element.MaxVertexIndex = EndQuad * VerticesPerQuad - 1;
        }

        TSharedPtr<FMcTerrainRegionRenderData, ESPMode::ThreadSafe> Data;
        const FMaterialRelevance MaterialRelevance;
        const FMaterialRenderProxy* Materials[LayerCount]{};
    };
}

void McTerrain::TraceRayTracingRegions(double Now, uint32 Scene, int32 Regions, int32 Sections, int32 Pending,
    uint32 SectionRebuilds, uint32 DroppedColumns)
{
    const FString& Path = RayStatisticsPath();
    static double NextWrite = 0;
    if (Path.IsEmpty() || Now < NextWrite) return;
    NextWrite = Now + 0.5;
    const FString Line = FString::Printf(TEXT("Scene=%u RegionChunks=%d Regions=%d Sections=%d Pending=%d ")
        TEXT("Rebuilds=%u Drops=%u BlasBuilds=%llu RaySubmitted=%llu RayOutOfRange=%llu\n"),
        Scene, BridgeQuality::TerrainRegionEdge(), Regions, Sections, Pending, SectionRebuilds, DroppedColumns,
        RayBlasBuilds.Load(), RaySubmitted.Load(), RayOutOfRange.Load());
    FFileHelper::SaveStringToFile(Line, *Path);
}

UMcTerrainRegionComponent::UMcTerrainRegionComponent()
{
    SetMobility(EComponentMobility::Movable);
    SetCollisionEnabled(ECollisionEnabled::NoCollision);
    SetCastShadow(true);
    // Voxel meshes omit faces between solid blocks. Their remaining faces can
    // be the only shadow casters for a ray approaching from inside the rock.
    bCastShadowAsTwoSided = true;
    bAffectDistanceFieldLighting = false;
    bUseAsOccluder = true;
    PrimaryComponentTick.bCanEverTick = false;
}

FPrimitiveSceneProxy* UMcTerrainRegionComponent::CreateSceneProxy()
{
    return RenderData ? new FMcTerrainSceneProxy(*this, RenderData, bRigidShadowCache) : nullptr;
}

void UMcTerrainRegionComponent::ApplyQualitySettings(bool bUseOpaqueRayFoliage, bool bUseRigidShadowCache)
{
    if (bOpaqueRayFoliage != bUseOpaqueRayFoliage)
    {
        bOpaqueRayFoliage = bUseOpaqueRayFoliage;
#if RHI_RAYTRACING
        if (RenderData)
        {
            ENQUEUE_RENDER_COMMAND(ConfigureMinecraftTerrainRayFoliage)(
                [Data = RenderData, bUseOpaqueRayFoliage](FRHICommandListImmediate& RHICmdList)
                {
                    Data->SetOpaqueRayFoliage(RHICmdList, bUseOpaqueRayFoliage);
                });
        }
#endif
    }
    if (bRigidShadowCache != bUseRigidShadowCache)
    {
        bRigidShadowCache = bUseRigidShadowCache;
        if (IsRegistered()) MarkRenderStateDirty();
    }
}

void UMcTerrainRegionComponent::OnComponentDestroyed(bool bDestroyingHierarchy)
{
    ReleaseComparisons();
    RenderData.Reset();
    Super::OnComponentDestroyed(bDestroyingHierarchy);
}

void UMcTerrainRegionComponent::BeginDestroy()
{
    ReleaseComparisons();
    Super::BeginDestroy();
}

void UMcTerrainRegionComponent::ReleaseComparisons()
{
    for (const auto& Pair : Comparisons)
    {
        ComparisonBytes -= AllocatedBytes(*Pair.Value);
    }
    Comparisons.Reset();
}

void McTerrain::FShadowAtlasCoverage::Include(FIntPoint Min, FIntPoint Max, FIntPoint CoordinateScale)
{
    constexpr int32 Edge = 128;
    const auto Cell = [](int32 Coord, int32 Scale) { return FMath::Clamp(Coord * Edge / Scale, 0, Edge - 1); };
    if (Cells.IsEmpty()) Cells.Init(false, Edge * Edge);
    const int32 X = Cell(Min.X, CoordinateScale.X);
    const int32 Width = Cell(Max.X, CoordinateScale.X) - X + 1;
    const int32 LastRow = Cell(Max.Y, CoordinateScale.Y);
    for (int32 Y = Cell(Min.Y, CoordinateScale.Y); Y <= LastRow; ++Y)
    {
        Cells.SetRange(Y * Edge + X, Width, true);
    }
}

bool McTerrain::FShadowAtlasCoverage::Intersects(const FShadowAtlasCoverage& Other) const
{
    return !Cells.IsEmpty() && !Other.Cells.IsEmpty() && static_cast<bool>(TConstDualSetBitIterator<>(Cells, Other.Cells));
}

void UMcTerrainRegionComponent::InvalidateMaskedShadows(const McTerrain::FShadowAtlasCoverage* Changed)
{
    if (IsRegistered() && !MaskedShadowUVs.IsEmpty() && (!Changed || MaskedShadowUVs.Intersects(*Changed)))
    {
        MarkRenderTransformDirty();
    }
}

FBoxSphereBounds UMcTerrainRegionComponent::CalcBounds(const FTransform& LocalToWorld) const
{
    return RegionBounds.IsValid ? FBoxSphereBounds(RegionBounds).TransformBy(LocalToWorld)
        : FBoxSphereBounds(LocalToWorld.GetTranslation(), FVector::ZeroVector, 0);
}

bool UMcTerrainRegionComponent::ClipTerrainSegment(int32 Slot, const FVector& WorldStart, const FVector& WorldEnd,
    double& Nearest) const
{
    const FBox* SectionBox = SectionBounds.Find(Slot);
    if (!SectionBox)
    {
        return true;
    }
    const FVector Start = GetComponentTransform().InverseTransformPosition(WorldStart);
    const FVector End = GetComponentTransform().InverseTransformPosition(WorldEnd);
    const FBox Sweep(Start.ComponentMin(End), Start.ComponentMax(End));
    if (!SectionBox->Intersect(Sweep))
    {
        return true;
    }
    const auto* Snapshot = Comparisons.Find(Slot);
    if (!Snapshot)
    {
        // Without the retained positions, the eye is the only known-safe point.
        return false;
    }
    const FBox3f LocalSweep(FVector3f(Sweep.Min), FVector3f(Sweep.Max));
    const auto ClipTriangle = [&](const FVector3f& A, const FVector3f& B, const FVector3f& C)
    {
        FVector Hit, Normal;
        if (FMath::SegmentTriangleIntersection(Start, End, FVector(A), FVector(B), FVector(C), Hit, Normal))
        {
            Nearest = FMath::Min(Nearest, FVector::Distance(Start, Hit));
        }
    };
    for (const int32 Layer : {Solid, Cutout, CutoutNoShadow, Foliage, FoliageInner, Translucent, SmallEmitter})
    {
        const auto& Positions = (*Snapshot)->Layers[Layer].Positions;
        for (int32 I = 0; I < Positions.Num(); I += 4)
        {
            const FVector3f* Quad = &Positions[I];
            if (FBox3f(Quad, 4).Intersect(LocalSweep))
            {
                ClipTriangle(Quad[0], Quad[1], Quad[2]);
                ClipTriangle(Quad[0], Quad[2], Quad[3]);
            }
        }
    }
    return true;
}

bool UMcTerrainRegionComponent::UpdateSections(TArray<McTerrain::FSectionUpdate>&& Updates,
    TArray<McTerrain::FRegionRenderUpload>& RenderUploads)
{
    TArray<FRegionUpload> Uploads;
    Uploads.Reserve(Updates.Num());
    bool bInvalidateShadow = false;
    const uint32 ShoreTime = uint32(GetWorld()->GetTimeSeconds() * 16.0) & ShoreTimeMask;
    for (FSectionUpdate& Update : Updates)
    {
        const TSharedPtr<const FSectionData, ESPMode::ThreadSafe> Old = Comparisons.FindRef(Update.Slot);
        if (Old)
        {
            ComparisonBytes -= AllocatedBytes(*Old);
            Comparisons.Remove(Update.Slot);
        }
        if (Old)
        {
            for (int32 Layer = 0; Layer < LayerCount; ++Layer)
            {
                if (Layer != Water) RetainShoreHistory(Old->Layers[Layer], Update.Data.Layers[Layer], ShoreTime);
            }
        }
        FRegionUpload Upload{Update.Slot, MakeShared<FSectionData, ESPMode::ThreadSafe>(MoveTemp(Update.Data))};
        const FSectionData& New = *Upload.Data;
        const FBox* OldBounds = SectionBounds.Find(Update.Slot);
        const bool bBoundsChanged = New.Bounds.IsValid != !!OldBounds ||
            (OldBounds && !(New.Bounds.Min == OldBounds->Min && New.Bounds.Max == OldBounds->Max));
        bool bChanged = bBoundsChanged;
        bInvalidateShadow |= bBoundsChanged;
        for (int32 Layer = 0; Layer < LayerCount; ++Layer)
        {
            const auto& Next = New.Layers[Layer];
            uint8 Changed = 0;
            if (Old)
            {
                const auto& Prev = Old->Layers[Layer];
                if (!SameBytes(Prev.Positions, Next.Positions)) Changed |= PositionChanged;
                if (!SameBytes(Prev.UVs, Next.UVs)) Changed |= UVChanged;
                if (!SameBytes(Prev.Tangents, Next.Tangents)) Changed |= TangentChanged;
                if (!SameBytes(Prev.Colors, Next.Colors)) Changed |= ColorChanged;
                if (!SameBytes(Prev.WetFaces, Next.WetFaces)) Changed |= FaceDataChanged;
                if ((Changed & PositionChanged) || (Changed && LayerCastsShadow(Layer) && !SameCoverage(Prev, Next, Changed)))
                {
                    bInvalidateShadow = true;
                }
            }
            else if (!Next.Positions.IsEmpty() || OldBounds)
            {
                Changed = AllStreams;
                bInvalidateShadow = true;
            }
            if ((Changed & UVChanged) && (Layer == Cutout || Layer == Foliage))
            {
                // Keeping the union across edits can only cause extra invalidations, never stale shadows.
                IncludeMaskedFaces(MaskedShadowUVs, Next.UVs);
            }
            Upload.Changed[Layer] = Changed;
            bChanged |= Changed != 0;
        }
        if (New.Bounds.IsValid)
        {
            SectionBounds.Add(Update.Slot, New.Bounds);
            const uint64 Bytes = AllocatedBytes(New);
            if (ComparisonBytes + Bytes <= MaxComparisonBytes)
            {
                Comparisons.Add(Update.Slot, Upload.Data);
                ComparisonBytes += Bytes;
            }
        }
        else
        {
            SectionBounds.Remove(Update.Slot);
        }
        if (bChanged)
        {
            Uploads.Add(MoveTemp(Upload));
        }
    }
    if (Uploads.IsEmpty())
    {
        return false;
    }
    RegionBounds.Init();
    for (const auto& Pair : SectionBounds)
    {
        RegionBounds += Pair.Value;
    }
    if (!RenderData)
    {
        RenderData = MakeShareable(new FMcTerrainRegionRenderData(bOpaqueRayFoliage), [](FMcTerrainRegionRenderData* Data)
        {
            ENQUEUE_RENDER_COMMAND(DeleteMinecraftTerrainRegion)([Data](FRHICommandListBase&) { delete Data; });
        });
    }
    const ERHIFeatureLevel::Type FeatureLevel = GetWorld()->GetFeatureLevel();
    RenderUploads.Add(
        [Data = RenderData, Uploads = MoveTemp(Uploads), FeatureLevel, bInvalidateShadow](FRHICommandListImmediate& RHICmdList)
        {
            Data->Apply(RHICmdList, FeatureLevel, Uploads, bInvalidateShadow);
        });
    return bInvalidateShadow;
}

namespace
{
    bool SupportsCaveGlow(EShaderPlatform Platform)
    {
        return IsFeatureLevelSupported(Platform, ERHIFeatureLevel::SM5) && IsUsingGBuffers(Platform);
    }

    class FCaveGlowMaskVS final : public FGlobalShader
    {
        DECLARE_GLOBAL_SHADER(FCaveGlowMaskVS);
        SHADER_USE_PARAMETER_STRUCT(FCaveGlowMaskVS, FGlobalShader);
        BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
            SHADER_PARAMETER(FMatrix44f, RegionViewProjection)
            SHADER_PARAMETER(FVector3f, RegionOrigin)
            SHADER_PARAMETER_SRV(Buffer<float>, RegionPositions)
            SHADER_PARAMETER_SRV(Buffer<float2>, RegionUvs)
        END_SHADER_PARAMETER_STRUCT()

        static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
        {
            return SupportsCaveGlow(Parameters.Platform);
        }
    };

    class FCaveGlowMaskPS final : public FGlobalShader
    {
        DECLARE_GLOBAL_SHADER(FCaveGlowMaskPS);
        SHADER_USE_PARAMETER_STRUCT(FCaveGlowMaskPS, FGlobalShader);
        BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
            SHADER_PARAMETER_RDG_TEXTURE(Texture2D<float>, OpaqueDepth)
            RENDER_TARGET_BINDING_SLOTS()
        END_SHADER_PARAMETER_STRUCT()

        static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
        {
            return SupportsCaveGlow(Parameters.Platform);
        }
    };

    class FCaveGlowCompositePS final : public FGlobalShader
    {
        DECLARE_GLOBAL_SHADER(FCaveGlowCompositePS);
        SHADER_USE_PARAMETER_STRUCT(FCaveGlowCompositePS, FGlobalShader);
        BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
            SHADER_PARAMETER_STRUCT_REF(FViewUniformShaderParameters, View)
            SHADER_PARAMETER_RDG_UNIFORM_BUFFER(FSceneTextureUniformParameters, SceneTextures)
            SHADER_PARAMETER_RDG_TEXTURE(Texture2D<float4>, LitScene)
            SHADER_PARAMETER_RDG_TEXTURE(Texture2D<float>, CaveMask)
            SHADER_PARAMETER(FIntPoint, ColorMin)
            SHADER_PARAMETER(FIntPoint, ColorSize)
            SHADER_PARAMETER(FIntPoint, MaskMin)
            SHADER_PARAMETER(FIntPoint, MaskSize)
            SHADER_PARAMETER(float, GlowStrength)
            RENDER_TARGET_BINDING_SLOTS()
        END_SHADER_PARAMETER_STRUCT()

        static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
        {
            return SupportsCaveGlow(Parameters.Platform);
        }
    };

    IMPLEMENT_GLOBAL_SHADER(FCaveGlowMaskVS, "/MinecraftUEViewer/Private/McCaveGlow.usf", "MaskVS", SF_Vertex);
    IMPLEMENT_GLOBAL_SHADER(FCaveGlowMaskPS, "/MinecraftUEViewer/Private/McCaveGlow.usf", "MaskPS", SF_Pixel);
    IMPLEMENT_GLOBAL_SHADER(FCaveGlowCompositePS, "/MinecraftUEViewer/Private/McCaveGlow.usf", "CompositePS", SF_Pixel);

    struct FCaveGlowRegion
    {
        TSharedPtr<FMcTerrainRegionRenderData, ESPMode::ThreadSafe> Data;
        FVector Origin;
        FBoxSphereBounds Bounds;
    };

    struct FCaveGlowDraw
    {
        FBufferRHIRef Indices;
        FShaderResourceViewRHIRef Positions;
        FShaderResourceViewRHIRef Uvs;
        FVector3f TranslatedOrigin;
        uint32 VertexCount;
        uint32 FirstIndex;
        uint32 NumTriangles;
    };
}

class FBridgeCaveGlow::FView final : public FWorldSceneViewExtension
{
public:
    FView(const FAutoRegister& AutoReg, UWorld* World) : FWorldSceneViewExtension(AutoReg, World) {}

    void SetFrame(float Strength, TArray<FCaveGlowRegion>&& Regions)
    {
        const bool bWasActive = bGameActive;
        bGameActive = Strength > 0.0f && !Regions.IsEmpty();
        if (bGameActive || bWasActive)
        {
            ENQUEUE_RENDER_COMMAND(MinecraftCaveGlowRegions)(
                [Self = StaticCastSharedRef<FView>(AsShared()), Strength, Regions = MoveTemp(Regions)](FRHICommandListImmediate&) mutable
                {
                    Self->RenderStrength = Strength;
                    Self->RenderRegions = MoveTemp(Regions);
                });
        }
    }

    virtual bool IsActiveThisFrame_Internal(const FSceneViewExtensionContext& Context) const override
    {
        return bGameActive && FWorldSceneViewExtension::IsActiveThisFrame_Internal(Context);
    }

    virtual int32 GetPriority() const override { return 2; }
    virtual void SetupViewFamily(FSceneViewFamily&) override {}
    virtual void SetupView(FSceneViewFamily&, FSceneView&) override {}
    virtual void BeginRenderViewFamily(FSceneViewFamily&) override {}

    virtual void PreRenderViewFamily_RenderThread(FRDGBuilder&, FSceneViewFamily&) override
    {
        Masks.Reset();
    }

    virtual void SubscribeToPostProcessingPass(EPostProcessingPass Pass, const FSceneView& View,
        FPostProcessingPassDelegateArray& Callbacks, bool) override
    {
        if (RenderStrength <= 0.0f || RenderRegions.IsEmpty() || !View.bIsGameView || View.bIsSceneCapture ||
            View.bIsReflectionCapture || View.bIsPlanarReflection || View.bIsOfflineRender ||
            View.Family->EngineShowFlags.PathTracing || View.Family->EngineShowFlags.VisualizeBuffer ||
            View.Family->EngineShowFlags.RayTracingDebug || !SupportsCaveGlow(View.GetShaderPlatform()))
        {
            return;
        }
        if (Pass == EPostProcessingPass::BeforeDOF)
        {
            Callbacks.Add(FPostProcessingPassDelegate::CreateRaw(this, &FView::DrawMask));
        }
        else if (Pass == EPostProcessingPass::MotionBlur)
        {
            // Temporal scene-color history has already been extracted at this point.
            Callbacks.Add(FPostProcessingPassDelegate::CreateRaw(this, &FView::Composite));
        }
    }

private:
    FScreenPassTexture DrawMask(FRDGBuilder& Graph, const FSceneView& View, const FPostProcessMaterialInputs& Inputs)
    {
        const FScreenPassTexture Scene = Inputs.ReturnUntouchedSceneColorForPostProcessing(Graph);
        const auto Textures = Inputs.SceneTextures.SceneTextures;
        if (!Scene.IsValid() || !Textures)
        {
            return Scene;
        }
        FRDGTextureRef Depth = Textures->GetParameters()->SceneDepthTexture;
        if (!Depth || Depth->Desc.NumSamples != 1 || Depth->Desc.Extent != Scene.Texture->Desc.Extent)
        {
            return Scene;
        }

        TArray<FCaveGlowDraw> Draws;
        for (const FCaveGlowRegion& Region : RenderRegions)
        {
            if (!Region.Data->IndexBuffer.IndexBufferRHI ||
                !View.ViewFrustum.IntersectBox(Region.Bounds.Origin, Region.Bounds.BoxExtent))
            {
                continue;
            }
            const FVector3f TranslatedOrigin(Region.Origin + View.ViewMatrices.GetPreViewTranslation());
            for (ELayer Layer : {Solid, Cutout, CutoutNoShadow, Foliage, FoliageInner, Vegetation})
            {
                for (const TUniquePtr<FVertexPage>& Page : Region.Data->Pages[Layer])
                {
                    for (const auto& Section : Page->Sections)
                    {
                        const FSectionRange& Range = Section.Value;
                        if (Range.bHasDarkVertices && View.ViewFrustum.IntersectBox(
                            Region.Origin + Range.LocalBounds.GetCenter(), Range.LocalBounds.GetExtent()))
                        {
                            Draws.Add({Region.Data->IndexBuffer.IndexBufferRHI, Page->GetPositionsSRV(), Page->GetUvsSRV(),
                                TranslatedOrigin, uint32(Page->HighWater * VerticesPerQuad), uint32(Range.FirstIndex),
                                uint32(Range.Count * TrianglesPerQuad)});
                        }
                    }
                }
            }
        }
        if (Draws.IsEmpty())
        {
            return Scene;
        }

        const FIntRect Rect = Scene.ViewRect;
        FRDGTextureRef Mask = Graph.CreateTexture(FRDGTextureDesc::Create2D(Depth->Desc.Extent, PF_G8,
            FClearValueBinding::Black, TexCreate_RenderTargetable | TexCreate_ShaderResource), TEXT("Minecraft.CaveGlowMask"));
        auto* Parameters = Graph.AllocParameters<FCaveGlowMaskPS::FParameters>();
        Parameters->OpaqueDepth = Depth;
        Parameters->RenderTargets[0] = FRenderTargetBinding(Mask, ERenderTargetLoadAction::EClear);
        const FGlobalShaderMap* Shaders = GetGlobalShaderMap(View.GetShaderPlatform());
        const TShaderMapRef<FCaveGlowMaskVS> VS(Shaders);
        const TShaderMapRef<FCaveGlowMaskPS> PS(Shaders);

        Graph.AddPass(RDG_EVENT_NAME("Minecraft.CaveGlowMask"), Parameters, ERDGPassFlags::Raster,
            [Parameters, VS, PS, ClipMatrix = FMatrix44f(View.ViewMatrices.GetTranslatedWorldToClip()), Rect, Draws = MoveTemp(Draws)](FRHICommandList& RHICmdList)
            {
                FGraphicsPipelineStateInitializer Pipeline;
                RHICmdList.ApplyCachedRenderTargets(Pipeline);
                Pipeline.BlendState = TStaticBlendState<CW_RED, BO_Max, BF_One, BF_One>::GetRHI();
                Pipeline.RasterizerState = TStaticRasterizerState<FM_Solid, CM_None>::GetRHI();
                Pipeline.DepthStencilState = TStaticDepthStencilState<false, CF_Always>::GetRHI();
                Pipeline.PrimitiveType = PT_TriangleList;
                Pipeline.BoundShaderState.VertexDeclarationRHI = GEmptyVertexDeclaration.VertexDeclarationRHI;
                Pipeline.BoundShaderState.VertexShaderRHI = VS.GetVertexShader();
                Pipeline.BoundShaderState.PixelShaderRHI = PS.GetPixelShader();
                SetGraphicsPipelineState(RHICmdList, Pipeline, 0);
                RHICmdList.SetViewport(Rect.Min.X, Rect.Min.Y, 0.0f, Rect.Max.X, Rect.Max.Y, 1.0f);
                SetShaderParameters(RHICmdList, PS, PS.GetPixelShader(), *Parameters);

                FCaveGlowMaskVS::FParameters Vertex;
                Vertex.RegionViewProjection = ClipMatrix;
                for (const FCaveGlowDraw& Draw : Draws)
                {
                    Vertex.RegionOrigin = Draw.TranslatedOrigin;
                    Vertex.RegionPositions = Draw.Positions;
                    Vertex.RegionUvs = Draw.Uvs;
                    SetShaderParameters(RHICmdList, VS, VS.GetVertexShader(), Vertex);
                    RHICmdList.DrawIndexedPrimitive(Draw.Indices, 0, 0, Draw.VertexCount, Draw.FirstIndex, Draw.NumTriangles, 1);
                }
            });
        Masks.Add(&View, FScreenPassTexture(Mask, Rect));
        return Scene;
    }

    FScreenPassTexture Composite(FRDGBuilder& Graph, const FSceneView& View, const FPostProcessMaterialInputs& Inputs)
    {
        const FScreenPassTexture* Mask = Masks.Find(&View);
        const auto Textures = Inputs.SceneTextures.SceneTextures;
        if (!Mask || !Textures || !Textures->GetParameters()->GBufferATexture ||
            !Textures->GetParameters()->GBufferBTexture || !Textures->GetParameters()->GBufferCTexture)
        {
            return Inputs.ReturnUntouchedSceneColorForPostProcessing(Graph);
        }

        const FScreenPassTexture Scene = FScreenPassTexture::CopyFromSlice(Graph, Inputs.GetInput(EPostProcessMaterialInput::SceneColor));
        FScreenPassRenderTarget Output = Inputs.OverrideOutput;
        if (!Output.IsValid())
        {
            Output = FScreenPassRenderTarget::CreateFromInput(Graph, Scene, ERenderTargetLoadAction::ENoAction,
                TEXT("Minecraft.CaveGlow"));
        }
        auto* Parameters = Graph.AllocParameters<FCaveGlowCompositePS::FParameters>();
        Parameters->View = View.ViewUniformBuffer;
        Parameters->SceneTextures = Textures;
        Parameters->LitScene = Scene.Texture;
        Parameters->CaveMask = Mask->Texture;
        Parameters->ColorMin = Scene.ViewRect.Min;
        Parameters->ColorSize = Scene.ViewRect.Size();
        Parameters->MaskMin = Mask->ViewRect.Min;
        Parameters->MaskSize = Mask->ViewRect.Size();
        Parameters->GlowStrength = RenderStrength;
        Parameters->RenderTargets[0] = Output.GetRenderTargetBinding();
        AddDrawScreenPass(Graph, RDG_EVENT_NAME("Minecraft.CaveGlow"), View, FScreenPassTextureViewport(Output),
            FScreenPassTextureViewport(Scene), TShaderMapRef<FCaveGlowCompositePS>(GetGlobalShaderMap(View.GetShaderPlatform())),
            Parameters);
        return MoveTemp(Output);
    }

    bool bGameActive = false;
    float RenderStrength = 0.0f;
    TArray<FCaveGlowRegion> RenderRegions;
    TMap<const FSceneView*, FScreenPassTexture> Masks;
};

FBridgeCaveGlow::FBridgeCaveGlow(UWorld* World)
    : View(FSceneViewExtensions::NewExtension<FView>(World))
{
}

FBridgeCaveGlow::~FBridgeCaveGlow()
{
    View->SetFrame(0.0f, {});
}

void FBridgeCaveGlow::Update(float Strength, const TMap<FIntPoint, TObjectPtr<UMcTerrainRegionComponent>>& Regions)
{
    TArray<FCaveGlowRegion> Visible;
    if (Strength > 0.0f)
    {
        Visible.Reserve(Regions.Num());
        for (const auto& Pair : Regions)
        {
            const UMcTerrainRegionComponent& Component = *Pair.Value;
            if (Component.IsVisible() && Component.RenderData)
            {
                Visible.Add({Component.RenderData, Component.GetComponentLocation(), Component.Bounds});
            }
        }
    }
    View->SetFrame(Strength, MoveTemp(Visible));
}
