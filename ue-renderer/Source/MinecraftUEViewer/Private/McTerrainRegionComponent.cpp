#include "McTerrainRegionComponent.h"
#include "BridgeTerrainRegions.h"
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
#include "ProfilingDebugging/CsvProfiler.h"
#include "RayTracingGeometry.h"
#include "RenderUtils.h"
#include "SceneInterface.h"
#include "SceneManagement.h"
#include "SceneView.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "Misc/AutomationTest.h"
#endif

#if RHI_RAYTRACING
#include "RayTracingInstance.h"
#endif

DEFINE_LOG_CATEGORY_STATIC(LogMinecraftTerrainRegion, Log, All);
CSV_DEFINE_CATEGORY(NearBridge, true);

namespace
{
    using namespace McTerrain;

    // Keep the shared index buffer's ray-traceable primitives contiguous.
    constexpr ELayer IndexLayerOrder[] = {Solid, Lava, Cutout, CutoutNoShadow, Foliage, Translucent, Vegetation, FoliageInner, SmallEmitter, Water};
    static_assert(UE_ARRAY_COUNT(IndexLayerOrder) == LayerCount);

    TAutoConsoleVariable<int32> CVarCsmCullTerrainPages(TEXT("mcue.Shadows.CsmCullTerrainPages"), 0,
        TEXT("Cull terrain pages outside CSM caster volumes when gathering shadow depth batches."),
        ECVF_RenderThreadSafe);
    TAutoConsoleVariable<int32> CVarTerrainWpoVelocity(TEXT("mcue.Terrain.WpoVelocity"), -1,
        TEXT("Output opaque terrain velocity for foliage WPO (-1=follow animated foliage shadows / Cinematic, 0=off, 1=on)."),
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
        int32 FirstIndex = INDEX_NONE;
        FBox LocalBounds{ForceInit};
        bool bHasDarkVertices = false;
        FXxHash128 VertexKey{};
    };

    struct FHotRange : FQuadRange
    {
        int32 Slot;
        FXxHash128 Key;
        double Expires;
    };

    constexpr int32 VerticesPerQuad = 4;
    constexpr int32 IndicesPerQuad = 6;
    constexpr int32 TrianglesPerQuad = 2;
    constexpr int32 MinPageQuads = 512;
    constexpr int32 MaxRegularPageQuads = 8192;
    constexpr int32 MaxSparePageQuads = 2048;
    // Game-thread snapshots stay with every resident section. Dropping one makes the
    // next identical remesh upload every stream, invalidate shadows, and fail held-light clipping.
    uint64 ComparisonBytes = 0;
#if WITH_DEV_AUTOMATION_TESTS
    int32 LiveVertexPages = 0; // Render thread only.
#endif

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
        if (const FLayerData* Source = Data.WaterSource.Get())
        {
            Bytes += sizeof(FLayerData) + Source->Positions.GetAllocatedSize() +
                Source->Colors.GetAllocatedSize() + Source->WetFaces.GetAllocatedSize();
        }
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

#if RHI_RAYTRACING
    template <typename TGeometry, typename TCollector>
    bool PrepareTerrainRayGeometry(const TGeometry& Geometry, TCollector& Collector)
    {
        if (!Geometry.IsValid()) return false;

        // UE keeps Valid set when evicting a BLAS. An instance would fail the
        // renderer's residency check, but skipping its reference would prevent
        // the geometry manager from bringing it back when the region reappears.
        if (Geometry.IsEvicted())
        {
            Collector.AddReferencedGeometry(Geometry.GetGeometryHandle());
            return false;
        }
        if (Geometry.HasPendingBuildRequest())
        {
            // A per-frame build budget can delay a newly resident BLAS.
            Collector.AddReferencedGeometry(Geometry.GetGeometryHandle());
            Geometry.BoostBuildPriority();
            return false;
        }
        return true;
    }
#endif

    bool LayerCastsShadow(int32 Layer)
    {
        return Layer == Solid || Layer == Lava || Layer == Cutout || Layer == Foliage;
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

    // Only a new range or a change in the global index offset invalidates
    // the quad pattern. The local vertex offset of an existing range is immutable.
    struct FIndexPatch
    {
        int32 Begin = MAX_int32;
        int32 End = 0;

        void Place(FSectionRange& Range, int32 FirstIndex)
        {
            if (Range.FirstIndex != FirstIndex)
            {
                Begin = FMath::Min(Begin, FirstIndex);
                End = FirstIndex + Range.Count * IndicesPerQuad;
                Range.FirstIndex = FirstIndex;
            }
        }

        void ReplaceAll(int32 Count) { Begin = 0; End = Count; }
    };

    void WriteQuadIndices(uint32* Out, int32 Start, int32 Count)
    {
        for (uint32 V = Start * VerticesPerQuad, End = V + Count * VerticesPerQuad; V < End; V += VerticesPerQuad)
        {
            *Out++ = V;
            *Out++ = V + 1;
            *Out++ = V + 2;
            *Out++ = V;
            *Out++ = V + 2;
            *Out++ = V + 3;
        }
    }

    void CopyQuadIndices(uint32* Out, const FSectionRange& Range)
    {
        // Common pages all use the same local triangle pattern. Large custom
        // sections can exceed a regular page and keep the general generator.
        if (Range.Start + Range.Count <= MaxRegularPageQuads)
        {
            static const TArray<uint32> Pattern = []
            {
                TArray<uint32> Result;
                Result.SetNumUninitialized(MaxRegularPageQuads * IndicesPerQuad);
                WriteQuadIndices(Result.GetData(), 0, MaxRegularPageQuads);
                return Result;
            }();
            FMemory::Memcpy(Out, Pattern.GetData() + Range.Start * IndicesPerQuad,
                Range.Count * IndicesPerQuad * sizeof(uint32));
        }
        else
        {
            WriteQuadIndices(Out, Range.Start, Range.Count);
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
            TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_CreateVertexPageRT);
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
#if WITH_DEV_AUTOMATION_TESTS
            ++LiveVertexPages;
#endif
        }

        ~FVertexPage()
        {
            VertexFactory.ReleaseResource();
            Positions.ReleaseResource();
            UVs.ReleaseResource();
            Tangents.ReleaseResource();
            Colors.ReleaseResource();
#if WITH_DEV_AUTOMATION_TESTS
            --LiveVertexPages;
#endif
        }

        // Hot ranges are borrowed from the ordinary free list. They never pin a
        // page, increase its high water mark or appear in the draw/BLAS index.
        void Retire(int32 Slot, const FSectionRange& Range)
        {
            if (Range.VertexKey != FXxHash128{} && !WetRanges.Contains(Range.Start))
            {
                const double Now = FPlatformTime::Seconds();
                Hot.RemoveAllSwap([&](const FHotRange& H) { return H.Slot == Slot || H.Expires <= Now; });
                if (Hot.Num() >= 64) Hot.RemoveAt(0, 1, EAllowShrinking::No);
                Hot.Add({{Range.Start, Range.Count}, Slot, Range.VertexKey, Now + 4.0});
            }
            FreeRange(Range);
        }

        int32 Restore(int32 Slot, int32 Count, FXxHash128 Key)
        {
            const int32 Index = Hot.IndexOfByPredicate([&](const FHotRange& H) { return H.Slot == Slot; });
            if (Index == INDEX_NONE) return INDEX_NONE;
            const FHotRange Saved = Hot[Index];
            Hot.RemoveAtSwap(Index, 1, EAllowShrinking::No);
            if (Saved.Count != Count || Saved.Key != Key || Saved.Expires <= FPlatformTime::Seconds())
                return INDEX_NONE;

            const int32 Start = Saved.Start;
            const int32 End = Start + Count;
            if (Start >= HighWater)
            {
                if (Start > HighWater) Free.Add({HighWater, Start - HighWater});
                HighWater = End;
            }
            else
            {
                const int32 Hole = Free.IndexOfByPredicate([&](const FQuadRange& R)
                    { return R.Start <= Start && R.Start + R.Count >= End; });
                if (Hole == INDEX_NONE) return INDEX_NONE;
                const FQuadRange R = Free[Hole];
                Free.RemoveAt(Hole, 1, EAllowShrinking::No);
                if (R.Start + R.Count > End) Free.Insert({End, R.Start + R.Count - End}, Hole);
                if (R.Start < Start) Free.Insert({R.Start, Start - R.Start}, Hole);
            }
            return Start;
        }

        int32 Allocate(int32 Count)
        {
            const int32 Start = AllocateFree(Count);
            if (Start != INDEX_NONE && !Hot.IsEmpty())
            {
                Hot.RemoveAllSwap([&](const FHotRange& H)
                    { return H.Start < Start + Count && Start < H.Start + H.Count; });
            }
            return Start;
        }

        int32 AllocateFree(int32 Count)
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
            TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_UploadVertexStreamsRT);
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
        TArray<FHotRange> Hot;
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

void McTerrain::FLayerData::ComputeVertexKey()
{
    VertexKey = {};
    if (Positions.IsEmpty() || !WetFaces.IsEmpty()) return;
    FXxHash128Builder Hash;
    Hash.Update(Positions.GetData(), Positions.Num() * sizeof(FVector3f));
    Hash.Update(UVs.GetData(), UVs.Num() * sizeof(FTerrainUVs));
    Hash.Update(Tangents.GetData(), Tangents.Num() * sizeof(FTangents));
    Hash.Update(Colors.GetData(), Colors.Num() * sizeof(FColor));
    VertexKey = Hash.Finalize();
}

class FMcTerrainRegionRenderData
{
public:
    FMcTerrainRegionRenderData(bool bUseOpaqueRayFoliage, bool bOptimized)
        : bOptimizedPipeline(bOptimized), bOpaqueRayFoliage(bUseOpaqueRayFoliage)
    {
    }

