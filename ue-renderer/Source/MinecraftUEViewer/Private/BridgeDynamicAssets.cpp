#include "BridgeDynamicAssets.h"
#include "BridgeAdoptionTrace.h"
#include "Engine/Texture2D.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "ProceduralMeshComponent.h"

UTexture2D* FBridgeDynamicAssets::FindTexture(uint32 Id) const { return Textures.FindRef(Id).Get(); }
UProceduralMeshComponent* FBridgeDynamicAssets::FindDraw(uint64 Key) const { return Components.FindRef(Key).Get(); }
UMaterialInstanceDynamic* FBridgeDynamicAssets::FindMaterial(uint64 Key) const { return Materials.FindRef(Key).Get(); }
UProceduralMeshComponent* FBridgeDynamicAssets::FindRigid(uint32 Part) const { return Rigid.FindRef(Part).Get(); }

void FBridgeDynamicAssets::AddMaterial(uint64 Key, UMaterialInstanceDynamic* Material) { Materials.Add(Key, Material); }
void FBridgeDynamicAssets::AddRigid(uint32 Part, UProceduralMeshComponent* Component) { Rigid.Add(Part, Component); }
void FBridgeDynamicAssets::AddDraw(uint64 Key, UProceduralMeshComponent* Component) { Components.Add(Key, Component); }
void FBridgeDynamicAssets::RemoveDraw(uint64 Key) { Components.Remove(Key); }

void FBridgeDynamicAssets::RemoveReflectionMesh(UProceduralMeshComponent* Source)
{
    if (FBridgeDynamicReflectionMesh* Entry = ReflectionMeshes.Find(Source))
    {
        Entry->Mesh->SetMaterial(0, nullptr);
        Entry->Mesh->DestroyComponent();
        ReflectionMeshes.Remove(Source);
    }
}

void FBridgeDynamicAssets::VisitMaterials(TFunctionRef<void(uint64, UMaterialInstanceDynamic*)> Visit) const
{
    for (const auto& Pair : Materials) Visit(Pair.Key, Pair.Value.Get());
}

bool FBridgeDynamicAssets::ApplyTextureRows(uint32 Id, int32 Width, int32 TexHeight, int32 First, int32 Rows,
    int64 RowBytes, const uint8* Pixels,
    TFunctionRef<void(uint64, UMaterialInstanceDynamic*, UTexture2D*)> Bind,
    TFunctionRef<void()> OnReplacement)
{
    const int64 PixelCount = int64(Width) * TexHeight;
    UTexture2D* Existing = FindTexture(Id);
    const int64 OldPixels = Existing ? int64(Existing->GetSizeX()) * Existing->GetSizeY() : 0;
    const auto RowsResult = Scene.AppendTextureRows(Id, Width, TexHeight, First, Rows, RowBytes,
        Pixels, OldPixels, BridgeWire::MaxDynamicScenePixels);
    if (RowsResult == BridgeDynamic::FSceneState::ETextureRows::Rejected)
    {
        return false;
    }
    if (RowsResult == BridgeDynamic::FSceneState::ETextureRows::Complete)
    {
        if (Existing && Width == Existing->GetSizeX() && TexHeight == Existing->GetSizeY())
        {
            struct FTextureUpdate
            {
                TArray<uint8> Pixels;
                FUpdateTextureRegion2D Region;
            };
            auto Update = MakeShared<FTextureUpdate>(FTextureUpdate{Scene.MoveUploadPixels(),
                FUpdateTextureRegion2D(0, 0, 0, 0, Width, TexHeight)});
            Existing->UpdateTextureRegions(0, 1, &Update->Region, Width * 4, 4, Update->Pixels.GetData(),
                [Update](uint8*, const FUpdateTextureRegion2D*) {});
            Scene.FinishTexture();
            return true;
        }
        auto* Texture = UTexture2D::CreateTransient(Width, TexHeight, PF_B8G8R8A8, NAME_None,
            TConstArrayView64<uint8>(Scene.CompletedTexture().Pixels.GetData(), Scene.CompletedTexture().Pixels.Num()));
        if (!Texture)
        {
            return false;
        }
        Texture->SRGB = true;
        Texture->Filter = TF_Nearest;
        Texture->AddressX = TA_Wrap;
        Texture->AddressY = TA_Wrap;
        Texture->NeverStream = true;
        Texture->UpdateResource();
        Textures.Add(Id, Texture);
        Scene.RecordTextureReplacement(PixelCount, OldPixels);
        VisitMaterials([&](uint64 Key, UMaterialInstanceDynamic* Material) { Bind(Key, Material, Texture); });
        Scene.FinishTexture();
        OnReplacement();
    }
    return true;
}

