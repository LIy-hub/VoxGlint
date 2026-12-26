#include "BridgeViewer.h"
#include "BridgeAtlasSampling.h"
#include "BridgeNearPipeline.h"
#include "BridgeQuality.h"

#if PLATFORM_WINDOWS
#include "VoxGlintWorkScheduling.h"
#endif

#include "Async/Async.h"
#include "HAL/IConsoleManager.h"
#include "ProfilingDebugging/CsvProfiler.h"
#include "DeviceProfiles/DeviceProfile.h"
#include "DeviceProfiles/DeviceProfileManager.h"
#include "Engine/Texture2D.h"
#include "Engine/TextureLODSettings.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "RenderingThread.h"
#include "TextureResource.h"

#include <tuple>

CSV_DECLARE_CATEGORY_EXTERN(NearBridge);

namespace
{
    using namespace BridgeWire;

    constexpr double TerrainEditIdleTimeout = 0.200;
    constexpr double TerrainEditMaxWait = 2.0;
    constexpr int64 MaxOwnedTerrainBytes = 24 * 1024 * 1024;
    TAutoConsoleVariable<int32> CVarEarlyTerrainDecode(
        TEXT("r.VoxGlint.EarlyTerrainDecode"), 1,
        TEXT("Start a small isolated urgent section on the decode pool before UI processing."));

    const TCHAR* const AtlasParameters[] = {TEXT("VoxelAtlas"), TEXT("NormalAtlas"), TEXT("PbrAtlas")};
    static_assert(UE_ARRAY_COUNT(AtlasParameters) == int32(ETerrainAtlas::Count));

    struct FQuadSurface
    {
        FVector3f Corners[4];

        explicit FQuadSurface(const FVector3f* Vertices)
        {
            // Match cyclic permutations while preserving the face's winding.
            int32 First = 0;
            for (int32 I = 1; I < 4; ++I)
            {
                const FVector3f& A = Vertices[I];
                const FVector3f& B = Vertices[First];
                if (std::tie(A.X, A.Y, A.Z) < std::tie(B.X, B.Y, B.Z))
                {
                    First = I;
                }
            }
            for (int32 I = 0; I < 4; ++I)
            {
                const FVector3f& Corner = Vertices[(First + I) % 4];
                // FVector compares signed zeros equal and hashes the underlying bytes.
                Corners[I] = FVector3f(Corner.X == 0 ? 0.0 : Corner.X, Corner.Y == 0 ? 0.0 : Corner.Y,
                    Corner.Z == 0 ? 0.0 : Corner.Z);
            }
        }

        bool operator==(const FQuadSurface& Other) const
        {
            return Corners[0] == Other.Corners[0] && Corners[1] == Other.Corners[1] &&
                Corners[2] == Other.Corners[2] && Corners[3] == Other.Corners[3];
        }

        friend uint32 GetTypeHash(const FQuadSurface& Surface)
        {
            using UE::Math::GetTypeHash;
            return HashCombine(HashCombine(GetTypeHash(Surface.Corners[0]), GetTypeHash(Surface.Corners[1])),
                HashCombine(GetTypeHash(Surface.Corners[2]), GetTypeHash(Surface.Corners[3])));
        }
    };

    struct FTriangleBasis
    {
        FVector3f Normal;
        FVector3f U = FVector3f::ZeroVector;
        FVector3f V = FVector3f::ZeroVector;
    };

    FTriangleBasis TriangleBasis(const FVector3f& A, const FVector3f& B, const FVector2f& Du, const FVector2f& Dv)
    {
        // The MC-to-UE transform reflects one axis, so front normals reverse the cross product.
        FTriangleBasis Basis{FVector3f::CrossProduct(B, A)};
        const float Determinant = Du.X * Dv.Y - Dv.X * Du.Y;
        if (FMath::Abs(Determinant) > 1.e-12f)
        {
            Basis.U = (A * Dv.Y - B * Du.Y) / Determinant;
            Basis.V = (B * Du.X - A * Dv.X) / Determinant;
        }
        return Basis;
    }

    FVector3f FaceNormal(uint8 Face, const FVector3f& Geometric)
    {
        static const FVector3f Cardinal[] = {
            {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}, {0, 1, 0}, {0, -1, 0}
        };
        static_assert(UE_ARRAY_COUNT(Cardinal) == GeometricNormal);
        return Face < GeometricNormal ? Cardinal[Face] :
            Geometric.GetSafeNormal(UE_SMALL_NUMBER, FVector3f::UpVector);
    }

    bool IsUnitTerrainTop(const FVector3f (&Positions)[4], const FVector3f& Normal)
    {
        if (Normal.Z < 0.99999f)
        {
            return false;
        }
        constexpr float ToleranceCm = 0.02f;
        constexpr float Span = float(BlockSize);
        const FVector3f& Corner = Positions[0];
        const FVector3f U = Positions[1] - Corner;
        const FVector3f V = Positions[3] - Corner;
        const bool bEdgesSpanOneBlock =
            (FMath::IsNearlyEqual(FMath::Abs(U.X), Span, ToleranceCm) && FMath::IsNearlyZero(U.Y, ToleranceCm) &&
             FMath::IsNearlyEqual(FMath::Abs(V.Y), Span, ToleranceCm) && FMath::IsNearlyZero(V.X, ToleranceCm)) ||
            (FMath::IsNearlyEqual(FMath::Abs(U.Y), Span, ToleranceCm) && FMath::IsNearlyZero(U.X, ToleranceCm) &&
             FMath::IsNearlyEqual(FMath::Abs(V.X), Span, ToleranceCm) && FMath::IsNearlyZero(V.Y, ToleranceCm));
        return bEdgesSpanOneBlock && FMath::IsNearlyZero(U.Z, ToleranceCm) && FMath::IsNearlyZero(V.Z, ToleranceCm) &&
            Positions[2].Equals(Corner + U + V, ToleranceCm) &&
            FMath::IsNearlyEqual(Corner.X, FMath::GridSnap(Corner.X, Span), ToleranceCm) &&
            FMath::IsNearlyEqual(Corner.Y, FMath::GridSnap(Corner.Y, Span), ToleranceCm);
    }

    bool IsWallHuggingQuad(uint8 Face, const FVector3f* Positions)
    {
        if (Face < 2 || Face >= GeometricNormal)
        {
            return false;
        }
        const float Coordinate = Face <= 3 ? Positions[0].X : Positions[0].Y;
        const float Span = float(BlockSize);
        const float Remainder = FMath::Fmod(Coordinate, Span);
        const float Local = Remainder < 0.0f ? Remainder + Span : Remainder;
        return Local < 12.0f || Local > Span - 12.0f;
    }

    FVector3f AdjustVegetationNormal(const FVector3f& Normal, uint8 Face, const FVector3f* Positions)
    {
        // Keep flat horizontal foliage (lily pads, petals, undersides) on their exact authored normal.
        if (Face <= 1 || FMath::Abs(Normal.Z) > 0.7f)
        {
            return Normal;
        }
        if (IsWallHuggingQuad(Face, Positions))
        {
            return (Normal * 0.85f + FVector3f::UpVector * 0.52f).GetSafeNormal();
        }
        // Keep the crossed cards mostly upward while giving each plane a distinct shading normal.
        return (Normal * 0.42f + FVector3f::UpVector * 0.91f).GetSafeNormal();
    }

    McTerrain::FTangents PackTangents(const FVector3f& Normal, const FVector3f& U, const FVector3f& V)
    {
        FVector3f Tangent = (U - Normal * FVector3f::DotProduct(Normal, U)).GetSafeNormal();
        if (Tangent.IsNearlyZero())
        {
            const FVector3f Axis = FMath::Abs(Normal.Z) < 0.9f ? FVector3f::UpVector : FVector3f::RightVector;
            Tangent = FVector3f::CrossProduct(Axis, Normal).GetSafeNormal();
        }
        const float Sign = FVector3f::DotProduct(FVector3f::CrossProduct(Normal, Tangent), V) < 0 ? -1.0f : 1.0f;
        return {FPackedNormal(Tangent), FPackedNormal(FVector4f(Normal.X, Normal.Y, Normal.Z, Sign))};
    }

    uint32 PackBytes(const uint8* Data)
    {
        return uint32(Data[0]) | uint32(Data[1]) << 8 | uint32(Data[2]) << 16 | uint32(Data[3]) << 24;
    }

    struct FWireShoreSegment
    {
        FIntVector A;
        FIntVector B;
    };

    FIntVector ReadFixedPosition(BridgeWire::FReader& Reader)
    {
        const int32 X = int16(Reader.U16());
        const int32 Y = int16(Reader.U16());
        const int32 Z = int16(Reader.U16());
        return FIntVector(Z, -X, Y);
    }

    void PackShorePoint(uint32* Words, FIntVector Point)
    {
        Words[0] = uint32(uint16(Point.X)) | uint32(uint16(Point.Y)) << 16;
        Words[1] = uint32(Point.Z) & ((1u << 18) - 1);
    }

