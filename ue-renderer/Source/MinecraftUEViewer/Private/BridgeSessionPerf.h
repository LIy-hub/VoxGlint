#pragma once
#include "CoreMinimal.h"

// GT owns frame assembly. RT publishes delayed samples tagged with the originating view.
namespace BridgeSessionPerf
{
    void Start();
    void Stop();
    bool Enabled();
    void Mark(const TCHAR* Next);
    void State(uint32 Scene, bool World, bool Play, FVector Position, int32 Sections, int32 Pending, uint64 Camera);
    void LightCounts(int32 Points, int32 Lava, int32 Clusters, int32 Api, int32 Held, int32 Lightning, int32 GlassPlanes);
    void Climate(float Overcast, float Thunder);
    void Settings(const FString& Text);
    void Lighting(uint64 Source, FString Data);
    void GpuPasses(uint64 Source, FString Data);
    void RtStages(uint64 Source, double TPreView, double TPreBase, double TPostBase, double TPrePost, double TPostView);
    void GPU(uint64 Source, const uint64* Stamps);
    void Submit(bool bBegin);
    void Milestone(const TCHAR* Name);
}