    ~FMcTerrainRegionRenderData()
    {
        check(IsInRenderingThread());
#if RHI_RAYTRACING
        Geometry.ReleaseResource();
        FixtureGeometry.ReleaseResource();
#endif
        IndexBuffer.ReleaseResource();
    }

    // Only the render thread touches this sparse index. Rebuild on mesh edits, never on atlas animation.
    struct FEmitterPlane { FVector3f Center, U, V; };
    TMap<int32, TArray<FEmitterPlane>> EmitterPlanes;
    TAtomic<bool> bHasEmitterPlanes{false};

    void UpdateEmitters(int32 Slot, const FLayerData& Layer)
    {
        EmitterPlanes.Remove(Slot);
        for (int32 I = 0; I < Layer.Positions.Num(); I += 4)
        {
            const int32 Flags = Layer.UVs[I].BlockLight >> 12;
            // Bit 3 carries the per-face emission level. Mode 1 explicitly suppresses emission.
            if (!(Flags & 8) || (Flags & 7) == 1) continue;
            const auto* P = &Layer.Positions[I];
            const FVector3f U = (P[1]-P[0])*.5f, V = (P[3]-P[0])*.5f;
            if (U.SizeSquared() < 1 || V.SizeSquared() < 1 ||
                FMath::Abs(U.Dot(V)) > .001f * U.Size() * V.Size() ||
                !(P[0]+P[2]).Equals(P[1]+P[3], .1f)) continue;
            EmitterPlanes.FindOrAdd(Slot).Add({(P[0]+P[2])*.5f, U, V});
        }
    }

    bool HasUploadedSlot(int32 Index) const
    {
        const FSlot* Slot = Slots.Find(Index);
        if (!Slot || !IndexBuffer.IsInitialized()) return false;
        for (const FVertexPage* Page : Slot->Pages)
            if (Page && Page->NumQuads > 0) return true;
        return false;
    }

