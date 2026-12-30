#pragma once

#include "CoreMinimal.h"
#include "BridgePerfCommand.h"

namespace BridgeDynamic
{
    constexpr uint32 BakedPoseFlag = 0x80000000u;

    struct FVertex
    {
        FVector3f Position;
        FVector3f Normal;
        FVector2f UV;
        FColor Color;
        uint8 Light;
        uint8 Overlay;
        uint8 Glint;
    };

    struct FMesh
    {
        uint64 MaterialKey = 0;
        FBox3f Bounds{ForceInit};
        TArray<FVertex> Vertices;
        TArray<int32> Indices;
        bool bWaterSprites = false;
    };

    struct FInstance
    {
        uint32 Mesh;
        uint32 PartId;
        FVector Position;
        FQuat Rotation;
        float Scale;

        bool operator==(const FInstance& Other) const
        {
            return Mesh == Other.Mesh && Position == Other.Position && Rotation == Other.Rotation && Scale == Other.Scale;
        }
    };

    struct FBatch
    {
        float VerticalFov = 0;
        double ReceivedAt = 0;
        double SampleAt = 0;
        FBridgePerfCommand::FStamp CaptureStamp;
        TArray<FInstance> Instances;
    };

    // One presentation timeline for every part in a world snapshot.
    struct FWorldPlayback
    {
        double PreviousSample = 0;
        double LastPresentedAt = 0;
        double Deadline = 0;
        double Delay = 0;
        bool bTimed = false;

        bool Advance(double SampleAt, double ReceivedAt, double Now);
    };

    struct FRigidMotion
    {
        struct FPoseKey
        {
            FVector Position;
            FQuat Rotation;
            float Scale;
            double At;
        };

        FInstance To{};
        double TargetAt = 0;
        FPoseKey History[3]{};
        int32 Count = 0;
        bool bRayTracing = false;
        uint64 MaterialKey = 0;

        void Push(const FInstance& Pose, const FWorldPlayback& Clock, bool bContinuous);
        FInstance Sample(double Now) const;
    };

    struct FSpace
    {
        TMap<uint32, FMesh> Meshes;
        TOptional<FBatch> Pending;
        TMap<uint64, TArray<FInstance>> Presented;
        TMap<uint32, FRigidMotion> Rigid;
        TArray<uint32> PartOrder;
        double LastBatchAt = 0;
        FWorldPlayback Playback;
        double NextRigidTrace = 0;
        int32 ResidentVertices = 0;
        int32 LastInstances = 0;
        uint32 MeshFrames = 0;
        uint32 BatchFrames = 0;
        uint32 PresentedScene = 0;
        uint32 RigidUploads = 0;
        uint32 RigidTransformUpdates = 0;
        uint32 RigidSnaps = 0;
    };

    struct FTextureUpload
    {
        uint32 Id = 0;
        int32 Width = 0;
        int32 Height = 0;
        int32 NextRow = 0;
        TArray<uint8> Pixels;
    };
}
