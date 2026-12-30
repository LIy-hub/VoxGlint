#include "BridgeOfflineTerrainState.h"
#if PLATFORM_WINDOWS || PLATFORM_MAC
#include "VoxelClipmapActor.h"
#endif

AVoxelClipmapActor* FBridgeOfflineTerrainState::Actor() const
{
#if PLATFORM_WINDOWS || PLATFORM_MAC
    return WeakActor.Get();
#else
    return nullptr;
#endif
}
bool FBridgeOfflineTerrainState::HasActor() const
{
#if PLATFORM_WINDOWS || PLATFORM_MAC
    return WeakActor.IsValid();
#else
    return false;
#endif
}
void FBridgeOfflineTerrainState::SetActor(AVoxelClipmapActor* InActor)
{
#if PLATFORM_WINDOWS || PLATFORM_MAC
    WeakActor = InActor;
#else
    (void)InActor;
#endif
}

void FBridgeOfflineTerrainState::Unload()
{
#if PLATFORM_WINDOWS || PLATFORM_MAC
    if (AVoxelClipmapActor* Current = WeakActor.Get())
    {
        Current->SetVoxelSource(nullptr);
        Current->Destroy();
        UE_LOG(LogTemp, Display, TEXT("Clipmap unloaded: scene=%u"), WorldEpoch);
    }
    WeakActor.Reset();
#endif
}