bool FBridgeDynamicAssets::EvictTexture(uint32 Id, TFunctionRef<bool(uint64,uint32)> UsesTexture,
    TFunctionRef<uint32(uint64)> SpaceId, TFunctionRef<void()> OnTextureEvicted)
{
    if (Scene.AnySpaceUsesTexture(Id, UsesTexture)) return false;
    Scene.DiscardUploadIf(Id);
    for (auto It = Components.CreateIterator(); It; ++It)
    {
        if (UsesTexture(It.Key(), Id))
        {
            RemoveReflectionMesh(It.Value().Get());
            It.Value()->SetMaterial(0, nullptr);
            It.Value()->DestroyComponent();
            Scene.PresentSpace(SpaceId(It.Key())).Presented.Remove(It.Key());
            It.RemoveCurrent();
        }
    }
    auto& World = Scene.PresentSpace(BridgeWire::DynamicWorld);
    for (auto It = World.Rigid.CreateIterator(); It; ++It)
    {
        if (UsesTexture(It.Value().MaterialKey, Id))
        {
            if (UProceduralMeshComponent* Component = FindRigid(It.Key()))
            {
                RemoveReflectionMesh(Component);
                Component->SetMaterial(0, nullptr);
                Component->DestroyComponent();
                BridgeAdoptionTrace::Record(World.PresentedScene, TEXT("part"), It.Key(), TEXT("evict"));
                Rigid.Remove(It.Key());
            }
            World.PartOrder.RemoveSingle(It.Key());
            It.RemoveCurrent();
        }
    }
    for (auto It = Materials.CreateIterator(); It; ++It)
    {
        if (UsesTexture(It.Key(), Id))
        {
            It.Value()->ClearParameterValues();
            It.RemoveCurrent();
        }
    }
    if (UTexture2D* Texture = FindTexture(Id))
    {
        Scene.RecordTextureEviction(int64(Texture->GetSizeX()) * Texture->GetSizeY());
        Texture->ReleaseResource();
        Textures.Remove(Id);
        OnTextureEvicted();
    }
    return true;
}

void FBridgeDynamicAssets::RemoveUnreferencedRigid(const TSet<uint32>& Referenced, uint32 SceneSerial)
{
    auto& World = Scene.PresentSpace(BridgeWire::DynamicWorld);
    for (auto It = Rigid.CreateIterator(); It; ++It)
    {
        if (!Referenced.Contains(It.Key()))
        {
            RemoveReflectionMesh(It.Value().Get());
            It.Value()->DestroyComponent();
            BridgeAdoptionTrace::Record(SceneSerial, TEXT("part"), It.Key(), TEXT("remove"));
            World.Rigid.Remove(It.Key());
            It.RemoveCurrent();
        }
    }
}

void FBridgeDynamicAssets::Reset()
{
    bReflectedEmission = bReflectedParticles = false;
    ParticleReflectionRange = INDEX_NONE;
    for (auto& Pair : ReflectionMeshes)
    {
        Pair.Value.Mesh->DestroyComponent();
    }
    ReflectionMeshes.Reset();
    for (const auto& Pair : Rigid)
    {
        Pair.Value->DestroyComponent();
        BridgeAdoptionTrace::Record(Scene.ReadSpace(BridgeWire::DynamicWorld).PresentedScene, TEXT("part"), Pair.Key, TEXT("reset"));
    }
    Rigid.Reset();
    for (const auto& Pair : Components)
    {
        Pair.Value->DestroyComponent();
    }
    Components.Reset();
    Materials.Reset();
    Textures.Reset();
    Scene.Reset();
}
