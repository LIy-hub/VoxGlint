#include "BridgeSceneEffects.h"
#include "GameFramework/Actor.h"

#include "Engine/Texture2D.h"
#include "Engine/World.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "ProceduralMeshComponent.h"

namespace
{
    using namespace BridgeWire;

    constexpr int32 MaxActiveCracks = 64;
    constexpr double CrackSurfaceOffset = 0.15; // Centimeters, including terrain's cutout lift.

    FIntVector BlockSection(const FIntVector& Block)
    {
        return FIntVector(Block.X >> 4, Block.Y >> 4, Block.Z >> 4);
    }

    UProceduralMeshComponent* MakeEffectMesh(AActor& Owner, const FVector& Location, UMaterialInterface* Material)
    {
        auto* Mesh = NewObject<UProceduralMeshComponent>(&Owner);
        Mesh->SetupAttachment(Owner.GetRootComponent());
        Mesh->SetRelativeLocation(Location);
        Mesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
        Mesh->SetCastShadow(false);
        Mesh->SetMaterial(0, Material);
        Mesh->SetVisibility(false);
        Mesh->RegisterComponent();
        return Mesh;
    }

}

bool FBridgeSceneEffects::ApplyCrackAtlas(const FInput& Input, BridgeWire::FReader Reader, int32 Size)
{
    using namespace BridgeWire;
    if (Size != 4 + CrackStages * CrackTextureBytes)
    {
        return false;
    }
    if (Reader.U32() != Input.SceneSerial || Input.Height == 0)
    {
        return true;
    }
    if (!CrackMaterials.IsEmpty())
    {
        return false;
    }

    auto* Base = LoadObject<UMaterialInterface>(nullptr, TEXT("/Game/Bridge/M_BlockCrack.M_BlockCrack"));
    if (!Base)
    {
        UE_LOG(LogTemp, Error, TEXT("Could not load Minecraft block crack material."));
        return false;
    }
    for (int32 Stage = 0; Stage < CrackStages; ++Stage)
    {
        auto* Texture = UTexture2D::CreateTransient(CrackTextureEdge, CrackTextureEdge, PF_B8G8R8A8, NAME_None,
            TConstArrayView64<uint8>(Reader.Data + Stage * CrackTextureBytes, CrackTextureBytes));
        if (!Texture)
        {
            return false;
        }
        Texture->SRGB = true;
        Texture->Filter = TF_Nearest;
        Texture->AddressX = TA_Wrap;
        Texture->AddressY = TA_Wrap;
        Texture->UpdateResource();
        auto* Material = UMaterialInstanceDynamic::Create(Base, &Input.Owner);
        Material->SetTextureParameterValue(TEXT("CrackStage"), Texture);
        CrackMaterials.Add(Material);
    }
    UE_CLOG(Input.bTrace, LogTemp, Display, TEXT("Minecraft block crack textures ready: scene=%u stages=%d."),
        Input.SceneSerial, CrackMaterials.Num());
    return true;
}

