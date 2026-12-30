#include "BridgeSceneEffects.h"
#include "GameFramework/Actor.h"

#include "Materials/MaterialInstanceDynamic.h"
#include "ProceduralMeshComponent.h"

namespace
{
    struct FBeamMesh
    {
        TArray<FVector> Positions;
        TArray<int32> Indices;
        TArray<FVector2D> UVs;
        TArray<FVector2D> Offsets;
        TArray<FColor> Colors;

        void AddSegment(int32 Bottom, int32 Height, FColor Color, bool bCore)
        {
            const double Radius = (bCore ? 0.20 : 0.25) * BridgeWire::BlockSize;
            const FVector2D CoreCorners[] = {{Radius, 0}, {0, Radius}, {-Radius, 0}, {0, -Radius}};
            const FVector2D GlowCorners[] = {{Radius, -Radius}, {Radius, Radius}, {-Radius, Radius}, {-Radius, -Radius}};
            const FVector2D* Corners = bCore ? CoreCorners : GlowCorners;
            Color.A = bCore ? 255 : 32;
            for (int32 Side = 0; Side < 4; ++Side)
            {
                const int32 First = Positions.Num();
                const FVector2D A = Corners[Side], B = Corners[(Side + 1) % 4];
                const double Z0 = Bottom * BridgeWire::BlockSize;
                const double Z1 = (Bottom + Height) * BridgeWire::BlockSize;
                Positions.Append({{A.X, A.Y, Z0}, {B.X, B.Y, Z0}, {B.X, B.Y, Z1}, {A.X, A.Y, Z1}});
                Indices.Append({First, First + 1, First + 2, First, First + 2, First + 3});
                UVs.Append({{0, double(Bottom)}, {1, double(Bottom)}, {1, double(Bottom + Height)}, {0, double(Bottom + Height)}});
                Offsets.Append({A, B, B, A});
                Colors.Append({Color, Color, Color, Color});
            }
        }
    };
}

bool FBridgeSceneEffects::ApplyBeaconBeam(const FInput& Input, BridgeWire::FReader Reader, int32 Size)
{
    using namespace BridgeWire;
    if (Size < BeaconBeamHeaderBytes)
    {
        return false;
    }
    if (Reader.U32() != Input.SceneSerial || Input.Height == 0)
    {
        return true;
    }
    const FIntVector Base{Reader.I32(), Reader.I32(), Reader.I32()};
    const int32 Count = Reader.U16();
    constexpr int64 WorldLimit = 32000000;
    if (Count > Input.Height || Size != BeaconBeamHeaderBytes + Count * BeaconSegmentBytes ||
        FMath::Abs(int64(Base.X)) > WorldLimit || FMath::Abs(int64(Base.Z)) > WorldLimit ||
        Base.Y < Input.MinY || Base.Y >= Input.MinY + Input.Height)
    {
        return false;
    }

    if (Count == 0)
    {
        TObjectPtr<UProceduralMeshComponent> Component;
        if (BeaconBeams.RemoveAndCopyValue(Base, Component))
        {
            Component->DestroyComponent();
        }
        return true;
    }

    FBeamMesh Core, Glow;
    int32 Bottom = 0;
    for (int32 I = 0; I < Count; ++I)
    {
        const int32 SegmentHeight = Reader.U16();
        const uint32 RGB = Reader.U32();
        const int32 RemainingHeight = I == Count - 1 ? BeaconTailBlocks : Input.MinY + Input.Height - Base.Y - Bottom;
        if (SegmentHeight < 1 || SegmentHeight > RemainingHeight || RGB > 0xFFFFFFu)
        {
            return false;
        }
        const FColor Tint(uint8(RGB >> 16), uint8(RGB >> 8), uint8(RGB));
        Core.AddSegment(Bottom, SegmentHeight, Tint, true);
        Glow.AddSegment(Bottom, SegmentHeight, Tint, false);
        Bottom += SegmentHeight;
    }
    if (!BeaconBeamMaterial)
    {
        UMaterialInterface* Material = LoadObject<UMaterialInterface>(nullptr, TEXT("/Game/Bridge/M_McBeaconBeam.M_McBeaconBeam"));
        if (!Material)
        {
            return true;
        }
        BeaconBeamMaterial = UMaterialInstanceDynamic::Create(Material, &Input.Owner);
    }
    TObjectPtr<UProceduralMeshComponent>& Component = BeaconBeams.FindOrAdd(Base);
    if (!Component)
    {
        Component = NewObject<UProceduralMeshComponent>(&Input.Owner);
        Component->SetupAttachment(Input.Owner.GetRootComponent());
        Component->SetRelativeLocation(ToUnreal(Base.X + 0.5, Base.Y, Base.Z + 0.5) * BlockSize);
        Component->SetCollisionEnabled(ECollisionEnabled::NoCollision);
        Component->SetCastShadow(false);
        Component->SetVisibleInRayTracing(false);
        Component->SetReceivesDecals(false);
        Component->bNeverDistanceCull = true;
        Component->bAllowCullDistanceVolume = false;
        Component->SetVisibility(false);
        Component->SetMaterial(0, BeaconBeamMaterial);
        Component->SetMaterial(1, BeaconBeamMaterial);
        Component->RegisterComponent();
    }
    Component->CreateMeshSection(0, Core.Positions, Core.Indices, {}, Core.UVs, Core.Offsets, {}, {}, Core.Colors, {}, false);
    Component->CreateMeshSection(1, Glow.Positions, Glow.Indices, {}, Glow.UVs, Glow.Offsets, {}, {}, Glow.Colors, {}, false);
    UE_CLOG(Input.bTrace, LogTemp, Display, TEXT("BeaconBeam scene=%u pos=(%d,%d,%d) segments=%d height=%d active=%d."),
        Input.SceneSerial, Base.X, Base.Y, Base.Z, Count, Bottom, BeaconBeams.Num());
    return true;
}

void FBridgeSceneEffects::PresentBeaconBeams(TFunctionRef<float()> ReadClock,
    TFunctionRef<bool(const FIntVector&)> IsVisible)
{
    if (BeaconBeams.IsEmpty())
    {
        return;
    }
    BeaconBeamMaterial->SetScalarParameterValue(TEXT("BeamTime"), ReadClock());
    for (const auto& Beam : BeaconBeams)
    {
        const FIntVector Section(Beam.Key.X >> 4, Beam.Key.Y >> 4, Beam.Key.Z >> 4);
        Beam.Value->SetVisibility(IsVisible(Section));
    }
}

void FBridgeSceneEffects::ResetBeaconBeams()
{
    for (const auto& Beam : BeaconBeams)
    {
        Beam.Value->DestroyComponent();
    }
    BeaconBeams.Reset();
}
