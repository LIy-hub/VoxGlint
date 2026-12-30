#pragma once

#include "CoreMinimal.h"
#include "BridgeGlassLighting.h"
#include "BridgeRasterCommon.h"
#include "BridgeWire.h"
#include "McTerrainRegionComponent.h"

class UWorld;

namespace BridgeRasterFloodfillMath
{
    inline int32 PositiveMod(int32 Value, int32 Modulus)
    {
        checkSlow(Modulus > 0);
        const int32 Remainder = Value % Modulus;
        return Remainder < 0 ? Remainder + Modulus : Remainder;
    }

    inline int32 FloorDiv16(int32 Value)
    {
        return Value >= 0 ? (Value / 16) : -int32(((int64(-Value) - 1) / 16) + 1);
    }

    inline int32 ClampVolumeSize(int32 RequestedSize)
    {
        return RequestedSize >= 96 ? 128 : 64;
    }

    inline FIntVector WorldToRing(const FIntVector& WorldBlock, int32 VolumeSize)
    {
        return FIntVector(
            PositiveMod(WorldBlock.X, VolumeSize),
            PositiveMod(WorldBlock.Y, VolumeSize),
            PositiveMod(WorldBlock.Z, VolumeSize));
    }

    inline bool SectionIntersectsWindow(const FIntVector& Section, const FIntVector& WindowMinBlocks, int32 VolumeSize)
    {
        const FIntVector MinB = Section * 16;
        const FIntVector MaxB = MinB + FIntVector(16);
        const FIntVector WinMax = WindowMinBlocks + FIntVector(VolumeSize);
        return MinB.X < WinMax.X && MaxB.X > WindowMinBlocks.X &&
               MinB.Y < WinMax.Y && MaxB.Y > WindowMinBlocks.Y &&
               MinB.Z < WinMax.Z && MaxB.Z > WindowMinBlocks.Z;
    }

    // 16-block aligned sliding window with 16-block single-axis hysteresis.
    // Returns the updated window minimum block coordinate and sets OutFullReset on initialization or teleport.
    inline FIntVector ComputeNextWindowMin(
        const FIntVector& CurrentMin,
        bool bHasWindow,
        const FIntVector& CameraBlock,
        int32 VolumeSize,
        bool& OutFullReset)
    {
        const int32 Half = VolumeSize / 2;
        if (!bHasWindow)
        {
            OutFullReset = true;
            return FIntVector(
                FloorDiv16(CameraBlock.X) * 16 - Half,
                FloorDiv16(CameraBlock.Y) * 16 - Half,
                FloorDiv16(CameraBlock.Z) * 16 - Half);
        }

        FIntVector Next = CurrentMin;
        for (int32 Axis = 0; Axis < 3; ++Axis)
        {
            const int32 Center = CurrentMin[Axis] + Half;
            const int32 Delta = CameraBlock[Axis] - Center;
            const int32 ShiftSections = Delta / 16; // Truncates toward zero: |Delta| < 16 yields 0.
            Next[Axis] += ShiftSections * 16;
        }

        const FIntVector AbsShift(
            FMath::Abs(Next.X - CurrentMin.X),
            FMath::Abs(Next.Y - CurrentMin.Y),
            FMath::Abs(Next.Z - CurrentMin.Z));
        OutFullReset = AbsShift.X >= VolumeSize || AbsShift.Y >= VolumeSize || AbsShift.Z >= VolumeSize;
        return Next;
    }

    // Converts base-2 log extinction per block (negative = exact zero transmission) and path length in blocks
    // to linear RGB transmittance in [0, 1].
    inline FVector3f ExtinctionToTransmission(const FVector3f& Extinction, float PathBlocks)
    {
        const float SafePath = FMath::Max(PathBlocks, 0.0f);
        auto Channel = [SafePath](float Ext) -> float
        {
            if (Ext < 0.0f)
            {
                return 0.0f;
            }
            if (Ext == 0.0f || SafePath == 0.0f)
            {
                return 1.0f;
            }
            const double Exponent = -double(Ext) * double(SafePath);
            if (Exponent <= -128.0)
            {
                return 0.0f;
            }
            return FMath::Clamp(float(FMath::Exp2(Exponent)), 0.0f, 1.0f);
        };
        return FVector3f(Channel(Extinction.X), Channel(Extinction.Y), Channel(Extinction.Z));
    }

    // Maps FSectionLight face bits (MC Direction order: 0=-Y,1=+Y,2=-Z,3=+Z,4=-X,5=+X)
    // to McTerrain::FSectionVoxelOpacity face bits (+X=0x01,-X=0x02,+Y=0x04,-Y=0x08,+Z=0x10,-Z=0x20).
    // Returns 0x3F (all 6 faces) for omnidirectional emitters (Sea Lantern, Glowstone, Torch).
    inline uint8 LightFaceMaskToEmissionMask(uint8 LightFlags)
    {
        constexpr uint8 LightFaceSource = 0x40u;
        constexpr uint8 LightFaceMask = 0x3Fu;
        if ((LightFlags & LightFaceSource) == 0u || (LightFlags & LightFaceMask) == 0u)
        {
            return McTerrain::FSectionVoxelOpacity::FaceMask;
        }

        static constexpr uint8 Map[6] = {
            McTerrain::FSectionVoxelOpacity::FaceNegY,
            McTerrain::FSectionVoxelOpacity::FacePosY,
            McTerrain::FSectionVoxelOpacity::FaceNegZ,
            McTerrain::FSectionVoxelOpacity::FacePosZ,
            McTerrain::FSectionVoxelOpacity::FaceNegX,
            McTerrain::FSectionVoxelOpacity::FacePosX
        };
        uint8 EmitFaces = 0u;
        const uint8 Faces = LightFlags & LightFaceMask;
        for (int32 Bit = 0; Bit < 6; ++Bit)
        {
            if ((Faces & (1u << Bit)) != 0u)
            {
                EmitFaces |= Map[Bit];
            }
        }
        return EmitFaces != 0u ? EmitFaces : McTerrain::FSectionVoxelOpacity::FaceMask;
    }