    void Apply(FRHICommandListImmediate& RHICmdList, ERHIFeatureLevel::Type FeatureLevel,
        TConstArrayView<FRegionUpload> Updates, bool bInvalidateShadow)
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftTerrainUpload);
        bool bLayoutChanged = false;
        bool bShadowBoundsChanged = false;
        bool bRayLayoutChanged = false;
        bool bFixturesChanged = false;
        bool bPositionsChanged = false;
        for (const FRegionUpload& Update : Updates)
        {
            for (int32 L : {Solid, Translucent})
            {
                if (Update.Changed[L] & (PositionChanged | UVChanged))
                    UpdateEmitters(Update.Slot * LayerCount + L, Update.Data->Layers[L]);
            }
            FSlot& Slot = Slots.FindOrAdd(Update.Slot);
            for (int32 Layer = 0; Layer < LayerCount; ++Layer)
            {
                const FLayerData& Data = Update.Data->Layers[Layer];
                const int32 Count = Data.Positions.Num() / VerticesPerQuad;
                FVertexPage*& Page = Slot.Pages[Layer];
                const uint8 Changed = Update.Changed[Layer];
                bFixturesChanged |= Layer == SmallEmitter && (Count || Page) && (Changed & PositionChanged);
                if (Page)
                {
                    FSectionRange& Range = Page->Sections.FindChecked(Update.Slot);
                    if (Range.Count == Count)
                    {
                        bShadowBoundsChanged |= LayerCastsShadow(Layer) &&
                            (Range.LocalBounds.Min != Update.Data->Bounds.Min || Range.LocalBounds.Max != Update.Data->Bounds.Max);
                        Range.LocalBounds = Update.Data->Bounds;
                        Range.VertexKey = Data.VertexKey;
                        if ((Changed & UVChanged) != 0)
                        {
                            Range.bHasDarkVertices = HasDarkVertices(Data, Layer);
                        }
                        Page->Upload(RHICmdList, Range.Start, Data, Changed);
                        bPositionsChanged |= IsLayerInRayTracing(Layer) && (Changed & PositionChanged) != 0;
                        continue;
                    }
                    if (Count == 0 && !Update.Data->Bounds.IsValid) Page->Retire(Update.Slot, Range);
                    else Page->FreeRange(Range);
                    Page->Sections.Remove(Update.Slot);
                    Page = nullptr;
                    bLayoutChanged = true;
                    bRayLayoutChanged |= IsLayerInRayTracing(Layer);
                }
                if (Count > 0)
                {
                    int32 Start = INDEX_NONE;
                    if (Data.VertexKey != FXxHash128{} && Data.WetFaces.IsEmpty())
                    {
                        for (const TUniquePtr<FVertexPage>& Candidate : Pages[Layer])
                        {
                            Start = Candidate->Restore(Update.Slot, Count, Data.VertexKey);
                            if (Start != INDEX_NONE)
                            {
                                Page = Candidate.Get();
                                break;
                            }
                        }
                    }
                    const bool bRestored = Page != nullptr;
                    if (!bRestored)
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
                        int32 RegularCapacity = FMath::Clamp(MinPageQuads << FMath::Min(Pages[Layer].Num(), 4),
                            MinPageQuads, MaxRegularPageQuads);
                        if (bOptimizedPipeline && LayerCastsShadow(Layer))
                        {
                            RegularCapacity = FMath::Max(RegularCapacity, MaxSparePageQuads);
                        }
                        const int32 Capacity = FMath::Max(RegularCapacity, int32(FMath::RoundUpToPowerOfTwo(uint32(Count))));
                        if (Layer != Water && SparePage && SparePage->Capacity >= Capacity)
                        {
                            TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_ReuseVertexPageRT);
                            check(SparePage->Sections.IsEmpty() && SparePage->HighWater == 0);
                            Page = Pages[Layer].Emplace_GetRef(MoveTemp(SparePage)).Get();
                        }
                        else
                        {
                            Page = Pages[Layer].Emplace_GetRef(MakeUnique<FVertexPage>(RHICmdList, FeatureLevel, Capacity, Layer == Water)).Get();
                        }
                        Start = Page->Allocate(Count);
                    }
                    Page->Sections.Add(Update.Slot, FSectionRange{{Start, Count}, INDEX_NONE, Update.Data->Bounds, HasDarkVertices(Data, Layer), Data.VertexKey});
                    if (!bRestored) Page->Upload(RHICmdList, Start, Data, AllStreams);
                    bLayoutChanged = true;
                    bRayLayoutChanged |= IsLayerInRayTracing(Layer);
                }
            }
            if (!Update.Data->Bounds.IsValid)
            {
                Slots.Remove(Update.Slot);
            }
        }
        bHasEmitterPlanes.Store(!EmitterPlanes.IsEmpty());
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
        // Fixtures occupy their own no-shadow instance. Otherwise a mixed
        // opaque terrain BLAS may occlude the point placed inside the lamp.
        const bool bUpdateTerrain = bRayLayoutChanged || bPositionsChanged || !bInitializedGeometry;
        const bool bUpdateFixtures = bFixturesChanged || (bLayoutChanged && !Pages[SmallEmitter].IsEmpty()) ||
            (Pages[SmallEmitter].IsEmpty() && FixtureGeometry.IsInitialized());
        if (IsRayTracingAllowed() && (bUpdateTerrain || bUpdateFixtures))
        {
            const double Start = FPlatformTime::Seconds();
            if (bUpdateTerrain) RebuildRayTracingGeometry(RHICmdList, Geometry, false);
            if (bUpdateFixtures) RebuildRayTracingGeometry(RHICmdList, FixtureGeometry, true);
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
    const bool bOptimizedPipeline;
    bool IsLayerInRayTracing(int32 Layer) const
    {
        return LayerInRayTracing(Layer, bOpaqueRayFoliage);
    }

#if RHI_RAYTRACING
    FRayTracingGeometry Geometry;
    FRayTracingGeometry FixtureGeometry;
    bool bInitializedGeometry = false;

    void SetOpaqueRayFoliage(FRHICommandListBase& RHICmdList, bool bUseOpaqueRayFoliage)
    {
        if (bOpaqueRayFoliage == bUseOpaqueRayFoliage) return;
        bOpaqueRayFoliage = bUseOpaqueRayFoliage;
        if (bInitializedGeometry && (!Pages[Foliage].IsEmpty() || !Pages[FoliageInner].IsEmpty()))
        {
            RebuildRayTracingGeometry(RHICmdList, Geometry, false);
        }
    }
#endif

private:
    bool bOpaqueRayFoliage;
    TUniquePtr<FVertexPage> SparePage;

    struct FSlot
    {
        FVertexPage* Pages[LayerCount]{};
    };

    void RefreshPageShadowBounds()
    {
        for (ELayer Layer : {Solid, Lava, Cutout, Foliage})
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

    void RebuildIndexRanges(FRHICommandListImmediate& RHICmdList)
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftTerrainIndices);
        FIndexPatch Patch;
        int32 IndexCount = 0;
        for (ELayer Layer : IndexLayerOrder)
        {
            Pages[Layer].RemoveAll([this, Layer](TUniquePtr<FVertexPage>& Page)
            {
                if (!Page->Sections.IsEmpty()) return false;
                if (bOptimizedPipeline && Layer != Water && Page->Capacity <= MaxSparePageQuads &&
                    (!SparePage || Page->Capacity > SparePage->Capacity))
                {
                    Page->Hot.Reset(); // Can be repurposed for a different layer.
                    SparePage = MoveTemp(Page);
                }
                return true;
            });
            for (const TUniquePtr<FVertexPage>& Page : Pages[Layer])
            {
                Page->Sections.ValueSort([](const FSectionRange& A, const FSectionRange& B) { return A.Start < B.Start; });
                Page->FirstIndex = IndexCount;
                for (auto& Pair : Page->Sections)
                {
                    FSectionRange& Range = Pair.Value;
                    Patch.Place(Range, IndexCount);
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
            Patch.ReplaceAll(IndexCount);
            const uint32 Capacity = FMath::RoundUpToPowerOfTwo(FMath::Max(Bytes, 4096u));
            IndexBuffer.IndexBufferRHI = RHICmdList.CreateBuffer(
                FRHIBufferCreateDesc::CreateIndex<uint32>(TEXT("MinecraftTerrain.Indices"), Capacity / sizeof(uint32))
                .AddUsage(BUF_Static | BUF_ShaderResource).DetermineInitialState());
        }
        const uint32 WriteBytes = Patch.End > Patch.Begin ? (Patch.End - Patch.Begin) * sizeof(uint32) : 0;
        if (!WriteBytes) return; // Removed only a trailing span.
#if PLATFORM_MAC
        // A Metal write lock can replace the backing allocation even at offset zero.
        // Preserve untouched spans using the same copy path as vertex patches.
        TArray<uint32> ChangedIndices;
        ChangedIndices.SetNumUninitialized(Patch.End - Patch.Begin);
        uint32* Indices = ChangedIndices.GetData();
#else
        uint32* Indices = static_cast<uint32*>(RHICmdList.LockBuffer(IndexBuffer.IndexBufferRHI,
            Patch.Begin * sizeof(uint32), WriteBytes, RLM_WriteOnly));
#endif
        for (ELayer Layer : IndexLayerOrder)
        {
            for (const TUniquePtr<FVertexPage>& Page : Pages[Layer])
            {
                for (const auto& Pair : Page->Sections)
                {
                    const FSectionRange& Range = Pair.Value;
                    if (Range.FirstIndex < Patch.Begin || Range.FirstIndex >= Patch.End) continue;
                    uint32* Out = Indices + (Range.FirstIndex - Patch.Begin);
                    CopyQuadIndices(Out, Range);
                }
            }
        }
#if PLATFORM_MAC
        UploadTerrainRange(RHICmdList, IndexBuffer.IndexBufferRHI, Patch.Begin * sizeof(uint32), Indices, WriteBytes);
#else
        RHICmdList.UnlockBuffer(IndexBuffer.IndexBufferRHI);
#endif
    }

#if RHI_RAYTRACING
    void RebuildRayTracingGeometry(FRHICommandListBase& RHICmdList, FRayTracingGeometry& Target, bool bFixtures)
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftTerrainBLAS);
        Target.ReleaseResource();
        if (!IndexBuffer.IndexBufferRHI)
        {
            Target.SetInitializer(FRayTracingGeometryInitializer{});
            return;
        }
        FRayTracingGeometryInitializer Initializer;
        Initializer.DebugName = bFixtures ? FName(TEXT("MinecraftLightFixtures")) : FName(TEXT("MinecraftTerrainRegion"));
        Initializer.IndexBuffer = IndexBuffer.IndexBufferRHI;
        Initializer.GeometryType = RTGT_Triangles;
        Initializer.bFastBuild = true;
        Initializer.bAllowUpdate = false;
        for (ELayer Layer : IndexLayerOrder)
        {
            if (bFixtures ? Layer != SmallEmitter : !IsLayerInRayTracing(Layer)) continue;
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
            Target.SetInitializer(FRayTracingGeometryInitializer{});
            return;
        }
        Target.SetInitializer(MoveTemp(Initializer));
        Target.InitResource(RHICmdList);
        if (!RayStatisticsPath().IsEmpty()) ++RayBlasBuilds;
    }