    McTerrain::FSectionData DecodeSection(const FIntVector& Section, int32 MinSectionY, int32 RegionWidth,
        const uint8* Payload, int32 PayloadBytes, const TAtomic<bool>* Cancelled)
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftTerrainDecode);
        McTerrain::FSectionData Result;
        BridgeWire::FReader Reader{Payload};
        int32 Counts[TerrainLayers];
        for (int32& Count : Counts)
        {
            Count = Reader.U32();
        }

        int32 Quads = 0;
        for (const int32 Count : Counts) Quads += Count / 4;
        FReader Metadata{Reader.Data + Quads * SectionQuadBytes};
        const uint32 WaterQuads = Metadata.U32();
        const uint32 ShoreCount = Metadata.U32();
        const uint8* WaterRecord = Metadata.Data;
        Metadata.Data += WaterQuads * WaterFaceBytes;
        TMap<int32, TArray<FWireShoreSegment, TInlineAllocator<MaxShoreSegmentsPerQuad>>> Shores[TerrainLayers];
        for (uint32 I = 0; I < ShoreCount; ++I)
        {
            const int32 Layer = Metadata.Byte();
            const uint32 Quad = Metadata.U32();
            if (Layer >= TerrainLayers || Layer == McTerrain::Water || Quad >= uint32(Counts[Layer] / 4))
            {
                return Result;
            }
            const FIntVector A = ReadFixedPosition(Metadata);
            const FIntVector B = ReadFixedPosition(Metadata);
            // Source section plus a one-cell halo, so that packed region XY always fits int16.
            if (A.GetAbsMax() > 18 * 64 || B.GetAbsMax() > 18 * 64 || A == B)
            {
                return Result;
            }
            auto& Segments = Shores[Layer].FindOrAdd(Quad);
            if (Segments.Num() >= MaxShoreSegmentsPerQuad)
            {
                return Result;
            }
            Segments.Add({A, B});
        }

        const int32 Remaining = PayloadBytes - int32(Metadata.Data - Payload);
        if (Remaining != 0)
        {
            if (Remaining < 0 || !BridgeVoxel::Validate(MakeArrayView(Metadata.Data, Remaining))) return Result;
            Result.VoxelVolume.Append(Metadata.Data, Remaining);
        }

        const int32 Mask = RegionWidth - 1;
        const FVector3f Offset(ToUnreal((Section.X & Mask) * 16, (Section.Y - MinSectionY) * 16,
            (Section.Z & Mask) * 16) * BlockSize);
        const FIntVector FixedOffset((Section.Z & Mask) * 1024, -(Section.X & Mask) * 1024,
            (Section.Y - MinSectionY) * 1024);
        TSet<FQuadSurface> SolidFaces;
        uint8 SolidBoundaryMask[4096];
        int16 SurfaceSlot[4096];
        uint8 SurfacePriority[4096];
        bool bSolidBoundaryInit = false;
        bool bSurfaceAlbedoInit = false;
        const bool bCheckOverlays = Counts[McTerrain::Cutout] > 0 || Counts[McTerrain::CutoutNoShadow] > 0;
        if (bCheckOverlays)
        {
            SolidFaces.Reserve(Counts[McTerrain::Solid] / 4);
        }
        uint64 SolidBits[64]{};
        uint64 LavaBits[64]{};
        struct FSolidSample { FVector2f UV; FColor Tint; };
        TArray<FSolidSample> SolidSamples;
        for (int32 Layer = 0; Layer < TerrainLayers; ++Layer)
        {
            if (Cancelled && Cancelled->Load()) return Result;
            auto& LayerData = Result.Layers[Layer];
            // Coincident overlays from Cutout may already be here when we reach CutoutNoShadow.
            const int32 Capacity = Counts[Layer] + LayerData.Positions.Num();
            LayerData.Positions.Reserve(Capacity);
            LayerData.UVs.Reserve(Capacity);
            LayerData.Tangents.Reserve(Capacity);
            LayerData.Colors.Reserve(Capacity);
            for (int32 Start = 0; Start < Counts[Layer]; Start += 4)
            {
                if ((Start & 1023) == 0 && Cancelled && Cancelled->Load()) return Result;
                const uint8 RawFace = Reader.Byte();
                const uint8 EmissionMode = (RawFace & FaceEmissionMask) >> 3;
                const bool bHasEmissionLevel = (RawFace & 0x40) != 0;
                if (EmissionMode > 5)
                {
                    return Result;
                }
                const uint8 Face = RawFace & FaceIndexMask;
                const bool bSpecialFace = (RawFace & FaceVegetationFlag) != 0;
                const bool bLava = bSpecialFace && Layer == McTerrain::Solid;
                const bool bFixtureFace = bSpecialFace && Layer == McTerrain::Cutout;
                const bool bInnerFoliageFace = bSpecialFace && Layer == McTerrain::Foliage;
                if (Face > GeometricNormal ||
                    (bSpecialFace && !bLava && !bFixtureFace && !bInnerFoliageFace && Layer != McTerrain::CutoutNoShadow))
                {
                    return Result;
                }
                FVector3f Positions[4];
                FVector2f UVs[4];
                FColor Colors[4];
                uint8 Light[4];
                for (int32 V = 0; V < 4; ++V)
                {
                    const float X = Reader.Float();
                    const float Y = Reader.Float();
                    const float Z = Reader.Float();
                    const float U = Reader.Float();
                    const float T = Reader.Float();
                    if (!(FMath::Abs(X) <= 1024 && FMath::Abs(Y) <= 1024 && FMath::Abs(Z) <= 1024 &&
                        FMath::IsFinite(U) && FMath::IsFinite(T)))
                    {
                        return Result;
                    }
                    const uint8 R = Reader.Byte();
                    const uint8 G = Reader.Byte();
                    const uint8 B = Reader.Byte();
                    const uint8 A = Reader.Byte();
                    Positions[V] = FVector3f(Z, -X, Y) * float(BlockSize);
                    UVs[V] = FVector2f(U, T);
                    // Match CreateMeshSection_LinearColor's previous color conversion.
                    // Negotiated lava motion is UNorm data, not sRGB. Older clients send opaque tint.
                    Colors[V] = bLava ? (A == 255 ? FColor(128, 128, 0, 0) : FColor(R, G, B, A))
                                      : FLinearColor(FColor(R, G, B, A)).ToFColor(false);
                    Light[V] = Reader.Byte();
                }

                const FVector3f Diagonal = Positions[2] - Positions[0];
                const FVector2f UVCenter = (UVs[0] + UVs[1] + UVs[2] + UVs[3]) * 0.25f;
                const FVector2f UVDiagonal = UVs[2] - UVs[0];
                const auto First = TriangleBasis(Positions[1] - Positions[0], Diagonal, UVs[1] - UVs[0], UVDiagonal);
                const auto Second = TriangleBasis(Diagonal, Positions[3] - Positions[0], UVDiagonal, UVs[3] - UVs[0]);
                const FVector3f Geometric = FaceNormal(Face, First.Normal + Second.Normal);

                int32 Bucket = Layer;
                FVector3f PositionOffset = Offset;
                if (bLava)
                {
                    Bucket = McTerrain::Lava;
                }
                else if (bFixtureFace)
                {
                    Bucket = McTerrain::SmallEmitter;
                }
                else if (bInnerFoliageFace)
                {
                    Bucket = McTerrain::FoliageInner;
                }
                else if (Layer == McTerrain::Solid && bCheckOverlays)
                {
                    SolidFaces.Emplace(Positions);
                }
                else if ((Layer == McTerrain::Cutout || Layer == McTerrain::CutoutNoShadow) &&
                    SolidFaces.Contains(FQuadSurface(Positions)))
                {
                    Bucket = McTerrain::CutoutNoShadow;
                    ++Result.SeparatedOverlays;
                    PositionOffset += Geometric * 0.1f;
                }
                if (Bucket == McTerrain::Lava || Bucket == McTerrain::Solid || Bucket == McTerrain::Cutout || Bucket == McTerrain::SmallEmitter)
                {
                    const bool bOpenSky = (FMath::Max(FMath::Max(Light[0], Light[1]), FMath::Max(Light[2], Light[3])) >> 4) >= 14;
                    const bool bBarrier = Bucket != McTerrain::SmallEmitter && Geometric.Z < 0.98f;
                    if (bOpenSky || bBarrier) Result.Lighting.Include(Positions, bBarrier, bOpenSky);
                    if (Bucket == McTerrain::Solid || Bucket == McTerrain::Cutout)
                    {
                        if (!Result.VoxelOpacity)
                        {
                            Result.VoxelOpacity = MakeShared<McTerrain::FSectionVoxelOpacity, ESPMode::ThreadSafe>();
                        }
                        if (!bSolidBoundaryInit)
                        {
                            FMemory::Memzero(SolidBoundaryMask, sizeof(SolidBoundaryMask));
                            bSolidBoundaryInit = true;
                        }
                        McTerrain::FSectionVoxelOpacity::IncludeQuad(
                            *Result.VoxelOpacity,
                            SolidBoundaryMask,
                            Positions,
                            Geometric,
                            Bucket == McTerrain::Solid,
                            EmissionMode > 0);
                    }
                }
                else if (bSpecialFace && !bInnerFoliageFace)
                {
                    Bucket = McTerrain::Vegetation;
                }
                if (Bucket == McTerrain::Solid || Bucket == McTerrain::Cutout || Bucket == McTerrain::Foliage)
                {
                    if (!Result.VoxelOpacity)
                    {
                        Result.VoxelOpacity = MakeShared<McTerrain::FSectionVoxelOpacity, ESPMode::ThreadSafe>();
                    }
                    if (!bSurfaceAlbedoInit)
                    {
                        FMemory::Memset(SurfaceSlot, 0xFF, sizeof(SurfaceSlot));
                        FMemory::Memzero(SurfacePriority, sizeof(SurfacePriority));
                        bSurfaceAlbedoInit = true;
                    }
                    McTerrain::FSectionVoxelOpacity::IncludeSurfaceQuad(
                        *Result.VoxelOpacity,
                        SurfaceSlot,
                        SurfacePriority,
                        Positions,
                        UVs,
                        Colors,
                        Light,
                        Geometric,
                        Bucket == McTerrain::Foliage,
                        EmissionMode > 0);
                }
                const bool bVegetation = Bucket == McTerrain::Vegetation;
                const FVector3f Normal = bVegetation ? AdjustVegetationNormal(Geometric, Face, Positions) : Geometric;
                const auto SharedTangents = PackTangents(Normal, First.U + Second.U, First.V + Second.V);
                auto& Data = Result.Layers[Bucket];
                bool bCanDisplace = false;
                if (Layer == McTerrain::Water)
                {
                    const uint8 Mode = WaterRecord[0];
                    if ((Mode & 0xc0) || ((Mode >> 2) & 3) == 3 || (WaterRecord[6] & ~3) || (WaterRecord[7] & ~15) ||
                        WaterRecord[8] > 64 || WaterRecord[9] > 64 || WaterRecord[10] > 64 || WaterRecord[11] > 64 ||
                        WaterRecord[2] == 128 || WaterRecord[3] == 128)
                    {
                        return Result;
                    }
                    auto& Record = Data.WetFaces.AddDefaulted_GetRef();
                    Record.Quad = Data.Positions.Num() / 4;
                    Record.Data.Words[0] = PackBytes(WaterRecord);
                    Record.Data.Words[1] = PackBytes(WaterRecord + 4);
                    Record.Data.Words[2] = PackBytes(WaterRecord + 8);
                    Record.Data.Words[3] = PackBytes(WaterRecord + 12);
                    const uint8 Role = Mode & 3;
                    const uint8 Flow = (Mode >> 2) & 3;
                    // The upper and reverse-wound underside share the same displacement.
                    // The material further locks every vertex near a non-flat or obstructed column.
                    bCanDisplace = (Mode & 15) == 0 && FMath::Abs(Normal.Z) > 0.99999f &&
                        FMath::IsNearlyEqual(Positions[0].Z, Positions[1].Z, 0.01f) &&
                        FMath::IsNearlyEqual(Positions[0].Z, Positions[2].Z, 0.01f) &&
                        FMath::IsNearlyEqual(Positions[0].Z, Positions[3].Z, 0.01f);
                    const bool bImpact = Role == 0 && Normal.Z > 0.0f && WaterRecord[13] >= 180;
                    const bool bToe = Flow == 2 && Role == 1 && WaterRecord[15] == 0 && WaterRecord[12] >= 2;
                    if (bImpact || bToe)
                    {
                        FVector3f Center = (Positions[0] + Positions[1] + Positions[2] + Positions[3]) * 0.25f;
                        if (bToe)
                        {
                            Center -= Normal * 12.0f;
                            Center.Z = FMath::Min(FMath::Min(Positions[0].Z, Positions[1].Z),
                                FMath::Min(Positions[2].Z, Positions[3].Z));
                        }
                        Result.Waterfalls.Add({
                            FVector(Section.X * 16 - double(Center.Y) / BlockSize, Section.Y * 16 + double(Center.Z) / BlockSize,
                                Section.Z * 16 + double(Center.X) / BlockSize),
                            float(WaterRecord[12]), bImpact});
                    }
                    WaterRecord += WaterFaceBytes;
                    for (FColor& Color : Colors)
                    {
                        Color.A = Mode | (bCanDisplace ? 64 : 0);
                    }
                }
                else if (const auto* Segments = Shores[Layer].Find(Start / 4))
                {
                    auto& Record = Data.WetFaces.AddDefaulted_GetRef();
                    Record.Quad = Data.Positions.Num() / 4;
                    for (int32 I = 0; I < Segments->Num(); ++I)
                    {
                        const auto& Segment = (*Segments)[I];
                        PackShorePoint(Record.Data.Words + I * 4, Segment.A + FixedOffset);
                        PackShorePoint(Record.Data.Words + I * 4 + 2, Segment.B + FixedOffset);
                    }
                }
                if (Bucket == McTerrain::Solid || Bucket == McTerrain::Lava)
                {
                    const FVector3f QCenter = (Positions[0] + Positions[1] + Positions[2] + Positions[3]) * 0.25f;
                    const FVector3f Inside = QCenter - Geometric * 10.0f;
                    const int32 MX = FMath::Clamp(FMath::FloorToInt(-Inside.Y / float(BlockSize)), 0, 15);
                    const int32 MY = FMath::Clamp(FMath::FloorToInt(Inside.Z / float(BlockSize)), 0, 15);
                    const int32 MZ = FMath::Clamp(FMath::FloorToInt(Inside.X / float(BlockSize)), 0, 15);
                    const uint32 CellIdx = (uint32(MY) << 8) | (uint32(MZ) << 4) | uint32(MX);
                    const uint64 Bit = 1ull << (CellIdx & 63);
                    if (Bucket == McTerrain::Lava)
                    {
                        LavaBits[CellIdx >> 6] |= Bit;
                    }
                    else if ((SolidBits[CellIdx >> 6] & Bit) == 0)
                    {
                        SolidBits[CellIdx >> 6] |= Bit;
                        if (SolidSamples.IsEmpty()) SolidSamples.SetNumZeroed(4096);
                        SolidSamples[CellIdx] = { (UVs[0] + UVs[2]) * 0.5f, Colors[0] };
                    }
                }
                if (Bucket == McTerrain::Solid)
                {
                    // The opaque terrain material can safely clamp bottom parallax within a complete block top.
                    const uint8 PuddleTop = IsUnitTerrainTop(Positions, Geometric) ? 255 : 0;
                    for (FColor& Color : Colors)
                    {
                        Color.A = PuddleTop;
                    }
                }
                const float PlantRootZ = bVegetation ? FMath::Min(FMath::Min(Positions[0].Z, Positions[1].Z),
                    FMath::Min(Positions[2].Z, Positions[3].Z)) : 0.0f;
                for (int32 V = 0; V < 4; ++V)
                {
                    const FVector3f Position = Positions[V] + PositionOffset;
                    Data.Positions.Add(Position);
                    // The vertex shader removes these seven bits before interpolating block light.
                    // Store the bend weight without expanding the terrain vertex format.
                    const int32 Bend = bVegetation
                        ? FMath::RoundToInt(127.0f * FMath::Clamp((Positions[V].Z - PlantRootZ) * 0.01f, 0.0f, 1.0f)) : 0;
                    Data.UVs.Add({BridgeAtlasSampling::EncodeAtlasUV(UVs[V].X, UVCenter.X), BridgeAtlasSampling::EncodeAtlasUV(UVs[V].Y, UVCenter.Y),
                        uint16((EmissionMode + (bHasEmissionLevel ? 8 : 0)) * 4096 + (Light[V] & 15) * 128 + Bend),
                        uint16((Light[V] >> 4) * 4369)});
                    if (V == 1 || V == 3)
                    {
                        const auto& Basis = V == 1 ? First : Second;
                        const FVector3f CornerNormal = FaceNormal(Face, Basis.Normal);
                        Data.Tangents.Add(PackTangents(
                            bVegetation ? AdjustVegetationNormal(CornerNormal, Face, Positions) : CornerNormal,
                            Basis.U, Basis.V));
                    }
                    else
                    {
                        Data.Tangents.Add(SharedTangents);
                    }
                    Data.Colors.Add(Colors[V]);
                    Result.Bounds += FVector(Position);
                    if (bCanDisplace)
                    {
                        Result.Bounds += FVector(Position) + FVector(0.0, 0.0, 8.0);
                        Result.Bounds += FVector(Position) - FVector(0.0, 0.0, 8.0);
                    }
                }
            }
        }
        if (!Result.Layers[McTerrain::Foliage].Positions.IsEmpty() || !Result.Layers[McTerrain::FoliageInner].Positions.IsEmpty() ||
            !Result.Layers[McTerrain::Vegetation].Positions.IsEmpty())
        {
            Result.Bounds = Result.Bounds.ExpandBy(7.0);
        }
        // Greedy-merge exposed non-lava solid voxels into compact boxes for Software Lumen Global SDF & Surface Cache.
        bool bAnySolidVoxel = false;
        for (int32 I = 0; I < 64; ++I)
        {
            SolidBits[I] &= ~LavaBits[I];
            bAnySolidVoxel |= SolidBits[I] != 0;
        }
        if (bAnySolidVoxel && !SolidSamples.IsEmpty())
        {
            const auto HasCell = [&](int32 X, int32 Y, int32 Z)
            {
                const uint32 Idx = (uint32(Y) << 8) | (uint32(Z) << 4) | uint32(X);
                return (SolidBits[Idx >> 6] & (1ull << (Idx & 63))) != 0;
            };
            const auto ClearCell = [&](int32 X, int32 Y, int32 Z)
            {
                const uint32 Idx = (uint32(Y) << 8) | (uint32(Z) << 4) | uint32(X);
                SolidBits[Idx >> 6] &= ~(1ull << (Idx & 63));
            };
            TArray<McTerrain::FLumenProxyBox> Merged;
            // Visit live bits in the original Y/Z/X order, skipping empty runs.
            // Greedy merging clears the shared mask, including bits in later words.
            for (uint32 Word = 0; Word < UE_ARRAY_COUNT(SolidBits); ++Word)
            while (const uint64 Occupied = SolidBits[Word])
            {
                const uint32 Cell = (Word << 6) | uint32(FMath::CountTrailingZeros64(Occupied));
                const int32 X = Cell & 15, Z = (Cell >> 4) & 15, Y = Cell >> 8;
                int32 MaxX = X + 1;
                while (MaxX < 16 && HasCell(MaxX, Y, Z)) ++MaxX;
                int32 MaxZ = Z + 1;
                while (MaxZ < 16)
                {
                    bool bRow = true;
                    for (int32 XX = X; XX < MaxX; ++XX) { if (!HasCell(XX, Y, MaxZ)) { bRow = false; break; } }
                    if (!bRow) break;
                    ++MaxZ;
                }
                int32 MaxY = Y + 1;
                while (MaxY < 16)
                {
                    bool bSlice = true;
                    for (int32 ZZ = Z; ZZ < MaxZ && bSlice; ++ZZ)
                    for (int32 XX = X; XX < MaxX; ++XX)
                    {
                        if (!HasCell(XX, MaxY, ZZ)) { bSlice = false; break; }
                    }
                    if (!bSlice) break;
                    ++MaxY;
                }
                const FSolidSample& Rep = SolidSamples[Cell];
                Merged.Add({uint8(X), uint8(Y), uint8(Z), uint8(MaxX), uint8(MaxY), uint8(MaxZ), Rep.UV, Rep.Tint});
                for (int32 YY = Y; YY < MaxY; ++YY)
                for (int32 ZZ = Z; ZZ < MaxZ; ++ZZ)
                for (int32 XX = X; XX < MaxX; ++XX) ClearCell(XX, YY, ZZ);
            }
            if (Merged.Num() > 24)
            {
                Merged.Sort([](const McTerrain::FLumenProxyBox& A, const McTerrain::FLumenProxyBox& B)
                {
                    const int32 VolA = (A.MaxX - A.MinX) * (A.MaxY - A.MinY) * (A.MaxZ - A.MinZ);
                    const int32 VolB = (B.MaxX - B.MinX) * (B.MaxY - B.MinY) * (B.MaxZ - B.MinZ);
                    return VolA > VolB;
                });
                Merged.SetNum(24);
            }
            Result.LumenBoxes = MoveTemp(Merged);
        }
        for (auto& Layer : Result.Layers) Layer.ComputeVertexKey();
        Result.bValid = true;
        return Result;
    }
}

