#pragma once

#include "CoreMinimal.h"
#include "Async/Future.h"
#include "BridgeWaterBoundaryBuildTicket.h"
#include "UObject/StrongObjectPtr.h"

class UTexture2D;

// A one-block edge of an actual near water quad, ordered along the chunk border.
struct FBridgeWaterTintEdge
{
    FIntPoint Corner;
    int32 BaseY = 0;
    int32 Side = 0; // X-, X+, Z-, Z+
    FVector2f Top;
    FColor First, Last;

    bool operator==(const FBridgeWaterTintEdge&) const = default;
};

class FBridgeWaterBoundaryTint
{
public:
    static void Append(TArray<FBridgeWaterTintEdge>& Edges, const FIntVector& Section, const FBox3f& Bounds,
        const FVector3f* Vertices, const FColor* Colors);

    void CommitSection(const FIntVector& Section, TArray<FBridgeWaterTintEdge>&& Edges);
    void RemoveSection(const FIntVector& Section);
    void Reset();
    void Update(const TMap<FIntPoint, uint32>& NearMasks, uint64 MaskRevision, FIntPoint Origin, int32 MinY);

    UTexture2D* GetTexture() const { return Texture.Get(); }
    const FLinearColor& GetInfo() const { return Info; }
    const FLinearColor& GetBounds() const { return Bounds; }

private:
    friend class FBridgeWaterBoundaryTintTest;
    using FEdges = TSharedPtr<const TArray<FBridgeWaterTintEdge>, ESPMode::ThreadSafe>;
    struct FAtlas
    {
        TArray<FLinearColor> Pixels;
        FLinearColor Info{0, 0, 0, 0}, Bounds{0, 0, 0, 0};
        int32 Edges = 0;
        uint64 BuildReceipt = 0;
    };
    static FAtlas Build(TMap<FIntVector, FEdges> Sections, TMap<FIntPoint, uint32> NearMasks,
        FIntPoint Origin, int32 MinY, uint64 BuildReceipt);

    TMap<FIntVector, FEdges> Sections;
    TFuture<FAtlas> Building;
    TStrongObjectPtr<UTexture2D> Texture;
    FLinearColor Info{0, 0, 0, 0}, Bounds{0, 0, 0, 0};
    int32 ActiveEdges = 0;
    BridgeWaterBoundary::FBuildTicket BuildTicket;
    uint64 Revision = 0, QueuedRevision = 0, QueuedMaskRevision = 0;
    double NextBuild = 0.0;
};
