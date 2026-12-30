#pragma once

#include "BridgeWire.h"
#include "Components/MeshComponent.h"
#include "PackedNormal.h"
#include "Hash/xxhash.h"
#include "McTerrainRegionComponent.generated.h"

class FRHICommandListImmediate;

namespace McTerrain
{
    using FRegionRenderUpload = TUniqueFunction<void(FRHICommandListImmediate&)>;
    enum ELayer : int32 { Solid, Cutout, CutoutNoShadow, Foliage, Water, Translucent, Vegetation, SmallEmitter, FoliageInner, Lava, LayerCount };
    static_assert(Translucent + 1 == BridgeWire::TerrainLayers);

    inline FIntPoint RegionOf(const FIntVector& Section, int32 Width)
    {
        const int32 Mask = Width - 1;
        return FIntPoint((Section.X - (Section.X & Mask)) / Width, (Section.Z - (Section.Z & Mask)) / Width);
    }

    inline int32 SlotOf(const FIntVector& Section, int32 MinSectionY, int32 Width)
    {
        const int32 Mask = Width - 1;
        return (Section.Y - MinSectionY) * Width * Width + (Section.Z & Mask) * Width + (Section.X & Mask);
    }

    void TraceRayTracingRegions(double Now, uint32 Scene, int32 Regions, int32 Sections, int32 Pending,
        uint32 SectionRebuilds, uint32 DroppedColumns);

    struct FTerrainUVs
    {
        uint16 U;
        uint16 V;
        uint16 BlockLight;
        uint16 SkyLight;
    };

    // Conservative UV coverage for atlas-driven cutout shadows. Empty until a masked face is used.
    struct FShadowAtlasCoverage
    {
        void Include(FIntPoint Min, FIntPoint Max, FIntPoint CoordinateScale);
        bool Intersects(const FShadowAtlasCoverage& Other) const;
        bool IsEmpty() const { return Cells.IsEmpty(); }

    private:
        TBitArray<> Cells;
    };

    struct FTangents
    {
        FPackedNormal X;
        FPackedNormal Z;
    };

    // Planar streams match the local vertex factory's typed SRVs and DXR's float3 positions.
    static_assert(sizeof(FVector3f) + sizeof(FTerrainUVs) + sizeof(FTangents) + sizeof(FColor) == 32);

    // One GPU record per wet quad, separate from the 32-byte vertex streams.
    struct FFaceData
    {
        uint32 Words[8]{};
    };

    struct FIndexedFaceData
    {
        int32 Quad;
        FFaceData Data;
    };

    struct FLayerData
    {
        TArray<FVector3f> Positions;
        TArray<FTerrainUVs> UVs;
        TArray<FTangents> Tangents;
        TArray<FColor> Colors;
        TArray<FIndexedFaceData> WetFaces;
        // Derived on the decode worker. Shore history may change WetFaces later.
        FXxHash128 VertexKey{};
        void ComputeVertexKey();
    };

    struct FWaterfallContact
    {
        FVector PositionMC;
        float Drop;
        bool bPoolSurface;
    };

    struct FBlockLightingGeometry
    {
        struct FCell
        {
            FBox3f Barrier{ForceInit};
        };

        TStaticArray<FCell, 64> Cells;
        uint64 OpenSky = 0;
        void Include(const FVector3f (&Positions)[4], bool bBarrier, bool bOpenSky);
    };

    // 16x16x16 per-voxel directional face occlusion mask in Minecraft section-local coordinates [0..15]^3.
    // Index layout: X + (Z << 4) + (Y << 8).
    // Bit layout:
    //   bit 0 (0x01): +X face blocks light
    //   bit 1 (0x02): -X face blocks light
    //   bit 2 (0x04): +Y face blocks light (MC up)
    //   bit 3 (0x08): -Y face blocks light (MC down)
    //   bit 4 (0x10): +Z face blocks light
    //   bit 5 (0x20): -Z face blocks light
    //   bit 6 (0x40): solid full voxel (only set when opposite full Solid boundary faces span the block)
    //   bit 7 (0x80): reserved (GPU marks tinted/filtering glass voxels)
    struct FSectionVoxelOpacity
    {
        static constexpr uint8 FacePosX = 0x01u;
        static constexpr uint8 FaceNegX = 0x02u;
        static constexpr uint8 FacePosY = 0x04u;
        static constexpr uint8 FaceNegY = 0x08u;
        static constexpr uint8 FacePosZ = 0x10u;
        static constexpr uint8 FaceNegZ = 0x20u;
        static constexpr uint8 FaceMask = 0x3Fu;
        static constexpr uint8 SolidVoxel = 0x40u;
        static constexpr uint8 GlassFilter = 0x80u;