bool ABridgeViewer::ApplyAtlasRows(BridgeWire::ETerrainAtlas Kind, BridgeWire::FReader Reader, int32 Size)
{
    using namespace BridgeWire;
    const int32 Index = int32(Kind);
    FBridgeTerrainAtlasUpload& Atlas = TerrainAtlases[Index];
    const FBridgeTerrainAtlasUpload& Albedo = TerrainAtlases[0];
    const bool bAlbedo = Kind == ETerrainAtlas::Albedo;
    if (bAtlasStaging && bAlbedo && Size >= AtlasRowsHeaderBytes &&
        Reader.Data[0] == 0 && Reader.Data[1] == 0 && Reader.Data[8] == 0 && Reader.Data[9] == 0)
    {
        for (FBridgeTerrainAtlasUpload& Staged : TerrainAtlases)
        {
            Staged = {};
        }
        bAtlasStaging = false;
    }
    if (Height == 0 || Size < AtlasRowsHeaderBytes || Atlas.IsComplete() ||
        (Index > 0 && !TerrainAtlases[Index - 1].IsComplete()))
    {
        return false;
    }
    const int32 Mip = Reader.U16();
    const int32 MipCount = Reader.U16();
    const int32 Width = Reader.U16();
    const int32 HeightPx = Reader.U16();
    const int32 FirstRow = Reader.U16();
    const int32 Rows = Reader.U16();
    const int64 PixelBytes = int64(Rows) * Width * 4;
    if (Width <= 0 || HeightPx <= 0 || Width > MaxAtlasEdge || HeightPx > MaxAtlasEdge ||
        MipCount < 1 || MipCount > MaxAtlasMips || Mip >= MipCount || Mip != Atlas.NextMip ||
        Rows <= 0 || FirstRow != Atlas.NextRow || FirstRow + Rows > HeightPx ||
        PixelBytes > AtlasPacketBytes || Size != AtlasRowsHeaderBytes + PixelBytes)
    {
        return false;
    }
    if (bAlbedo && Mip == 0 && FirstRow == 0)
    {
        if (bAtlasUseDisk)
        {
            return false;
        }
        if (AtlasReadCancelled)
        {
            *AtlasReadCancelled = true;
        }
        PendingAtlasOffer.Reset();
        PreparedAtlasFile.Reset();
        ReleaseReusableTerrainAtlases();
        SetAtlasReply(EAtlasCacheStatus::Rejected);
    }
    if (!Atlas.Texture)
    {
        if ((FMath::Min(Width, HeightPx) >> (MipCount - 1)) == 0 ||
            (!bAlbedo && (MipCount != Albedo.MipCount || Width != Albedo.Texture->GetSizeX() ||
                HeightPx != Albedo.Texture->GetSizeY())))
        {
            return false;
        }
        StartTerrainTexture(Atlas, Width, HeightPx, MipCount, bAlbedo);
    }

    FTexturePlatformData& Data = *Atlas.Texture->GetPlatformData();
    if (MipCount != Atlas.MipCount || Width != (Data.SizeX >> Mip) || HeightPx != (Data.SizeY >> Mip))
    {
        return false;
    }
    if (FirstRow == 0)
    {
        Data.Mips.Add(new FTexture2DMipMap(Width, HeightPx, 1));
    }
    FByteBulkData& Pixels = Data.Mips[Mip].BulkData;
    void* Destination = Pixels.Lock(LOCK_READ_WRITE);
    const int64 Pitch = int64(Width) * 4;
    if (FirstRow == 0)
    {
        Destination = Pixels.Realloc(Pitch * HeightPx);
    }
    FMemory::Memcpy(static_cast<uint8*>(Destination) + int64(FirstRow) * Pitch, Reader.Data, PixelBytes);
    Pixels.Unlock();
    Atlas.NextRow += Rows;
    if (Atlas.NextRow < HeightPx)
    {
        return true;
    }
    Atlas.NextRow = 0;
    if (++Atlas.NextMip < Atlas.MipCount)
    {
        return true;
    }

    UE_LOG(LogTemp, Display, TEXT("Received Minecraft %s %dx%d, mips=%d scene=%u."),
        AtlasParameters[Index], Data.SizeX, Data.SizeY, Atlas.MipCount, SceneSerial);
    if (Kind == ETerrainAtlas::Pbr)
    {
        return FinishTerrainAtlases();
    }
    return true;
}

void ABridgeViewer::StartTerrainTexture(FBridgeTerrainAtlasUpload& Atlas, int32 Width, int32 HeightPx,
    int32 MipCount, bool bAlbedo)
{
    Atlas.Texture = NewObject<UTexture2D>(GetTransientPackage(), NAME_None, RF_Transient);
    auto* Data = new FTexturePlatformData();
    Data->SizeX = Width;
    Data->SizeY = HeightPx;
    Data->PixelFormat = PF_B8G8R8A8;
    Data->SetNumSlices(1);
    Atlas.Texture->SetPlatformData(Data);
    Atlas.Texture->bNotOfflineProcessed = true;
    Atlas.Texture->NeverStream = true;
    Atlas.Texture->SRGB = bAlbedo;
    Atlas.Texture->AddressX = TA_Clamp;
    Atlas.Texture->AddressY = TA_Clamp;
    Atlas.MipCount = MipCount;
}

bool ABridgeViewer::FinishTerrainAtlases()
{
    for (const FBridgeTerrainAtlasUpload& Upload : TerrainAtlases)
    {
        if (!Upload.IsComplete())
        {
            UE_LOG(LogTemp, Error, TEXT("Incomplete Minecraft terrain atlas set, scene=%u."), SceneSerial);
            return false;
        }
    }
    if (!AtlasOfferIdentity.IsEmpty())
    {
        ReusableAtlasIdentity = AtlasOfferIdentity;
        for (int32 Index = 0; Index < UE_ARRAY_COUNT(TerrainAtlases); ++Index)
        {
            ReusableTerrainAtlases[Index] = TerrainAtlases[Index];
        }
    }
    return BuildTerrainMaterials();
}

