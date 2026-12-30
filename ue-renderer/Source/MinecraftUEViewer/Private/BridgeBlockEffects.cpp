#include "BridgeViewer.h"

#include "Camera/CameraActor.h"

bool ABridgeViewer::ApplyCrackAtlas(BridgeWire::FReader Reader, int32 Size)
{
    return SceneEffects.ApplyCrackAtlas({*this, SceneState.Serial(), MinY, Height, bTrace}, Reader, Size);
}

bool ABridgeViewer::ApplyCrackUpdate(BridgeWire::FReader Reader, int32 Size)
{
    return SceneEffects.ApplyCrackUpdate({*this, SceneState.Serial(), MinY, Height, bTrace}, Reader, Size);
}

void ABridgeViewer::TickBlockEffects()
{
    const auto HasSection = [this](const FIntVector& Section) { return HasTerrainSection(Section); };
    SceneEffects.DrawBlockSelectionOutline({*this, SceneState.Serial(), MinY, Height, bTrace}, McState, bHasMcState,
        [this]() { return HudState.IsOpaque(); }, ControlShm,
        [this]() { return Camera != nullptr; },
        [this]() { return Camera ? Camera->GetActorLocation() : CameraBasePosUE; }, HasSection);
    SceneEffects.PresentCracks(HasSection);
}

void ABridgeViewer::DropBlockEffects(const FIntPoint& Column)
{
    SceneEffects.DropBlockEffects(Column);
}

void ABridgeViewer::ResetBlockEffects()
{
    SceneEffects.ResetBlockEffects();
}