#endif

    TMap<int32, FSlot> Slots;
};

#if WITH_DEV_AUTOMATION_TESTS
#if RHI_RAYTRACING
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNearBridgeRayTracingResidencyTest, "MinecraftUEViewer.NearBridge.RayTracingResidency",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FNearBridgeRayTracingResidencyTest::RunTest(const FString& Parameters)
{
    // Exercise the collection policy without evicting resources behind UE's
    // geometry manager or changing the running editor's global BLAS budget.
    struct FProbeGeometry
    {
        int32 Handle;
        bool bValid = true;
        bool bEvicted = false;
        bool bPending = false;
        mutable int32 Boosts = 0;

        bool IsValid() const { return bValid; }
        bool IsEvicted() const { return bEvicted; }
        bool HasPendingBuildRequest() const { return bPending; }
        int32 GetGeometryHandle() const { return Handle; }
        void BoostBuildPriority() const { ++Boosts; }
    };
    struct FProbeCollector
    {
        TArray<int32> References;
        void AddReferencedGeometry(int32 Handle) { References.Add(Handle); }
    } Collector;

    FProbeGeometry Terrain{1}, Fixtures{2};
    Terrain.bEvicted = true;
    TestFalse(TEXT("Valid but evicted terrain cannot enter the TLAS"), PrepareTerrainRayGeometry(Terrain, Collector));
    TestTrue(TEXT("Resident light fixtures remain visible"), PrepareTerrainRayGeometry(Fixtures, Collector));
    TestTrue(TEXT("Only the evicted terrain needs an explicit reference"), Collector.References == TArray<int32>{1});

    Collector.References.Reset();
    Terrain.bEvicted = false;
    Terrain.bPending = true;
    Fixtures.bEvicted = true;
    TestFalse(TEXT("Restored terrain waits for its BLAS build"), PrepareTerrainRayGeometry(Terrain, Collector));
    TestFalse(TEXT("Evicted fixtures are deferred independently"), PrepareTerrainRayGeometry(Fixtures, Collector));
    TestTrue(TEXT("Both deferred handles stay referenced"), Collector.References == TArray<int32>{1, 2});
    TestEqual(TEXT("The pending build gains priority"), Terrain.Boosts, 1);
    TestEqual(TEXT("Evicted geometry has no build to boost"), Fixtures.Boosts, 0);

    Collector.References.Reset();
    Terrain.bPending = false;
    Fixtures.bEvicted = false;
    TestTrue(TEXT("Terrain resumes without a remesh"), PrepareTerrainRayGeometry(Terrain, Collector));
    TestTrue(TEXT("Fixtures resume without a remesh"), PrepareTerrainRayGeometry(Fixtures, Collector));
    Fixtures.bValid = false;
    TestFalse(TEXT("A removed fixture cannot enter the TLAS"), PrepareTerrainRayGeometry(Fixtures, Collector));
    TestTrue(TEXT("Submitted and removed geometry need no extra references"), Collector.References.IsEmpty());
    return !HasAnyErrors();
}
#endif

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNearBridgeIndexPatchTest, "MinecraftUEViewer.NearBridge.IndexPatch",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FNearBridgeIndexPatchTest::RunTest(const FString& Parameters)
{
    TArray<FSectionRange> Ranges;
    TArray<uint32> Actual;
    const auto Check = [&]()
    {
        int32 Size = 0;
        FIndexPatch Patch;
        for (FSectionRange& Range : Ranges)
        {
            Patch.Place(Range, Size);
            Size += Range.Count * IndicesPerQuad;
        }
        Actual.SetNum(Size);
        TArray<uint32> Expected;
        Expected.SetNumUninitialized(Size);
        for (const FSectionRange& Range : Ranges)
        {
            WriteQuadIndices(Expected.GetData() + Range.FirstIndex, Range.Start, Range.Count);
            if (Range.FirstIndex >= Patch.Begin && Range.FirstIndex < Patch.End)
                CopyQuadIndices(Actual.GetData() + Range.FirstIndex, Range);
        }
        TestTrue(TEXT("Patched indices match a full rebuild"), Actual == Expected);
        return Patch.End > Patch.Begin ? Patch.End - Patch.Begin : 0;
    };
    Ranges.Add(FSectionRange{{0, 3}});
    Ranges.Add(FSectionRange{{7, 4}});
    Ranges.Add(FSectionRange{{0, 2}});
    TestEqual(TEXT("Initial upload is complete"), Check(), 54);
    Ranges[1] = FSectionRange{{10, 4}};
    TestEqual(TEXT("Same size replacement has a new local vertex offset"), Check(), 24);
    Ranges.Pop();
    TestEqual(TEXT("Tail removal needs no upload"), Check(), 0);
    Ranges.Insert(FSectionRange{{MaxRegularPageQuads, 5}}, 1);
    TestEqual(TEXT("Oversized page and displaced suffix"), Check(), 54);
    Ranges.RemoveAt(0);
    TestEqual(TEXT("Removing the head moves all remaining ranges"), Check(), 54);
    return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNearBridgeHotRangeTest, "MinecraftUEViewer.NearBridge.HotVertexRanges",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FNearBridgeHotRangeTest::RunTest(const FString& Parameters)
{
    bool bPassed = false;
    ENQUEUE_RENDER_COMMAND(CheckHotRanges)([&bPassed](FRHICommandListImmediate& RHICmdList)
    {
        FVertexPage Page(RHICmdList, GMaxRHIFeatureLevel, 64, false);
        const FXxHash128 Key = FXxHash128::HashBuffer("mesh", 4);
        const FXxHash128 Different = FXxHash128::HashBuffer("edit", 4);
        const FSectionRange Range{{4, 8}, 0, FBox(ForceInit), false, Key};
        if (Page.Allocate(16) != 0) return;
        Page.Retire(3, Range);
        Page.FreeRange({0, 4});
        if (Page.Restore(3, 8, Key) != 4 || Page.Allocate(4) != 0) return;
        Page.Retire(3, Range);
        if (Page.Restore(3, 8, Different) != INDEX_NONE || Page.Allocate(8) != 4) return;
        Page.Retire(3, Range);
        if (Page.Allocate(1) != 4 || Page.Restore(3, 8, Key) != INDEX_NONE || Page.Allocate(7) != 5) return;
        Page.FreeRange({12, 4});
        Page.Retire(3, Range);
        if (Page.Restore(3, 8, Key) != 4 || Page.HighWater != 12) return;
        Page.Retire(3, Range);
        Page.Hot[0].Expires = 0;
        bPassed = Page.Restore(3, 8, Key) == INDEX_NONE && Page.Allocate(8) == 4;
    });
    FlushRenderingCommands();
    TestTrue(TEXT("Hot ranges survive coalescing and reject overwrites, changes and expiration"), bPassed);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNearBridgeVertexPageReuseTest, "MinecraftUEViewer.NearBridge.VertexPageReuseAndRelease",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FNearBridgeVertexPageReuseTest::RunTest(const FString& Parameters)
{
    struct FResult { bool bHiddenBeforeUpload = false, bReused = false, bNoLeak = false; } Result;
    ENQUEUE_RENDER_COMMAND(CheckMinecraftNearPageReuse)([&Result](FRHICommandListImmediate& RHICmdList)
    {
        const int32 Before = LiveVertexPages;
        {
            FMcTerrainRegionRenderData Region(false, true);
            const auto MakeQuad = [](int32 Slot)
            {
                const auto Data = MakeShared<FSectionData, ESPMode::ThreadSafe>();
                FLayerData& Layer = Data->Layers[Solid];
                Layer.Positions = {{0, 0, 0}, {1, 0, 0}, {1, 1, 0}, {0, 1, 0}};
                Layer.UVs.SetNumZeroed(4);
                Layer.Tangents.SetNumZeroed(4);
                Layer.Colors.Init(FColor::White, 4);
                Data->Bounds = FBox(FVector::ZeroVector, FVector(1.0, 1.0, 0.0));
                FRegionUpload Upload{Slot, Data};
                Upload.Changed[Solid] = AllStreams;
                return Upload;
            };
            const FRegionUpload First = MakeQuad(0);
            Result.bHiddenBeforeUpload = !Region.HasUploadedSlot(0);
            Region.Apply(RHICmdList, GMaxRHIFeatureLevel, MakeArrayView(&First, 1), false);
            const FVertexPage* Page = Region.Pages[Solid][0].Get();
            const FRegionUpload Removal{0, MakeShared<FSectionData, ESPMode::ThreadSafe>()};
            Region.Apply(RHICmdList, GMaxRHIFeatureLevel, MakeArrayView(&Removal, 1), false);
            const FRegionUpload Next = MakeQuad(1);
            Region.Apply(RHICmdList, GMaxRHIFeatureLevel, MakeArrayView(&Next, 1), false);
            Result.bReused = Region.HasUploadedSlot(1) && !Region.HasUploadedSlot(0) &&
                Region.Pages[Solid][0].Get() == Page && LiveVertexPages == Before + 1;
        }
        Result.bNoLeak = LiveVertexPages == Before;
    });
    FlushRenderingCommands();
    TestTrue(TEXT("Queued geometry is invisible to the readiness check"), Result.bHiddenBeforeUpload);
    TestTrue(TEXT("The next slot reused the exact same GPU page"), Result.bReused);
    TestTrue(TEXT("Region teardown released the active and spare pages"), Result.bNoLeak);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNearBridgeComparisonRetentionTest, "MinecraftUEViewer.NearBridge.ComparisonRetention",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FNearBridgeComparisonRetentionTest::RunTest(const FString& Parameters)
{
    UWorld* World = UWorld::CreateWorld(EWorldType::Game, false);
    AActor* Owner = World ? World->SpawnActor<AActor>() : nullptr;
    UMcTerrainRegionComponent* Region = Owner ? NewObject<UMcTerrainRegionComponent>(Owner) : nullptr;
    if (!TestNotNull(TEXT("Region for the comparison snapshot test"), Region))
    {
        if (World) World->DestroyWorld(false);
        return false;
    }
    Region->RegisterComponent();

    constexpr int32 QuadsPerSection = 180000;
    const auto MakeSection = [](int32 Slot)
    {
        McTerrain::FSectionData Data;
        McTerrain::FLayerData& Layer = Data.Layers[McTerrain::Solid];
        Layer.Positions.Reserve(QuadsPerSection * 4);
        Layer.UVs.SetNumZeroed(QuadsPerSection * 4);
        Layer.Tangents.SetNumZeroed(QuadsPerSection * 4);
        Layer.Colors.Init(FColor::White, QuadsPerSection * 4);
        const float Origin = float(Slot) * 4.0f;
        for (int32 Quad = 0; Quad < QuadsPerSection; ++Quad)
        {
            const float X = Origin + float(Quad % 256);
            const float Y = float(Quad / 256);
            Layer.Positions.Add(FVector3f(X, Y, 0.0f));
            Layer.Positions.Add(FVector3f(X + 1.0f, Y, 0.0f));
            Layer.Positions.Add(FVector3f(X + 1.0f, Y + 1.0f, 0.0f));
            Layer.Positions.Add(FVector3f(X, Y + 1.0f, 0.0f));
        }
        Data.Bounds = FBox(FVector(Origin, 0.0, 0.0), FVector(Origin + 256.0, 704.0, 0.0));
        Data.bValid = true;
        return Data;
    };

    TArray<McTerrain::FSectionUpdate> First;
    for (int32 Slot = 0; Slot < 3; ++Slot)
    {
        First.Add({Slot, MakeSection(Slot)});
    }
    TArray<McTerrain::FRegionRenderUpload> Uploads;
    TestTrue(TEXT("The first upload stores the resident snapshots"), Region->UpdateSections(MoveTemp(First), Uploads));
    TestEqual(TEXT("The first upload reaches the renderer"), Uploads.Num(), 1);

    double Nearest = 100.0;
    TestTrue(TEXT("A retained snapshot can clip the held-light segment"),
        Region->ClipTerrainSegment(2, FVector(8.5, 1.5, 10.0), FVector(8.5, 1.5, -10.0), Nearest));

    TArray<McTerrain::FSectionUpdate> Repeat;
    Repeat.Add({2, MakeSection(2)});
    Uploads.Reset();
    TestFalse(TEXT("An identical remesh past the old snapshot budget uploads nothing"),
        Region->UpdateSections(MoveTemp(Repeat), Uploads));
    TestEqual(TEXT("An identical remesh emits no render upload"), Uploads.Num(), 0);

    TArray<McTerrain::FSectionUpdate> Changed;
    McTerrain::FSectionData Moved = MakeSection(2);
    Moved.Layers[McTerrain::Solid].Positions[0].Z = 1.0f;
    Changed.Add({2, MoveTemp(Moved)});
    Uploads.Reset();
    TestTrue(TEXT("A real position change still uploads"), Region->UpdateSections(MoveTemp(Changed), Uploads));
    TestEqual(TEXT("A real position change reaches the renderer"), Uploads.Num(), 1);

    Region->DestroyComponent();
    World->DestroyWorld(false);
    return !HasAnyErrors();
}
#endif

namespace
{
    class FMcTerrainSceneProxy final : public FPrimitiveSceneProxy
    {
    public:
        FMcTerrainSceneProxy(const UMcTerrainRegionComponent& Component,
            TSharedPtr<FMcTerrainRegionRenderData, ESPMode::ThreadSafe> InData, bool bUseRigidShadowCache,
            bool bUseAnimatedFoliageShadows)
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
                // Foliage's ShadowPassSwitch supplies zero WPO below Ultra. Its primary-view
                // WPO is still reported by IsUsingWorldPositionOffset_Concurrent.
                if (LayerCastsShadow(Layer) && (Layer != Foliage || bUseAnimatedFoliageShadows))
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
            TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_GatherTerrainMeshes);
            if (!Data->IndexBuffer.IndexBufferRHI)
            {
                return;
            }
            const bool bPageCulling = CVarCsmCullTerrainPages.GetValueOnRenderThread() != 0;
            int32 MeshBatches = 0;
            int32 TranslucentBatches = 0;
            for (int32 ViewIndex = 0; ViewIndex < Views.Num(); ++ViewIndex)
            {
                if (!(VisibilityMap & (1u << ViewIndex)))
                {
                    continue;
                }
                const FSceneView& View = *Views[ViewIndex];
                const FConvexVolume* ShadowFrustum = bPageCulling || Data->bOptimizedPipeline
                    ? View.GetDynamicMeshElementsShadowCullFrustum() : nullptr;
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
                        ++MeshBatches;
                    }
                }
                const FVector Origin = RegionToWorld.InverseTransformPosition(View.ViewMatrices.GetViewOrigin());
                TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_GatherTerrainTranslucency);
                TranslucentSections.Sort([&](const auto& A, const auto& B)
                {
                    return FVector::DistSquared(A.Value->LocalBounds.GetCenter(), Origin) >
                        FVector::DistSquared(B.Value->LocalBounds.GetCenter(), Origin);
                });
                for (int32 SectionIndex = 0; SectionIndex < TranslucentSections.Num(); ++SectionIndex)
                {
                    const auto& Pair = TranslucentSections[SectionIndex];
                    const FSectionRange& Range = *Pair.Value;
                    if (Data->bOptimizedPipeline)
                    {
                        const FBox WorldBounds = Range.LocalBounds.TransformBy(RegionToWorld);
                        if (!View.GetCullingFrustum().IntersectBox(WorldBounds.GetCenter(),
                            WorldBounds.GetExtent() + FVector(GetAbsMaxDisplacement() + 1.0))) continue;
                    }
                    int32 Quads = Range.Count;
                    int32 EndQuad = Range.Start + Range.Count;
                    if (Data->bOptimizedPipeline)
                    {
                        // Merge only consecutive spans of the same page in the
                        // original back-to-front list and in ascending index order.
                        while (SectionIndex + 1 < TranslucentSections.Num())
                        {
                            const auto& Next = TranslucentSections[SectionIndex + 1];
                            if (Next.Key != Pair.Key || Next.Value->FirstIndex != Range.FirstIndex + Quads * IndicesPerQuad) break;
                            Quads += Next.Value->Count;
                            EndQuad = Next.Value->Start + Next.Value->Count;
                            ++SectionIndex;
                        }
                    }
                    FMeshBatch& Batch = Collector.AllocateMesh();
                    FillBatch(Batch, *Pair.Key, Translucent, Range.FirstIndex, Quads, Range.Start, EndQuad);
                    Collector.AddMesh(ViewIndex, Batch);
                    ++TranslucentBatches;
                }
            }
            CSV_CUSTOM_STAT(NearBridge, TerrainPageDrawBatches, MeshBatches, ECsvCustomStatOp::Accumulate);
            CSV_CUSTOM_STAT(NearBridge, TerrainTranslucentDrawBatches, TranslucentBatches, ECsvCustomStatOp::Accumulate);
        }