bool ABridgeViewer::BuildAtlasBoundsTexture()
{
    AtlasBoundsTexture = nullptr;
    if (AtlasSpriteBounds.IsEmpty())
    {
        // Protocol v30 recordings/peers that did not negotiate the bounds extension.
        return true;
    }
    const FBridgeTerrainAtlasUpload& Albedo = TerrainAtlases[0];
    const FIntPoint Size(Albedo.Texture->GetSizeX(), Albedo.Texture->GetSizeY());
    if (AtlasBoundsSize != Size || AtlasBoundsMips != Albedo.MipCount)
    {
        UE_LOG(LogTemp, Error, TEXT("Sprite layout does not match terrain atlas for scene %u."), SceneSerial);
        return false;
    }

    using namespace BridgeAtlasSampling;
    TArray<FSpriteBox> Cells;
    bool bCoarsened = false;
    const FIntPoint Grid = BuildLookup(Size, AtlasSpriteBounds, Cells, bCoarsened);
    const int32 Columns = Grid.X, Rows = Grid.Y;
    UE_CLOG(bCoarsened, LogTemp, Warning,
        TEXT("Fine sprite boundaries on %dx%d atlas: use point samples in mixed %dx%d lookup cells."),
        Size.X, Size.Y, Columns, Rows);
    AtlasBoundsTexture = UTexture2D::CreateTransient(Columns, Rows, PF_A16B16G16R16, NAME_None,
        TConstArrayView64<uint8>(reinterpret_cast<const uint8*>(Cells.GetData()), Cells.Num() * sizeof(FSpriteBox)));
    if (!AtlasBoundsTexture)
    {
        UE_LOG(LogTemp, Error, TEXT("Failed to create terrain sprite lookup for scene %u."), SceneSerial);
        return false;
    }
    AtlasBoundsTexture->SRGB = false;
    AtlasBoundsTexture->NeverStream = true;
    AtlasBoundsTexture->Filter = TF_Nearest;
    AtlasBoundsTexture->AddressX = AtlasBoundsTexture->AddressY = TA_Clamp;
    AtlasBoundsTexture->UpdateResource();
    UE_LOG(LogTemp, Display, TEXT("Terrain sprite isolation: %d sprites, %dx%d lookup, scene=%u."),
        AtlasSpriteBounds.Num(), Columns, Rows, SceneSerial);
    return true;
}

bool ABridgeViewer::BuildTerrainMaterials()
{
    if (!BuildAtlasBoundsTexture()) return false;
    using namespace BridgeWire;
    TArray<TObjectPtr<UMaterialInstanceDynamic>> Instances;
    Instances.Reserve(McTerrain::LayerCount);
    for (UMaterialInterface* Base : TerrainMaterialBases)
    {
        Instances.Add(IsValid(Base) ? UMaterialInstanceDynamic::Create(Base, this) : nullptr);
    }
    if (Instances.Num() != McTerrain::LayerCount || Instances.Contains(nullptr))
    {
        UE_LOG(LogTemp, Error, TEXT("Failed to create a complete terrain material set, scene=%u."), SceneSerial);
        return false;
    }
    TerrainMaterials = MoveTemp(Instances);
    TerrainWeatherBinding.PublishMaterials();
    if (WaterSim)
    {
        WaterSim->Bind(*TerrainMaterials[McTerrain::Water]);
    }
    if (LightingLod) LightingLod->BindTerrainMaterials(*this);
    UpdateTerrainFiltering();
    UpdateTerrainLightingParameters();
    UpdateTerrainFabWeatherTextures();
    const FBridgeTerrainAtlasUpload& Atlas = TerrainAtlases[0];
    UE_LOG(LogTemp, Display, TEXT("Received Minecraft block atlases %dx%d, mips=%d scene=%u."),
        Atlas.Texture->GetSizeX(), Atlas.Texture->GetSizeY(), Atlas.MipCount, SceneSerial);
    return true;
}

void ABridgeViewer::UpdateTerrainFiltering()
{
    using namespace BridgeWire;
    if (TerrainMaterials.IsEmpty())
    {
        return;
    }

    const bool bUseAF = !bTerrainNoAF && !bTerrainMip0 && TerrainFiltering == ETerrainFiltering::Anisotropic &&
        RequestedAnisotropy >= 2;
    const bool bUseRgss = !bTerrainMip0 && TerrainFiltering == ETerrainFiltering::Rgss;
    const int32 Anisotropy = bUseAF ? 1 << FMath::FloorLog2(uint32(RequestedAnisotropy)) : 1;
    const TextureGroup Group = Anisotropy == 8 ? TEXTUREGROUP_Project03 : Anisotropy == 4 ? TEXTUREGROUP_Project02 :
        Anisotropy == 2 ? TEXTUREGROUP_Project01 : TEXTUREGROUP_Pixels2D;
    const auto& GroupSettings = UDeviceProfileManager::Get().GetActiveProfile()->GetTextureLODSettings()->GetTextureLODGroup(Group);
    const bool bSamplerConfigured = bUseAF && GroupSettings.MaxAniso == Anisotropy &&
        GroupSettings.Filter == ETextureSamplerFilter::AnisotropicLinear;
    int32 TextureUploads = 0;
    for (int32 Index = 0; Index < UE_ARRAY_COUNT(TerrainAtlases); ++Index)
    {
        UTexture2D* Texture = TerrainAtlases[Index].Texture;
        const bool bHasResource = Texture->GetResource() != nullptr;
        const bool bUpdateResource = !bHasResource || Texture->LODGroup != Group;
        if (bUpdateResource)
        {
            Texture->Filter = bSamplerConfigured ? TF_Default : TF_Trilinear;
            Texture->LODGroup = Group;
            Texture->UpdateResource();
            ++TextureUploads;
        }
        const FName Parameter(AtlasParameters[Index]);
        const auto BindTexture = [Parameter, Texture, bRebind = bUpdateResource && bHasResource](UMaterialInstanceDynamic* Material)
        {
            if (bRebind)
            {
                Material->SetTextureParameterValue(Parameter, nullptr);
            }
            Material->SetTextureParameterValue(Parameter, Texture);
        };
        for (UMaterialInstanceDynamic* Material : TerrainMaterials)
        {
            BindTexture(Material);
        }
    }
    UE_CLOG(bUseAF && !bSamplerConfigured, LogTemp, Warning, TEXT("Minecraft terrain atlas AF group lacks the requested sampler."));

    static const FName FilterParameter(TEXT("TerrainFilter"));
    static const FName SizeParameter(TEXT("AtlasDimensions"));
    const auto& Albedo = TerrainAtlases[0];
    static const FName BoundsParameter(TEXT("AtlasSpriteBounds"));
    const FLinearColor Dimensions(Albedo.Texture->GetSizeX(), Albedo.Texture->GetSizeY(),
        AtlasBoundsTexture ? float(Anisotropy) : 0.0f, 0);
    const float Mode = bTerrainMip0 ? 3.0f : bSamplerConfigured ? 2.0f : bUseRgss ? 1.0f : 0.0f;
    for (UMaterialInstanceDynamic* Material : TerrainMaterials)
    {
        Material->SetScalarParameterValue(FilterParameter, Mode);
        Material->SetVectorParameterValue(SizeParameter, Dimensions);
        if (AtlasBoundsTexture) Material->SetTextureParameterValue(BoundsParameter, AtlasBoundsTexture);
    }
    for (const auto& Pair : TerrainRegions)
    {
        Pair.Value->InvalidateMaskedShadows();
    }
    const TCHAR* Effective = bTerrainMip0 ? TEXT("mip0-point") : bSamplerConfigured ? TEXT("anisotropic") :
        bUseRgss ? TEXT("rgss") : TEXT("trilinear");
    const int32 EffectiveAF = bSamplerConfigured ? Anisotropy : 1;
    BridgeQuality::SetTerrainAtlasStatus(Effective, EffectiveAF, Albedo.MipCount,
        AtlasBoundsTexture ? AtlasSpriteBounds.Num() : 0);
    UE_LOG(LogTemp, Display, TEXT("Minecraft terrain filtering: scene=%u requested=%u configuredAF=%u effective=%s af=%d mips=%d textureUploads=%d."),
        SceneSerial, uint32(TerrainFiltering), uint32(RequestedAnisotropy),
        Effective, EffectiveAF, Albedo.MipCount, TextureUploads);
}

bool ABridgeViewer::IsSectionInWorld(const FIntVector& Section) const
{
    using BridgeWire::MaxChunkCoordinate;
    return Section.X >= -MaxChunkCoordinate && Section.X <= MaxChunkCoordinate &&
        Section.Z >= -MaxChunkCoordinate && Section.Z <= MaxChunkCoordinate &&
        Section.Y >= MinY / 16 && Section.Y < (MinY + Height) / 16;
}

bool ABridgeViewer::ApplyTerrainEditBatch(BridgeWire::FReader Reader, int32 Size)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_TerrainEditManifest);
    using namespace BridgeWire;
    if (Size < TerrainEditBatchHeaderBytes || TerrainMaterials.IsEmpty() || Reader.U32() != SceneSerial || Height == 0)
    {
        return false;
    }
    const uint64 Id = Reader.U64();
    const int32 ColumnCount = Reader.U16();
    if (Id <= LastTerrainEditBatch || ColumnCount == 0 || ColumnCount > MaxChunks ||
        Size != TerrainEditBatchHeaderBytes + ColumnCount * TerrainEditColumnBytes)
    {
        return false;
    }

    TSet<FIntPoint> Columns;
    TSet<FIntVector> Members;
    TSet<uint64> MergeBatches;
    const int32 BaseY = MinY / 16;
    const int32 SectionCount = Height / 16;
    for (int32 Index = 0; Index < ColumnCount; ++Index)
    {
        const int32 X = Reader.I32();
        const int32 Z = Reader.I32();
        const uint64 Mask = Reader.U64();
        const FIntPoint Column(X, Z);
        if (Mask == 0 || (SectionCount < 64 && (Mask >> SectionCount) != 0) ||
            Columns.Contains(Column) || !IsSectionInWorld(FIntVector(X, BaseY, Z)))
        {
            return false;
        }
        Columns.Add(Column);
        for (int32 Y = 0; Y < SectionCount; ++Y)
        {
            if ((Mask & (1ull << Y)) == 0) continue;
            const FIntVector Section(X, BaseY + Y, Z);
            Members.Add(Section);
            if (const FSectionEdit* Edit = SectionEdits.Find(Section); Edit && Edit->CommitBatch != 0)
            {
                MergeBatches.Add(Edit->CommitBatch);
            }
        }
    }

    FTerrainEditBatch Next;
    Next.StartedAt = Next.LastProgressAt = TerrainEditClock;
    // Keep older siblings waiting for the new surface they depend on. Only the overlapping results go stale.
    for (const uint64 MergeId : MergeBatches)
    {
        FTerrainEditBatch& Previous = TerrainEditBatches.FindChecked(MergeId);
        Next.StartedAt = FMath::Min(Next.StartedAt, Previous.StartedAt);
        for (const FIntVector& Section : Previous.Members)
        {
            SectionEdits.FindChecked(Section).CommitBatch = Id;
            Next.Members.Add(Section);
        }
        for (auto& Pair : Previous.Staged)
        {
            Next.Staged.Add(Pair.Key, MoveTemp(Pair.Value));
        }
        TerrainEditBatches.Remove(MergeId);
    }
    for (const FIntVector& Section : Members)
    {
        CancelPendingSection(Section);
        if (const FStagedTerrainSection* Staged = Next.Staged.Find(Section); Staged && PerfCapture.Tracks(Staged->CaptureStamp))
            PerfCapture.Mark(FBridgePerfCommand::EStage::EditSuperseded, SceneSerial, Staged->Token);
        Next.Staged.Remove(Section);
        Next.Members.Add(Section);
        SectionEdits.Add(Section, {Id, Id});
    }
    UE_CLOG(bTrace, LogTemp, Display, TEXT("Terrain edit batch begin scene=%u batch=%llu sections=%d waiting=%d merged=%d."),
        SceneSerial, Id, Members.Num(), Next.Members.Num(), MergeBatches.Num());
    TerrainEditBatches.Add(Id, MoveTemp(Next));
    LastTerrainEditBatch = Id;
    return true;
}

