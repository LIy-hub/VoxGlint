#include "BridgeGlassLighting.h"

#include "ColoredTransmission.h"
#include "Engine/World.h"
#include "TextureResource.h"
#include "Engine/Texture2D.h"
#include "GameFramework/Actor.h"
#include "HAL/IConsoleManager.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "RHIGlobals.h"

#include <algorithm>

DEFINE_LOG_CATEGORY_STATIC(LogMinecraftGlassLighting, Log, All);

namespace
{
    constexpr int32 TextureWidth = 512;
    constexpr float BlockCm = float(BridgeWire::BlockSize);

    TAutoConsoleVariable<int32> GlassLightingEnabled(TEXT("mcue.Glass.Lighting"), 0,
        TEXT("Enable native direct light filtering by streamed glass volumes (0=off by default, 1=on)."));

    float Extinction(float T, float ReferenceDepth)
    {
        // Reserve a negative value for exact zero transmission through any positive thickness.
        return T == 0.f ? -1.f : float(FMath::Min(1.e30, -FMath::Log2(double(T)) / double(ReferenceDepth)));
    }

    FIntPoint PlanarAxes(int32 Normal)
    {
        return FIntPoint((Normal + 1) % 3, (Normal + 2) % 3);
    }
}

bool FBridgeGlassLighting::Receive(const FIntVector& Section, BridgeWire::FReader Reader, int32 Size, bool bDefer)
{
    using namespace BridgeWire;
    if (Size < SectionGlassHeaderBytes - 16)
    {
        return false;
    }
    const uint16 Part = Reader.U16();
    const uint16 Parts = Reader.U16();
    const uint16 MaterialCount = Reader.U16();
    const uint16 BoxCount = Reader.U16();
    if (Parts == 0 || Parts > MaxGlassParts || Part >= Parts || MaterialCount > MaxGlassPartEntries ||
        BoxCount > MaxGlassPartEntries || Size != SectionGlassHeaderBytes - 16 +
            MaterialCount * GlassMaterialBytes + BoxCount * GlassBoxBytes ||
        (BoxCount == 0 && (Part != 0 || Parts != 1 || MaterialCount != 0)))
    {
        return false;
    }

    TArray<FVector3f> Materials;
    Materials.Reserve(MaterialCount);
    for (uint16 I = 0; I < MaterialCount; ++I)
    {
        const float R = Reader.Float();
        const float G = Reader.Float();
        const float B = Reader.Float();
        const float Depth = Reader.Float();
        if (!(R >= 0.f && R <= 1.f && G >= 0.f && G <= 1.f && B >= 0.f && B <= 1.f &&
            Depth > 0.f && FMath::IsFinite(Depth)))
        {
            return false;
        }
        Materials.Emplace(Extinction(R, Depth), Extinction(G, Depth), Extinction(B, Depth));
    }

    TArray<FVolume> Volumes;
    Volumes.Reserve(BoxCount);
    for (uint16 I = 0; I < BoxCount; ++I)
    {
        const uint16 Cell = Reader.U16();
        const uint16 Material = Reader.U16();
        const float X0 = Reader.Float(), Y0 = Reader.Float(), Z0 = Reader.Float();
        const float X1 = Reader.Float(), Y1 = Reader.Float(), Z1 = Reader.Float();
        if (Cell >= 4096 || Material >= MaterialCount ||
            !FMath::IsFinite(X0) || !FMath::IsFinite(Y0) || !FMath::IsFinite(Z0) ||
            !FMath::IsFinite(X1) || !FMath::IsFinite(Y1) || !FMath::IsFinite(Z1) ||
            !(X0 < X1 && Y0 < Y1 && Z0 < Z1))
        {
            return false;
        }
        if (Materials[Material] != FVector3f::ZeroVector)
        {
            const float X = Cell & 15u;
            const float Y = (Cell >> 4u) & 15u;
            const float Z = (Cell >> 8u) & 15u;
            Volumes.Add({FVector3f(Z + Z0, -(X + X1), Y + Y0), FVector3f(Z + Z1, -(X + X0), Y + Y1), Materials[Material]});
        }
    }

    if (Parts > 1)
    {
        FPendingSection* State = Pending.Find(Section);
        if (Part == 0)
        {
            State = &Pending.Add(Section, FPendingSection{0, Parts, {}});
        }
        if (!State || State->Parts != Parts || State->Next != Part)
        {
            return false;
        }
        State->Volumes.Append(MoveTemp(Volumes));
        if (++State->Next < Parts)
        {
            return true;
        }
        Volumes = MoveTemp(State->Volumes);
    }
    Pending.Remove(Section);

    if (bDefer)
    {
        AwaitingMesh.Add(Section, MoveTemp(Volumes));
    }
    else
    {
        AwaitingMesh.Remove(Section);
        Staged.Remove(Section);
        SetSection(Section, MoveTemp(Volumes));
    }
    return true;
}

