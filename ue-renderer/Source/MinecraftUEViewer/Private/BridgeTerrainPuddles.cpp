#include "BridgeViewer.h"
#include "BridgeUdwWeather.h"
#include "Engine/Texture2D.h"
#include "Materials/MaterialInstanceDynamic.h"

void ABridgeViewer::UpdateTerrainFabWeatherTextures()
{
    const bool bUseFab = FBridgeUdwWeather::IsRequested() && UdwWeather && UdwWeather->IsFab();
    TerrainWeatherBinding.Reconcile(bUseFab, [this](bool bFab)
    {
        check(TerrainMaterials.Num() == McTerrain::LayerCount);
        const auto Update = [bFab](UMaterialInstanceDynamic& Material, const TCHAR* Parameter,
            const TCHAR* Enabled, const TCHAR* Path)
        {
            UTexture2D* Texture = bFab ? LoadObject<UTexture2D>(nullptr, Path, nullptr, LOAD_NoWarn) : nullptr;
            UE_CLOG(bFab && !Texture, LogTemp, Warning,
                TEXT("VoxGlint weather texture unavailable, using procedural detail: %s"), Path);
            // Always replace the old texture, even on a failed backend change.
            Material.SetTextureParameterValue(Parameter, Texture ? Texture :
                LoadObject<UTexture2D>(nullptr, TEXT("/Engine/EngineResources/Gray.Gray")));
            Material.SetScalarParameterValue(Enabled, Texture ? 1.0f : 0.0f);
            return Texture != nullptr;
        };
        return BridgeScene::FWeatherTextures{
            Update(*TerrainMaterials[McTerrain::Solid], TEXT("TerrainFabSnowNormal"), TEXT("TerrainFabSnowNormalValid"),
                TEXT("/Game/UltraDynamicSky/Textures/Weather/Snow_Normal.Snow_Normal")),
            Update(*TerrainMaterials[McTerrain::Translucent], TEXT("TerrainFabGlassDroplets"), TEXT("TerrainFabGlassDropletsValid"),
                TEXT("/Game/UltraDynamicSky/Textures/Weather/WaterDroplets_Small.WaterDroplets_Small"))};
    });
}

FBridgeSurfaceWetness::FMoisture ABridgeViewer::SampleTerrainMoisture(const FVector& PositionMC) const
{
    return Wetness.SampleTerrainMoisture(PositionMC, [this](int32 X, int32 Z, int32& TopY, uint8& Type)
    {
        return SamplePrecipColumn(X, Z, TopY, Type);
    });
}