bool ABridgeViewer::ApplyTerrainShm(BridgeWire::FReader Descriptor, int32 Size)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_TerrainShmDescriptor);
    using namespace BridgeWire;
    using namespace BridgeShm;
    const bool bTimed = (DynamicCapabilities & CapFrameTiming) &&
        (Size == TerrainShmBytes + FBridgePerfCommand::StampBytes || Size == TerrainShmBatchedBytes + FBridgePerfCommand::StampBytes);
    if (bTimed) Size -= FBridgePerfCommand::StampBytes;
    const bool bBatched = Size == TerrainShmBatchedBytes;
    if ((!bBatched && Size != TerrainShmBytes) || TerrainMaterials.IsEmpty() || Descriptor.U32() != SceneSerial)
    {
        return false;
    }
    const uint64 Token = Descriptor.U64();
    const uint32 Offset = Descriptor.U32();
    const uint32 MeshBytes = Descriptor.U32();
    const uint32 LightBytes = Descriptor.U32();
    const uint8 Priority = Descriptor.Byte();
    const uint64 BatchId = bBatched ? Descriptor.U64() : 0;
    if (Token <= LastTerrainToken || Priority > 1 || MeshBytes < SectionHeaderBytes + SectionWaterHeaderBytes ||
        MeshBytes >= MaxSectionFrame || LightBytes < SectionLightsHeaderBytes || LightBytes > MaxMaterialLightBytes ||
        MeshBytes + LightBytes > MaxTerrainBodyBytes || (bBatched && (BatchId == 0 || BatchId > LastTerrainEditBatch)))
    {
        return false;
    }
    const uint32 BodyBytes = MeshBytes + LightBytes;
    const uint8* Data = TerrainShm.Resolve(Offset, BodyBytes);
    const uint32 PriorityStart = TerrainHeaderBytes + TerrainBulkBytes;
    const uint32 LargeStart = PriorityStart + TerrainPriorityBytes;
    if (!Data || (Offset < PriorityStart && Offset + BodyBytes > PriorityStart) ||
        (Offset >= PriorityStart && Offset < LargeStart && (Priority == 0 || Offset + BodyBytes > LargeStart)) ||
        (Offset >= LargeStart && (Offset != LargeStart || BodyBytes <= TerrainBulkBytes)))
    {
        return false;
    }
    int32 HeldLeases = 0;
    for (const auto& Pair : PendingSections)
    {
        const FPendingSection& Pending = Pair.Value;
        if (!Pending.OwnedPayload.IsEmpty()) continue;
        ++HeldLeases;
        if (Pending.Offset < Offset + BodyBytes && Offset < Pending.Offset + Pending.MeshBytes + Pending.LightBytes)
        {
            return false;
        }
    }
    if (HeldLeases >= MaxTerrainLeases) return false;
    FReader Reader{Data};
    const int32 X = Reader.I32();
    const int32 Y = Reader.I32();
    const int32 Z = Reader.I32();
    const FIntVector Section(X, Y, Z);
    const FIntPoint Column(X, Z);
    if (!IsSectionInWorld(Section) ||
        (!TerrainColumns.Contains(Column) && TerrainColumns.Num() >= MaxChunks))
    {
        return false;
    }
    const uint8* LayerData = Reader.Data;
    uint64 Total = 0;
    uint32 WaterVertices = 0;
    for (int32 Layer = 0; Layer < TerrainLayers; ++Layer)
    {
        const uint32 Count = Reader.U32();
        if (Count % 4 != 0)
        {
            return false;
        }
        Total += Count;
        if (Layer == McTerrain::Water) WaterVertices = Count;
    }
    const uint64 GeometryBytes = SectionHeaderBytes + Total / 4 * SectionQuadBytes;
    if (Total > MaxSectionVertices || MeshBytes < GeometryBytes + SectionWaterHeaderBytes)
    {
        return false;
    }
    FReader Metadata{LayerData - 12 + GeometryBytes};
    const uint64 WaterCount = Metadata.U32();
    const uint64 ShoreCount = Metadata.U32();
    const uint64 BaseBytes = GeometryBytes + SectionWaterHeaderBytes + WaterCount * WaterFaceBytes + ShoreCount * ShoreSegmentBytes;
    if (WaterCount != WaterVertices / 4 || ShoreCount > (Total - WaterVertices) / 4 * MaxShoreSegmentsPerQuad ||
        MeshBytes < BaseBytes || (MeshBytes != BaseBytes &&
            (!(DynamicCapabilities & CapVoxelLighting) || MeshBytes - BaseBytes > BridgeVoxel::MaxBytes)))
    {
        return false;
    }

    FReader Lights{Data + MeshBytes};
    if (Lights.U32() != SceneSerial || Lights.I32() != X || Lights.I32() != Y || Lights.I32() != Z)
    {
        return false;
    }

    LastTerrainToken = Token;
    const auto CaptureStamp = bTimed ? PerfCapture.ReadStamp(Descriptor) : FBridgePerfCommand::FStamp{};
    if (PerfCapture.Tracks(CaptureStamp))
        PerfCapture.Mark(FBridgePerfCommand::EStage::EditDescriptor, SceneSerial, Token, BatchId);
    FSectionEdit* Edit = SectionEdits.Find(Section);
    if (bBatched && (!Edit || Edit->ExpectedBatch != BatchId))
    {
        // The section has been superseded, unloaded, or already committed.
        if (PerfCapture.Tracks(CaptureStamp))
            PerfCapture.Mark(FBridgePerfCommand::EStage::EditSuperseded, SceneSerial, Token, BatchId);
        ReleaseTerrainLease(Token);
        return true;
    }
    const double ReceivedAt = FPlatformTime::Seconds();
    GlassLighting.BindDeferredSection(Section);
    if (Edit)
    {
        // A later ordinary rebuild is also authoritative for this slot and must join any outstanding group.
        Edit->ExpectedBatch = BatchId;
        if (Edit->CommitBatch != 0)
        {
            FTerrainEditBatch& Batch = TerrainEditBatches.FindChecked(Edit->CommitBatch);
            if (const FStagedTerrainSection* Staged = Batch.Staged.Find(Section); Staged && PerfCapture.Tracks(Staged->CaptureStamp))
                PerfCapture.Mark(FBridgePerfCommand::EStage::EditSuperseded, SceneSerial, Staged->Token, BatchId);
            Batch.Staged.Remove(Section);
            Batch.LastProgressAt = TerrainEditClock;
        }
    }

    TerrainColumns.Add(Column);
    FPendingSection Pending{Token, Offset, int32(MeshBytes), int32(LightBytes), Priority != 0, ReceivedAt, {}};
    Pending.CaptureStamp = CaptureStamp;
    if (bOptimizeNearBridge)
    {
        CancelPendingSection(Section);
        // Keep a bounded detached inbox. When it fills, the existing SHM lease
        // provides backpressure until the section can be dispatched.
        if (PendingSections.Num() < MaxTerrainLeases * 2 && OwnedTerrainBytes + BodyBytes <= MaxOwnedTerrainBytes)
        {
            TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_CopyTerrainShm);
            Pending.OwnedPayload.Append(Data, BodyBytes);
            OwnedTerrainBytes += BodyBytes;
            ReleaseTerrainLease(Token);
        }
    }
    else if (const FPendingSection* Previous = PendingSections.Find(Section))
    {
        if (PerfCapture.Tracks(Previous->CaptureStamp))
            PerfCapture.Mark(FBridgePerfCommand::EStage::EditSuperseded, SceneSerial, Previous->Token, BatchId);
        ReleaseTerrainLease(Previous->Token);
    }
    // Overlap decoding with the remainder of inbox/UI work. The ordinary harvest
    // still owns generation checks, fairness, commit budgets and GPU submission.
    const bool bEarly = bOptimizeNearBridge && Pending.bUrgent && !Edit && ReadyScene == SceneSerial
        && CVarEarlyTerrainDecode.GetValueOnGameThread() != 0
        && BridgeNear::CanStartIsolatedDecode(Pending.OwnedPayload.Num(), PendingSections.Num(), DecodeJobs.Num(),
            TerrainEditBatches.Num(), PendingRemoval.Num()) && !ShouldBurstNearPreflight();
    PendingSections.Add(Section, MoveTemp(Pending));
    ++SectionFrames;
    return !bEarly || DispatchTerrainDecode(Section, BridgeQuality::TerrainRegionEdge(), true);
}

void ABridgeViewer::ReleaseTerrainLease(uint64 Token)
{
    if (Client)
    {
        TerrainReleases.Add(Token);
    }
}

void ABridgeViewer::CancelPendingSection(const FIntVector& Section, bool bDropped)
{
    const auto Outcome = bDropped ? FBridgePerfCommand::EStage::EditDropped : FBridgePerfCommand::EStage::EditSuperseded;
    FPendingSection Pending;
    if (PendingSections.RemoveAndCopyValue(Section, Pending))
    {
        if (PerfCapture.Tracks(Pending.CaptureStamp)) PerfCapture.Mark(Outcome, SceneSerial, Pending.Token);
        if (Pending.OwnedPayload.IsEmpty()) ReleaseTerrainLease(Pending.Token);
        OwnedTerrainBytes -= Pending.OwnedPayload.Num();
    }
    uint64 Revision;
    if (DecodingSections.RemoveAndCopyValue(Section, Revision))
    {
        for (const FSectionDecodeJob& Job : DecodeJobs)
        {
            if (Job.Revision == Revision)
            {
                if (PerfCapture.Tracks(Job.CaptureStamp)) PerfCapture.Mark(Outcome, SceneSerial, Job.Token);
                if (Job.Cancelled) Job.Cancelled->Store(true);
                break;
            }
        }
    }
}

void ABridgeViewer::DropSectionEdit(const FIntVector& Section)
{
    FSectionEdit Edit;
    if (SectionEdits.RemoveAndCopyValue(Section, Edit) && Edit.CommitBatch != 0)
    {
        FTerrainEditBatch& Batch = TerrainEditBatches.FindChecked(Edit.CommitBatch);
        if (const FStagedTerrainSection* Staged = Batch.Staged.Find(Section); Staged && PerfCapture.Tracks(Staged->CaptureStamp))
            PerfCapture.Mark(FBridgePerfCommand::EStage::EditDropped, SceneSerial, Staged->Token, Edit.CommitBatch);
        Batch.Members.Remove(Section);
        Batch.Staged.Remove(Section);
        if (Batch.Members.IsEmpty())
        {
            TerrainEditBatches.Remove(Edit.CommitBatch);
        }
    }
}

void ABridgeViewer::ClearPendingSections()
{
    for (const auto& Pair : PendingSections)
    {
        if (Pair.Value.OwnedPayload.IsEmpty()) ReleaseTerrainLease(Pair.Value.Token);
    }
    PendingSections.Reset();
    OwnedTerrainBytes = 0;
    for (const FSectionDecodeJob& Job : DecodeJobs)
    {
        if (Job.Cancelled) Job.Cancelled->Store(true);
    }
    TerrainEditBatches.Reset();
    SectionEdits.Reset();
    LastTerrainEditBatch = 0;
    ConsecutiveUrgentCommits = 0;
}