        struct FSurfaceCell
        {
            uint16 CellIndex = 0; // X | (Z << 4) | (Y << 8)
            uint8 R = 255;        // Linear vertex tint R
            uint8 G = 255;        // Linear vertex tint G
            uint8 B = 255;        // Linear vertex tint B
            uint8 Sky = 0;        // Max sky light [0..15]
            uint16 U = 0;         // Normalized center U in BlockAtlas [0..65535]
            uint16 V = 0;         // Normalized center V in BlockAtlas [0..65535]
        };

        TStaticArray<uint8, 4096> Cells;
        TArray<FSurfaceCell> Surfaces;

        FSectionVoxelOpacity()
        {
            FMemory::Memzero(Cells.GetData(), Cells.Num() * sizeof(uint8));
        }

        static FORCEINLINE int32 Index(int32 X, int32 Y, int32 Z)
        {
            return (X & 15) | ((Z & 15) << 4) | ((Y & 15) << 8);
        }

        static FORCEINLINE bool IsInBounds(int32 X, int32 Y, int32 Z)
        {
            return uint32(X) < 16u && uint32(Y) < 16u && uint32(Z) < 16u;
        }

        FORCEINLINE uint8 Get(int32 X, int32 Y, int32 Z) const
        {
            return IsInBounds(X, Y, Z) ? Cells[Index(X, Y, Z)] : 0u;
        }

        FORCEINLINE void OrCell(int32 X, int32 Y, int32 Z, uint8 Bits)
        {
            if (IsInBounds(X, Y, Z))
            {
                Cells[Index(X, Y, Z)] |= Bits;
            }
        }

        // Maps a cardinal MC outward normal to its face occlusion bit (0 if not axis-aligned).
        static FORCEINLINE uint8 FaceBitForMCNormal(const FVector3f& NormalMC)
        {
            const float AbsX = FMath::Abs(NormalMC.X);
            const float AbsY = FMath::Abs(NormalMC.Y);
            const float AbsZ = FMath::Abs(NormalMC.Z);
            int32 Axis = 0;
            float MaxComp = AbsX;
            if (AbsY > MaxComp) { Axis = 1; MaxComp = AbsY; }
            if (AbsZ > MaxComp) { Axis = 2; MaxComp = AbsZ; }
            if (MaxComp < 0.98f)
            {
                return 0u;
            }
            const int32 Sign = NormalMC[Axis] >= 0.0f ? 1 : -1;
            return uint8(1u << (Axis * 2 + (Sign > 0 ? 0 : 1)));
        }