void FBridgeGlassLighting::BindDeferredSection(const FIntVector& Section)
{
    TArray<FVolume> Volumes;
    if (AwaitingMesh.RemoveAndCopyValue(Section, Volumes))
    {
        Staged.Add(Section, MoveTemp(Volumes));
    }
}

void FBridgeGlassLighting::CommitDeferredSection(const FIntVector& Section)
{
    TArray<FVolume> Volumes;
    if (Staged.RemoveAndCopyValue(Section, Volumes))
    {
        SetSection(Section, MoveTemp(Volumes));
    }
}

void FBridgeGlassLighting::SetSection(const FIntVector& Section, TArray<FVolume>&& Volumes)
{
    if (Volumes.IsEmpty())
    {
        if (Sections.Remove(Section)) ++Revision;
    }
    else if (const TArray<FVolume>* Old = Sections.Find(Section); !Old || *Old != Volumes)
    {
        Sections.Add(Section, MoveTemp(Volumes));
        ++Revision;
    }
}

void FBridgeGlassLighting::Drop(const FIntVector& Section)
{
    Pending.Remove(Section);
    AwaitingMesh.Remove(Section);
    Staged.Remove(Section);
    if (Sections.Remove(Section)) ++Revision;
}

void FBridgeGlassLighting::Reset()
{
    if (PublishedScene)
    {
        ENQUEUE_RENDER_COMMAND(RemoveTransmission)([Scene = PublishedScene](FRHICommandListImmediate&)
        {
            SetColoredTransmission(Scene, nullptr, FVector::ZeroVector, 1, 0, FBox3f(ForceInit));
        });
        PublishedScene = nullptr;
    }
    Previous.Reset();
    BuiltRevision = MAX_uint64;
    PackedPlanes = 0;
    Sections.Reset();
    Pending.Reset();
    AwaitingMesh.Reset();
    Staged.Reset();
    Nodes.Reset();
    VolumeTexture.Reset();
    bReportedVolumeLimit = false;
    ++Revision;
}

void FBridgeGlassLighting::BuildNodes(FVolume* Begin, FVolume* End, FVolume* Root)
{
    FBox3f Bounds(ForceInit);
    FBox3f Centers(ForceInit);
    for (const FVolume* It = Begin; It != End; ++It)
    {
        Bounds += It->Min;
        Bounds += It->Max;
        Centers += It->Min * 0.5f + It->Max * 0.5f;
    }
    const int32 Index = Nodes.AddDefaulted();
    Nodes[Index].Bounds = Bounds;
    if (End - Begin == 1)
    {
        Nodes[Index].Volume = int32(Begin - Root);
        Nodes[Index].GridAxis = Begin->GridAxis;
        Nodes[Index].FirstGridCell = Begin->FirstGridCell;
    }
    else
    {
        const FVector3f Extent = Centers.GetSize();
        const int32 Axis = Extent.X >= Extent.Y && Extent.X >= Extent.Z ? 0 : (Extent.Y >= Extent.Z ? 1 : 2);
        FVolume* Middle = Begin + (End - Begin) / 2;
        std::nth_element(Begin, Middle, End, [Axis](const FVolume& A, const FVolume& B)
        {
            return A.Min[Axis] * 0.5f + A.Max[Axis] * 0.5f < B.Min[Axis] * 0.5f + B.Max[Axis] * 0.5f;
        });
        BuildNodes(Begin, Middle, Root);
        BuildNodes(Middle, End, Root);
    }
    Nodes[Index].Escape = Nodes.Num();
}