bool ABridgeViewer::ApplyDrop(BridgeWire::FReader Reader, int32 Size)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_DropNearColumns);
    if (Size <= 0 || Size % 8 != 0 || Size / 8 > BridgeWire::MaxChunks)
    {
        return false;
    }
    for (int32 Offset = 0; Offset < Size; Offset += 8)
    {
        const int32 X = Reader.I32();
        const int32 Z = Reader.I32();
        const FIntPoint Column(X, Z);
        DropBlockEffects(Column);
        if (WaterParticles) WaterParticles->ReplaceChunk(Column, {});
        DropPrecipitationChunk(Column);
        if (ChunkWaterData.Remove(Column)) DirtyWaterChunks.Add(Column);
        for (int32 Y = MinY / 16; GlassLighting.HasSections() && Y < (MinY + Height) / 16; ++Y)
        {
            GlassLighting.Drop(FIntVector(X, Y, Z));
        }
        if (RasterFloodfill) RasterFloodfill->DropColumn(Column);
        const bool bHadColumn = TerrainColumns.Remove(Column) != 0;
        bool bTerrainStillVisible = false;
        for (int32 Y = MinY / 16; Y < (MinY + Height) / 16; ++Y)
        {
            const FIntVector Section(X, Y, Z);
            DropSectionEdit(Section); // A manifest can precede the first mesh for this column.
            if (!bHadColumn) continue;
            if (WaterfallSections.Remove(Section)) WaterfallScanIn = 0.0f;
            CancelPendingSection(Section, true);
            const bool bHasMesh = HasTerrainSection(Section);
            bTerrainStillVisible |= bHasMesh;
            if (bHasMesh || SectionLights.Contains(Section) || (VoxelLighting && VoxelLighting->Window.Contains(Section)))
            {
                PendingRemoval.Add(Section);
            }
        }
        if (!bHadColumn) continue;
        if (EndShellLod && !bTerrainStillVisible) EndShellLod->SetColumnLive(Column, false);
        ++DropFrames;
    }
    return true;
}

bool ABridgeViewer::ApplySceneReady(BridgeWire::FReader Reader, int32 Size)
{
    if (Size != 4 || TerrainMaterials.IsEmpty() || Reader.U32() != SceneSerial)
    {
        return false;
    }
    bSceneMeshesReceived = true;
    return true;
}

bool ABridgeViewer::HasTerrainSection(const FIntVector& Section) const
{
    const int32 Width = BridgeQuality::TerrainRegionEdge();
    const auto* Region = TerrainRegions.Find(McTerrain::RegionOf(Section, Width));
    return Region && (*Region)->HasSection(McTerrain::SlotOf(Section, MinY / 16, Width));
}

FVector ABridgeViewer::ClipHeldLightOffset(const FVector& Anchor, const FVector& Offset) const
{
    constexpr double ClearanceCm = 6.0;
    const double Reach = Offset.Size();
    const FVector Direction = Offset / Reach;
    const FVector End = Anchor + Direction * (Reach + ClearanceCm);
    const auto SectionAt = [](const FVector& P)
    {
        constexpr double Edge = 16.0 * BridgeWire::BlockSize;
        return FIntVector(FMath::FloorToInt32(-P.Y / Edge), FMath::FloorToInt32(P.Z / Edge), FMath::FloorToInt32(P.X / Edge));
    };
    // Include neighboring section meshes whose models extend slightly beyond their own block.
    const FVector Pad(BridgeWire::BlockSize);
    const FIntVector A = SectionAt(Anchor.ComponentMin(End) - Pad);
    const FIntVector B = SectionAt(Anchor.ComponentMax(End) + Pad);
    const int32 Width = BridgeQuality::TerrainRegionEdge();
    double Nearest = Reach + ClearanceCm;
    for (int32 Z = A.Z; Z <= B.Z; ++Z)
    {
        for (int32 X = B.X; X <= A.X; ++X)
        {
            const UMcTerrainRegionComponent* Region = TerrainRegions.FindRef(McTerrain::RegionOf(FIntVector(X, 0, Z), Width));
            if (!Region)
            {
                continue;
            }
            for (int32 Y = A.Y; Y <= B.Y; ++Y)
            {
                if (!Region->ClipTerrainSegment(McTerrain::SlotOf(FIntVector(X, Y, Z), MinY / 16, Width), Anchor, End, Nearest))
                {
                    return Anchor;
                }
            }
        }
    }
    return Anchor + Direction * FMath::Max(0.0, Nearest - ClearanceCm);
}

int32 ABridgeViewer::GetPendingSectionCount() const
{
    int32 Count = PendingSections.Num() + DecodingSections.Num() + PendingRemoval.Num();
    for (const auto& Pair : TerrainEditBatches)
    {
        for (const FIntVector& Section : Pair.Value.Members)
        {
            Count += !PendingSections.Contains(Section) && !DecodingSections.Contains(Section);
        }
    }
    return Count;
}

