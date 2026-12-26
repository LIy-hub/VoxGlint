#pragma once

#include "CoreMinimal.h"
#include "Engine/Texture.h"
#include "RHIResources.h"
#include "ClipmapVoxyAtlas.generated.h"

namespace MinecraftVoxelClipmap
{
inline constexpr int32 VoxyAtlasModelsPerRow = 128;
inline constexpr int32 VoxyAtlasModelWidth = 48;
inline constexpr int32 VoxyAtlasModelHeight = 32;
inline constexpr int32 VoxyAtlasMips = 4;
inline constexpr int32 VoxyAtlasModelBytes = 8160;

struct FClipmapVoxyAtlasTile
{
    uint16 Slot;
    TSharedPtr<const TArray<uint8>, ESPMode::ThreadSafe> Rgba;
};

struct FClipmapVoxyAtlasReceipt : TSharedFromThis<FClipmapVoxyAtlasReceipt, ESPMode::ThreadSafe>
{
    enum class EState : uint8 { Pending, Ready, Failed };
    EState GetState() const { return State.Load(); }
    void Pump();

    TAtomic<EState> State{EState::Pending};
    TAtomic<bool> bPollQueued{false};
    FGPUFenceRHIRef Fence; // Render thread only.
};
}

UCLASS(Transient)
class UClipmapVoxyAtlas final : public UTexture
{
    GENERATED_BODY()

public:
    void Init();
    TSharedPtr<MinecraftVoxelClipmap::FClipmapVoxyAtlasReceipt, ESPMode::ThreadSafe> Upload(
        TArray<MinecraftVoxelClipmap::FClipmapVoxyAtlasTile>&& Tiles);
    int64 GetAllocatedBytes() const;

    FTextureResource* CreateResource() override;
    ETextureClass GetTextureClass() const override { return ETextureClass::TwoD; }
    EMaterialValueType GetMaterialType() const override { return MCT_Texture2D; }
    float GetSurfaceWidth() const override;
    float GetSurfaceHeight() const override { return float(Height); }
    float GetSurfaceDepth() const override { return 0.0f; }
    uint32 GetSurfaceArraySize() const override { return 0; }

private:
    int32 Height = 0;
};