#if RHI_RAYTRACING
        virtual bool IsRayTracingRelevant() const override { return true; }
        virtual bool HasRayTracingRepresentation() const override { return true; }

        virtual void GetDynamicRayTracingInstances(FRayTracingInstanceCollector& Collector) override
        {
            TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_GatherTerrainRayTracing);
            if (!Data->Geometry.IsValid() && !Data->FixtureGeometry.IsValid())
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
            const bool bTerrainReady = PrepareTerrainRayGeometry(Data->Geometry, Collector);
            const bool bFixturesReady = PrepareTerrainRayGeometry(Data->FixtureGeometry, Collector);
            if (!bTerrainReady && !bFixturesReady) return;

            auto& Uniform = Collector.AllocateOneFrameResource<FDynamicPrimitiveUniformBuffer>();
            FPrimitiveUniformShaderParametersBuilder Builder;
            BuildUniformShaderParameters(Builder);
            Uniform.Set(Collector.GetRHICommandList(), Builder);
            const auto Submit = [&](FRayTracingGeometry& Target, bool bFixtures)
            {
                FRayTracingInstance Instance;
                Instance.Geometry = &Target;
                Instance.InstanceTransforms.Add(GetLocalToWorld());
                for (ELayer Layer : IndexLayerOrder)
                {
                    if (bFixtures ? Layer != SmallEmitter : !Data->IsLayerInRayTracing(Layer)) continue;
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
            };
            if (bTerrainReady) Submit(Data->Geometry, false);
            if (bFixturesReady) Submit(Data->FixtureGeometry, true);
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
    // Terrain regions are placed once before registration and never move. Stationary keeps
    // IsMeshShapeOftenMoving() false so streamed regions enter the static VSM cache immediately
    // while still allowing MarkRenderTransformDirty() invalidations on block edits.
    SetMobility(EComponentMobility::Stationary);
    SetCollisionEnabled(ECollisionEnabled::NoCollision);
    SetCastShadow(true);
    // Voxel meshes omit faces between solid blocks. Their remaining faces can
    // be the only shadow casters for a ray approaching from inside the rock.
    bCastShadowAsTwoSided = true;
    bAffectDistanceFieldLighting = false;
    bUseAsOccluder = true;
    PrimaryComponentTick.bCanEverTick = false;
}