bool FBridgeGlassLighting::AppendPlanarGrid(const TArray<FVolume>& Section, const FVector3f& Offset,
    TArray<FVolume>& Gathered, TArray<FVector4f>& GridData)
{
    if (Section.Num() < 32)
    {
        return false;
    }
    FBox3f Bounds(ForceInit);
    for (const FVolume& Cell : Section)
    {
        const FVector3f& P = Cell.Min;
        if (P.X < 0.f || P.X >= 16.f || P.Y < -16.f || P.Y >= 0.f || P.Z < 0.f || P.Z >= 16.f ||
            P.X != FMath::FloorToFloat(P.X) || P.Y != FMath::FloorToFloat(P.Y) || P.Z != FMath::FloorToFloat(P.Z) ||
            Cell.Max != P + FVector3f::OneVector)
        {
            return false;
        }
        Bounds += P;
        Bounds += Cell.Max;
    }
    const FVector3f Span = Bounds.GetSize();
    int32 Normal = INDEX_NONE;
    for (int32 Axis = 0; Axis < 3; ++Axis)
    {
        if (Span[Axis] == 1.f)
        {
            Normal = Axis;
            break;
        }
    }
    if (Normal == INDEX_NONE)
    {
        return false;
    }
    const FIntPoint Axes = PlanarAxes(Normal);
    const int32 Width = int32(Span[Axes.X]);
    const int32 CellCount = Width * int32(Span[Axes.Y]);
    if (CellCount > 6 * (Section.Num() - 1))
    {
        // Retain the existing texture capacity guarantee even for a very sparse wall.
        return false;
    }
    TArray<FVector4f, TInlineAllocator<256>> Cells;
    Cells.SetNumZeroed(CellCount);
    for (const FVolume& Volume : Section)
    {
        const FVector3f Local = Volume.Min - Bounds.Min;
        const int32 Index = int32(Local[Axes.X]) + Width * int32(Local[Axes.Y]);
        if (Cells[Index].W != 0.f)
        {
            return false;
        }
        Cells[Index] = FVector4f(Volume.Extinction, 1.f);
    }
    const int32 FirstCell = GridData.Num();
    GridData.Append(Cells.GetData(), Cells.Num());
    Gathered.Add({Bounds.Min + Offset, Bounds.Max + Offset, FVector3f::ZeroVector, Normal, FirstCell});
    return true;
}