        // Extracts directional face occlusion (and solid full-block flag) from a section-local UE cm quad.
        // Writes strictly to the owning block determined by floor(Center - Normal * eps) so single-block
        // thick walls, 2-block thick walls, floors, and corners block light cleanly without occluding air
        // voxels, while slabs/stairs/partial solid blocks clear SolidVoxel via SolidBoundaryMask bit 7.
        static FORCEINLINE bool IncludeQuad(
            FSectionVoxelOpacity& Opacity,
            uint8 (&SolidBoundaryMask)[4096],
            const FVector3f (&PositionsUE)[4],
            const FVector3f& GeometricUE,
            bool bSolidLayer,
            bool bEmissive)
        {
            static constexpr uint8 PartialSolidBit = 0x80u;

            const FVector3f NormalMC(-GeometricUE.Y, GeometricUE.Z, GeometricUE.X);
            const float AbsX = FMath::Abs(NormalMC.X);
            const float AbsY = FMath::Abs(NormalMC.Y);
            const float AbsZ = FMath::Abs(NormalMC.Z);
            int32 Axis = 0;
            float MaxComp = AbsX;
            if (AbsY > MaxComp) { Axis = 1; MaxComp = AbsY; }
            if (AbsZ > MaxComp) { Axis = 2; MaxComp = AbsZ; }

            FVector3f P[4];
            FVector3f Center = FVector3f::ZeroVector;
            FBox3f Bounds(ForceInit);
            for (int32 V = 0; V < 4; ++V)
            {
                P[V] = FVector3f(-PositionsUE[V].Y, PositionsUE[V].Z, PositionsUE[V].X) * 0.01f;
                Center += P[V];
                Bounds += P[V];
            }
            Center *= 0.25f;

            if (MaxComp < 0.98f)
            {
                if (bSolidLayer && !bEmissive)
                {
                    const int32 BX = FMath::FloorToInt32(Center.X);
                    const int32 BY = FMath::FloorToInt32(Center.Y);
                    const int32 BZ = FMath::FloorToInt32(Center.Z);
                    if (IsInBounds(BX, BY, BZ))
                    {
                        const int32 CellIdx = Index(BX, BY, BZ);
                        SolidBoundaryMask[CellIdx] |= PartialSolidBit;
                        Opacity.Cells[CellIdx] &= uint8(~SolidVoxel);
                    }
                }
                return false;
            }

            const int32 Sign = NormalMC[Axis] >= 0.0f ? 1 : -1;
            const uint8 FaceBit = uint8(1u << (Axis * 2 + (Sign > 0 ? 0 : 1)));

            FVector3f CardinalN = FVector3f::ZeroVector;
            CardinalN[Axis] = float(Sign);
            const FVector3f Probe = Center - CardinalN * 0.05f;
            const int32 BX = FMath::FloorToInt32(Probe.X);
            const int32 BY = FMath::FloorToInt32(Probe.Y);
            const int32 BZ = FMath::FloorToInt32(Probe.Z);
            if (!IsInBounds(BX, BY, BZ))
            {
                return false;
            }

            const int32 CellIdx = Index(BX, BY, BZ);
            const int32 UAxis = (Axis + 1) % 3;
            const int32 VAxis = (Axis + 2) % 3;
            const float SpanN = Bounds.Max[Axis] - Bounds.Min[Axis];
            const float SpanU = Bounds.Max[UAxis] - Bounds.Min[UAxis];
            const float SpanV = Bounds.Max[VAxis] - Bounds.Min[VAxis];
            const float Area = 0.5f * (
                FVector3f::CrossProduct(P[1] - P[0], P[2] - P[0]).Size() +
                FVector3f::CrossProduct(P[2] - P[0], P[3] - P[0]).Size());
            if (SpanN > 0.06f || SpanU < 0.90f || SpanV < 0.90f || Area < 0.85f)
            {
                if (bSolidLayer && !bEmissive)
                {
                    SolidBoundaryMask[CellIdx] |= PartialSolidBit;
                    Opacity.Cells[CellIdx] &= uint8(~SolidVoxel);
                }
                return false;
            }

            const int32 OwnerCoord[3] = {BX, BY, BZ};
            const float LocalN = Center[Axis] - float(OwnerCoord[Axis]);
            // Skip thin cutout planes hugging the opposite inner face (rails, ladders, vines, inner door faces)
            // so light entering from the open side still illuminates the cell.
            if (!bSolidLayer && ((Sign > 0 && LocalN < 0.25f) || (Sign < 0 && LocalN > 0.75f)))
            {
                return false;
            }
            if (bEmissive)
            {
                // Thin cutout glowing faces (glow lichen, vines) stay open, while full 1x1 solid opaque
                // glowing cubes (Sea Lantern, Glowstone, Shroomlight, Froglight, Redstone Lamp) populate
                // FaceBit + SolidVoxel so sunlight/volumetrics/floodfill/bounce above them cannot leak
                // through to their underside; FloodfillStepCS still radiates their own direct emission.
                const bool bOnSolidBoundary = bSolidLayer &&
                    ((Sign < 0 && LocalN <= 0.08f) || (Sign > 0 && LocalN >= 0.92f));
                if (!bOnSolidBoundary)
                {
                    return false;
                }
            }

            Opacity.Cells[CellIdx] |= FaceBit;

            if (bSolidLayer)
            {
                if (Sign < 0 && LocalN <= 0.08f)
                {
                    SolidBoundaryMask[CellIdx] |= uint8(1u << Axis);
                }
                else if (Sign > 0 && LocalN >= 0.92f)
                {
                    SolidBoundaryMask[CellIdx] |= uint8(1u << (Axis + 3));
                }
                else
                {
                    // Full-area interior face (e.g. half-slab top/bottom at 0.5) marks a non-full solid voxel.
                    SolidBoundaryMask[CellIdx] |= PartialSolidBit;
                    Opacity.Cells[CellIdx] &= uint8(~SolidVoxel);
                }

                const uint8 Mask = SolidBoundaryMask[CellIdx];
                if ((Mask & PartialSolidBit) == 0u && (Mask & 0x3Fu) != 0u)
                {
                    Opacity.Cells[CellIdx] |= SolidVoxel;
                }
            }
            return true;
        }