    inline uint8 LightFaceMaskToOpacityClearMask(uint8 LightFlags)
    {
        return LightFaceMaskToEmissionMask(LightFlags) | McTerrain::FSectionVoxelOpacity::SolidVoxel;
    }
}

// 1-block GPU 3D colored floodfill volume with directional face occlusion, tinted glass filtering,
// and a 16-block aligned sliding ring window.
//
// Published texture contracts (in BridgeRaster::FSharedRenderState):
// - FloodfillRDG (PF_FloatRGBA): .rgb is stored in sqrt propagation space
//   (sample linear irradiance as Floodfill.rgb * Floodfill.rgb * FloodfillGain); .a is [0..1] envelope.
// - OcclusionRDG (PF_R8_UINT): McTerrain::FSectionVoxelOpacity bit layout (bits 0..5 faces, 6 solid, 7 glass).
// - TransmissionRDG (PF_FloatRGBA): .rgb is linear transmittance [0..1], .a is glass thickness [0..1].
// - Ring indexing: RingCoord = (uint3(WorldBlock) & uint3(VolumeSize - 1)) = (LocalInWindow + RingWrap) & (VolumeSize - 1).
class FBridgeRasterFloodfill
{
public:
    explicit FBridgeRasterFloodfill(UWorld* World, TSharedRef<BridgeRaster::FSharedRenderState> InSharedState);
    ~FBridgeRasterFloodfill();

    FBridgeRasterFloodfill(const FBridgeRasterFloodfill&) = delete;
    FBridgeRasterFloodfill& operator=(const FBridgeRasterFloodfill&) = delete;

    void CommitSection(
        const FIntVector& Section,
        const McTerrain::FSectionVoxelOpacity* Opacity,
        TConstArrayView<BridgeWire::FSectionLight> Lights,
        TConstArrayView<FBridgeGlassLighting::FSectionGlassVolume> GlassVolumes);
    void UpdateSectionGlass(
        const FIntVector& Section,
        TConstArrayView<FBridgeGlassLighting::FSectionGlassVolume> GlassVolumes);
    void DropSection(const FIntVector& Section);
    void DropColumn(const FIntPoint& Column);
    void Reset();
    void UpdateFrame(const BridgeRaster::FFrameContext& Frame);

private:
    class FView;

    struct FSparseGlassCell
    {
        uint16 CellIndex = 0;
        uint16 Pad = 0;
        FVector4f Transmission = FVector4f(1.0f, 1.0f, 1.0f, 0.0f);
    };

    struct FSparseEmissionCell
    {
        uint16 CellIndex = 0;
        uint8 FaceClearMask = 0;
        uint8 Pad = 0;
        FVector4f Emission = FVector4f(0.0f, 0.0f, 0.0f, 0.0f); // .rgb in sqrt propagation space, .a = 1.0
    };

    struct FSectionSource
    {
        TArray<uint8> Occlusion; // Empty if all zeros, otherwise 4096 bytes.
        TArray<FSparseGlassCell> Glass;
        TArray<FSparseEmissionCell> Emissions;
        TArray<McTerrain::FSectionVoxelOpacity::FSurfaceCell> Surfaces;

        bool IsEmpty() const
        {
            return Occlusion.IsEmpty() && Glass.IsEmpty() && Emissions.IsEmpty() && Surfaces.IsEmpty();
        }
    };

    static bool NeedsFloodfillReset(const FSectionSource* OldSource, const FSectionSource& NewSource);
    static void BuildGlassCells(
        TConstArrayView<FBridgeGlassLighting::FSectionGlassVolume> GlassVolumes,
        TArray<FSparseGlassCell>& OutGlass);
    static FSectionSource BuildSectionSource(
        const FIntVector& Section,
        const McTerrain::FSectionVoxelOpacity* Opacity,
        TConstArrayView<BridgeWire::FSectionLight> Lights,
        TConstArrayView<FBridgeGlassLighting::FSectionGlassVolume> GlassVolumes);

    TSharedRef<BridgeRaster::FSharedRenderState> SharedState;
    TSharedPtr<FView, ESPMode::ThreadSafe> View;

    TMap<FIntVector, FSectionSource> CachedSections;
    TSet<FIntVector> DirectEmitters;
    TMap<FIntVector, bool> PendingUploads; // Section -> bResetFloodfill

    FIntVector ActiveWindowMin = FIntVector::ZeroValue;
    int32 ActiveVolumeSize = 128;
    int32 ActiveDimension = 0;
    uint32 ActiveSceneRevision = 0;
    int32 BurstFramesRemaining = 0;
    int32 BounceBurstFramesRemaining = 0;
    FVector3f LastKeyLightDirMC = FVector3f(0.0f, 1.0f, 0.0f);
    float LastKeyLightStrength = -1.0f;
    float LastColorStrength = -1.0f;
    bool bHasWindow = false;
    bool bWasActive = false;
    bool bPendingReset = false;
    bool bAtlasWasBound = false;
    bool bBounceWasEnabled = false;
};