void FBridgeGlassLighting::Rebuild(const FVector& CameraCm)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftGlassBuildVolumes);
    BuiltRevision = Revision;
    PackedPlanes = 0;
    Nodes.Reset();
    if (Sections.IsEmpty())
    {
        return;
    }
    // Keep packed coordinates stable across edits as the camera moves.
    if (!PublishedScene || FVector::DistSquared(CameraCm, AnchorCm) > FMath::Square(1024.0 * BlockCm))
    {
        AnchorCm = CameraCm.GridSnap(128.0 * BlockCm);
    }
    // A binary tree needs two nodes per box, minus its missing last branch. The device's
    // maximum 2D texture size is the limit for packing its three-texel nodes.
    const int32 MaxTextureDimension = int32(GetMax2DTextureDimension());
    if (MaxTextureDimension < TextureWidth)
    {
        return;
    }
    const int32 MaxRenderedBoxes = (TextureWidth * MaxTextureDimension / 3 + 1) / 2;
    struct FSectionVolumes
    {
        FVector Offset;
        const TArray<FVolume>* Volumes;
    };
    TArray<FSectionVolumes> Loaded;
    Loaded.Reserve(Sections.Num());
    int64 BoxCount = 0;
    for (const auto& Pair : Sections)
    {
        const FVector Offset = BridgeWire::ToUnreal(Pair.Key) * 16.0 - AnchorCm / BlockCm;
        Loaded.Add({Offset, &Pair.Value});
        BoxCount += Pair.Value.Num();
    }
    if (BoxCount > MaxRenderedBoxes)
    {
        UE_CLOG(!bReportedVolumeLimit, LogMinecraftGlassLighting, Warning,
            TEXT("Glass volume limit reached. Rendering the nearest %d of %lld boxes."), MaxRenderedBoxes, BoxCount);
        bReportedVolumeLimit = true;
        Loaded.Sort([](const FSectionVolumes& A, const FSectionVolumes& B)
        {
            return A.Offset.SizeSquared() < B.Offset.SizeSquared();
        });
    }
    TArray<FVolume> Volumes;
    Volumes.Reserve(int32(FMath::Min<int64>(MaxRenderedBoxes, BoxCount)));
    TArray<FVector4f> GridData;
    int32 UploadedBoxes = 0;
    static const bool bPackPlanes = !FParse::Param(FCommandLine::Get(), TEXT("BridgeGlassUseBoxBvh"));
    for (const FSectionVolumes& Section : Loaded)
    {
        const FVector3f Offset(Section.Offset);
        const int32 Count = FMath::Min(Section.Volumes->Num(), MaxRenderedBoxes - UploadedBoxes);
        if (bPackPlanes && Count == Section.Volumes->Num() && AppendPlanarGrid(*Section.Volumes, Offset, Volumes, GridData))
        {
            ++PackedPlanes;
        }
        else
        {
            for (int32 I = 0; I < Count; ++I)
            {
                const FVolume& Volume = (*Section.Volumes)[I];
                Volumes.Add({Volume.Min + Offset, Volume.Max + Offset, Volume.Extinction});
            }
        }
        UploadedBoxes += Count;
        if (UploadedBoxes == MaxRenderedBoxes) break;
    }

    Nodes.Reserve(Volumes.Num() * 2 - 1);
    BuildNodes(Volumes.GetData(), Volumes.GetData() + Volumes.Num(), Volumes.GetData());
    const int32 NodeTexels = Nodes.Num() * 3;
    const int32 Rows = FMath::DivideAndRoundUp(NodeTexels + GridData.Num(), TextureWidth);
    TArray<FVector4f> Data;
    Data.SetNumZeroed(TextureWidth * Rows);
    for (int32 I = 0; I < Nodes.Num(); ++I)
    {
        const FNode& Node = Nodes[I];
        Data[I * 3 + 0] = FVector4f(Node.Bounds.Min, float(Node.Escape));
        // Type 0 is a branch, 1 a box, and 2–4 a grid with the corresponding normal axis.
        const float Type = Node.Volume == INDEX_NONE ? 0.f : float(Node.GridAxis + 2);
        Data[I * 3 + 1] = FVector4f(Node.Bounds.Max, Type);
        if (Node.GridAxis != INDEX_NONE)
        {
            Data[I * 3 + 2] = FVector4f(float(NodeTexels + Node.FirstGridCell), 0.f, 0.f, 0.f);
        }
        else if (Node.Volume != INDEX_NONE)
        {
            Data[I * 3 + 2] = FVector4f(Volumes[Node.Volume].Extinction, 0.f);
        }
    }
    if (!GridData.IsEmpty())
    {
        FMemory::Memcpy(Data.GetData() + NodeTexels, GridData.GetData(), GridData.Num() * sizeof(FVector4f));
    }
    if (VolumeTexture && Previous.Num() >= Data.Num())
    {
        const int32 Pitch = TextureWidth * sizeof(FVector4f);
        for (int32 Row = 0; Row < Rows;)
        {
            auto Changed = [&](int32 Y) {
                return FMemory::Memcmp(&Previous[Y * TextureWidth], &Data[Y * TextureWidth], Pitch) != 0;
            };
            if (!Changed(Row)) { ++Row; continue; }
            const int32 First = Row++;
            while (Row < Rows && Changed(Row)) ++Row;
            const int32 Bytes = Pitch * (Row - First);
            auto* Copy = new uint8[Bytes];
            FMemory::Memcpy(Copy, &Data[First * TextureWidth], Bytes);
            FMemory::Memcpy(&Previous[First * TextureWidth], Copy, Bytes);
            VolumeTexture->UpdateTextureRegions(0, 1, new FUpdateTextureRegion2D(0, First, 0, 0, TextureWidth, Row - First),
                Pitch, sizeof(FVector4f), Copy, [](uint8* Buffer, const FUpdateTextureRegion2D* Region)
                { delete[] Buffer; delete Region; });
        }
    }
    else
    {
        Data.SetNumZeroed(TextureWidth * FMath::Min(MaxTextureDimension, int32(FMath::RoundUpToPowerOfTwo(uint32(Rows)))));
        Previous = MoveTemp(Data);
        VolumeTexture.Reset(UTexture2D::CreateTransient(TextureWidth, Previous.Num() / TextureWidth, PF_A32B32G32R32F, NAME_None,
            TConstArrayView64<uint8>(reinterpret_cast<const uint8*>(Previous.GetData()), int64(Previous.Num()) * sizeof(FVector4f))));
        if (VolumeTexture)
        {
            VolumeTexture->SRGB = false;
            VolumeTexture->NeverStream = true;
            VolumeTexture->UpdateResource();
        }
    }
    UE_CLOG(FParse::Param(FCommandLine::Get(), TEXT("BridgeTrace")), LogMinecraftGlassLighting, Display,
        TEXT("Glass volumes: sections=%d uploaded=%d received=%lld nodes=%d planarGrids=%d."),
        Sections.Num(), UploadedBoxes, BoxCount, Nodes.Num(), PackedPlanes);
}