        // Captures representative surface tint, BlockAtlas center UV, and sky light per exposed voxel
        // for GPU 3D colored diffuse bounce. Prioritizes +Y top faces > side faces > -Y undersides so
        // grass tops stay green and UVs never average across unrelated atlas tiles.
        static FORCEINLINE void IncludeSurfaceQuad(
            FSectionVoxelOpacity& Opacity,
            int16 (&SurfaceSlot)[4096],
            uint8 (&SurfacePriority)[4096],
            const FVector3f (&PositionsUE)[4],
            const FVector2f (&UVs)[4],
            const FColor (&ColorsLinear)[4],
            const uint8 (&Light)[4],
            const FVector3f& GeometricUE,
            bool bFoliageLayer,
            bool bEmissive)
        {
            if (bEmissive)
            {
                return;
            }

            FVector3f CenterMC = FVector3f::ZeroVector;
            FVector2f UVCenter = FVector2f::ZeroVector;
            int32 SumR = 0, SumG = 0, SumB = 0;
            uint8 MaxSky = 0;
            for (int32 V = 0; V < 4; ++V)
            {
                CenterMC += FVector3f(-PositionsUE[V].Y, PositionsUE[V].Z, PositionsUE[V].X) * 0.01f;
                UVCenter += UVs[V];
                SumR += ColorsLinear[V].R;
                SumG += ColorsLinear[V].G;
                SumB += ColorsLinear[V].B;
                MaxSky = FMath::Max(MaxSky, uint8(Light[V] >> 4));
            }
            CenterMC *= 0.25f;
            UVCenter *= 0.25f;

            const FVector3f NormalMC = FVector3f(-GeometricUE.Y, GeometricUE.Z, GeometricUE.X).GetSafeNormal();
            const FVector3f Probe = bFoliageLayer ? CenterMC : (CenterMC - NormalMC * 0.05f);
            const int32 BX = FMath::Clamp(FMath::FloorToInt32(Probe.X), 0, 15);
            const int32 BY = FMath::Clamp(FMath::FloorToInt32(Probe.Y), 0, 15);
            const int32 BZ = FMath::Clamp(FMath::FloorToInt32(Probe.Z), 0, 15);
            if (!bFoliageLayer && !IsInBounds(FMath::FloorToInt32(Probe.X), FMath::FloorToInt32(Probe.Y), FMath::FloorToInt32(Probe.Z)))
            {
                return;
            }

            uint8 Priority = 1u;
            if (bFoliageLayer)
            {
                Priority = 2u;
            }
            else if (NormalMC.Y > 0.5f)
            {
                Priority = 4u; // Upward-facing top surface (grass top, sunlit floors)
            }
            else if (FMath::Abs(NormalMC.Y) <= 0.5f)
            {
                Priority = 3u; // Vertical wall surface (red brick walls, pillars)
            }

            const int32 CellIdx = Index(BX, BY, BZ);
            const uint8 R = uint8(FMath::Clamp((SumR + 2) >> 2, 0, 255));
            const uint8 G = uint8(FMath::Clamp((SumG + 2) >> 2, 0, 255));
            const uint8 B = uint8(FMath::Clamp((SumB + 2) >> 2, 0, 255));
            const uint16 U = uint16(FMath::Clamp(FMath::RoundToInt(FMath::Clamp(UVCenter.X, 0.0f, 1.0f) * 65535.0f), 0, 65535));
            const uint16 V = uint16(FMath::Clamp(FMath::RoundToInt(FMath::Clamp(UVCenter.Y, 0.0f, 1.0f) * 65535.0f), 0, 65535));

            const int16 Existing = SurfaceSlot[CellIdx];
            if (Existing < 0)
            {
                SurfaceSlot[CellIdx] = int16(Opacity.Surfaces.Num());
                SurfacePriority[CellIdx] = Priority;
                Opacity.Surfaces.Add({uint16(CellIdx), R, G, B, MaxSky, U, V});
            }
            else
            {
                FSurfaceCell& Cell = Opacity.Surfaces[Existing];
                Cell.Sky = FMath::Max(Cell.Sky, MaxSky);
                if (Priority > SurfacePriority[CellIdx])
                {
                    SurfacePriority[CellIdx] = Priority;
                    Cell.R = R;
                    Cell.G = G;
                    Cell.B = B;
                    Cell.U = U;
                    Cell.V = V;
                }
            }
        }
    };

    struct FLumenProxyBox
    {
        uint8 MinX, MinY, MinZ;
        uint8 MaxX, MaxY, MaxZ;
        FVector2f RepUV = FVector2f::ZeroVector;
        FColor Tint = FColor::White;
    };

