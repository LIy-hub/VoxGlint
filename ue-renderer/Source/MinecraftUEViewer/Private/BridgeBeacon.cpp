#include "BridgeViewer.h"

bool ABridgeViewer::ApplyBeaconBeam(BridgeWire::FReader Reader, int32 Size)
{
    return SceneEffects.ApplyBeaconBeam({*this, SceneState.Serial(), MinY, Height, bTrace}, Reader, Size);
}

void ABridgeViewer::PresentBeaconBeams()
{
    SceneEffects.PresentBeaconBeams([this]() { return WeatherSim.Climate.Clock(); },
        [this](const FIntVector& Section) { return !RegionOwner.IsHiddenForSpace() && HasTerrainSection(Section); });
}

void ABridgeViewer::ResetBeaconBeams()
{
    SceneEffects.ResetBeaconBeams();
}