bool FBridgeSceneEffects::ApplyCrackUpdate(const FInput& Input, BridgeWire::FReader Reader, int32 Size)
{
    using namespace BridgeWire;
    constexpr int32 HeaderBytes = 21;
    if (Size < HeaderBytes)
    {
        return false;
    }
    if (Reader.U32() != Input.SceneSerial || Input.Height == 0)
    {
        return true;
    }
    const int32 SourceId = Reader.I32();
    const int32 X = Reader.I32();
    const int32 Y = Reader.I32();
    const int32 Z = Reader.I32();
    const FIntVector Block(X, Y, Z);
    const uint8 Stage = Reader.Byte();
    if (X < -MaxBlockCoordinate || X > MaxBlockCoordinate || Y < Input.MinY || Y >= Input.MinY + Input.Height ||
        Z < -MaxBlockCoordinate || Z > MaxBlockCoordinate)
    {
        return false;
    }
    const FCrackState* Previous = Cracks.Find(Block);
    if (Stage == ClearCrackStage)
    {
        if (Size != HeaderBytes)
        {
            return false;
        }
        if (Previous && Previous->SourceId == SourceId)
        {
            RemoveCrack(Block);
            UE_CLOG(Input.bTrace, LogTemp, Display,
                TEXT("Minecraft block crack cleared: scene=%u block=%s source=%d."), Input.SceneSerial, *Block.ToString(), SourceId);
        }
        return true;
    }
    if (Stage >= CrackStages || Size < HeaderBytes + 4 || !CrackMaterials.IsValidIndex(Stage))
    {
        return false;
    }
    const uint32 Count = Reader.U32();
    if (Count > MaxCrackVertices || Count % 4 != 0 || Size != HeaderBytes + 4 + int32(Count) * CrackVertexBytes)
    {
        return false;
    }
    if (Count == 0)
    {
        RemoveCrack(Block);
        return true;
    }
    if (!Previous && Cracks.Num() >= MaxActiveCracks)
    {
        return true;
    }

    TArray<FVector> Vertices;
    TArray<FVector> Normals;
    TArray<FVector2D> UVs;
    TArray<int32> Triangles;
    Vertices.Reserve(Count);
    Normals.Reserve(Count);
    UVs.Reserve(Count);
    Triangles.Reserve(Count / 4 * 6);
    for (int32 Start = 0; Start < int32(Count); Start += 4)
    {
        for (int32 Index = 0; Index < 4; ++Index)
        {
            const float LocalX = Reader.Float();
            const float LocalY = Reader.Float();
            const float LocalZ = Reader.Float();
            const float U = Reader.Float();
            const float V = Reader.Float();
            if (!(FMath::Abs(LocalX) <= 4 && FMath::Abs(LocalY) <= 4 && FMath::Abs(LocalZ) <= 4 &&
                  FMath::Abs(U) <= 64 && FMath::Abs(V) <= 64))
            {
                return false;
            }
            Vertices.Add(ToUnreal(LocalX, LocalY, LocalZ) * BlockSize);
            UVs.Emplace(U, V);
        }
        const FVector EdgeU = Vertices[Start + 1] - Vertices[Start];
        const FVector EdgeV = Vertices[Start + 2] - Vertices[Start];
        const FVector Normal = FVector::CrossProduct(EdgeV, EdgeU).GetSafeNormal();
        for (int32 Index = 0; Index < 4; ++Index)
        {
            Vertices[Start + Index] += Normal * CrackSurfaceOffset;
            Normals.Add(Normal);
        }
        Triangles.Append({Start, Start + 1, Start + 2, Start, Start + 2, Start + 3});
    }

    const bool bChanged = !Previous || Previous->Stage != Stage || Previous->SourceId != SourceId;
    Cracks.Add(Block, {SourceId, Stage});
    auto& Mesh = CrackMeshes.FindOrAdd(Block);
    if (!Mesh)
    {
        Mesh = MakeEffectMesh(Input.Owner, ToUnreal(Block) * BlockSize, CrackMaterials[Stage]);
    }
    Mesh->SetMaterial(0, CrackMaterials[Stage]);
    Mesh->CreateMeshSection_LinearColor(0, Vertices, Triangles, Normals, UVs, {}, {}, false);
    UE_CLOG(Input.bTrace && bChanged, LogTemp, Display,
        TEXT("Minecraft block crack: scene=%u block=%s source=%d stage=%u vertices=%u."),
        Input.SceneSerial, *Block.ToString(), SourceId, uint32(Stage), Count);
    return true;
}

void FBridgeSceneEffects::PresentCracks(TFunctionRef<bool(const FIntVector&)> HasTerrainSection)
{
    for (const auto& Pair : CrackMeshes)
    {
        Pair.Value->SetVisibility(HasTerrainSection(BlockSection(Pair.Key)));
    }
}