bool UMcTerrainRegionComponent::SupportsWorldPositionOffsetVelocity() const
{
    const int32 Mode = CVarTerrainWpoVelocity.GetValueOnAnyThread();
    return Mode > 0 || (Mode < 0 && bAnimatedFoliageShadows);
}

void UMcTerrainRegionComponent::EnableOptimizedPipeline()
{
    check(!IsRegistered());
    bOptimizedPipeline = true;
    SetGenerateOverlapEvents(false);
    SetCanEverAffectNavigation(false);
}

FPrimitiveSceneProxy* UMcTerrainRegionComponent::CreateSceneProxy()
{
    TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_CreateTerrainProxy);
    return RenderData ? new FMcTerrainSceneProxy(*this, RenderData, bRigidShadowCache, bAnimatedFoliageShadows) : nullptr;
}

void UMcTerrainRegionComponent::QueueClipmapMaskReadinessAudit(int32 Slot, FIntPoint Column, uint64 SubmitFrame) const
{
    const FPrimitiveSceneProxy* Proxy = GetSceneProxy();
    ENQUEUE_RENDER_COMMAND(ClipmapNearColumnReady)(
        [Data = RenderData, Proxy, Slot, Column, SubmitFrame](FRHICommandListImmediate&)
        {
            TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_NearColumnUploadedAndRegisteredRT);
            const bool bReady = Data && Data->HasUploadedSlot(Slot) && Proxy && Proxy->GetPrimitiveSceneInfo();
            UE_LOG(LogTemp, Display, TEXT("Clipmap near geometry ordered: gt=%llu rt=%u column=(%d,%d) uploaded_and_registered=%d"),
                SubmitFrame, GFrameNumberRenderThread, Column.X, Column.Y, int32(bReady));
            ensureMsgf(bReady, TEXT("Clipmap near mask command preceded drawable terrain."));
        });
}

