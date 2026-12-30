#include "BridgeWaterGridOwner.h"
#include "BridgeFluidMaterial.h"
#include "BridgeQuality.h"
#include "BridgeTerrainRegions.h"
#include "Engine/Texture2D.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "HAL/IConsoleManager.h"
#if !UE_BUILD_SHIPPING
#include "HAL/FileManager.h"
#include "Misc/CommandLine.h"
#include "Misc/FileHelper.h"
#include "Misc/Parse.h"
#include "BridgeFlowLab.inl"
#endif

namespace
{
    TAutoConsoleVariable<int32> CVarWaterFlowMap(TEXT("mc.WaterFlowMap"), 0,
        TEXT("0 original flow, 1 continuous flow, 2 flow and surface gradients"));
}

int32 FBridgeWaterGridOwner::FlowMode()
{
    return FMath::Clamp(CVarWaterFlowMap.GetValueOnGameThread(), 0, 2);
}

void FBridgeWaterGridOwner::CommitSection(FIntVector Section, uint64 Token)
{
    if (!HasLinkedFlow()) return;
    FluidTopology.Committed.Add(Section, Token);
    FluidTopology.Faces.Remove(Section);
    const FIntPoint Tile(Section.X, Section.Z);
    if (FluidTopology.Falls.Remove(Section)) ++WaterGridRevision;
    if (bFallsRequested || FluidTopology.Chunks.Contains(Tile)) DirtyWaterChunks.Add(Tile);
}

void FBridgeWaterGridOwner::RemoveSection(FIntVector Section)
{
    FluidTopology.Faces.Remove(Section);
    if (FluidTopology.Falls.Remove(Section)) ++WaterGridRevision;
    if (FluidTopology.Committed.Remove(Section)) DirtyWaterChunks.Add({Section.X, Section.Z});
}

// Decode on demand from the existing resident snapshot. The normal mesh
// worker does not allocate a second face stream for inactive consumers.
void FBridgeWaterGridOwner::RefreshFlowFaces(FIntPoint Origin, bool bFull, const FBridgeTerrainRegions& Regions, int32 Height)
{
    const int32 Width=BridgeQuality::TerrainRegionEdge();
    const int32 Mask=Width-1;
    // The anchor can sit 16 m from the camera. Cover the 48 m
    // waterfall search and its receiver halo, including intermediate spans.
    const int32 Pad=bFallsRequested ? 62 : 88;
    const FIntPoint Low((Origin.X+Pad)>>4,(Origin.Y+Pad)>>4);
    const FIntPoint High((Origin.X+271-Pad)>>4,(Origin.Y+271-Pad)>>4);
    if (bFull)
    {
        for (auto It=FluidTopology.Falls.CreateIterator();It;++It)
        {
            const auto K=It.Key();
            if (K.X<Low.X || K.Z<Low.Y || K.X>High.X || K.Z>High.Y) It.RemoveCurrent();
        }
        for (auto It=FluidTopology.Faces.CreateIterator();It;++It)
        {
            const auto K=It.Key();
            if (K.X<Low.X || K.Z<Low.Y || K.X>High.X || K.Z>High.Y) It.RemoveCurrent();
        }
    }
    for (int32 Z=Low.Y;Z<=High.Y;++Z)
    for (int32 X=Low.X;X<=High.X;++X)
    {
        const FIntPoint Chunk(X,Z);
        if (!bFull && !DirtyWaterChunks.Contains(Chunk)) continue;
        const auto* Snapshot=FluidTopology.Chunks.Find(Chunk);
        if (!Snapshot && !bFallsRequested) continue;
        const UMcTerrainRegionComponent* Region=Regions.FindRegion(McTerrain::RegionOf({X,0,Z},Width));
        if (!Region) continue;
        for (int32 Y=0;Y<(bFallsRequested ? Height/16 : Snapshot->Tokens.Num());++Y)
        {
            const FIntVector Key(X,FluidTopology.FirstSection+Y,Z);
            const uint64 Token=FluidTopology.Committed.FindRef(Key);
            const bool bTop=Snapshot && Snapshot->Tokens.IsValidIndex(Y) && Token &&
                Token==Snapshot->Tokens[Y] && !FluidTopology.Faces.Contains(Key);
            const bool bSide=bFallsRequested && Token && !FluidTopology.Falls.Contains(Key);
            if (!bTop && !bSide) continue;
            const auto* Layer=Region->ResidentWater(McTerrain::SlotOf(Key,FluidTopology.FirstSection,Width));
            if (!Layer || Layer->WetFaces.IsEmpty()) continue;
            TArray<BridgeFluid::FFlowFace> Batch;
            BridgeFluidFalls::FSection Segments;
            const FVector3f Offset(BridgeWire::ToUnreal((X&Mask)*16,Y*16,(Z&Mask)*16)*BridgeWire::BlockSize);
            for (const auto& Record:Layer->WetFaces)
            {
                const uint32* Words=Record.Data.Words;
                const uint8 Mode=uint8(Words[0]);
                const int32 First=int32(Record.Quad)*4;
                if (!Layer->Positions.IsValidIndex(First+3)) continue;
                const FVector3f* V=Layer->Positions.GetData()+First;
                const FVector3f N=FVector3f::CrossProduct(V[2]-V[0],V[1]-V[0]);
                if (((Mode>>2)&3)==2)
                {
                    if (bSide && Words[4]==0)
                    {
                        FVector3f Local[4];
                        uint8 Raw[16];
                        for (int32 L=0;L<4;++L) Local[L]=V[L]-Offset;
                        for (int32 I=0;I<16;++I) Raw[I]=uint8(Words[I/4]>>(8*(I%4)));
                        BridgeFluidFalls::Capture(Segments,Local,N.GetSafeNormal(),Raw);
                    }
                    continue;
                }
                if (!bTop || (Mode&3) || N.Z<=0) continue;
                const FVector3f C=((V[0]+V[1]+V[2]+V[3])*.25f-Offset)/float(BridgeWire::BlockSize);
                const int32 LX=FMath::FloorToInt(-C.Y), LZ=FMath::FloorToInt(C.X);
                const uint32 H=Words[2];
                const float Surface=(uint8(H)+uint8(H>>8)+uint8(H>>16)+uint8(H>>24))/256.f;
                const int32 LY=FMath::RoundToInt(C.Z-Surface);
                if (((LX|LY|LZ)&~15) || FMath::Abs(C.Z-LY-Surface)>=.025f) continue;
                Batch.Add({uint16(LX|(LZ<<4)|(LY<<8)),Mode,uint8(Words[1]),int8(Words[0]>>16),int8(Words[0]>>24),
                    {uint8(H),uint8(H>>8),uint8(H>>16),uint8(H>>24)},uint8(Words[3]),uint8(Words[1]>>24),uint8(Words[3]>>8),uint8(Words[4]>>8)});
            }
            if (!Batch.IsEmpty()) FluidTopology.Faces.Add(Key,MoveTemp(Batch));
            if (!Segments.IsEmpty())
            {
                FluidTopology.Falls.Add(Key,MoveTemp(Segments));
                ++WaterGridRevision;
            }
        }
    }
}

