#pragma once

#include "CoreMinimal.h"
#include "BridgeWire.h"
#include "BridgeShmProtocol.h"
#include "Templates/Function.h"
#include "BridgeSceneEffects.generated.h"

class AActor;
class UMaterialInterface;
class UMaterialInstanceDynamic;
class UProceduralMeshComponent;

// GT scene effects owner. Held by a reflected Viewer UPROPERTY; all
// mesh/material refs retain their original GC reachability and Actor Outer.
USTRUCT()
struct FBridgeSceneEffects
{
    GENERATED_BODY()

public:
    struct FInput
    {
        AActor& Owner;
        uint32 SceneSerial;
        int32 MinY;
        int32 Height;
        bool bTrace;
    };

    bool ApplyCrackAtlas(const FInput& Input, BridgeWire::FReader Reader, int32 Size);
    bool ApplyCrackUpdate(const FInput& Input, BridgeWire::FReader Reader, int32 Size);
    bool ApplyBeaconBeam(const FInput& Input, BridgeWire::FReader Reader, int32 Size);

    void DrawBlockSelectionOutline(const FInput& Input, const BridgeShm::FMcToUeState& McState,
        bool bHasMcState, TFunctionRef<bool()> IsHudOpaque, BridgeShm::FControlShmClient& ControlShm,
        TFunctionRef<bool()> HasCamera, TFunctionRef<FVector()> ReadEye,
        TFunctionRef<bool(const FIntVector&)> HasTerrainSection);
    void PresentCracks(TFunctionRef<bool(const FIntVector&)> HasTerrainSection);
    void PresentBeaconBeams(TFunctionRef<float()> ReadClock,
        TFunctionRef<bool(const FIntVector&)> IsVisible);

    void DropBlockEffects(const FIntPoint& Column);
    void ResetBlockEffects();
    void ResetBeaconBeams();

private:
    void RemoveCrack(const FIntVector& Block);

    BridgeShm::FSelectionOutline SelectionOutline{};
    uint64 SelectionOutlineSequence = 0;
    FIntVector LastSelectionOutlineBlock = FIntVector(INT32_MIN, INT32_MIN, INT32_MIN);
    uint32 LastSelectionOutlineRevision = MAX_uint32;
    int32 LastSelectionOutlineEdgeCount = -1;
    FVector LastSelectionOutlineEye = FVector(DBL_MAX, DBL_MAX, DBL_MAX);

    UPROPERTY()
    TObjectPtr<UMaterialInterface> SelectionOutlineMaterial;
    UPROPERTY()
    TObjectPtr<UProceduralMeshComponent> SelectionOutlineMesh;
    UPROPERTY()
    TArray<TObjectPtr<UMaterialInstanceDynamic>> CrackMaterials;
    UPROPERTY()
    TMap<FIntVector, TObjectPtr<UProceduralMeshComponent>> CrackMeshes;

    struct FCrackState
    {
        int32 SourceId;
        uint8 Stage;
    };
    TMap<FIntVector, FCrackState> Cracks;

    UPROPERTY()
    TMap<FIntVector, TObjectPtr<UProceduralMeshComponent>> BeaconBeams;
    UPROPERTY()
    TObjectPtr<UMaterialInstanceDynamic> BeaconBeamMaterial;
};