bool ABridgeViewer::UploadPendingSections(double FrameStart)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftTerrainCommit);
    const uint64 SubmitFrame = GFrameCounter;
    constexpr int32 UploadBudgetBytes = 2 * 1024 * 1024;
    const double StartAt = FPlatformTime::Seconds();
    const bool bBurst = bOptimizeNearBridge && ShouldBurstNearPreflight();
    BridgeNear::FCommitBudget CommitBudget(StartAt, bBurst, FrameStart);
    const double StopAt = bOptimizeNearBridge ? CommitBudget.GetDeadline() : StartAt + 0.002;
    FVector TravelDirection = CameraForwardMC;
    if (bOptimizeNearBridge && CameraFrames > 0)
    {
        const FVector Motion = CameraPositionMC - PreviousNearPriorityEye.Get(CameraPositionMC);
        if (Motion.SizeSquared() >= 0.25 && Motion.SizeSquared() <= 64.0 * 64.0) TravelDirection = Motion.GetSafeNormal();
        PreviousNearPriorityEye = CameraPositionMC;
    }
    const double ViewCone = FMath::Cos(FMath::DegreesToRadians(double(HandVerticalFov) * 0.72));
    const auto PriorityScore = [&](const FIntVector& Section, double ReceivedAt)
    {
        const FVector Delta = FVector(Section) * 16.0 + FVector(8.0) - CameraPositionMC;
        const double Distance = Delta.Size();
        const double Forward = FVector::DotProduct(Delta, CameraForwardMC);
        const double Lead = FVector::DotProduct(Delta, TravelDirection);
        const bool bInView = Forward + 14.0 >= Distance * ViewCone;
        // Age bounds overtaking when fresh sections arrive continuously.
        return (bInView ? Distance : Distance + 96.0) - Lead * 0.22 - (StartAt - ReceivedAt) * 96.0;
    };
    const int32 RegionWidth = BridgeQuality::TerrainRegionEdge();
    TMap<FIntPoint, TArray<McTerrain::FSectionUpdate>> Commits;
    const bool bGroupOuterRegions = bOptimizeNearBridge && !bBurst && ReadyScene == SceneSerial && CameraFrames > 0;
    const bool bGroupRayUploads = bGroupOuterRegions && RegionWidth > 1 &&
        BridgeQuality::HardwareLighting();
    const auto ShouldBatchNow = [&](const FIntVector& Section, FIntPoint Region, bool bImmediate, bool bUpload = false)
    {
        return !bGroupOuterRegions || BridgeNear::IsOuterRegionBatchFrame(Section, Region, CameraPositionMC, SubmitFrame,
            bImmediate || Commits.Contains(Region), bUpload && bGroupRayUploads);
    };
    TMap<FIntVector, TArray<BridgeWire::FSectionLight>> LightCommits;
    TArray<FIntVector, TInlineAllocator<32>> Removals;
    struct FCommitTrace
    {
        FIntVector Section;
        uint64 Token;
        double ReceivedAt;
        uint64 BatchId;
        FBridgePerfCommand::FStamp CaptureStamp;
    };
    TArray<FCommitTrace, TInlineAllocator<4>> Traces;

    const auto CommitSection = [&](const FIntVector& Section, FStagedTerrainSection&& Staged, uint64 BatchId)
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_StageSectionCommit);
        McTerrain::FSectionData& Data = Staged.Data;
        GlassLighting.CommitDeferredSection(Section);
        PendingRemoval.Remove(Section);
        if (!Data.Waterfalls.IsEmpty())
        {
            WaterfallSections.Add(Section, MoveTemp(Data.Waterfalls));
            WaterfallScanIn = 0.0f;
        }
        else if (WaterfallSections.Remove(Section))
        {
            WaterfallScanIn = 0.0f;
        }
        if (WaterOptics) WaterOptics->CommitSection(Section, RegionWidth, MinY, Data);
        if (LightingLod) LightingLod->CommitSection(Section, &Data.Lighting, Staged.Lights, bOptimizeNearBridge);
        if (RasterFloodfill)
        {
            TArray<FBridgeGlassLighting::FSectionGlassVolume> GlassVolumes;
            GlassLighting.CopySectionVolumes(Section, GlassVolumes);
            RasterFloodfill->CommitSection(Section, Data.VoxelOpacity.Get(), Staged.Lights, GlassVolumes);
        }
        if (LumenTerrain) LumenTerrain->CommitSection(Section, Data.LumenBoxes, TerrainAtlases[int32(BridgeWire::ETerrainAtlas::Albedo)].Texture.Get());
        if (VoxelLighting) VoxelLighting->Window.Commit(Section, MoveTemp(Data.VoxelVolume));
        if (Data.Bounds.IsValid || HasTerrainSection(Section))
        {
            Commits.FindOrAdd(McTerrain::RegionOf(Section, RegionWidth)).Add({
                McTerrain::SlotOf(Section, MinY / 16, RegionWidth), MoveTemp(Data)});
        }
        LightCommits.Add(Section, MoveTemp(Staged.Lights));
        if ((bTrace && (Staged.bUrgent || BatchId != 0)) || Staged.CaptureStamp.Counter != 0)
        {
            Traces.Add({Section, Staged.Token, Staged.ReceivedAt, BatchId, Staged.CaptureStamp});
        }
        ++SectionRebuilds;
    };

    if (bOptimizeNearBridge)
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_SelectRemovalRegions);
        TArray<FIntPoint, TInlineAllocator<4>> SelectedRegions;
        const int32 RegionLimit = bBurst ? 4 : 2;
        const int32 RemovalLimit = bBurst ? 64 : 32;
        for (auto It = PendingRemoval.CreateIterator(); It && Removals.Num() < RemovalLimit; ++It)
        {
            if (FPlatformTime::Seconds() >= StartAt + 0.00025) break;
            const FIntPoint Region = McTerrain::RegionOf(*It, RegionWidth);
            if (!ShouldBatchNow(*It, Region, false)) continue;
            if (!SelectedRegions.Contains(Region))
            {
                if (SelectedRegions.Num() == RegionLimit) continue;
                SelectedRegions.Add(Region);
            }
            Removals.Add(*It);
            It.RemoveCurrent();
        }
    }
    else
    {
        for (int32 I = 0; I < 32 && !PendingRemoval.IsEmpty() && FPlatformTime::Seconds() < StartAt + 0.00025; ++I)
        {
            auto First = PendingRemoval.CreateIterator();
            Removals.Add(*First);
            First.RemoveCurrent();
        }
    }

    int32 UploadedBytes = 0;
    bool bReadyEditGroup = false;
    if (bOptimizeNearBridge)
    {
        for (const auto& Pair : TerrainEditBatches)
        {
            const FTerrainEditBatch& Batch = Pair.Value;
            if (!Batch.Staged.IsEmpty() && (Batch.Staged.Num() == Batch.Members.Num() ||
                TerrainEditClock - Batch.LastProgressAt >= TerrainEditIdleTimeout || TerrainEditClock - Batch.StartedAt >= TerrainEditMaxWait))
            {
                bReadyEditGroup = true;
                break;
            }
        }
    }
    const double HarvestStop = CommitBudget.GetHarvestDeadline(bOptimizeNearBridge &&
        (!TerrainEditBatches.IsEmpty() || !Removals.IsEmpty()));
    while (!DecodeJobs.IsEmpty() && FPlatformTime::Seconds() < HarvestStop)
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_HarvestDecode);
        int32 Near = INDEX_NONE;
        int32 Bulk = INDEX_NONE;
        int32 Stale = INDEX_NONE;
        double NearScore = TNumericLimits<double>::Max();
        double BulkScore = TNumericLimits<double>::Max();
        const double Now = FPlatformTime::Seconds();
        for (int32 Index = 0; Index < DecodeJobs.Num(); ++Index)
        {
            const FSectionDecodeJob& Job = DecodeJobs[Index];
            if (!Job.Result.IsReady())
            {
                continue;
            }
            const bool bCurrent = BridgeNear::IsCurrentGeneration(DecodingSections, Job.Section, Job.Revision);
            if (!bCurrent || PendingSections.Contains(Job.Section))
            {
                if (bCurrent)
                {
                    DecodingSections.Remove(Job.Section);
                }
                Stale = Index;
                break;
            }
            if (bReadyEditGroup)
            {
                const FSectionEdit* Edit = SectionEdits.Find(Job.Section);
                if (!Edit || Edit->CommitBatch == 0) continue;
            }
            if (bGroupOuterRegions && !ShouldBatchNow(Job.Section, McTerrain::RegionOf(Job.Section, RegionWidth),
                Job.bUrgent || SectionEdits.Contains(Job.Section) ||
                (bGroupRayUploads && Now - Job.ReceivedAt >= 0.065), true)) continue;
            if (bOptimizeNearBridge ? CommitBudget.CanRun(Now, 1, Job.PayloadBytes) :
                UploadedBytes == 0 || UploadedBytes + Job.PayloadBytes <= UploadBudgetBytes)
            {
                int32& Candidate = Job.bUrgent ? Near : Bulk;
                double& CandidateScore = Job.bUrgent ? NearScore : BulkScore;
                const double Score = bOptimizeNearBridge && CameraFrames > 0 ? PriorityScore(Job.Section, Job.ReceivedAt) : 0.0;
                if (Candidate == INDEX_NONE || Score < CandidateScore ||
                    (Score == CandidateScore && Job.Revision < DecodeJobs[Candidate].Revision))
                {
                    Candidate = Index;
                    CandidateScore = Score;
                }
            }
        }
        if (Stale != INDEX_NONE)
        {
            DecodeJobs.RemoveAtSwap(Stale, EAllowShrinking::No);
            continue;
        }
        const int32 Selected = Near != INDEX_NONE && (Bulk == INDEX_NONE || ConsecutiveUrgentCommits < 3) ? Near : Bulk;
        if (Selected == INDEX_NONE)
        {
            break;
        }
        FSectionDecodeJob& Job = DecodeJobs[Selected];
        DecodingSections.Remove(Job.Section);
        FDecodedTerrainSection Decoded = Job.Result.Consume();
        if (PerfCapture.Tracks(Job.CaptureStamp))
        {
            if (Decoded.DecodeStart) PerfCapture.Mark(FBridgePerfCommand::EStage::EditDecodeStart, SceneSerial, Job.Token, 0, Decoded.DecodeStart);
            if (Decoded.DecodeEnd) PerfCapture.Mark(FBridgePerfCommand::EStage::EditDecodeEnd, SceneSerial, Job.Token, 0, Decoded.DecodeEnd);
            PerfCapture.Mark(FBridgePerfCommand::EStage::EditHarvest, SceneSerial, Job.Token);
        }
        if (!Decoded.bLightsValid)
        {
            UE_LOG(LogTemp, Warning, TEXT("Rejected invalid Minecraft section lights %s."), *Job.Section.ToString());
            return false;
        }
        McTerrain::FSectionData& Data = Decoded.Geometry;
        if (!Data.bValid)
        {
            UE_LOG(LogTemp, Warning, TEXT("Rejected invalid Minecraft section mesh %s."), *Job.Section.ToString());
            return false;
        }
        UE_CLOG(bTrace, LogTemp, VeryVerbose,
            TEXT("Minecraft section %s decoded: solid=%d cutout=%d cutoutNoShadow=%d vegetation=%d foliage=%d foliageInner=%d water=%d translucent=%d smallEmitter=%d overlays=%d."),
            *Job.Section.ToString(), Data.Layers[McTerrain::Solid].Positions.Num(),
            Data.Layers[McTerrain::Cutout].Positions.Num(), Data.Layers[McTerrain::CutoutNoShadow].Positions.Num(),
            Data.Layers[McTerrain::Vegetation].Positions.Num(), Data.Layers[McTerrain::Foliage].Positions.Num(),
            Data.Layers[McTerrain::FoliageInner].Positions.Num(),
            Data.Layers[McTerrain::Water].Positions.Num(), Data.Layers[McTerrain::Translucent].Positions.Num(),
            Data.Layers[McTerrain::SmallEmitter].Positions.Num(), Data.SeparatedOverlays);
        FStagedTerrainSection Staged{MoveTemp(Data), MoveTemp(Decoded.Lights), Job.Token, Job.ReceivedAt,
            Job.bUrgent, Job.PayloadBytes, Job.CaptureStamp};
        const FSectionEdit* Edit = SectionEdits.Find(Job.Section);
        if (Edit && Edit->CommitBatch != 0)
        {
            FTerrainEditBatch& Batch = TerrainEditBatches.FindChecked(Edit->CommitBatch);
            Batch.Staged.Add(Job.Section, MoveTemp(Staged));
            Batch.LastProgressAt = TerrainEditClock;
            if (PerfCapture.Tracks(Job.CaptureStamp))
                PerfCapture.Mark(FBridgePerfCommand::EStage::EditStaged, SceneSerial, Job.Token, Edit->CommitBatch);
            UE_CLOG(bTrace, LogTemp, Display,
                TEXT("Terrain edit batch staged scene=%u batch=%llu token=%llu ready=%d expected=%d frame=%llu."),
                SceneSerial, Edit->CommitBatch, Job.Token, Batch.Staged.Num(), Batch.Members.Num(), SubmitFrame);
        }
        else
        {
            const uint64 LateBatch = Edit ? Edit->ExpectedBatch : 0;
            SectionEdits.Remove(Job.Section);
            if (bOptimizeNearBridge) CommitBudget.Add(1, Job.PayloadBytes);
            CommitSection(Job.Section, MoveTemp(Staged), LateBatch);
        }
        ConsecutiveUrgentCommits = Job.bUrgent ? FMath::Min(ConsecutiveUrgentCommits + 1, 3) : 0;
        UploadedBytes += Job.PayloadBytes;
        DecodeJobs.RemoveAtSwap(Selected, EAllowShrinking::No);
    }

    const double BatchNow = TerrainEditClock;
    for (auto It = TerrainEditBatches.CreateIterator(); It; ++It)
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_CommitEditBatch);
        const uint64 Id = It.Key();
        FTerrainEditBatch& Batch = It.Value();
        const bool bComplete = Batch.Staged.Num() == Batch.Members.Num();
        if (!bComplete && BatchNow - Batch.LastProgressAt < TerrainEditIdleTimeout &&
            BatchNow - Batch.StartedAt < TerrainEditMaxWait)
        {
            continue;
        }
        if (bOptimizeNearBridge && !Batch.Staged.IsEmpty())
        {
            int64 Bytes = 0;
            for (const auto& Pair : Batch.Staged) Bytes += Pair.Value.PayloadBytes;
            if (!CommitBudget.CanRun(FPlatformTime::Seconds(), Batch.Staged.Num(), Bytes)) continue;
            CommitBudget.Add(Batch.Staged.Num(), Bytes);
        }
        UE_CLOG(bTrace, LogTemp, Display,
            TEXT("Terrain edit batch submit scene=%u batch=%llu status=%s ready=%d expected=%d waitMs=%.1f frame=%llu."),
            SceneSerial, Id, bComplete ? TEXT("complete") : TEXT("timeout"), Batch.Staged.Num(), Batch.Members.Num(),
            (BatchNow - Batch.StartedAt) * 1000.0, SubmitFrame);
        PerfCapture.Mark(FBridgePerfCommand::EStage::EditBatchCommit, SceneSerial, Id, Batch.Members.Num(),
            0, Batch.Staged.Num());

        // A ready group crosses the frame boundary as a unit, even when larger than the ordinary upload budget.
        for (auto& Pair : Batch.Staged)
        {
            CommitSection(Pair.Key, MoveTemp(Pair.Value), Id);
            SectionEdits.Remove(Pair.Key);
        }
        for (const FIntVector& Section : Batch.Members)
        {
            if (FSectionEdit* Edit = SectionEdits.Find(Section))
            {
                // Keep this version eligible for a late update until the next edit or unload.
                Edit->CommitBatch = 0;
            }
        }
        It.RemoveCurrent();
    }

    for (const FIntVector& Section : Removals)
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_CommitRemoval);
        if (!bOptimizeNearBridge && LightingLod) LightingLod->CommitSection(Section, nullptr, {});
        // A reloaded section that committed above supersedes its queued drop.
        if (LightCommits.Contains(Section))
        {
            continue;
        }
        if (bOptimizeNearBridge)
        {
            if (!CommitBudget.CanRun(FPlatformTime::Seconds(), 1, 0))
            {
                PendingRemoval.Add(Section);
                continue;
            }
            CommitBudget.Add(1, 0);
            if (LightingLod) LightingLod->CommitSection(Section, nullptr, {}, true);
        }
        if (HasTerrainSection(Section))
        {
            Commits.FindOrAdd(McTerrain::RegionOf(Section, RegionWidth)).Add({
                McTerrain::SlotOf(Section, MinY / 16, RegionWidth), {}});
        }
        if (WaterOptics) WaterOptics->RemoveSection(Section);
        if (RasterFloodfill) RasterFloodfill->DropSection(Section);
        if (LumenTerrain) LumenTerrain->RemoveSection(Section);
        if (VoxelLighting) VoxelLighting->Window.Remove(Section);
        LightCommits.FindOrAdd(Section);
    }

    TArray<McTerrain::FRegionRenderUpload> RenderUploads;
    RenderUploads.Reserve(Commits.Num());
    struct FRegionCommit
    {
        FIntPoint Key;
        UMcTerrainRegionComponent* Region;
        bool bInvalidateShadow;
    };
    TArray<FRegionCommit> RegionCommits;
    RegionCommits.Reserve(Commits.Num());
    for (auto& Pair : Commits)
    {
        UMcTerrainRegionComponent* Region = TerrainRegions.FindRef(Pair.Key);
        if (!Region)
        {
            TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_CreateTerrainRegion);
            if (!Pair.Value.ContainsByPredicate([](const McTerrain::FSectionUpdate& Update) { return Update.Data.Bounds.IsValid; }))
            {
                continue;
            }
            Region = NewObject<UMcTerrainRegionComponent>(this);
            if (bOptimizeNearBridge) Region->EnableOptimizedPipeline();
            Region->SetupAttachment(RootComponent);
            if (bSpaceTerrainHidden)
            {
                Region->SetVisibility(false);
            }
            const int32 Blocks = RegionWidth * 16;
            Region->SetRelativeLocation(BridgeWire::ToUnreal(Pair.Key.X * Blocks, MinY, Pair.Key.Y * Blocks) * BridgeWire::BlockSize);
            for (int32 Layer = 0; Layer < McTerrain::LayerCount; ++Layer)
            {
                Region->SetMaterial(Layer, TerrainMaterials[Layer]);
            }
            const bool bAnimatedFoliageShadows = BridgeQuality::PresetTier() >= 4 && BridgeQuality::FoliageWindEnabled() &&
                Environment && Environment->Dimension == BridgeWire::EDimension::Overworld;
            Region->ApplyQualitySettings(BridgeQuality::OpaqueTerrainRayFoliage(), BridgeQuality::UsesRigidTerrainShadowCache(),
                bAnimatedFoliageShadows);
            TerrainRegions.Add(Pair.Key, Region);
        }
        LoadedSections -= Region->GetSectionCount();
        const bool bInvalidateShadow = Region->UpdateSections(MoveTemp(Pair.Value), RenderUploads);
        LoadedSections += Region->GetSectionCount();
        RegionCommits.Add({Pair.Key, Region, bInvalidateShadow});
    }
    CSV_CUSTOM_STAT(NearBridge, TerrainRegionsUploaded, RenderUploads.Num(), ECsvCustomStatOp::Set);
    if (!RenderUploads.IsEmpty())
    {
        ENQUEUE_RENDER_COMMAND(UploadMinecraftTerrainFrame)(
            [Uploads = MoveTemp(RenderUploads), bTrace = bTrace && !Traces.IsEmpty(), SubmitFrame](FRHICommandListImmediate& RHICmdList) mutable
            {
                TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_UploadTerrainFrameRT);
                for (auto& Upload : Uploads) Upload(RHICmdList);
                UE_CLOG(bTrace, LogTemp, Display, TEXT("Terrain render upload frame=%llu regions=%d."), SubmitFrame, Uploads.Num());
            });
    }
    int32 MarkedTerrainTransforms = 0;
    for (const FRegionCommit& Commit : RegionCommits)
    {
        UMcTerrainRegionComponent* Region = Commit.Region;
        if (Region->GetSectionCount() == 0)
        {
            TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_DestroyTerrainRegion);
            Region->DestroyComponent();
            TerrainRegions.Remove(Commit.Key);
        }
        else if (!Region->IsRegistered())
        {
            TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_RegisterTerrainRegion);
            Region->RegisterComponent();
        }
        else if (Commit.bInvalidateShadow)
        {
            TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_InvalidateTerrainTransform);
            Region->MarkRenderTransformDirty();
            ++MarkedTerrainTransforms;
        }
    }
    CSV_CUSTOM_STAT(NearBridge, TerrainTransformsMarked, MarkedTerrainTransforms, ECsvCustomStatOp::Set);

    // The render pipe sees UploadMinecraftTerrainFrame, Add/RemovePrimitive and then
    // the near-column audit/mask updates. The post-update clipmap tick follows this actor.
    bool bLightsChanged = false;
    TSet<FIntPoint> DroppedShellColumns;
    TSet<FIntPoint, DefaultKeyFuncs<FIntPoint>, TInlineSetAllocator<32>> CommittedColumns;
    for (auto& Pair : LightCommits)
    {
        if (bTrackOfflineChunks) CommittedColumns.Add(FIntPoint(Pair.Key.X, Pair.Key.Z));
        if (EndShellLod)
        {
            const FIntPoint Column(Pair.Key.X, Pair.Key.Z);
            if (TerrainColumns.Contains(Column)) EndShellLod->SetColumnLive(Column, true);
            else DroppedShellColumns.Add(Column);
        }
        // Separate lava emitters for geometry-aware clustering and native Lumen cards.
        TArray<BridgeWire::FSectionLight> LavaSources;
        for (int32 I = Pair.Value.Num() - 1; I >= 0; --I)
        {
            if (!Pair.Value[I].bLava) continue;
            LavaSources.Add(MoveTemp(Pair.Value[I]));
            Pair.Value.RemoveAtSwap(I, 1, EAllowShrinking::No);
            bLightsChanged = true;
        }
        if (LavaLighting)
        {
            LavaLighting->CommitSection(Pair.Key, MoveTemp(LavaSources));
        }
        RebuildSectionLightRects(Pair.Key, Pair.Value);
        if (Pair.Value.IsEmpty())
        {
            bLightsChanged |= SectionLights.Remove(Pair.Key) != 0;
        }
        else
        {
            SectionLights.Add(Pair.Key, MoveTemp(Pair.Value));
            bLightsChanged = true;
        }
    }
    for (FIntPoint Column : CommittedColumns)
    {
        RefreshOfflineClipmapColumn(Column);
    }
    // The live flag survives a budgeted unload until the last rendered section is gone.
    for (FIntPoint Column : DroppedShellColumns)
    {
        const int32 BaseY = MinY / 16;
        const FIntVector Base(Column.X, BaseY, Column.Y);
        const UMcTerrainRegionComponent* Region = TerrainRegions.FindRef(McTerrain::RegionOf(Base, RegionWidth));
        bool bHasMesh = false;
        for (int32 Y = BaseY; Region && Y < BaseY + Height / 16 && !bHasMesh; ++Y)
            bHasMesh = Region->HasSection(McTerrain::SlotOf(FIntVector(Column.X, Y, Column.Y), BaseY, RegionWidth));
        EndShellLod->SetColumnLive(Column, bHasMesh);
    }
    if (bLightsChanged)
    {
        NextPointLightUpdate = 0.0;
    }

    using FRenderMarker = FBridgePerfCommand::FRenderMarker;
    TArray<FRenderMarker> RenderMarkers;
    for (auto& Trace : Traces)
    {
        if (PerfCapture.Tracks(Trace.CaptureStamp)) RenderMarkers.Add({Trace.Token, Trace.BatchId});
        if (Trace.CaptureStamp.Counter != 0) PerfCapture.CommitEdit(SceneSerial, Trace.Token, Trace.CaptureStamp);
        UE_CLOG(bTrace, LogTemp, Display, TEXT("V27 terrain near commit scene=%u token=%llu section=%s sinceDescriptorMs=%.3f batch=%llu frame=%llu."),
            SceneSerial, Trace.Token, *Trace.Section.ToString(), (FPlatformTime::Seconds() - Trace.ReceivedAt) * 1000.0,
            Trace.BatchId, SubmitFrame);
    }
    if (!RenderMarkers.IsEmpty())
    {
        ENQUEUE_RENDER_COMMAND(RecordMinecraftTerrainEditAdoption)(
            [Capture = PerfCapture.GetRenderTiming(), Scene = SceneSerial, SubmitFrame, Markers = MoveTemp(RenderMarkers)](FRHICommandListImmediate&)
            {
                FBridgePerfCommand::MarkTerrainRender(Capture, Scene, SubmitFrame, Markers);
            });
    }

    for (const bool bUrgent : {true, false})
    {
        // Separate quotas reserve dispatch capacity for edits while allowing a bulk job to advance every tick.
        constexpr int32 NearDecodeJobs = 4;
        constexpr int32 BulkDecodeJobs = 24;
        const int32 MaxJobs = bUrgent ? NearDecodeJobs : BulkDecodeJobs;
        const int32 Budget = (bUrgent ? 2 : 6) * 1024 * 1024;
        int32 ActiveJobs = 0;
        int32 ActiveBytes = 0;
        for (const auto& Job : DecodeJobs)
        {
            if (Job.bUrgent == bUrgent)
            {
                ++ActiveJobs;
                ActiveBytes += Job.PayloadBytes;
            }
        }
        for (int32 Dispatched = 0; !PendingSections.IsEmpty() && ActiveJobs < MaxJobs &&
            (Dispatched == 0 || FPlatformTime::Seconds() < StopAt); ++Dispatched)
        {
            TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_DispatchDecode);
            const TPair<FIntVector, FPendingSection>* Next = nullptr;
            double NextScore = TNumericLimits<double>::Max();
            for (auto& Pair : PendingSections)
            {
                if (Pair.Value.bUrgent != bUrgent) continue;
                const double Score = bOptimizeNearBridge && CameraFrames > 0 ? PriorityScore(Pair.Key, Pair.Value.ReceivedAt) : 0.0;
                if (!Next || Score < NextScore || (Score == NextScore && Pair.Value.Token < Next->Value.Token))
                {
                    Next = &Pair;
                    NextScore = Score;
                }
            }
            if (!Next)
            {
                break;
            }
            const int32 Bytes = Next->Value.MeshBytes + Next->Value.LightBytes;
            if (ActiveJobs != 0 && ActiveBytes + Bytes > Budget)
            {
                break;
            }
            if (!DispatchTerrainDecode(Next->Key, RegionWidth, false)) return false;
            ++ActiveJobs;
            ActiveBytes += Bytes;
        }
    }
    return true;
}