void UMcTerrainRegionComponent::ApplyQualitySettings(bool bUseOpaqueRayFoliage, bool bUseRigidShadowCache,
    bool bUseAnimatedFoliageShadows)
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
    if (bRigidShadowCache != bUseRigidShadowCache || bAnimatedFoliageShadows != bUseAnimatedFoliageShadows)
    {
        bRigidShadowCache = bUseRigidShadowCache;
        bAnimatedFoliageShadows = bUseAnimatedFoliageShadows;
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
    for (const int32 Layer : {Solid, Cutout, CutoutNoShadow, Foliage, FoliageInner, Translucent, SmallEmitter, Lava})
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
    TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_UpdateTerrainRegionGT);
    TArray<FRegionUpload> Uploads;
    Uploads.Reserve(Updates.Num());
    bool bInvalidateShadow = false;
    bool bSectionBoundsChanged = false;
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
        bSectionBoundsChanged |= bBoundsChanged;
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
                TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_IncludeMaskedFaces);
                // Keeping the union across edits can only cause extra invalidations, never stale shadows.
                IncludeMaskedFaces(MaskedShadowUVs, Next.UVs);
            }
            Upload.Changed[Layer] = Changed;
            bChanged |= Changed != 0;
        }
        if (New.Bounds.IsValid)
        {
            SectionBounds.Add(Update.Slot, New.Bounds);
            Comparisons.Add(Update.Slot, Upload.Data);
            ComparisonBytes += AllocatedBytes(New);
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
    const FBox PreviousRegionBounds = RegionBounds;
    if (!bOptimizedPipeline || bSectionBoundsChanged)
    {
        RegionBounds.Init();
        for (const auto& Pair : SectionBounds) RegionBounds += Pair.Value;
    }
    if (!RenderData)
    {
        RenderData = MakeShareable(new FMcTerrainRegionRenderData(bOpaqueRayFoliage, bOptimizedPipeline), [](FMcTerrainRegionRenderData* Data)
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
    if (!bOptimizedPipeline || !bInvalidateShadow) return bInvalidateShadow;

    const bool bRegionBoundsChanged = PreviousRegionBounds.IsValid != RegionBounds.IsValid ||
        PreviousRegionBounds.Min != RegionBounds.Min || PreviousRegionBounds.Max != RegionBounds.Max;
    if (bRegionBoundsChanged) return true;

    // Exact bounds still reach the scene on the upload frame. A movable region
    // with uncached CSMs is drawn from its updated buffers on every pass.
    const FSceneInterface* Scene = GetWorld()->Scene;
    static const IConsoleVariable* CsmCaching = IConsoleManager::Get().FindConsoleVariable(TEXT("r.Shadow.CSMCaching"));
    return bRigidShadowCache || !Scene || !CsmCaching || CsmCaching->GetInt() != 0 ||
        UseVirtualShadowMaps(Scene->GetShaderPlatform(), FeatureLevel) || IsRayTracingEnabled();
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

    TAutoConsoleVariable<int32> CVarEmitterReflections(TEXT("mcue.Reflections.EmitterPlanes"), 1,
        TEXT("Reflect visible emissive terrain in smooth opaque surfaces."), ECVF_RenderThreadSafe);

    class FEmitterReflectionPS final : public FGlobalShader
    {
        DECLARE_GLOBAL_SHADER(FEmitterReflectionPS);
        SHADER_USE_PARAMETER_STRUCT(FEmitterReflectionPS, FGlobalShader);
        BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
            SHADER_PARAMETER_STRUCT_REF(FViewUniformShaderParameters, View)
            SHADER_PARAMETER_RDG_UNIFORM_BUFFER(FSceneTextureUniformParameters, SceneTextures)
            SHADER_PARAMETER_RDG_TEXTURE(Texture2D<float4>, LitScene)
            SHADER_PARAMETER_RDG_TEXTURE(Texture2D<float>, OpaqueDepth)
            SHADER_PARAMETER(FIntPoint, ColorMin)
            SHADER_PARAMETER(FIntPoint, ColorSize)
            SHADER_PARAMETER(int32, PlaneCount)
            SHADER_PARAMETER_ARRAY(FVector4f, Planes, [48])
            RENDER_TARGET_BINDING_SLOTS()
        END_SHADER_PARAMETER_STRUCT()
        static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
        {
            return SupportsCaveGlow(Parameters.Platform);
        }
    };
    IMPLEMENT_GLOBAL_SHADER(FEmitterReflectionPS, "/MinecraftUEViewer/Private/McEmitterReflection.usf", "MainPS", SF_Pixel);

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
            SHADER_PARAMETER(FVector3f, GlowTint)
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

    void SetFrame(float Strength, FLinearColor Tint, TArray<FCaveGlowRegion>&& Regions, bool bReflect = false)
    {
        const bool bWasActive = bGameActive;
        bGameActive = !Regions.IsEmpty();
        if (bGameActive || bWasActive)
        {
            const FVector3f RenderTintVec(FMath::Max(0.01f, Tint.R), FMath::Max(0.01f, Tint.G), FMath::Max(0.01f, Tint.B));
            ENQUEUE_RENDER_COMMAND(MinecraftCaveGlowRegions)(
                [Self = StaticCastSharedRef<FView>(AsShared()), Strength, RenderTintVec, bReflect, Regions = MoveTemp(Regions)](FRHICommandListImmediate&) mutable
                {
                    Self->bReflectEmitters = bReflect;
                    Self->RenderStrength = Strength;
                    Self->RenderTint = RenderTintVec;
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

    virtual void SubscribeToPostProcessingPass(EPostProcessingPass Pass, const FSceneView& SceneView,
        FPostProcessingPassDelegateArray& Callbacks, bool) override
    {
        if (RenderRegions.IsEmpty() || !SceneView.bIsGameView || SceneView.bIsSceneCapture ||
            SceneView.bIsReflectionCapture || SceneView.bIsPlanarReflection || SceneView.bIsOfflineRender ||
            SceneView.Family->EngineShowFlags.PathTracing || SceneView.Family->EngineShowFlags.VisualizeBuffer ||
            SceneView.Family->EngineShowFlags.RayTracingDebug || !SupportsCaveGlow(SceneView.GetShaderPlatform()))
        {
            return;
        }
        if (RenderStrength > 0 && Pass == EPostProcessingPass::BeforeDOF)
        {
            Callbacks.Add(FPostProcessingPassDelegate::CreateRaw(this, &FView::DrawMask));
        }
        else if (Pass == EPostProcessingPass::MotionBlur)
        {
            // Temporal scene-color history has already been extracted at this point.
            if (bReflectEmitters && Algo::AnyOf(RenderRegions,
                [](const FCaveGlowRegion& Region){ return !Region.Data->EmitterPlanes.IsEmpty(); }))
                Callbacks.Add(FPostProcessingPassDelegate::CreateRaw(this, &FView::ReflectEmitters));
            if (RenderStrength > 0)
                Callbacks.Add(FPostProcessingPassDelegate::CreateRaw(this, &FView::Composite));
        }
    }

private:
    // Share region lifetimes and the post-temporal HDR hook with cave glow. The two
    // effects have independent enable flags and neither samples its own history.
    FScreenPassTexture ReflectEmitters(FRDGBuilder& Graph, const FSceneView& SceneView, const FPostProcessMaterialInputs& Inputs)
    {
        const auto Textures = Inputs.SceneTextures.SceneTextures;
        if (!Textures || !Textures->GetParameters()->GBufferATexture || !Textures->GetParameters()->GBufferBTexture ||
            !Textures->GetParameters()->GBufferCTexture || !Textures->GetParameters()->SceneDepthTexture)
            return Inputs.ReturnUntouchedSceneColorForPostProcessing(Graph);

        using FPlaneData = FMcTerrainRegionRenderData::FEmitterPlane;
        TArray<FPlaneData, TInlineAllocator<16>> Selected;
        const FVector Eye = SceneView.ViewMatrices.GetViewOrigin();
        const auto Closer = [](const FPlaneData& A, const FPlaneData& B)
        {
            return A.Center.SizeSquared() < B.Center.SizeSquared();
        };
        for (const auto& Region : RenderRegions)
        {
            if (Region.Data->EmitterPlanes.IsEmpty() ||
                Region.Bounds.GetBox().ComputeSquaredDistanceToPoint(Eye) > 1600.*1600.) continue;
            for (const auto& Entry : Region.Data->EmitterPlanes)
            {
                for (auto Plane : Entry.Value)
                {
                    const FVector Center = Region.Origin + FVector(Plane.Center);
                    Plane.Center = FVector3f(Center - Eye);
                    // MC winding flips during the coordinate conversion. Skip rear faces before
                    // spending the bounded per-pixel intersection budget.
                    if (FVector3f::DotProduct(FVector3f::CrossProduct(Plane.U,Plane.V), Plane.Center) <= 0 ||
                        Plane.Center.SizeSquared() > 1600.f*1600.f ||
                        !SceneView.ViewFrustum.IntersectSphere(Center, (Plane.U+Plane.V).Size())) continue;
                    if (Selected.Num() == 16)
                    {
                        if (!Closer(Plane,Selected.Last())) continue;
                        Selected.Pop(EAllowShrinking::No);
                    }
                    Selected.Add(Plane);
                    Selected.Sort(Closer);
                }
            }
        }
        if (Selected.IsEmpty()) return Inputs.ReturnUntouchedSceneColorForPostProcessing(Graph);

        const FScreenPassTexture Scene = FScreenPassTexture::CopyFromSlice(Graph, Inputs.GetInput(EPostProcessMaterialInput::SceneColor));
        FScreenPassRenderTarget Output = Inputs.OverrideOutput;
        if (!Output.IsValid())
            Output = FScreenPassRenderTarget::CreateFromInput(Graph, Scene, ERenderTargetLoadAction::ENoAction,
                TEXT("Minecraft.EmitterReflections"));
        auto* Parameters = Graph.AllocParameters<FEmitterReflectionPS::FParameters>();
        Parameters->View = SceneView.ViewUniformBuffer;
        Parameters->SceneTextures = Textures;
        Parameters->OpaqueDepth = Textures->GetParameters()->SceneDepthTexture;
        Parameters->LitScene = Scene.Texture;
        Parameters->ColorMin = Scene.ViewRect.Min;
        Parameters->ColorSize = Scene.ViewRect.Size();
        Parameters->PlaneCount = Selected.Num();
        for (int32 I = 0; I < Selected.Num(); ++I)
        {
            const auto& P = Selected[I];
            Parameters->Planes[I*3] = FVector4f(P.Center, 0);
            Parameters->Planes[I*3+1] = FVector4f(P.U.GetSafeNormal(), P.U.Size());
            Parameters->Planes[I*3+2] = FVector4f(P.V.GetSafeNormal(), P.V.Size());
        }
        Parameters->RenderTargets[0] = Output.GetRenderTargetBinding();
        AddDrawScreenPass(Graph, RDG_EVENT_NAME("Minecraft.EmitterReflections"), SceneView, FScreenPassTextureViewport(Output),
            FScreenPassTextureViewport(Scene), TShaderMapRef<FEmitterReflectionPS>(GetGlobalShaderMap(SceneView.GetShaderPlatform())),
            Parameters);
        return MoveTemp(Output);
    }

    FScreenPassTexture DrawMask(FRDGBuilder& Graph, const FSceneView& SceneView, const FPostProcessMaterialInputs& Inputs)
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
                !SceneView.ViewFrustum.IntersectBox(Region.Bounds.Origin, Region.Bounds.BoxExtent))
            {
                continue;
            }
            const FVector3f TranslatedOrigin(Region.Origin + SceneView.ViewMatrices.GetPreViewTranslation());
            for (ELayer Layer : {Solid, Cutout, CutoutNoShadow, Foliage, FoliageInner, Vegetation})
            {
                for (const TUniquePtr<FVertexPage>& Page : Region.Data->Pages[Layer])
                {
                    for (const auto& Section : Page->Sections)
                    {
                        const FSectionRange& Range = Section.Value;
                        if (Range.bHasDarkVertices && SceneView.ViewFrustum.IntersectBox(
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
        const FGlobalShaderMap* Shaders = GetGlobalShaderMap(SceneView.GetShaderPlatform());
        const TShaderMapRef<FCaveGlowMaskVS> VS(Shaders);
        const TShaderMapRef<FCaveGlowMaskPS> PS(Shaders);

        Graph.AddPass(RDG_EVENT_NAME("Minecraft.CaveGlowMask"), Parameters, ERDGPassFlags::Raster,
            [Parameters, VS, PS, ClipMatrix = FMatrix44f(SceneView.ViewMatrices.GetTranslatedWorldToClip()), Rect, Draws = MoveTemp(Draws)](FRHICommandList& RHICmdList)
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
        Masks.Add(&SceneView, FScreenPassTexture(Mask, Rect));
        return Scene;
    }

    FScreenPassTexture Composite(FRDGBuilder& Graph, const FSceneView& SceneView, const FPostProcessMaterialInputs& Inputs)
    {
        const FScreenPassTexture* Mask = Masks.Find(&SceneView);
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
        Parameters->View = SceneView.ViewUniformBuffer;
        Parameters->SceneTextures = Textures;
        Parameters->LitScene = Scene.Texture;
        Parameters->CaveMask = Mask->Texture;
        Parameters->ColorMin = Scene.ViewRect.Min;
        Parameters->ColorSize = Scene.ViewRect.Size();
        Parameters->MaskMin = Mask->ViewRect.Min;
        Parameters->MaskSize = Mask->ViewRect.Size();
        Parameters->GlowStrength = RenderStrength;
        Parameters->GlowTint = RenderTint;
        Parameters->RenderTargets[0] = Output.GetRenderTargetBinding();
        AddDrawScreenPass(Graph, RDG_EVENT_NAME("Minecraft.CaveGlow"), SceneView, FScreenPassTextureViewport(Output),
            FScreenPassTextureViewport(Scene), TShaderMapRef<FCaveGlowCompositePS>(GetGlobalShaderMap(SceneView.GetShaderPlatform())),
            Parameters);
        return MoveTemp(Output);
    }

    bool bGameActive = false;
    bool bReflectEmitters = false;
    float RenderStrength = 0.0f;
    FVector3f RenderTint = FVector3f(1.0f, 1.0f, 1.0f);
    TArray<FCaveGlowRegion> RenderRegions;
    TMap<const FSceneView*, FScreenPassTexture> Masks;
};

FBridgeCaveGlow::FBridgeCaveGlow(UWorld* World)
    : View(FSceneViewExtensions::NewExtension<FView>(World))
{
}

FBridgeCaveGlow::~FBridgeCaveGlow()
{
    View->SetFrame(0.0f, FLinearColor::White, {});
}

bool UMcTerrainRegionComponent::ReadCaveGlowSnapshot(FCaveGlowSnapshot& Snapshot) const
{
    if (!IsVisible() || !RenderData) return false;
    Snapshot = {RenderData, GetComponentLocation(), Bounds};
    return true;
}

void FBridgeCaveGlow::Update(float Strength, const FBridgeTerrainRegions& Regions,
    FLinearColor Tint)
{
    TArray<FCaveGlowRegion> Visible;
    const bool bReflect = CVarEmitterReflections.GetValueOnGameThread() != 0 &&
        (BridgeQuality::LumenReflectionsEnabled() || BridgeQuality::VoxelReflectionRoughness() > 0);
    if (Strength > 0.0f || bReflect)
    {
        Visible.Reserve(Regions.RegionCount());
        Regions.VisitCaveGlowSnapshots([&Visible, Strength](UMcTerrainRegionComponent::FCaveGlowSnapshot&& Snapshot)
        {
            if (Strength <= 0 && !Snapshot.Data->bHasEmitterPlanes.Load()) return;
            Visible.Add({MoveTemp(Snapshot.Data), Snapshot.Origin, Snapshot.Bounds});
        });
    }
    View->SetFrame(Strength, Tint, MoveTemp(Visible), bReflect);
}