void FBridgeSceneEffects::DrawBlockSelectionOutline(const FInput& Input, const BridgeShm::FMcToUeState& McState,
    bool bHasMcState, TFunctionRef<bool()> IsHudOpaque, BridgeShm::FControlShmClient& ControlShm,
    TFunctionRef<bool()> HasCamera, TFunctionRef<FVector()> ReadEye,
    TFunctionRef<bool(const FIntVector&)> HasTerrainSection)
{
    using namespace BridgeWire;
    const auto HideOutline = [this]()
    {
        if (SelectionOutlineMesh && SelectionOutlineMesh->IsVisible())
        {
            SelectionOutlineMesh->SetVisibility(false);
        }
    };
    if (!bHasMcState || McState.WorldSerial != Input.SceneSerial || Input.Height == 0 || IsHudOpaque() ||
        (McState.Flags & BridgeShm::FlagHasBlockHit) == 0 ||
        (McState.Flags & BridgeShm::FlagGuiOpen) != 0)
    {
        HideOutline();
        return;
    }
    const FIntVector Block(McState.HitBlockX, McState.HitBlockY, McState.HitBlockZ);
    if (!HasTerrainSection(BlockSection(Block)))
    {
        HideOutline();
        return;
    }
    if (McState.SelectionRevision != 0)
    {
        ControlShm.PollSelectionOutline(SelectionOutline, SelectionOutlineSequence);
        if (!HasCamera() || SelectionOutline.Revision != McState.SelectionRevision ||
            SelectionOutline.EdgeCount > BridgeShm::MaxSelectionEdges || SelectionOutline.EdgeCount == 0)
        {
            HideOutline();
            return;
        }
    }
    if (!SelectionOutlineMaterial)
    {
        SelectionOutlineMaterial = LoadObject<UMaterialInterface>(
            nullptr, TEXT("/Game/Bridge/M_McDynamicUnlitTranslucent.M_McDynamicUnlitTranslucent"));
        if (!SelectionOutlineMaterial)
        {
            HideOutline();
            return;
        }
    }
    if (!SelectionOutlineMesh)
    {
        SelectionOutlineMesh = NewObject<UProceduralMeshComponent>(&Input.Owner);
        SelectionOutlineMesh->SetupAttachment(Input.Owner.GetRootComponent());
        SelectionOutlineMesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
        SelectionOutlineMesh->SetCastShadow(false);
        SelectionOutlineMesh->bCastDynamicShadow = false;
        SelectionOutlineMesh->bAffectDynamicIndirectLighting = false;
        SelectionOutlineMesh->bAffectDistanceFieldLighting = false;
        SelectionOutlineMesh->bReceivesDecals = false;
        SelectionOutlineMesh->bVisibleInRayTracing = false;
        SelectionOutlineMesh->bVisibleInReflectionCaptures = false;
        SelectionOutlineMesh->bVisibleInRealTimeSkyCaptures = false;
        SelectionOutlineMesh->SetTranslucentSortPriority(10);
        SelectionOutlineMesh->SetMaterial(0, SelectionOutlineMaterial);
        SelectionOutlineMesh->SetVisibility(false);
        SelectionOutlineMesh->RegisterComponent();
    }

    const FVector Eye = ReadEye();
    const int32 EdgeCount = McState.SelectionRevision != 0 ? int32(SelectionOutline.EdgeCount) : 12;
    if (SelectionOutlineMesh->IsVisible() &&
        Block == LastSelectionOutlineBlock &&
        McState.SelectionRevision == LastSelectionOutlineRevision &&
        EdgeCount == LastSelectionOutlineEdgeCount &&
        FVector::DistSquared(Eye, LastSelectionOutlineEye) < 0.25)
    {
        return;
    }

    constexpr double Expand = 0.0025;
    const FLinearColor OutlineColor(0.0f, 0.0f, 0.0f, 0.45f);
    const FVector BlockOriginUE = ToUnreal(Block) * BlockSize;
    SelectionOutlineMesh->SetRelativeLocation(BlockOriginUE);

    TArray<FVector> Vertices;
    TArray<int32> Triangles;
    TArray<FVector> Normals;
    TArray<FVector2D> UVs;
    TArray<FLinearColor> Colors;
    Vertices.Reserve(EdgeCount * 4);
    Triangles.Reserve(EdgeCount * 6);
    Normals.Reserve(EdgeCount * 4);
    UVs.Reserve(EdgeCount * 4);
    Colors.Reserve(EdgeCount * 4);

    const auto EmitEdge = [&](const FVector& A, const FVector& B)
    {
        const int32 Base = Vertices.Num();
        const FVector Dir = B - A;
        const double LenSq = Dir.SizeSquared();
        const FVector Mid = (A + B) * 0.5;
        const FVector ToEye = Eye - Mid;
        const FVector Side = LenSq >= 1e-6 ? FVector::CrossProduct(Dir, ToEye).GetSafeNormal() : FVector::ZeroVector;
        if (LenSq < 1e-6 || Side.IsNearlyZero())
        {
            const FVector LocalA = A - BlockOriginUE;
            Vertices.Add(LocalA);
            Vertices.Add(LocalA);
            Vertices.Add(LocalA);
            Vertices.Add(LocalA);
            Normals.Add(FVector::UpVector);
            Normals.Add(FVector::UpVector);
            Normals.Add(FVector::UpVector);
            Normals.Add(FVector::UpVector);
            UVs.Emplace(0.0, 0.0);
            UVs.Emplace(1.0, 0.0);
            UVs.Emplace(1.0, 1.0);
            UVs.Emplace(0.0, 1.0);
            Colors.Add(FLinearColor(0.0f, 0.0f, 0.0f, 0.0f));
            Colors.Add(FLinearColor(0.0f, 0.0f, 0.0f, 0.0f));
            Colors.Add(FLinearColor(0.0f, 0.0f, 0.0f, 0.0f));
            Colors.Add(FLinearColor(0.0f, 0.0f, 0.0f, 0.0f));
            Triangles.Append({Base, Base + 1, Base + 2, Base, Base + 2, Base + 3});
            return;
        }
        const double Len = FMath::Sqrt(LenSq);
        const FVector DirUnit = Dir / Len;
        const double Dist = ToEye.Size();
        const double HalfWidth = FMath::Clamp(Dist * 0.00085, 0.08, 1.5);
        // Extend endpoints along the edge so ribbon corners meet cleanly without notches.
        const FVector ExtA = A - DirUnit * HalfWidth;
        const FVector ExtB = B + DirUnit * HalfWidth;
        const FVector SideOffset = Side * HalfWidth;
        const FVector Normal = ToEye.GetSafeNormal();
        Vertices.Add((ExtA - SideOffset) - BlockOriginUE);
        Vertices.Add((ExtB - SideOffset) - BlockOriginUE);
        Vertices.Add((ExtB + SideOffset) - BlockOriginUE);
        Vertices.Add((ExtA + SideOffset) - BlockOriginUE);
        Normals.Add(Normal);
        Normals.Add(Normal);
        Normals.Add(Normal);
        Normals.Add(Normal);
        UVs.Emplace(0.0, 0.0);
        UVs.Emplace(1.0, 0.0);
        UVs.Emplace(1.0, 1.0);
        UVs.Emplace(0.0, 1.0);
        Colors.Add(OutlineColor);
        Colors.Add(OutlineColor);
        Colors.Add(OutlineColor);
        Colors.Add(OutlineColor);
        Triangles.Append({Base, Base + 1, Base + 2, Base, Base + 2, Base + 3});
    };

    if (McState.SelectionRevision != 0)
    {
        const auto ToPoint = [&Block, &Eye](const FVector3f& Offset)
        {
            const FVector Point = ToUnreal(Block.X + double(Offset.X), Block.Y + double(Offset.Y),
                Block.Z + double(Offset.Z)) * BlockSize;
            // Bias toward the eye so lines remain visible on the block surface.
            return Point + (Eye - Point).GetSafeNormal() * (Expand * BlockSize);
        };
        for (uint16 Index = 0; Index < SelectionOutline.EdgeCount; ++Index)
        {
            const BridgeShm::FSelectionEdge& Edge = SelectionOutline.Edges[Index];
            if (!Edge.Start.ContainsNaN() && !Edge.End.ContainsNaN())
            {
                EmitEdge(ToPoint(Edge.Start), ToPoint(Edge.End));
            }
            else
            {
                EmitEdge(BlockOriginUE, BlockOriginUE);
            }
        }
    }
    else
    {
        const double X0 = double(Block.X) - Expand;
        const double X1 = double(Block.X) + 1.0 + Expand;
        const double Y0 = double(Block.Y) - Expand;
        const double Y1 = double(Block.Y) + 1.0 + Expand;
        const double Z0 = double(Block.Z) - Expand;
        const double Z1 = double(Block.Z) + 1.0 + Expand;
        const FVector Corners[8] = {
            ToUnreal(X0, Y0, Z0) * BlockSize, ToUnreal(X1, Y0, Z0) * BlockSize,
            ToUnreal(X1, Y0, Z1) * BlockSize, ToUnreal(X0, Y0, Z1) * BlockSize,
            ToUnreal(X0, Y1, Z0) * BlockSize, ToUnreal(X1, Y1, Z0) * BlockSize,
            ToUnreal(X1, Y1, Z1) * BlockSize, ToUnreal(X0, Y1, Z1) * BlockSize
        };
        static constexpr int32 Edges[12][2] = {
            {0, 1}, {1, 2}, {2, 3}, {3, 0},
            {4, 5}, {5, 6}, {6, 7}, {7, 4},
            {0, 4}, {1, 5}, {2, 6}, {3, 7}
        };
        for (const auto& Edge : Edges)
        {
            EmitEdge(Corners[Edge[0]], Corners[Edge[1]]);
        }
    }

    if (SelectionOutlineMesh->GetNumSections() > 0 &&
        EdgeCount == LastSelectionOutlineEdgeCount && LastSelectionOutlineEdgeCount > 0)
    {
        SelectionOutlineMesh->UpdateMeshSection_LinearColor(0, Vertices, Normals, UVs, Colors, {});
    }
    else
    {
        SelectionOutlineMesh->CreateMeshSection_LinearColor(0, Vertices, Triangles, Normals, UVs, Colors, {}, false);
    }
    if (!SelectionOutlineMesh->IsVisible())
    {
        SelectionOutlineMesh->SetVisibility(true);
    }
    LastSelectionOutlineBlock = Block;
    LastSelectionOutlineRevision = McState.SelectionRevision;
    LastSelectionOutlineEdgeCount = EdgeCount;
    LastSelectionOutlineEye = Eye;
}