    struct FSectionData
    {
        FLayerData Layers[LayerCount];
        // G2 retains just the input streams needed by flow, falls and biome tint.
        // Both versions live and retire with the same section revision.
        TSharedPtr<const FLayerData, ESPMode::ThreadSafe> WaterSource;
        TArray<FWaterfallContact> Waterfalls;
#if !UE_BUILD_SHIPPING
        TArray<FString> FlowAudit;
#endif
        TArray<FLumenProxyBox> LumenBoxes;
        TArray<uint8> VoxelVolume;
        FBox Bounds{ForceInit};
        FBlockLightingGeometry Lighting;
        TSharedPtr<FSectionVoxelOpacity, ESPMode::ThreadSafe> VoxelOpacity;
        int32 SeparatedOverlays = 0;
        bool bValid = false;
    };

    struct FSectionUpdate
    {
        int32 Slot;
        FSectionData Data;
    };
}

class FMcTerrainRegionRenderData;

UCLASS()
class UMcTerrainRegionComponent final : public UMeshComponent
{
    GENERATED_BODY()

public:
    UMcTerrainRegionComponent();
    virtual FPrimitiveSceneProxy* CreateSceneProxy() override;
    virtual void OnComponentDestroyed(bool bDestroyingHierarchy) override;
    virtual void BeginDestroy() override;
    virtual FBoxSphereBounds CalcBounds(const FTransform& LocalToWorld) const override;
    virtual int32 GetNumMaterials() const override { return McTerrain::LayerCount; }
    virtual bool SupportsWorldPositionOffsetVelocity() const override;

    bool HasSection(int32 Slot) const { return SectionBounds.Contains(Slot); }
    void QueueClipmapMaskReadinessAudit(int32 Slot, FIntPoint Column, uint64 SubmitFrame) const;
    int32 GetSectionCount() const { return SectionBounds.Num(); }

    // Valid on the game thread until the next region update. Callers copy
    // only what they need, without retaining a section or an upload buffer.
    const McTerrain::FLayerData* ResidentWater(int32 Slot) const
    {
        check(IsInGameThread());
        const auto* Entry=Comparisons.Find(Slot);
        if (!Entry || !Entry->IsValid()) return nullptr;
        return (*Entry)->WaterSource ? (*Entry)->WaterSource.Get() : &(*Entry)->Layers[McTerrain::Water];
    }
    bool ClipTerrainSegment(int32 Slot, const FVector& WorldStart, const FVector& WorldEnd, double& Nearest) const;
    bool UpdateSections(TArray<McTerrain::FSectionUpdate>&& Updates, TArray<McTerrain::FRegionRenderUpload>& RenderUploads);
    void InvalidateMaskedShadows(const McTerrain::FShadowAtlasCoverage* Changed = nullptr);
    void ApplyQualitySettings(bool bUseOpaqueRayFoliage, bool bUseRigidShadowCache, bool bUseAnimatedFoliageShadows);
    void EnableOptimizedPipeline();

    // Synchronous GT observation; the shared pointer owns the render data for
    // the already existing queued view command. No UObject reference escapes.
    struct FCaveGlowSnapshot
    {
        TSharedPtr<FMcTerrainRegionRenderData, ESPMode::ThreadSafe> Data;
        FVector Origin;
        FBoxSphereBounds Bounds;
    };
    bool ReadCaveGlowSnapshot(FCaveGlowSnapshot& Snapshot) const;

private:
    void ReleaseComparisons();

    TMap<int32, FBox> SectionBounds;
    TMap<int32, TSharedPtr<const McTerrain::FSectionData, ESPMode::ThreadSafe>> Comparisons;
    FBox RegionBounds{ForceInit};
    McTerrain::FShadowAtlasCoverage MaskedShadowUVs;
    bool bOpaqueRayFoliage = false;
    bool bRigidShadowCache = false;
    bool bAnimatedFoliageShadows = false;
    bool bOptimizedPipeline = false;
    TSharedPtr<FMcTerrainRegionRenderData, ESPMode::ThreadSafe> RenderData;
};

struct FBridgeTerrainRegions;

class FBridgeCaveGlow
{
public:
    explicit FBridgeCaveGlow(UWorld* World);
    ~FBridgeCaveGlow();
    void Update(float Strength, const FBridgeTerrainRegions& Regions,
        FLinearColor Tint = FLinearColor::White);

private:
    class FView;
    TSharedPtr<FView, ESPMode::ThreadSafe> View;
};
