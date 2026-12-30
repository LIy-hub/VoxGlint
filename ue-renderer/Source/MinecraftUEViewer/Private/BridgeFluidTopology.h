#pragma once

#include "CoreMinimal.h"
#include "BridgeWire.h"
#include "BridgeFluidFalls.h"

class UTexture2D;

namespace BridgeFluid
{
    struct FSurface
    {
        uint32 Cell = 0;
        uint16 Group = 0;
        uint8 Open = 0;
        // Assigned locally, never transmitted. A dry interval or a change
        // of compatible group revokes history even within one render frame.
        uint16 History=0;
        // Local only. Cleared and re-derived from committed face evidence.
        uint8 WavePreset=0;
        bool operator==(const FSurface& B) const
        {
            return Cell==B.Cell && Group==B.Group && Open==B.Open;
        }
        int32 Height64() const { return (Cell & 2047u) * 64 + ((Cell >> 11) & 63u); }
    };

    // Allocated only on wet chunks. A second plane exists only where needed.
    struct FChunk
    {
        TArray<FSurface> Top, Lower;
        TArray<uint64> Tokens; // relative to dimension minimum, zero while terrain is dirty
        bool operator==(const FChunk&) const = default;
        void MatchHistory(const FChunk* Previous,uint16 Serial);
        bool Decode(BridgeWire::FReader Reader, int32 Bytes, TConstArrayView<uint32> Cells, int32 WorldHeight, bool bLinked = false);
    };

    struct FFlowFace
    {
        uint16 Local; // x | z << 4 | y << 8
        uint8 Flags, Strength;
        int8 DX, DZ;
        uint8 Corners[4];
        uint8 Drop;
        uint8 Blocked = 0, Impact = 0;
        uint8 WavePreset=0;
    };

    struct FVelocityDomain;

    struct FVelocitySample
    {
        FVector2D Velocity = FVector2D::ZeroVector;
        uint8 Targets = 0; // two bits per direction, 0 wall or destination page + 1
        uint8 Layer = 0;
    };

    struct FVelocityField
    {
        static constexpr int32 Width=96, Page=Width*Width;
        FIntPoint Origin=FIntPoint::ZeroValue;
        // CPU view uses exactly the same signed six-bit samples as the GPU.
        TArray<FVector4f> Packed;
        TArray<uint32> Connectivity; // actual level in the high bits, low byte is reachable pages
        TArray<int32> Active;
        bool Sample(FIntPoint Block, int32 Layer, int32 Height64, FVector2D UV, FVelocitySample& Out) const;
        void Upload(UTexture2D& Texture) const;
        void Reset() { Packed.Empty(); Connectivity.Empty(); Active.Empty(); }
    };

    struct FTopology
    {
        TMap<FIntPoint, FChunk> Chunks;
        TMap<FIntVector,uint64> Committed;
        TMap<FIntVector,TArray<FFlowFace>> Faces;
        TMap<FIntVector,BridgeFluidFalls::FSection> Falls;
        void BuildDomain(FIntPoint Origin, FVelocityDomain& Domain, FVelocityField& Field,
                         const FIntRect* Clip=nullptr, int32 BlockY=0) const;
        void ReconstructFlow(FIntPoint Origin, TArray<FVector4f>& Pixels, FVelocityField* Field=nullptr) const;
        void BuildFlow(UTexture2D& Texture, FIntPoint Origin);
        FVelocityField Flow;
        // Water-grid adapter. Unknown compatibility groups keep their
        // original face rendering and never acquire vanilla water behaviour.
        static constexpr uint16 WaterGroup = 1;
        // Called only on changes, before acquiring a water-only velocity field.
        bool HasWaterInput(FIntPoint Origin) const;
        bool HasFlow(FIntPoint Center, int32 Radius, double EyeY) const;
        bool Velocity(const FVector& Position, uint16 Group, FVector2D& Out) const;
        void AdvanceHistory(TSet<FIntPoint>& Dirty);
        uint16 HistorySerial=0;
        bool bClearHistory=false;
        uint8 ProfileMode=0;
        FIntRect ProfileArea{0,0,0,0};
        bool AcceptsWaves(const FSurface& S) const
        {
            return S.Group==WaterGroup || (bLinked && ProfileMode && S.Group>1 && S.WavePreset);
        }
        void MatchProfiles(FIntPoint Chunk);
        int32 FirstSection = 0;
        bool bLinked = false;
        bool Ready(FIntPoint Chunk, const FChunk& Data, FSurface Surface) const;
        FSurface Get(FIntPoint P, int32 Layer) const;
        uint8 Edges(FIntPoint P, FSurface Surface) const;
        void Upload(UTexture2D& Texture, FIntPoint Origin, const FIntRect& Dirty) const;
    };
}