bool ABridgeViewer::DispatchTerrainDecode(FIntVector Section, int32 RegionWidth, bool bEarly)
{
    FQueuedThreadPool* DecodePool = GThreadPool;
#if PLATFORM_WINDOWS
    if (FQueuedThreadPool* Dedicated = MinecraftVoxelClipmap::TerrainDecodePool()) DecodePool = Dedicated;
#endif
    FPendingSection* Next = &PendingSections.FindChecked(Section);
    const int32 Bytes = Next->MeshBytes + Next->LightBytes;
    const bool bUrgent = Next->bUrgent;
    const bool bOwnsPayload = !Next->OwnedPayload.IsEmpty();
    const uint8* Data = bOwnsPayload ? Next->OwnedPayload.GetData() : TerrainShm.Resolve(Next->Offset, Bytes);
    TArray<BridgeWire::FSectionLight> Lights;
    if (!Data || (!bOptimizeNearBridge &&
        !DecodeSectionLights({Data + Next->MeshBytes}, Next->LightBytes, SceneSerial, Section, Lights)))
    {
        UE_LOG(LogTemp, Warning, TEXT("Rejected invalid Minecraft section lights %s."), *Section.ToString());
        return false;
    }
    TArray<uint8> Payload;
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_CopyTerrainShm);
        if (bOwnsPayload)
        {
            OwnedTerrainBytes -= Next->OwnedPayload.Num();
            Payload = MoveTemp(Next->OwnedPayload);
        }
        else if (bOptimizeNearBridge) Payload.Append(Data, Bytes);
        else Payload.Append(Data + 12, Next->MeshBytes - 12);
    }
    const uint64 Revision = ++NextDecodeRevision;
    const int32 MeshBytes = Next->MeshBytes;
    const int32 LightBytes = Next->LightBytes;
    const uint64 Token = Next->Token;
    const double ReceivedAt = Next->ReceivedAt;
    const auto CaptureStamp = Next->CaptureStamp;
    const bool bTiming = PerfCapture.Tracks(CaptureStamp);
    if (bTrace && bUrgent)
    {
        int32 BulkQueued = 0;
        for (const auto& Pair : PendingSections)
        {
            BulkQueued += !Pair.Value.bUrgent;
        }
        UE_LOG(LogTemp, Display, TEXT("V27 terrain near dispatch scene=%u token=%llu section=%s bulkPending=%d sinceDescriptorMs=%.3f. early=%d"),
            SceneSerial, Token, *Section.ToString(), BulkQueued, (FPlatformTime::Seconds() - ReceivedAt) * 1000.0, bEarly ? 1 : 0);
    }
    if (!bOwnsPayload) ReleaseTerrainLease(Token); // Workers only see the detached body.
    PendingSections.Remove(Section);
    DecodingSections.Add(Section, Revision);
    const auto Cancelled = bOptimizeNearBridge ? MakeShared<TAtomic<bool>, ESPMode::ThreadSafe>(false)
        : TSharedPtr<TAtomic<bool>, ESPMode::ThreadSafe>();
    if (bTiming) PerfCapture.Mark(FBridgePerfCommand::EStage::EditDecodeDispatched, SceneSerial, Token, bEarly ? 1 : 0);
    DecodeJobs.Add({Section, Revision, Token, Bytes, bUrgent, ReceivedAt, CaptureStamp, Cancelled,
        AsyncPool(*DecodePool,
            [Section, MinSectionY = MinY / 16, RegionWidth, Scene = SceneSerial, MeshBytes, LightBytes,
                bWorkerDecodeLights = bOptimizeNearBridge, bTiming, Cancelled, Lights = MoveTemp(Lights), Payload = MoveTemp(Payload)]() mutable
            {
                FDecodedTerrainSection Result;
                if (Cancelled && Cancelled->Load()) return Result;
                if (bTiming) Result.DecodeStart = FPlatformTime::Cycles64();
                Result.Lights = MoveTemp(Lights);
                if (bWorkerDecodeLights)
                {
                    Result.bLightsValid = DecodeSectionLights({Payload.GetData() + MeshBytes}, LightBytes, Scene, Section, Result.Lights);
                }
                if (Result.bLightsValid)
                    Result.Geometry = DecodeSection(Section, MinSectionY, RegionWidth,
                        Payload.GetData() + (bWorkerDecodeLights ? 12 : 0), MeshBytes - 12, Cancelled.Get());
                if (bTiming) Result.DecodeEnd = FPlatformTime::Cycles64();
                return Result;
            },
            nullptr, bUrgent ? EQueuedWorkPriority::High : EQueuedWorkPriority::Normal)});
    return true;
}