void FBridgeSceneEffects::RemoveCrack(const FIntVector& Block)
{
    Cracks.Remove(Block);
    TObjectPtr<UProceduralMeshComponent> Mesh;
    if (CrackMeshes.RemoveAndCopyValue(Block, Mesh))
    {
        Mesh->DestroyComponent();
    }
}

void FBridgeSceneEffects::DropBlockEffects(const FIntPoint& Column)
{
    for (auto It = CrackMeshes.CreateIterator(); It; ++It)
    {
        const FIntVector Section = BlockSection(It.Key());
        if (Section.X == Column.X && Section.Z == Column.Y)
        {
            Cracks.Remove(It.Key());
            It.Value()->DestroyComponent();
            It.RemoveCurrent();
        }
    }
}

void FBridgeSceneEffects::ResetBlockEffects()
{
    SelectionOutline.Revision = 0;
    SelectionOutlineSequence = 0;
    LastSelectionOutlineBlock = FIntVector(INT32_MIN, INT32_MIN, INT32_MIN);
    LastSelectionOutlineRevision = MAX_uint32;
    LastSelectionOutlineEdgeCount = -1;
    LastSelectionOutlineEye = FVector(DBL_MAX, DBL_MAX, DBL_MAX);
    if (SelectionOutlineMesh)
    {
        SelectionOutlineMesh->DestroyComponent();
        SelectionOutlineMesh = nullptr;
    }
    SelectionOutlineMaterial = nullptr;
    for (const auto& Pair : CrackMeshes)
    {
        Pair.Value->DestroyComponent();
    }
    CrackMeshes.Reset();
    Cracks.Reset();
    CrackMaterials.Reset();
}