bool FBridgeGlassLighting::IsEnabled() const
{
    static const bool bDisabled = FParse::Param(FCommandLine::Get(), TEXT("BridgeGlassDisabled"));
    return !bDisabled && GlassLightingEnabled.GetValueOnGameThread() != 0;
}

void FBridgeGlassLighting::Update(AActor& Owner, const FVector& CameraCm)
{
    UWorld* World = Owner.GetWorld();
    FSceneInterface* Scene = World && IsEnabled() && !Sections.IsEmpty() ? World->Scene : nullptr;
    if (Scene && Scene == PublishedScene && WorldOrigin == World->OriginLocation && BuiltRevision == Revision &&
        FVector::DistSquared(CameraCm + FVector(WorldOrigin), AnchorCm) <= FMath::Square(1024.0 * BlockCm)) return;

    if (Scene)
    {
        WorldOrigin = World->OriginLocation;
        Rebuild(CameraCm + FVector(WorldOrigin));
        if (!VolumeTexture || Nodes.IsEmpty()) Scene = nullptr;
    }
    FTextureResource* Resource = Scene ? VolumeTexture->GetResource() : nullptr;
    ENQUEUE_RENDER_COMMAND(PublishTransmission)([Old = PublishedScene, Scene, Resource,
        Origin = AnchorCm - FVector(WorldOrigin), Count = Nodes.Num(),
        Bounds = Scene ? Nodes[0].Bounds : FBox3f(ForceInit)](FRHICommandListImmediate&)
    {
        if (Old && Old != Scene) SetColoredTransmission(Old, nullptr, Origin, BlockCm, 0, Bounds);
        if (Scene) SetColoredTransmission(Scene, Resource, Origin, BlockCm, Count, Bounds);
    });
    PublishedScene = Scene;
    if (!Scene)
    {
        VolumeTexture.Reset();
        Previous.Empty();
        Nodes.Empty();
        PackedPlanes = 0;
    }
}