void FBridgeWaterGridOwner::ReleaseWaterFlow(UMaterialInstanceDynamic* WaterMaterial)
{
    if (WaterFlowTexture && WaterMaterial)
    {
        WaterMaterial->SetScalarParameterValue(TEXT("WaterFlowMode"), 0);
        BridgeFluid::RestoreTexture(*WaterMaterial, TEXT("WaterFlowField"));
    }
    WaterFlowTexture = nullptr;
    FluidTopology.Flow.Reset();
    if (!bFallsRequested && !bHabitatRequested && !FluidTopology.ProfileMode) FluidTopology.Faces.Empty();
    bWaterFlowInput = false;
    bFlowRequested = false;
}

#if !UE_BUILD_SHIPPING
void FBridgeWaterGridOwner::TickFlowLab()
{
    if (auto* Lab = FlowLab::Get(); Lab && bWaterGridReady)
        Lab->Tick(FluidTopology, WaterFlowTexture, WaterGridOrigin);
}
#endif

float FBridgeWaterGridOwner::MaterialClock(float Clock) const
{
#if !UE_BUILD_SHIPPING
    if (auto* Lab = FlowLab::Get(); Lab && Lab->bHold) return Lab->Clock;
#endif
    return Clock;
}

void FBridgeWaterGridOwner::BindFlow(UMaterialInstanceDynamic& Material) const
{
    bool bFlowReady = HasLinkedFlow() && bWaterGridReady && WaterFlowTexture && WaterFlowTexture->GetResource();
#if !UE_BUILD_SHIPPING
    if (auto* Lab = FlowLab::Get()) bFlowReady &= Lab->bReady;
#endif
    if (bFlowReady) Material.SetTextureParameterValue(TEXT("WaterFlowField"), WaterFlowTexture);
    Material.SetScalarParameterValue(TEXT("WaterFlowMode"), bFlowReady ? FlowMode() : 0);
}
