#include "BridgeLavaLighting.h"
#include "BridgeProxySpecular.h"
#include "BridgeGlassSun.h"

#include "BridgeGlassLighting.h"
#include "BridgeLightingLod.h"
#include "BridgeNetherAtmosphere.h"
#include "BridgeQuality.h"
#include "Components/SceneComponent.h"
#include "Components/PointLightComponent.h"
#include "ProceduralMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "GameFramework/Actor.h"
#include "HAL/IConsoleManager.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInterface.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"

DEFINE_LOG_CATEGORY_STATIC(LogMinecraftLavaLighting, Log, All);

namespace
{
    constexpr double BlockLightDistanceBlocks = 80.0;
    constexpr int8 FirstLavaClusterSlot = 54;
    constexpr int8 NumLavaClusterSlots = 8; // Slots 54..61 inclusive, avoiding non-lava slots 0..53.
    const FIntVector CardinalNormals[] = {
        {0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}
    };

    TAutoConsoleVariable<int32> CVarLavaClusterMode(TEXT("mcue.Lava.ClusterMode"), 1,
        TEXT("Lava clustering mode: 1 = geometry-aware hybrid (lakes, streams, waterfalls, irregular), 0 = legacy flat-rect only."));
    TAutoConsoleVariable<float> CVarLavaVisibleRadiance(TEXT("mcue.Lava.VisibleRadiance"), 1.0f,
        TEXT("Multiplier for visible lava surface emissive radiance (M_McLava), independent of Lumen GI and proxy lights."));
    TAutoConsoleVariable<float> CVarLavaReflection(TEXT("mcue.Lava.ReflectionRadiance"), 1.0f,
        TEXT("Lava emission in hit shaders and reflection captures. Screen traces reuse the visible image."));
    TAutoConsoleVariable<int32> CVarLavaRefresh(TEXT("mcue.Lava.CardRefresh"), 2,
        TEXT("Maximum nearby lava card recaptures per 100 ms (0 disables animated refresh)."));
    TAutoConsoleVariable<float> CVarLavaGI(TEXT("mcue.Lava.GI"), 1.0f,
        TEXT("Native Lumen emissive card radiance multiplier (0 disables lava Lumen cards)."));
    TAutoConsoleVariable<float> CVarLavaDirect(TEXT("mcue.Lava.Direct"), 1.0f,
        TEXT("Adaptive residual lava direct proxy light multiplier."));
    TAutoConsoleVariable<float> CVarLavaLakeProxy(TEXT("mcue.Lava.LakeProxy"), 1.0f,
        TEXT("Residual direct proxy multiplier for large GI-covered lava lakes (0 = pure Lumen GI + emissive material)."));
    TAutoConsoleVariable<float> CVarLavaBounce(TEXT("mcue.Lava.Bounce"), 0.0f,
        TEXT("Additional proxy indirect bounce lighting intensity when Lumen cards are active."));
    TAutoConsoleVariable<float> CVarLavaSpecular(TEXT("mcue.Lava.Specular"), -1.f,
        TEXT("Specular from area-normalized lava proxies (-1 = follow proxy policy, 0..1 = override)."));
    TAutoConsoleVariable<float> CVarLavaVolumetric(TEXT("mcue.Lava.VolumetricScattering"), 0.02f,
        TEXT("Volumetric fog scattering scale for lava proxy lights (radiance-clamped to avoid fog blobs)."));
    TAutoConsoleVariable<int32> CVarLavaCardMaxEdge(TEXT("mcue.Lava.CardMaxEdge"), 16,
        TEXT("Maximum rectangle edge in blocks for flat lava Lumen cards (4..16)."));
    TAutoConsoleVariable<float> CVarLavaMaxPeakRadiance(TEXT("mcue.Lava.MaxPeakRadiance"), 420.0f,
        TEXT("Maximum UE Rect Light surface radiance cap for lava proxy lights."));
    TAutoConsoleVariable<int32> CVarLavaDebugStats(TEXT("mcue.Lava.DebugStats"), 0,
        TEXT("Log periodic lava clustering, Lumen card, and proxy stats (0 = off)."));

    uint8 DominantCardinalFace(const FVector3f& N)
    {
        const FVector3f A = N.GetAbs();
        if (A.Y >= A.X && A.Y >= A.Z) return N.Y >= 0.0f ? 1u : 0u;
        if (A.Z >= A.X) return N.Z >= 0.0f ? 3u : 2u;
        return N.X >= 0.0f ? 5u : 4u;
    }

    float FaceLightRangeBlocks(uint8 Level)
    {
        return 2.4f + 8.1f * (float(Level) / 15.0f);
    }

    bool ColorsCompatible(const FLinearColor& A, const FLinearColor& B, float MinCosine)
    {
        const FVector3f VA(A.R, A.G, A.B);
        const FVector3f VB(B.R, B.G, B.B);
        const float LenSqA = VA.SizeSquared();
        const float LenSqB = VB.SizeSquared();
        if (LenSqA < 1.e-6f || LenSqB < 1.e-6f) return LenSqA == LenSqB;
        return FVector3f::DotProduct(VA, VB) * FMath::InvSqrt(LenSqA * LenSqB) >= MinCosine;
    }

    FVector3f OrthogonalUnit(const FVector3f& Normal, const FVector3f& Hint)
    {
        FVector3f Projected = Hint - Normal * FVector3f::DotProduct(Hint, Normal);
        if (Projected.SizeSquared() > 1.e-5f) return Projected.GetUnsafeNormal();
        const FVector3f Fallback = FMath::Abs(Normal.Y) < 0.8f ? FVector3f(0.0f, 1.0f, 0.0f) : FVector3f(1.0f, 0.0f, 0.0f);
        return FVector3f::CrossProduct(Normal, Fallback).GetSafeNormal();
    }

    FVector3f TileOriginMC(const FIntVector& Key)
    {
        return FVector3f(float(Key.X * 16 + 16), float(Key.Y * 16 + 16), float(Key.Z * 16 + 16));
    }
}

FBridgeLavaLighting::FBridgeLavaLighting(AActor* InOwner)
    : OwnerActor(InOwner)
{
}

FBridgeLavaLighting::~FBridgeLavaLighting()
{
    Reset();
}

FIntVector FBridgeLavaLighting::MakeSlotKey(const FIntVector& Block, int8 Slot)
{
    static_assert(8 + BridgeWire::MaxMaterialPatches <= 64);
    return FIntVector(Block.X, Block.Y * 64 + Slot + 1, Block.Z);
}

float FBridgeLavaLighting::VisibleRadianceScale()
{
    return FMath::Clamp(CVarLavaVisibleRadiance.GetValueOnGameThread(), 0.1f, 4.0f);
}

float FBridgeLavaLighting::ReflectionRadianceScale()
{
    return FMath::Clamp(CVarLavaReflection.GetValueOnGameThread(), 0.0f, 4.0f);
}

float FBridgeLavaLighting::GlobalGiScale()
{
    return FMath::Max(0.0f, CVarLavaGI.GetValueOnGameThread());
}

float FBridgeLavaLighting::DirectProxyScale()
{
    return FMath::Max(0.0f, CVarLavaDirect.GetValueOnGameThread());
}

float FBridgeLavaLighting::IndirectBounceScale()
{
    return FMath::Max(0.0f, CVarLavaBounce.GetValueOnGameThread());
}

float FBridgeLavaLighting::SpecularScale()
{
    return FBridgeProxySpecular::Read().WithOverride(CVarLavaSpecular.GetValueOnGameThread(), .12f);
}

float FBridgeLavaLighting::VolumetricScatteringScale()
{
    return FMath::Clamp(CVarLavaVolumetric.GetValueOnGameThread(), 0.0f, 1.0f);
}

bool FBridgeLavaLighting::IsHybridClusteringEnabled()
{
    return CVarLavaClusterMode.GetValueOnGameThread() != 0;
}

void FBridgeLavaLighting::CommitSection(const FIntVector& Section, TArray<BridgeWire::FSectionLight>&& LavaSources)
{
    RemoveSection(Section);
    if (LavaSources.IsEmpty()) return;

    for (const BridgeWire::FSectionLight& Source : LavaSources)
    {
        const FIntVector TileKey = (Source.Block - FIntVector(8)) >> 4;
        FLavaTile& Tile = Tiles.FindOrAdd(TileKey);
        const FVector3f BlockOrigin(Source.Block);

        if (Source.bMaterial && !Source.Patches.IsEmpty())
        {
            // Deduplicate coplanar/double-sided fluid quads per block normal bucket so energy is never doubled.
            struct FBucketBest
            {
                int32 PatchIndex = INDEX_NONE;
                float Area = -1.0f;
            };
            FBucketBest BestByFace[6];
            TArray<int32, TInlineAllocator<6>> AcceptedIndices;
            for (int32 P = 0; P < Source.Patches.Num(); ++P)
            {
                const auto& Patch = Source.Patches[P];
                const float Area = FMath::Max(0.0f, Patch.Width * Patch.Height);
                if (Area < 1.e-4f || Patch.Power <= 0.0f) continue;
                const uint8 Face = DominantCardinalFace(Patch.Normal);
                if (Area > BestByFace[Face].Area)
                {
                    BestByFace[Face].PatchIndex = P;
                    BestByFace[Face].Area = Area;
                }
            }
            float TotalPower = 0.0f;
            for (int32 Face = 0; Face < 6; ++Face)
            {
                const int32 P = BestByFace[Face].PatchIndex;
                if (P == INDEX_NONE) continue;
                AcceptedIndices.Add(P);
                TotalPower += Source.Patches[P].Power;
            }
            if (AcceptedIndices.IsEmpty() || TotalPower <= 0.0f) continue;

            for (const int32 P : AcceptedIndices)
            {
                const auto& Patch = Source.Patches[P];
                const FVector3f Normal = Patch.Normal.GetSafeNormal();
                const FVector3f WidthAxis = OrthogonalUnit(Normal, Patch.WidthAxis);
                const float Width = FMath::Max(0.05f, Patch.Width);
                const float Height = FMath::Max(0.05f, Patch.Height);
                const float Area = Width * Height;
                const uint8 Cardinal = DominantCardinalFace(Normal);
                // Normalize power to per-unit-area emissive strength; fall back to 1.0 when patch already holds unit radiance.
                const float NormPower = FMath::Clamp(Patch.Power / FMath::Max(Area, 0.25f), 0.10f, 3.0f);

                FLavaFace Face;
                Face.Block = Source.Block;
                Face.WorldCenterMC = BlockOrigin + Patch.Center;
                Face.NormalMC = Normal;
                Face.WidthAxisMC = WidthAxis;
                Face.LinearColor = FLinearColor::FromSRGBColor(Patch.Color);
                Face.Width = Width;
                Face.Height = Height;
                Face.Area = Area;
                Face.Power = NormPower;
                Face.SurfaceShare = Source.SurfaceShare * (Patch.Power / TotalPower);
                Face.Level = Source.Level;
                Face.CardinalFace = Cardinal;
                Face.bSloped = Normal.Y > 0.35f && Normal.Y < 0.996f;
                Face.bVertical = FMath::Abs(Normal.Y) <= 0.35f;
                Face.bFromMaterial = true;
                Tile.Faces.Add(Face);
            }
        }
        else
        {
            const uint32 Mask = Source.Flags & 0x3fu;
            const int32 BitCount = FMath::CountBits(Mask);
            if (BitCount == 0) continue;
            const float Share = Source.SurfaceShare / float(BitCount);
            const FLinearColor Color = FLinearColor::FromSRGBColor(Source.Color);
            const float LevelScale = float(Source.Level) / 15.0f;
            for (uint8 FaceIdx = 0; FaceIdx < 6; ++FaceIdx)
            {
                if (!(Mask & (1u << FaceIdx))) continue;
                const FVector3f Normal(CardinalNormals[FaceIdx]);
                const FVector3f WidthAxis = Normal.X != 0.0f ? FVector3f(0.0f, 1.0f, 0.0f) : FVector3f(1.0f, 0.0f, 0.0f);
                FLavaFace Face;
                Face.Block = Source.Block;
                Face.WorldCenterMC = BlockOrigin + FVector3f(0.5f) + Normal * 0.5f;
                Face.NormalMC = Normal;
                Face.WidthAxisMC = WidthAxis;
                Face.LinearColor = Color;
                Face.Width = 1.0f;
                Face.Height = 1.0f;
                Face.Area = 1.0f;
                Face.Power = FMath::Clamp(LevelScale, 0.1f, 1.0f);
                Face.SurfaceShare = Share;
                Face.Level = Source.Level;
                Face.CardinalFace = FaceIdx;
                Face.bVertical = FaceIdx >= 2;
                Face.bFromMaterial = false;
                Tile.Faces.Add(Face);
            }
        }
        Tile.bClustersDirty = true;
        DirtyTiles.Add(TileKey);
    }
}

void FBridgeLavaLighting::RemoveSection(const FIntVector& Section)
{
    const FIntVector First = Section - FIntVector(1);
    for (int32 I = 0; I < 8; ++I)
    {
        const FIntVector Key = First + FIntVector(I & 1, (I >> 1) & 1, I >> 2);
        FLavaTile* Tile = Tiles.Find(Key);
        if (!Tile) continue;
        const int32 Removed = Tile->Faces.RemoveAllSwap([&](const FLavaFace& F)
        {
            return (F.Block >> 4) == Section;
        });
        if (Removed > 0)
        {
            Tile->bClustersDirty = true;
            DirtyTiles.Add(Key);
        }
    }
}

void FBridgeLavaLighting::Reset()
{
    for (auto& Pair : Tiles)
    {
        for (auto& CardPair : Pair.Value.ActiveCards)
        {
            ReleaseCard(CardPair.Value);
        }
    }
    for (FEruption& Jet : Jets)
    {
        if (Jet.Light.IsValid()) Jet.Light->DestroyComponent();
        if (Jet.Mesh.IsValid()) Jet.Mesh->DestroyComponent();
        Jet = FEruption{};
    }
    LastVentCheck = -100.f;
    Tiles.Reset();
    DirtyTiles.Reset();
    for (auto& Comp : CardPool)
    {
        if (Comp.IsValid())
        {
            Comp->DestroyComponent();
        }
    }
    CardPool.Reset();
    RefreshCursor = 0;
    LastRefresh = -1.0f;
    LastJetClock = 0.f;
    FreeCards.Reset();
    WindowCenterMC = FVector::ZeroVector;
    LastCardGain = -1.0f;
}

int32 FBridgeLavaLighting::AcquireCard()
{
    if (!FreeCards.IsEmpty())
    {
        return FreeCards.Pop(EAllowShrinking::No);
    }
    if (!OwnerActor) return INDEX_NONE;
    if (!CubeMesh.IsValid())
    {
        CubeMesh.Reset(LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube")));
    }
    if (!CardBaseMaterial.IsValid())
    {
        CardBaseMaterial.Reset(LoadObject<UMaterialInterface>(nullptr, TEXT("/Game/Bridge/M_McLavaCard.M_McLavaCard")));
    }
    if (!CubeMesh.IsValid() || !CardBaseMaterial.IsValid()) return INDEX_NONE;

    UStaticMeshComponent* Card = NewObject<UStaticMeshComponent>(OwnerActor);
    Card->SetupAttachment(OwnerActor->GetRootComponent());
    Card->SetMobility(EComponentMobility::Movable);
    Card->SetCollisionEnabled(ECollisionEnabled::NoCollision);
    Card->SetCanEverAffectNavigation(false);
    Card->SetGenerateOverlapEvents(false);
    Card->SetStaticMesh(CubeMesh.Get());
    Card->SetHiddenInGame(true);
    Card->SetAffectIndirectLightingWhileHidden(true);
    Card->SetEmissiveLightSource(true);
    Card->SetCastShadow(true);
    Card->bCastHiddenShadow = false;
    Card->bAffectDistanceFieldLighting = true;
    // Zero lighting channel mask triggers SkipZeroChannelCardLighting in LumenSceneLighting
    // so steady-state emissive-only lava cards incur zero DirectLighting & Radiosity updates.
    Card->SetLightingChannels(false, false, false);
    Card->SetMaterial(0, UMaterialInstanceDynamic::Create(CardBaseMaterial.Get(), Card));
    Card->SetVisibility(false);
    Card->RegisterComponent();
    return CardPool.Add(TStrongObjectPtr<UStaticMeshComponent>(Card));
}

void FBridgeLavaLighting::ReleaseCard(FCardHandle& Handle)
{
    if (Handle.PoolIndex != INDEX_NONE && CardPool.IsValidIndex(Handle.PoolIndex))
    {
        if (UStaticMeshComponent* Comp = CardPool[Handle.PoolIndex].Get())
        {
            Comp->SetVisibility(false);
        }
        FreeCards.Add(Handle.PoolIndex);
    }
    Handle.PoolIndex = INDEX_NONE;
}

FIntVector FBridgeLavaLighting::AllocateClusterKey(const FIntVector& MinBlock, uint8 PreferredSlot, TSet<FIntVector>& UsedKeys) const
{
    const uint8 Base = uint8(PreferredSlot % NumLavaClusterSlots);
    for (int32 Attempt = 0; Attempt < NumLavaClusterSlots; ++Attempt)
    {
        const int8 Slot = FirstLavaClusterSlot + int8((Base + Attempt) % NumLavaClusterSlots);
        const FIntVector Key = MakeSlotKey(MinBlock, Slot);
        if (!UsedKeys.Contains(Key))
        {
            UsedKeys.Add(Key);
            return Key;
        }
    }
    // Fallback for extremely crowded single block: hash offset Y safely away from standard slots.
    const FIntVector Fallback(MinBlock.X, MinBlock.Y * 64 + FirstLavaClusterSlot + 1, MinBlock.Z);
    UsedKeys.Add(Fallback);
    return Fallback;
}

void FBridgeLavaLighting::RebuildTileLegacy(FLavaTile& Tile)
{
    Tile.Clusters.Reset();
    const int32 Num = Tile.Faces.Num();
    if (Num == 0) return;

    Tile.Faces.Sort([](const FLavaFace& A, const FLavaFace& B)
    {
        if (A.Block != B.Block)
        {
            if (A.Block.X != B.Block.X) return A.Block.X < B.Block.X;
            if (A.Block.Y != B.Block.Y) return A.Block.Y < B.Block.Y;
            return A.Block.Z < B.Block.Z;
        }
        return A.CardinalFace < B.CardinalFace;
    });

    TBitArray<> Used(false, Num);
    TSet<FIntVector> UsedKeys;
    TMap<FIntVector, int32> ByBlockFace;
    ByBlockFace.Reserve(Num);
    for (int32 I = 0; I < Num; ++I)
    {
        const FLavaFace& F = Tile.Faces[I];
        const FVector3f ExpectedNormal(CardinalNormals[F.CardinalFace]);
        const bool bInsetTop = F.CardinalFace == 1 && F.bFromMaterial &&
            FMath::IsNearlyEqual(F.WorldCenterMC.X - F.Block.X, 0.5f, 0.002f) &&
            FMath::IsNearlyEqual(F.WorldCenterMC.Z - F.Block.Z, 0.5f, 0.002f) &&
            (F.WorldCenterMC.Y - F.Block.Y) > 0.0f && (F.WorldCenterMC.Y - F.Block.Y) <= 1.0f;
        const bool bExactUnit = F.NormalMC.Equals(ExpectedNormal, 0.002f) &&
            FMath::IsNearlyEqual(F.Width, 1.0f, 0.002f) &&
            FMath::IsNearlyEqual(F.Height, 1.0f, 0.002f) &&
            (bInsetTop || (F.WorldCenterMC - FVector3f(F.Block)).Equals(FVector3f(0.5f) + ExpectedNormal * 0.5f, 0.002f));
        if (bExactUnit)
        {
            ByBlockFace.Add(MakeSlotKey(F.Block, int8(F.CardinalFace)), I);
        }
    }

    for (int32 AnchorIdx = 0; AnchorIdx < Num; ++AnchorIdx)
    {
        if (Used[AnchorIdx]) continue;
        const FLavaFace& A = Tile.Faces[AnchorIdx];
        const int32* SelfLookup = ByBlockFace.Find(MakeSlotKey(A.Block, int8(A.CardinalFace)));
        if (SelfLookup && *SelfLookup == AnchorIdx)
        {
            const FIntVector N = CardinalNormals[A.CardinalFace];
            const FIntVector U = N.X ? FIntVector(0, 1, 0) : FIntVector(1, 0, 0);
            const FIntVector V = N.Z ? FIntVector(0, 1, 0) : FIntVector(0, 0, 1);
            const auto Matches = [&](const FIntVector& BPos)
            {
                const int32* OtherIdx = ByBlockFace.Find(MakeSlotKey(BPos, int8(A.CardinalFace)));
                if (!OtherIdx || Used[*OtherIdx]) return false;
                const FLavaFace& B = Tile.Faces[*OtherIdx];
                return B.Level == A.Level &&
                    FMath::IsNearlyEqual(B.SurfaceShare, A.SurfaceShare, 0.02f) &&
                    FMath::IsNearlyEqual(B.WorldCenterMC.Y - B.Block.Y, A.WorldCenterMC.Y - A.Block.Y, 0.002f) &&
                    B.LinearColor.Equals(A.LinearColor, 0.02f) &&
                    FMath::IsNearlyEqual(B.Power, A.Power, 0.02f);
            };
            constexpr int32 LegacyMaxEdge = 8;
            int32 Width = 1;
            while (Width < LegacyMaxEdge && Matches(A.Block + U * Width)) ++Width;
            int32 Height = 1;
            int32 Span = Width;
            for (int32 Y = 1; Y < LegacyMaxEdge; ++Y)
            {
                int32 X = 0;
                while (X < Span && Matches(A.Block + U * X + V * Y)) ++X;
                if (!X) break;
                Span = X;
                if (Span * (Y + 1) > Width * Height)
                {
                    Width = Span;
                    Height = Y + 1;
                }
                if (Span * LegacyMaxEdge <= Width * Height) break;
            }
            if (Width * Height >= 2)
            {
                FLavaCluster C;
                C.MinBlock = A.Block;
                C.StableKey = AllocateClusterKey(A.Block, A.CardinalFace, UsedKeys);
                C.NormalMC = FVector(N);
                C.AxisUMC = FVector(U);
                C.CenterMC = FVector(A.WorldCenterMC) + (FVector(U * (Width - 1)) + FVector(V * (Height - 1))) * 0.5;
                C.LinearColor = A.LinearColor;
                C.WidthBlocks = float(Width) - 1.0f + 10.0f / 16.0f;
                C.HeightBlocks = float(Height) - 1.0f + 10.0f / 16.0f;
                C.DepthBlocks = 0.0f;
                C.ActualArea = float(Width * Height);
                C.FillRatio = 1.0f;
                C.MeanPower = A.Power;
                C.MeanSurfaceShare = A.SurfaceShare;
                C.FaceCount = Width * Height;
                C.Level = A.Level;
                C.CardinalFace = A.CardinalFace;
                C.bFlatRect = true;
                C.Topology = (A.CardinalFace == 1 && C.FaceCount >= 16) ? ELavaTopology::Lake
                    : (C.FaceCount >= 4 ? ELavaTopology::Pool : ELavaTopology::Irregular);
                const FVector ExtU = C.AxisUMC * (0.5 * Width);
                const FVector ExtV = FVector(V) * (0.5 * Height);
                const FVector Ext = ExtU.GetAbs() + ExtV.GetAbs() + C.NormalMC.GetAbs() * 0.1;
                C.WorldBoundsMC = FBox(C.CenterMC - Ext, C.CenterMC + Ext);
                for (int32 Y = 0; Y < Height; ++Y)
                for (int32 X = 0; X < Width; ++X)
                {
                    Used[ByBlockFace.FindChecked(MakeSlotKey(A.Block + U * X + V * Y, int8(A.CardinalFace)))] = true;
                }
                Tile.Clusters.Add(C);
                continue;
            }
        }
        Used[AnchorIdx] = true;
        FLavaCluster Single;
        Single.MinBlock = A.Block;
        Single.StableKey = AllocateClusterKey(A.Block, A.CardinalFace, UsedKeys);
        Single.CenterMC = FVector(A.WorldCenterMC);
        Single.NormalMC = FVector(A.NormalMC);
        Single.AxisUMC = FVector(A.WidthAxisMC);
        Single.LinearColor = A.LinearColor;
        Single.WidthBlocks = FMath::Min(A.Width, 10.0f / 16.0f);
        Single.HeightBlocks = FMath::Min(A.Height, 10.0f / 16.0f);
        Single.ActualArea = A.Area;
        Single.FillRatio = 1.0f;
        Single.MeanPower = A.Power;
        Single.MeanSurfaceShare = A.SurfaceShare;
        Single.FaceCount = 1;
        Single.Level = A.Level;
        Single.CardinalFace = A.CardinalFace;
        Single.Topology = ELavaTopology::Pocket;
        Single.WorldBoundsMC = FBox(Single.CenterMC - FVector(0.5), Single.CenterMC + FVector(0.5));
        Tile.Clusters.Add(Single);
    }
}

void FBridgeLavaLighting::RebuildTile(FLavaTile& Tile, const FBridgeLightingLod* LightingLod)
{
    Tile.Clusters.Reset();
    const int32 Num = Tile.Faces.Num();
    if (Num == 0) return;

    if (!IsHybridClusteringEnabled())
    {
        RebuildTileLegacy(Tile);
        return;
    }

    // Canonical order guarantees 100% camera-independent stable cluster IDs.
    Tile.Faces.Sort([](const FLavaFace& A, const FLavaFace& B)
    {
        if (A.Block != B.Block)
        {
            if (A.Block.X != B.Block.X) return A.Block.X < B.Block.X;
            if (A.Block.Y != B.Block.Y) return A.Block.Y < B.Block.Y;
            return A.Block.Z < B.Block.Z;
        }
        return A.CardinalFace < B.CardinalFace;
    });

    const int32 MaxEdge = FMath::Clamp(CVarLavaCardMaxEdge.GetValueOnGameThread(), 4, 16);
    TBitArray<> Used(false, Num);
    TSet<FIntVector> UsedKeys;

    // Stage 1: Axis-aligned flat maximal rectangles (lakes, flat pools, vertical flat waterfalls).
    TMap<FIntVector, int32> FlatLookup;
    FlatLookup.Reserve(Num);
    for (int32 I = 0; I < Num; ++I)
    {
        const FLavaFace& F = Tile.Faces[I];
        const FVector3f ExpectedN(CardinalNormals[F.CardinalFace]);
        const bool bFlat = FVector3f::DotProduct(F.NormalMC, ExpectedN) >= 0.999f &&
            F.Width >= 0.85f && F.Width <= 1.05f &&
            F.Height >= 0.85f && F.Height <= 1.05f;
        if (bFlat)
        {
            FlatLookup.Add(MakeSlotKey(F.Block, int8(F.CardinalFace)), I);
        }
    }

    const auto PlaneCoordOf = [](const FLavaFace& F) -> float
    {
        const FVector3f Local = F.WorldCenterMC - FVector3f(F.Block);
        switch (F.CardinalFace)
        {
            case 0: case 1: return Local.Y;
            case 2: case 3: return Local.Z;
            default: return Local.X;
        }
    };

    for (int32 AnchorIdx = 0; AnchorIdx < Num; ++AnchorIdx)
    {
        if (Used[AnchorIdx]) continue;
        const FLavaFace& A = Tile.Faces[AnchorIdx];
        const int32* SelfPtr = FlatLookup.Find(MakeSlotKey(A.Block, int8(A.CardinalFace)));
        if (!SelfPtr || *SelfPtr != AnchorIdx) continue;

        const FIntVector N = CardinalNormals[A.CardinalFace];
        const FIntVector U = N.X ? FIntVector(0, 1, 0) : FIntVector(1, 0, 0);
        const FIntVector V = N.Z ? FIntVector(0, 1, 0) : FIntVector(0, 0, 1);
        const float AnchorPlane = PlaneCoordOf(A);

        const auto Matches = [&](const FIntVector& BPos)
        {
            const int32* OtherIdx = FlatLookup.Find(MakeSlotKey(BPos, int8(A.CardinalFace)));
            if (!OtherIdx || Used[*OtherIdx]) return false;
            const FLavaFace& B = Tile.Faces[*OtherIdx];
            if (B.Level != A.Level) return false;
            if (FMath::Abs(PlaneCoordOf(B) - AnchorPlane) > 0.06f) return false;
            if (!ColorsCompatible(A.LinearColor, B.LinearColor, 0.92f)) return false;
            return true;
        };

        int32 Width = 1;
        while (Width < MaxEdge && Matches(A.Block + U * Width)) ++Width;
        int32 Height = 1;
        int32 Span = Width;
        for (int32 Y = 1; Y < MaxEdge; ++Y)
        {
            int32 X = 0;
            while (X < Span && Matches(A.Block + U * X + V * Y)) ++X;
            if (!X) break;
            Span = X;
            if (Span * (Y + 1) > Width * Height)
            {
                Width = Span;
                Height = Y + 1;
            }
            if (Span * MaxEdge <= Width * Height) break;
        }
        if (Width * Height < 2) continue;

        FLinearColor ColorSum = FLinearColor::Black;
        float AreaSum = 0.0f;
        float PowerSum = 0.0f;
        float ShareSum = 0.0f;
        FVector CenterSum = FVector::ZeroVector;
        FBox Bounds(ForceInit);
        for (int32 Y = 0; Y < Height; ++Y)
        for (int32 X = 0; X < Width; ++X)
        {
            const int32 Idx = FlatLookup.FindChecked(MakeSlotKey(A.Block + U * X + V * Y, int8(A.CardinalFace)));
            Used[Idx] = true;
            const FLavaFace& F = Tile.Faces[Idx];
            ColorSum += F.LinearColor * F.Area;
            AreaSum += F.Area;
            PowerSum += F.Power * F.Area;
            ShareSum += F.SurfaceShare;
            CenterSum += FVector(F.WorldCenterMC) * F.Area;
            Bounds += FVector(F.WorldCenterMC);
        }

        const int32 Count = Width * Height;
        FLavaCluster C;
        C.MinBlock = A.Block;
        C.StableKey = AllocateClusterKey(A.Block, A.CardinalFace, UsedKeys);
        C.NormalMC = FVector(N);
        C.AxisUMC = FVector(U);
        C.CenterMC = AreaSum > 0.0f ? (CenterSum / AreaSum) : FVector(A.WorldCenterMC);
        C.LinearColor = AreaSum > 0.0f ? (ColorSum / AreaSum) : A.LinearColor;
        C.LinearColor.A = 1.0f;
        C.WidthBlocks = float(Width);
        C.HeightBlocks = float(Height);
        C.DepthBlocks = 0.0f;
        C.ActualArea = AreaSum;
        C.FillRatio = FMath::Clamp(AreaSum / FMath::Max(C.WidthBlocks * C.HeightBlocks, 0.25f), 0.25f, 1.0f);
        C.MeanPower = AreaSum > 0.0f ? (PowerSum / AreaSum) : A.Power;
        C.MeanSurfaceShare = ShareSum / float(Count);
        C.FaceCount = Count;
        C.Level = A.Level;
        C.CardinalFace = A.CardinalFace;
        C.bFlatRect = true;
        C.bOmnidirectionalCard = false;
        const FVector Expand = FVector(U).GetAbs() * 0.5 + FVector(V).GetAbs() * 0.5 + FVector(N).GetAbs() * 0.12;
        C.WorldBoundsMC = Bounds.ExpandBy(Expand);

        if (A.CardinalFace == 1 && Count >= 16)
        {
            C.Topology = ELavaTopology::Lake;
        }
        else if (A.CardinalFace >= 2 && (Height >= 3 || Width >= 3 || Count >= 4))
        {
            C.Topology = ELavaTopology::Waterfall;
        }
        else if (Count >= 4)
        {
            C.Topology = ELavaTopology::Pool;
        }
        else
        {
            C.Topology = ELavaTopology::Irregular;
        }
        Tile.Clusters.Add(C);
    }

    // Stage 2: Connected-component + normal clustering + PCA OBR fitting for sloped flows,
    // stepped cascades, waterfalls, corners, and irregular/branched channels.
    TMap<FIntVector, TArray<int32, TInlineAllocator<4>>> SpatialHash;
    for (int32 I = 0; I < Num; ++I)
    {
        if (!Used[I])
        {
            SpatialHash.FindOrAdd(Tile.Faces[I].Block).Add(I);
        }
    }

    TArray<int32> Queue;
    for (int32 Seed = 0; Seed < Num; ++Seed)
    {
        if (Used[Seed]) continue;
        Used[Seed] = true;
        Queue.Reset();
        Queue.Add(Seed);

        for (int32 Head = 0; Head < Queue.Num(); ++Head)
        {
            const FLavaFace& Cur = Tile.Faces[Queue[Head]];
            for (int32 DX = -1; DX <= 1; ++DX)
            for (int32 DY = -1; DY <= 1; ++DY)
            for (int32 DZ = -1; DZ <= 1; ++DZ)
            {
                if (DX == 0 && DY == 0 && DZ == 0) continue;
                // 18-connectivity bridges sloped steps and diagonal turns without jumping across detached corners.
                if (FMath::Abs(DX) + FMath::Abs(DY) + FMath::Abs(DZ) > 2) continue;
                const FIntVector NeighborBlock = Cur.Block + FIntVector(DX, DY, DZ);
                const auto* List = SpatialHash.Find(NeighborBlock);
                if (!List) continue;
                for (const int32 OtherIdx : *List)
                {
                    if (Used[OtherIdx]) continue;
                    const FLavaFace& Other = Tile.Faces[OtherIdx];
                    if (FVector3f::DotProduct(Cur.NormalMC, Other.NormalMC) < 0.78f) continue;
                    if (FVector3f::DistSquared(Cur.WorldCenterMC, Other.WorldCenterMC) > FMath::Square(1.75f)) continue;
                    if (!ColorsCompatible(Cur.LinearColor, Other.LinearColor, 0.92f)) continue;
                    if (LightingLod)
                    {
                        const FVector Mid = FVector((Cur.WorldCenterMC + Other.WorldCenterMC) * 0.5f + (Cur.NormalMC + Other.NormalMC) * 0.125f);
                        const FBox Probe(Mid - FVector(0.08), Mid + FVector(0.08));
                        if (LightingLod->IntersectsBarrier(Probe)) continue;
                    }
                    Used[OtherIdx] = true;
                    Queue.Add(OtherIdx);
                }
            }
        }

        // Canonical sort inside component ensures deterministic splitting order.
        Queue.Sort([&](int32 I, int32 J)
        {
            const FLavaFace& A = Tile.Faces[I];
            const FLavaFace& B = Tile.Faces[J];
            if (A.Block != B.Block)
            {
                if (A.Block.X != B.Block.X) return A.Block.X < B.Block.X;
                if (A.Block.Y != B.Block.Y) return A.Block.Y < B.Block.Y;
                return A.Block.Z < B.Block.Z;
            }
            return A.CardinalFace < B.CardinalFace;
        });
        FitAndPartitionComponent(Tile, MoveTemp(Queue), 0, Tile.Clusters, UsedKeys);
    }
}

void FBridgeLavaLighting::FitAndPartitionComponent(
    const FLavaTile& Tile,
    TArray<int32>&& Indices,
    int32 Depth,
    TArray<FLavaCluster>& OutClusters,
    TSet<FIntVector>& UsedKeys) const
{
    if (Indices.IsEmpty()) return;

    FVector CenterSum = FVector::ZeroVector;
    FVector NormalSum = FVector::ZeroVector;
    FLinearColor ColorSum = FLinearColor::Black;
    float AreaSum = 0.0f;
    float PowerSum = 0.0f;
    float ShareSum = 0.0f;
    uint8 MaxLevel = 1;
    FIntVector MinBlock = Tile.Faces[Indices[0]].Block;
    FBox Bounds(ForceInit);

    for (const int32 Idx : Indices)
    {
        const FLavaFace& F = Tile.Faces[Idx];
        const float W = FMath::Max(F.Area, 0.05f);
        CenterSum += FVector(F.WorldCenterMC) * W;
        NormalSum += FVector(F.NormalMC) * W;
        ColorSum += F.LinearColor * W;
        AreaSum += F.Area;
        PowerSum += F.Power * W;
        ShareSum += F.SurfaceShare;
        MaxLevel = FMath::Max(MaxLevel, F.Level);
        Bounds += FVector(F.WorldCenterMC);
        if (F.Block.X < MinBlock.X ||
            (F.Block.X == MinBlock.X && (F.Block.Y < MinBlock.Y || (F.Block.Y == MinBlock.Y && F.Block.Z < MinBlock.Z))))
        {
            MinBlock = F.Block;
        }
    }

    const FVector Centroid = CenterSum / FMath::Max(AreaSum, 0.05f);
    const FVector Normal = NormalSum.SizeSquared() > 1.e-5 ? NormalSum.GetUnsafeNormal() : FVector(0.0, 1.0, 0.0);
    const FVector RefHint = FMath::Abs(Normal.Y) < 0.85 ? FVector(0.0, 1.0, 0.0) : FVector(1.0, 0.0, 0.0);
    const FVector T0 = FVector::CrossProduct(Normal, RefHint).GetSafeNormal();
    const FVector T1 = FVector::CrossProduct(Normal, T0).GetSafeNormal();

    // Exact 2x2 area-weighted covariance PCA to align the OBR with the dominant flow/strip axis.
    double C00 = 0.0, C01 = 0.0, C11 = 0.0;
    float MinNormalDot = 1.0f;
    for (const int32 Idx : Indices)
    {
        const FLavaFace& F = Tile.Faces[Idx];
        const FVector D = FVector(F.WorldCenterMC) - Centroid;
        const double P0 = FVector::DotProduct(D, T0);
        const double P1 = FVector::DotProduct(D, T1);
        const double W = FMath::Max(double(F.Area), 0.05);
        C00 += W * P0 * P0;
        C01 += W * P0 * P1;
        C11 += W * P1 * P1;
        MinNormalDot = FMath::Min(MinNormalDot, float(FVector::DotProduct(FVector(F.NormalMC), Normal)));
    }
    FVector AxisU = T0;
    if (FMath::Abs(C01) > 1.e-6 || C11 > C00)
    {
        const double Angle = 0.5 * FMath::Atan2(2.0 * C01, C00 - C11);
        AxisU = (T0 * FMath::Cos(Angle) + T1 * FMath::Sin(Angle)).GetSafeNormal();
    }
    const FVector AxisV = FVector::CrossProduct(Normal, AxisU).GetSafeNormal();

    double MinU = DBL_MAX, MaxU = -DBL_MAX;
    double MinV = DBL_MAX, MaxV = -DBL_MAX;
    double MinN = DBL_MAX, MaxN = -DBL_MAX;
    for (const int32 Idx : Indices)
    {
        const FLavaFace& F = Tile.Faces[Idx];
        const FVector FU = FVector(F.WidthAxisMC) * (0.5 * F.Width);
        const FVector FV = FVector::CrossProduct(FVector(F.NormalMC), FVector(F.WidthAxisMC)).GetSafeNormal() * (0.5 * F.Height);
        for (int32 SU = -1; SU <= 1; SU += 2)
        for (int32 SV = -1; SV <= 1; SV += 2)
        {
            const FVector Corner = FVector(F.WorldCenterMC) + FU * SU + FV * SV - Centroid;
            const double U = FVector::DotProduct(Corner, AxisU);
            const double V = FVector::DotProduct(Corner, AxisV);
            const double N = FVector::DotProduct(Corner, Normal);
            MinU = FMath::Min(MinU, U); MaxU = FMath::Max(MaxU, U);
            MinV = FMath::Min(MinV, V); MaxV = FMath::Max(MaxV, V);
            MinN = FMath::Min(MinN, N); MaxN = FMath::Max(MaxN, N);
        }
    }

    const float Width = FMath::Max(float(MaxU - MinU), 0.75f);
    const float Height = FMath::Max(float(MaxV - MinV), 0.75f);
    const float DepthN = FMath::Max(float(MaxN - MinN), 0.0f);
    const float FillRatio = FMath::Clamp(AreaSum / FMath::Max(Width * Height, 0.25f), 0.25f, 1.0f);

    // Adaptively bisect curved, L-shaped, overly long, or steep stepped components.
    if (Depth < 3 && Indices.Num() >= 4 &&
        (FillRatio < 0.58f || Width > 10.0f || Height > 10.0f || DepthN > 1.35f))
    {
        Indices.Sort([&](int32 I, int32 J)
        {
            const double UI = FVector::DotProduct(FVector(Tile.Faces[I].WorldCenterMC) - Centroid, AxisU);
            const double UJ = FVector::DotProduct(FVector(Tile.Faces[J].WorldCenterMC) - Centroid, AxisU);
            return UI < UJ;
        });
        const int32 Mid = Indices.Num() / 2;
        if (Mid >= 2 && Indices.Num() - Mid >= 2)
        {
            TArray<int32> Left(Indices.GetData(), Mid);
            TArray<int32> Right(Indices.GetData() + Mid, Indices.Num() - Mid);
            FitAndPartitionComponent(Tile, MoveTemp(Left), Depth + 1, OutClusters, UsedKeys);
            FitAndPartitionComponent(Tile, MoveTemp(Right), Depth + 1, OutClusters, UsedKeys);
            return;
        }
    }

    const FVector BoxCenter = Centroid + AxisU * (0.5 * (MinU + MaxU)) + AxisV * (0.5 * (MinV + MaxV)) + Normal * (0.5 * (MinN + MaxN));
    const uint8 Cardinal = DominantCardinalFace(FVector3f(Normal));
    const uint8 Bucket = (Normal.Y > 0.35 && Normal.Y < 0.995) ? 6u : (MinNormalDot < 0.90f ? 7u : Cardinal);

    FLavaCluster C;
    C.MinBlock = MinBlock;
    C.StableKey = AllocateClusterKey(MinBlock, Bucket, UsedKeys);
    C.CenterMC = BoxCenter;
    C.NormalMC = Normal;
    C.AxisUMC = AxisU;
    C.LinearColor = ColorSum / FMath::Max(AreaSum, 0.05f);
    C.LinearColor.A = 1.0f;
    C.WidthBlocks = Width;
    C.HeightBlocks = Height;
    C.DepthBlocks = DepthN;
    C.ActualArea = AreaSum;
    C.FillRatio = FillRatio;
    C.MeanPower = PowerSum / FMath::Max(AreaSum, 0.05f);
    C.MeanSurfaceShare = ShareSum / float(Indices.Num());
    C.FaceCount = Indices.Num();
    C.Level = MaxLevel;
    C.CardinalFace = Cardinal;
    C.bFlatRect = false;
    C.bOmnidirectionalCard = (MinNormalDot < 0.90f) || (DepthN > 0.45f && Indices.Num() >= 2);
    C.WorldBoundsMC = Bounds.ExpandBy(FVector(0.5));

    if (Indices.Num() == 1 || AreaSum < 1.5f)
    {
        C.Topology = ELavaTopology::Pocket;
    }
    else if (FMath::Abs(Normal.Y) <= 0.35)
    {
        C.Topology = ELavaTopology::Waterfall;
    }
    else if ((Width / Height >= 2.1f || Height / Width >= 2.1f) || (Normal.Y > 0.35 && Normal.Y < 0.995))
    {
        C.Topology = ELavaTopology::Stream;
    }
    else
    {
        C.Topology = ELavaTopology::Irregular;
    }
    OutClusters.Add(C);
}

void FBridgeLavaLighting::Update(const FVector& CameraPositionMC, const FBridgeLightingLod* LightingLod, bool bNetherModern, float Clock)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftFitLavaHybrid);

    const int32 ClusterMode = CVarLavaClusterMode.GetValueOnGameThread();
    const int32 CardMaxEdge = FMath::Clamp(CVarLavaCardMaxEdge.GetValueOnGameThread(), 4, 16);
    const bool bModeChanged = ClusterMode != LastClusterMode || CardMaxEdge != LastCardMaxEdge;
    if (bModeChanged)
    {
        LastClusterMode = ClusterMode;
        LastCardMaxEdge = CardMaxEdge;
        for (auto& Pair : Tiles)
        {
            Pair.Value.bClustersDirty = true;
            DirtyTiles.Add(Pair.Key);
        }
    }

    const float Gain = BridgeQuality::LumenGiEnabled()
        ? GlobalGiScale() * BridgeQuality::BlockLightScale() * (bNetherModern ? FBridgeNetherAtmosphere::EmissiveScale() : 1.0f)
        : 0.0f;
    const bool bGainChanged = !FMath::IsNearlyEqual(Gain, LastCardGain, 0.005f) || bNetherModern != bLastNetherModern;
    const bool bMoved = FVector::DistSquared(CameraPositionMC, WindowCenterMC) >= 64.0;

    TSet<FIntVector> ResidencyChanges;
    const auto InCardWindow = [&](const FIntVector& Key, bool bResident)
    {
        const FVector Delta = (FVector(TileOriginMC(Key)) - WindowCenterMC).GetAbs();
        const double DistSq = (Delta - FVector(8.0)).ComponentMax(FVector::ZeroVector).SizeSquared();
        const double Radius = BlockLightDistanceBlocks + (bResident ? 28.0 : 12.0);
        return Gain > 0.001f && DistSq <= FMath::Square(Radius);
    };

    if (bMoved || bGainChanged || bModeChanged)
    {
        WindowCenterMC = CameraPositionMC;
        LastCardGain = Gain;
        bLastNetherModern = bNetherModern;
        for (const auto& Pair : Tiles)
        {
            const bool bResident = !Pair.Value.ActiveCards.IsEmpty();
            if (bResident ? (bGainChanged || !InCardWindow(Pair.Key, true)) : InCardWindow(Pair.Key, false))
            {
                ResidencyChanges.Add(Pair.Key);
            }
        }
    }

    if (!DirtyTiles.IsEmpty() || !ResidencyChanges.IsEmpty())
    {
        for (const FIntVector& Key : DirtyTiles)
        {
            if (FLavaTile* Tile = Tiles.Find(Key))
            {
                if (Tile->Faces.IsEmpty())
                {
                    for (auto& CardPair : Tile->ActiveCards) ReleaseCard(CardPair.Value);
                    Tile->ActiveCards.Reset();
                    Tile->Clusters.Reset();
                }
                else
                {
                    RebuildTile(*Tile, LightingLod);
                    FindVents(*Tile);
                }
                Tile->bClustersDirty = false;
            }
        }
        ResidencyChanges.Append(DirtyTiles);
        DirtyTiles.Reset();

        for (const FIntVector& Key : ResidencyChanges)
        {
            FLavaTile* Tile = Tiles.Find(Key);
            if (!Tile) continue;
            if (Tile->Faces.IsEmpty())
            {
                Tiles.Remove(Key);
                continue;
            }
            const bool bInWindow = InCardWindow(Key, !Tile->ActiveCards.IsEmpty());
            TMap<FIntVector, FCardHandle> OldCards = MoveTemp(Tile->ActiveCards);
            Tile->ActiveCards.Reset();

            for (FLavaCluster& Cluster : Tile->Clusters)
            {
                Cluster.bHasActiveCard = false;
                // Legacy mode only creates cards for flat merged rects >= 4 blocks; hybrid mode covers
                // lakes, pools, waterfalls, sloped streams, and irregular emitters >= 0.75 blocks.
                const bool bEligible = bInWindow && (ClusterMode == 0
                    ? (Cluster.bFlatRect && Cluster.FaceCount >= 4)
                    : (Cluster.ActualArea >= 0.75f));
                if (!bEligible) continue;

                FCardHandle Handle;
                const bool bReused = OldCards.RemoveAndCopyValue(Cluster.StableKey, Handle);
                if (!bReused)
                {
                    Handle.PoolIndex = AcquireCard();
                    if (Handle.PoolIndex == INDEX_NONE) continue;
                }
                UStaticMeshComponent* Card = CardPool[Handle.PoolIndex].Get();
                if (!Card) continue;

                const FVector N_ue = BridgeWire::ToUnreal(Cluster.NormalMC.X, Cluster.NormalMC.Y, Cluster.NormalMC.Z).GetSafeNormal();
                const FVector U_ue = BridgeWire::ToUnreal(Cluster.AxisUMC.X, Cluster.AxisUMC.Y, Cluster.AxisUMC.Z).GetSafeNormal();
                const FVector P_ue = BridgeWire::ToUnreal(Cluster.CenterMC.X, Cluster.CenterMC.Y, Cluster.CenterMC.Z) * BridgeWire::BlockSize;
                const float ThicknessBlocks = Cluster.bOmnidirectionalCard
                    ? FMath::Clamp(Cluster.DepthBlocks + 0.40f, 0.45f, 0.90f)
                    : 0.50f;
                const float RecessCm = (Cluster.bOmnidirectionalCard ? 0.20f : 0.5f * ThicknessBlocks) * BridgeWire::BlockSize;
                const FTransform Local(
                    FRotationMatrix::MakeFromXY(N_ue, U_ue).ToQuat(),
                    P_ue - N_ue * RecessCm,
                    FVector(ThicknessBlocks, FMath::Max(Cluster.WidthBlocks, 0.75f), FMath::Max(Cluster.HeightBlocks, 0.75f)) * (BridgeWire::BlockSize / 100.0));

                const bool bTransformChanged = !bReused || !Handle.LastTransform.Equals(Local, 0.05);
                if (bTransformChanged)
                {
                    Card->SetRelativeTransform(Local);
                    Handle.LastTransform = Local;
                }

                // Energy-conserving card radiance weighted by actual fill ratio so irregular OBRs never over-emit.
                const FLinearColor Radiance = Cluster.LinearColor * (48.0f * Gain * Cluster.MeanPower * Cluster.FillRatio);
                const FLinearColor Direction(N_ue.X, N_ue.Y, N_ue.Z, Cluster.bOmnidirectionalCard ? 1.0f : 0.0f);
                const bool bRadianceChanged = !bReused ||
                    !Handle.LastRadiance.Equals(Radiance, FMath::Max(0.05f, 0.02f * Radiance.GetMax())) ||
                    !Handle.LastDirection.Equals(Direction, 0.01f);

                if (auto* Mat = Cast<UMaterialInstanceDynamic>(Card->GetMaterial(0)))
                {
                    if (bRadianceChanged)
                    {
                        Mat->SetScalarParameterValue(TEXT("EnvClock"), Clock);
                        Mat->SetVectorParameterValue(TEXT("Radiance"), Radiance);
                        Mat->SetVectorParameterValue(TEXT("Direction"), Direction);
                        Handle.LastRadiance = Radiance;
                        Handle.LastDirection = Direction;
                    }
                }

                if (!bReused)
                {
                    Card->SetVisibility(true);
                }
                else if (bRadianceChanged || bTransformChanged)
                {
                    Card->InvalidateLumenSurfaceCache();
                }

                Cluster.bHasActiveCard = true;
                Tile->ActiveCards.Add(Cluster.StableKey, Handle);
            }

            for (auto& Leftover : OldCards)
            {
                ReleaseCard(Leftover.Value);
            }
        }
    }

    // Refresh the low-frequency heat field only. Limit both the pool walk and recaptures,
    // including after a teleport or pause. Static cards keep their last low-pass sample.
    int32 Budget = FMath::Clamp(CVarLavaRefresh.GetValueOnGameThread(), 0, 8);
    if (Gain > 0.001f && Budget && FMath::Abs(Clock - LastRefresh) >= 0.1f)
    {
        LastRefresh = Clock;
        const FVector Eye = BridgeWire::ToUnreal(CameraPositionMC.X, CameraPositionMC.Y, CameraPositionMC.Z) * BridgeWire::BlockSize;
        const int32 Count = CardPool.Num();
        for (int32 I = 0; I < FMath::Min(Count, 32) && Budget > 0; ++I)
        {
            if (RefreshCursor >= Count) RefreshCursor = 0;
            UStaticMeshComponent* Card = CardPool[RefreshCursor++].Get();
            if (!Card || !Card->IsVisible() ||
                FVector::DistSquared(Eye, Card->GetRelativeLocation()) > FMath::Square(24.0 * BridgeWire::BlockSize)) continue;
            if (auto* Mat = Cast<UMaterialInstanceDynamic>(Card->GetMaterial(0)))
            {
                Mat->SetScalarParameterValue(TEXT("EnvClock"), Clock);
                Card->InvalidateLumenSurfaceCache();
                --Budget;
            }
        }
    }

    if (CVarLavaDebugStats.GetValueOnGameThread() != 0)
    {
        const double Now = FPlatformTime::Seconds();
        if (Now >= NextDebugLogAt)
        {
            NextDebugLogAt = Now + 2.0;
            const FLavaLightingStats S = GetStats();
            UE_LOG(LogMinecraftLavaLighting, Display,
                TEXT("LavaStats mode=%d tiles=%d faces=%d clusters=%d (lake=%d pool=%d fall=%d stream=%d irreg=%d pocket=%d) cards=%d/%d"),
                ClusterMode, S.Tiles, S.SourceFaces, S.Clusters,
                S.Lakes, S.Pools, S.Waterfalls, S.Streams, S.Irregulars, S.Pockets,
                S.ActiveCards, S.PooledCards);
        }
    }
}

void FBridgeLavaLighting::GatherProxyCandidates(
    const FVector& CameraPositionMC,
    const FVector& CameraForwardMC,
    double HalfFrustumConeRad,
    double TurnAlpha,
    bool bScreenImportance,
    double BaseHysteresis,
    double MaxRangeBlocks,
    bool bMegaLights,
    bool bLumenGiActive,
    bool bMergeLakeTops,
    float BaseLumens,
    const FBridgeLightingLod* LightingLod,
    const FBridgeGlassLighting* GlassLighting,
    const TFunctionRef<bool(const FIntVector&)>& IsCurrentlySelected,
    TArray<FLavaProxyDescriptor>& OutCandidates) const
{
    const float DirectScale = DirectProxyScale();
    if (DirectScale <= 0.0f || Tiles.IsEmpty()) return;

    const int32 ClusterMode = CVarLavaClusterMode.GetValueOnGameThread();
    const float LakeProxyScale = FMath::Clamp(CVarLavaLakeProxy.GetValueOnGameThread(), 0.0f, 1.0f);
    const float BounceScale = IndirectBounceScale();
    const float SpecScale = SpecularScale();
    const float VolScale = VolumetricScatteringScale();
    const float MaxPeakRad = FMath::Max(40.0f, CVarLavaMaxPeakRadiance.GetValueOnGameThread());
    const float CardWeight = FMath::Clamp(GlobalGiScale(), 0.0f, 1.0f);
    const double RangeSq = FMath::Square(MaxRangeBlocks);
    constexpr double RearPenaltyRangeSq = FMath::Square(8.0);
    const bool bHasCamFwd = !CameraForwardMC.IsNearlyZero();
    const FVector CamFwdDir = bHasCamFwd ? CameraForwardMC.GetSafeNormal() : FVector::ZeroVector;

    for (const auto& Pair : Tiles)
    {
        const FVector Center = FVector(TileOriginMC(Pair.Key));
        const FVector Delta = (Center - CameraPositionMC).GetAbs();
        const FVector DistToBounds = (Delta - FVector(8.0)).ComponentMax(FVector::ZeroVector);
        if (DistToBounds.SizeSquared() > RangeSq) continue;

        for (const FLavaCluster& Cluster : Pair.Value.Clusters)
        {
            // Legacy Nether toggle suppresses lake top-face proxies while preserving cards and waterfalls.
            if (!bMergeLakeTops && Cluster.Topology == ELavaTopology::Lake && Cluster.CardinalFace == 1)
            {
                continue;
            }

            const FVector ToCluster = Cluster.CenterMC - CameraPositionMC;
            const double DistanceSq = ToCluster.SizeSquared();
            if (DistanceSq > RangeSq) continue;

            const bool bCardActive = bLumenGiActive && Cluster.bHasActiveCard && CardWeight > 0.01f;
            const bool bHardwareGi = BridgeQuality::HardwareGiEnabled();
            float Residual = 1.0f;
            if (ClusterMode == 0)
            {
                Residual = bCardActive
                    ? FMath::Lerp(1.0f, FMath::InvSqrt(float(FMath::Max(1, Cluster.FaceCount))), CardWeight)
                    : 1.0f;
            }
            else
            {
                const float InvSqrtCount = FMath::InvSqrt(float(FMath::Max(1, Cluster.FaceCount)));
                switch (Cluster.Topology)
                {
                    case ELavaTopology::Lake:
                        Residual = bCardActive
                            ? (LakeProxyScale * (bHardwareGi ? 0.14f : 0.45f) * InvSqrtCount)
                            : (0.65f * InvSqrtCount);
                        break;
                    case ELavaTopology::Pool:
                        Residual = bCardActive
                            ? ((bHardwareGi ? 0.16f : 0.50f) * InvSqrtCount)
                            : (0.80f * InvSqrtCount);
                        break;
                    case ELavaTopology::Waterfall:
                        Residual = bCardActive ? ((bHardwareGi ? 0.24f : 0.55f) * InvSqrtCount) : (0.85f * InvSqrtCount);
                        break;
                    case ELavaTopology::Stream:
                        Residual = bCardActive ? ((bHardwareGi ? 0.28f : 0.60f) * InvSqrtCount) : (0.90f * InvSqrtCount);
                        break;
                    case ELavaTopology::Irregular:
                        Residual = bCardActive ? ((bHardwareGi ? 0.26f : 0.55f) * InvSqrtCount) : (0.85f * InvSqrtCount);
                        break;
                    case ELavaTopology::Pocket:
                    default:
                        Residual = bCardActive ? (bHardwareGi ? 0.48f : 0.72f) : 1.0f;
                        break;
                }
            }
            if (Residual <= 1.e-4f) continue;

            const float ProxyWidth = FMath::Clamp(Cluster.WidthBlocks, ClusterMode == 0 ? 0.625f : 0.85f, 12.0f);
            const float ProxyHeight = FMath::Clamp(Cluster.HeightBlocks, ClusterMode == 0 ? 0.625f : 0.85f, 12.0f);
            const float LevelNorm = float(Cluster.Level) / 15.0f;
            const float RawFlux = BaseLumens * FMath::Pow(LevelNorm, 1.25f) *
                Cluster.ActualArea * Residual * DirectScale * Cluster.MeanSurfaceShare;

            // Convert lumens to UE Rect Light radiance: L = (lumens * 10000 / PI) / (0.5 * W_cm * H_cm).
            const float AreaCm2 = (ProxyWidth * float(BridgeWire::BlockSize)) * (ProxyHeight * float(BridgeWire::BlockSize));
            const float RawRadiance = (RawFlux * (10000.0f / UE_PI)) / FMath::Max(0.5f * AreaCm2, 1.0f);
            const float ClampedLumens = (ClusterMode != 0 && RawRadiance > MaxPeakRad)
                ? RawFlux * (MaxPeakRad / RawRadiance)
                : RawFlux;
            if (ClusterMode != 0 && ClampedLumens < 8.0f) continue;

            const float EffectiveRadiance = (ClampedLumens * (10000.0f / UE_PI)) / FMath::Max(0.5f * AreaCm2, 1.0f);
            const float ExtentHalfDiag = 0.5f * FVector2f(ProxyWidth, ProxyHeight).Size();
            const float RangeBlocks = FaceLightRangeBlocks(Cluster.Level);
            const float RadiusScale = FMath::Clamp(
                FMath::Sqrt((ClampedLumens / FMath::Max(BaseLumens, 1.0f)) / float(FMath::Max(1, Cluster.FaceCount))),
                0.45f, 1.0f);
            const float DistributedRadiusCm = FMath::RoundToFloat(RadiusScale * RangeBlocks * float(BridgeWire::BlockSize) * 2.0f) * 0.5f;
            const float AttenuationRadiusCm = FMath::RoundToFloat((DistributedRadiusCm + ExtentHalfDiag * float(BridgeWire::BlockSize)) * 2.0f) * 0.5f;

            // Check obstruction & glass guards.
            bool bOccluded = false;
            if (LightingLod)
            {
                const FVector AbsN = Cluster.NormalMC.GetAbs();
                const FVector LateralInset = (FVector(1.0) - AbsN) * 0.15;
                const FVector MidP = Cluster.WorldBoundsMC.GetCenter();
                const FVector MinP = (Cluster.WorldBoundsMC.Min + LateralInset).ComponentMin(MidP - FVector(0.01));
                const FVector MaxP = (Cluster.WorldBoundsMC.Max - LateralInset).ComponentMax(MidP + FVector(0.01));
                const FBox InsetBounds(MinP, MaxP);
                const FBox FrontPrism = InsetBounds.ShiftBy(Cluster.NormalMC * 0.15) +
                    InsetBounds.ShiftBy(Cluster.NormalMC * 0.75);
                bOccluded = LightingLod->IntersectsBarrier(FrontPrism);
            }
            if (bOccluded && bCardActive) continue;
            const bool bGlassBlocked = GlassLighting &&
                GlassLighting->MayIntersect(FBox(Cluster.CenterMC - FVector(RangeBlocks), Cluster.CenterMC + FVector(RangeBlocks)));
            if (bGlassBlocked && !bCardActive) continue;

            const bool bSelectedNow = IsCurrentlySelected(Cluster.StableKey);
            double ViewPenalty = 1.0;
            double Hysteresis = bSelectedNow ? BaseHysteresis : 1.0;
            if (bHasCamFwd && DistanceSq > 1.e-6)
            {
                const double Distance = FMath::Sqrt(DistanceSq);
                const double Cosine = FMath::Clamp(FVector::DotProduct(ToCluster, CamFwdDir) / Distance, -1.0, 1.0);
                if (bScreenImportance)
                {
                    const double InfluenceBlocks = double(AttenuationRadiusCm) / BridgeWire::BlockSize;
                    const double NearInside = 1.0 - FMath::SmoothStep(0.45 * InfluenceBlocks, 1.05 * InfluenceBlocks, Distance);
                    const double SphereHalfAngle = Distance > InfluenceBlocks
                        ? FMath::Asin(FMath::Clamp(InfluenceBlocks / Distance, 0.0, 1.0))
                        : UE_HALF_PI;
                    const double ViewAngle = FMath::Acos(Cosine);
                    const double CenterOutside = ViewAngle - HalfFrustumConeRad;
                    const double SphereOutside = ViewAngle - (HalfFrustumConeRad + SphereHalfAngle);
                    if (CenterOutside <= 0.0)
                    {
                        ViewPenalty = FMath::Lerp(0.92, 1.0, FMath::SmoothStep(0.0, FMath::Max(0.2, HalfFrustumConeRad), ViewAngle));
                    }
                    else if (SphereOutside <= 0.0)
                    {
                        const double OverlapFrac = FMath::Clamp(CenterOutside / FMath::Max(0.15, SphereHalfAngle), 0.0, 1.0);
                        ViewPenalty = FMath::Lerp(1.0, 1.45, FMath::SmoothStep(0.0, 1.0, OverlapFrac));
                    }
                    else
                    {
                        ViewPenalty = FMath::Lerp(1.45, 2.85, FMath::SmoothStep(0.0, 0.65, SphereOutside));
                    }
                    ViewPenalty = FMath::Lerp(ViewPenalty, FMath::Min(ViewPenalty, 1.12), NearInside);
                    if (bSelectedNow && SphereOutside > 0.0 && TurnAlpha > 0.0)
                    {
                        Hysteresis = FMath::Lerp(BaseHysteresis, 0.95,
                            TurnAlpha * FMath::SmoothStep(0.0, 0.45, SphereOutside) * (1.0 - NearInside));
                    }
                }
                else if (DistanceSq > RearPenaltyRangeSq)
                {
                    ViewPenalty += 0.35 * (1.0 - FMath::SmoothStep(-0.25, -0.05, Cosine));
                }
            }
            const double BaseScore = ((DistanceSq + 1.0) * ViewPenalty) / FMath::Square(double(FMath::Max<uint8>(1, Cluster.Level)));

            FLavaProxyDescriptor Desc;
            Desc.Key = Cluster.StableKey;
            Desc.AnchorBlock = Cluster.MinBlock;
            Desc.CenterMC = Cluster.CenterMC + Cluster.NormalMC * (bMegaLights ? -0.002 : 0.015);
            Desc.NormalMC = Cluster.NormalMC;
            Desc.AxisUMC = Cluster.AxisUMC;
            Desc.Color = Cluster.LinearColor;
            Desc.WidthBlocks = ProxyWidth;
            Desc.HeightBlocks = ProxyHeight;
            Desc.DepthBlocks = Cluster.DepthBlocks;
            Desc.TargetLumens = ClampedLumens;
            Desc.DistributedRadiusCm = DistributedRadiusCm;
            Desc.AttenuationRadiusCm = AttenuationRadiusCm;
            Desc.IndirectLightingIntensity = bCardActive ? BounceScale : FMath::Max(0.35f, BounceScale);
            Desc.SpecularScale = SpecScale;
            // Suppress froxel singularities right above high-radiance lava streams/surfaces.
            Desc.VolumetricScatteringIntensity = ClusterMode == 0
                ? VolScale
                : VolScale * FMath::Clamp(120.0f / FMath::Max(EffectiveRadiance, 120.0f), 0.15f, 1.0f);
            Desc.PriorityScore = float(BaseScore * Hysteresis * FMath::InvSqrt(float(FMath::Max(1, Cluster.FaceCount))));
            Desc.SourceCount = Cluster.FaceCount;
            Desc.Level = Cluster.Level;
            Desc.GeometricFace = Cluster.CardinalFace;
            Desc.Topology = Cluster.Topology;
            Desc.bRequiresShadow = bOccluded;
            Desc.bHasActiveCard = bCardActive;
            Desc.bFlatRect = Cluster.bFlatRect;
            OutCandidates.Add(Desc);
        }
    }
}

int32 FBridgeLavaLighting::TotalSourceCount() const
{
    int32 Total = 0;
    for (const auto& Pair : Tiles) Total += Pair.Value.Faces.Num();
    return Total;
}

int32 FBridgeLavaLighting::EruptionShadowMapCount() const
{
    int32 Count = 0;
    for (const FEruption& Jet : Jets)
    {
        const UPointLightComponent* Light = Jet.Light.Get();
        if (Light && Light->IsRegistered() && Light->IsVisible() && Light->Intensity > 0.f &&
            Light->CastShadows && !Light->bAllowMegaLights)
            ++Count;
    }
    return Count;
}

FLavaLightingStats FBridgeLavaLighting::GetStats() const
{
    FLavaLightingStats S;
    S.Tiles = Tiles.Num();
    S.PooledCards = CardPool.Num();
    for (const auto& Pair : Tiles)
    {
        S.SourceFaces += Pair.Value.Faces.Num();
        S.Clusters += Pair.Value.Clusters.Num();
        S.ActiveCards += Pair.Value.ActiveCards.Num();
        for (const FLavaCluster& C : Pair.Value.Clusters)
        {
            switch (C.Topology)
            {
                case ELavaTopology::Lake: ++S.Lakes; break;
                case ELavaTopology::Pool: ++S.Pools; break;
                case ELavaTopology::Waterfall: ++S.Waterfalls; break;
                case ELavaTopology::Stream: ++S.Streams; break;
                case ELavaTopology::Irregular: ++S.Irregulars; break;
                case ELavaTopology::Pocket: ++S.Pockets; break;
            }
        }
    }
    return S;
}

namespace
{
    TAutoConsoleVariable<int32> CVarEruptions(TEXT("mcue.Lava.Eruptions"), 2,
        TEXT("Maximum nearby lava fountains (0..2). Zero disables surface bursts, particles and lights."));
    TAutoConsoleVariable<float> CVarEruptionLight(TEXT("mcue.Lava.EruptionLight"), 1.f,
        TEXT("Local light gain for lava fountains. Zero leaves only the emissive material."));
    TAutoConsoleVariable<int32> CVarEruptionMegaLights(TEXT("mcue.Lava.EruptionMegaLights"), 1,
        TEXT("Route dynamic lava eruption fountain lights through MegaLights with ray-traced shadows when MegaLights is active."));

    uint32 VentHash(const FIntVector& B)
    {
        uint32 V = uint32(B.X) * 73856093u ^ uint32(B.Y) * 19349663u ^ uint32(B.Z) * 83492791u;
        V = (V ^ (V >> 16)) * 0x7feb352du;
        V = (V ^ (V >> 15)) * 0x846ca68bu;
        return V ^ (V >> 16);
    }
}

void FBridgeLavaLighting::FindVents(FLavaTile& Tile)
{
    // Cache only during section rebuilds. The 3x3 test rejects isolated source blocks,
    // narrow streams, and the lips of waterfalls. Retain alternatives for low ceilings.
    Tile.Vents.Reset();
    if (Tile.Faces.Num() < 9) return;
    TMap<FIntVector, float> Tops;
    for (const FLavaFace& Face : Tile.Faces)
    {
        if (Face.NormalMC.Y > .98f && Face.Area > .75f)
            Tops.Add(Face.Block, Face.WorldCenterMC.Y);
    }
    TArray<FIntVector> Blocks;
    Tops.GetKeys(Blocks);
    Blocks.Sort([](const FIntVector& A, const FIntVector& B) { return VentHash(A) < VentHash(B); });
    for (const FIntVector& B : Blocks)
    {
        const float Y = Tops.FindChecked(B);
        const FVector P(B.X + .5, Y, B.Z + .5);
        if (Tile.Vents.ContainsByPredicate([&](const FVector& V){ return FVector::DistSquared(V, P) < 16.; })) continue;
        bool bClear = true;
        for (int32 Z = -1; Z <= 1 && bClear; ++Z)
        for (int32 X = -1; X <= 1; ++X)
        {
            const float* H = Tops.Find(B + FIntVector(X, 0, Z));
            if (!H || FMath::Abs(*H - Y) > .15f) { bClear = false; break; }
        }
        if (bClear) Tile.Vents.Add(P);
        if (Tile.Vents.Num() == 4) break;
    }
}

bool FBridgeLavaLighting::CreateEruption(FEruption& Jet)
{
    UMaterialInterface* Base = LoadObject<UMaterialInterface>(nullptr,
        TEXT("/Game/Bridge/M_McLavaFountain.M_McLavaFountain"));
    if (!Base) return false;
    Jet.Material.Reset(UMaterialInstanceDynamic::Create(Base, OwnerActor));
    Jet.Mesh.Reset(NewObject<UProceduralMeshComponent>(OwnerActor));
    auto* Mesh = Jet.Mesh.Get();
    Mesh->SetupAttachment(OwnerActor->GetRootComponent());
    Mesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
    Mesh->SetCanEverAffectNavigation(false);
    Mesh->SetVisibleInRayTracing(false);
    Mesh->SetCastShadow(false);
    Mesh->SetReceivesDecals(false);
    Mesh->SetVisibility(false);
    Mesh->SetMaterial(0, Jet.Material.Get());

    // Closed surfaces in a static vertex buffer. UV0 and UV1.xy store the
    // object-space direction and shape class. Quantize the rest positions so
    // subtracting them in WPO is exact even with half precision UVs.
    TArray<FVector> Verts;
    TArray<FVector2D> Radial, Profile, Seeds, Timing;
    TArray<int32> Indices;
    FRandomStream R(91807);
    constexpr int32 Globules = 208;
    constexpr int32 Droplets = 2640;
    constexpr int32 VertCount = Globules * 42 + Droplets * 6 + 64 * 17 + 2;
    Verts.Reserve(VertCount);
    Radial.Reserve(VertCount);
    Profile.Reserve(VertCount);
    Seeds.Reserve(VertCount);
    Timing.Reserve(VertCount);
    Indices.Reserve(VertCount * 6);

    auto AddBody = [&](int32 Type, int32 Sides, int32 Rings, double Emission)
    {
        const FVector2D Rand(R.FRand(), R.FRand());
        const FVector2D Time(Emission, R.FRand());
        const int32 First = Verts.Num();
        auto Add = [&](FVector V)
        {
            V = V.GridSnap(1. / 1024.);
            Verts.Add(V * 800.);
            Radial.Emplace(V.X, V.Y);
            Profile.Emplace(V.Z, double(Type));
            Seeds.Add(Rand);
            Timing.Add(Time);
        };
        Add(FVector::DownVector);
        for (int32 Ring = 0; Ring < Rings; ++Ring)
        {
            const double Latitude = UE_DOUBLE_PI * ((Ring + 1.) / (Rings + 1.) - .5);
            for (int32 Side = 0; Side < Sides; ++Side)
            {
                const double Lon = 2. * UE_DOUBLE_PI * Side / Sides;
                Add(FVector(FMath::Cos(Latitude) * FMath::Cos(Lon),
                    FMath::Cos(Latitude) * FMath::Sin(Lon), FMath::Sin(Latitude)));
            }
        }
        const int32 Last = Verts.Num();
        Add(FVector::UpVector);
        for (int32 Side = 0; Side < Sides; ++Side)
        {
            int32 A = First + 1 + Side;
            int32 B = First + 1 + (Side + 1) % Sides;
            Indices.Append({First, A, B});
            for (int32 Ring = 1; Ring < Rings; ++Ring)
            {
                Indices.Append({A, A + Sides, B, B, A + Sides, B + Sides});
                A += Sides;
                B += Sides;
            }
            Indices.Append({Last, B, A});
        }
    };
    AddBody(2, 64, 17, 0.);
    for (int32 I = 0; I < Globules; ++I) AddBody(1, 8, 5, (I + .5) / Globules);
    for (int32 I = 0; I < Droplets; ++I) AddBody(0, 4, 1, (I + .5) / Droplets);
    check(Verts.Num() == VertCount);
    Mesh->CreateMeshSection(0, Verts, Indices, {}, Radial, Profile, Seeds, Timing, {}, {}, false);
    Mesh->RegisterComponent();
    return true;
}

void FBridgeLavaLighting::CreateEruptionLight(FEruption& Jet)
{
    Jet.Light.Reset(NewObject<UPointLightComponent>(OwnerActor));
    auto* Light = Jet.Light.Get();
    Light->SetupAttachment(OwnerActor->GetRootComponent());
    Light->SetMobility(EComponentMobility::Movable);
    Light->SetIntensityUnits(ELightUnits::Lumens);
    Light->SetCastShadows(false);
    Light->SetCastRaytracedShadows(ECastRayTracedShadow::Disabled);
    Light->MegaLightsShadowMethod = EMegaLightsShadowMethod::RayTracing;
    Light->bAllowMegaLights = false;
    Light->SetSourceRadius(42.f);
    Light->SetIndirectLightingIntensity(0.f);
    Light->SetVolumetricScatteringIntensity(.18f);
    Light->SetVisibility(false);
    Light->RegisterComponent();
}

void FBridgeLavaLighting::UpdateEruptions(const FVector& EyeMC, const FVector& ForwardMC, const FBridgeLightingLod* Lod,
    float Clock, UMaterialInstanceDynamic* Surface, float LightScale)
{
    const int32 Limit = FMath::Clamp(CVarEruptions.GetValueOnGameThread(), 0, 2);
    const float Dt = FMath::Abs(Clock - LastVentCheck);
    if (!Jets[0].Mesh.IsValid() && !Jets[1].Mesh.IsValid() && (!Limit || Tiles.IsEmpty())) return;
    if (Limit && Surface && !Tiles.IsEmpty() &&
        (Dt >= .25f || FVector::DistSquared(EyeMC, LastVentEye) > 9.))
    {
        LastVentEye = EyeMC;
        LastVentCheck = Clock;
        struct FSite { FVector Origin; double Score; float Scale; };
        TArray<FSite, TInlineAllocator<64>> Sites;
        const FIntVector Near = (FIntVector(EyeMC) - FIntVector(8)) >> 4;
        for (int32 Z = -3; Z <= 3; ++Z)
        for (int32 X = -3; X <= 3; ++X)
        for (int32 Y = -2; Y <= 2; ++Y)
        {
            auto* Tile = Tiles.Find(Near + FIntVector(X,Y,Z));
            if (!Tile) continue;
            for (const FVector& P : Tile->Vents)
            {
                const double D2 = FVector::DistSquared(EyeMC, P);
                if (D2 > 42.*42. || EyeMC.Y < P.Y - 4.) continue;
                const auto Clear = [&](double Height) {
                    return !Lod || !Lod->IntersectsBarrier(FBox(P - FVector(.48,-.32,.48), P + FVector(.48,Height,.48)));
                };
                const float Scale = Clear(6.5) ? 1.f : (Clear(3.) ? .46f : (Clear(1.6) ? .23f : 0.f));
                if (!Scale) continue;
                // A fountain behind the viewer should not consume the last slot.
                const double Facing = FVector::DotProduct((P - EyeMC).GetSafeNormal(), ForwardMC);
                const double Penalty = 1. + 12. * (1. - FMath::SmoothStep(.15, .85, Facing));
                const bool bHeld = (Jets[0].bSelected && Jets[0].Origin == P) || (Jets[1].bSelected && Jets[1].Origin == P);
                Sites.Add({P, (D2 + 16.) * Penalty * (bHeld ? .67 : 1.), Scale});
                break;
            }
        }
        Sites.Sort([](const FSite& A, const FSite& B){ return A.Score < B.Score; });
        for (FEruption& J : Jets) J.bSelected = false;
        // Keep identity stable when two sites exchange distance order.
        FSite* Picks[2]{};
        int32 N = 0;
        for (FSite& S : Sites)
        {
            if (N && FVector::DistSquared(Picks[0]->Origin, S.Origin) < 121.) continue;
            Picks[N++] = &S;
            if (N == Limit) break;
        }
        for (int32 Pass = 0; Pass < 2; ++Pass)
        for (FSite*& Pick : Picks)
        {
            if (!Pick) continue;
            for (FEruption& J : Jets)
            {
                if (J.bSelected || (Pass == 0 ? J.Origin != Pick->Origin : J.Fade > 0.f)) continue;
                if (!J.Mesh.IsValid() && !CreateEruption(J)) break;
                if (J.Origin != Pick->Origin)
                {
                    J.Origin = Pick->Origin;
                    J.LastEvent = INDEX_NONE;
                    J.Phase = (VentHash(FIntVector(FMath::FloorToInt(J.Origin.X),
                        FMath::FloorToInt(J.Origin.Y), FMath::FloorToInt(J.Origin.Z))) % 8000) * .001f;
                    UE_CLOG(CVarLavaDebugStats.GetValueOnGameThread(), LogMinecraftLavaLighting, Display,
                        TEXT("LavaVent %s scale=%.2f phase=%.3f"), *J.Origin.ToString(), Pick->Scale, J.Phase);
                }
                J.bSelected = true;
                J.Scale = Pick->Scale;
                Pick = nullptr;
                break;
            }
        }
    }
    const float Step = FMath::Min(.15f, FMath::Abs(Clock - LastJetClock));
    const float EruptionLightScale = BridgeQuality::AutomaticLightsEnabled()
        ? FMath::Clamp(CVarEruptionLight.GetValueOnGameThread(), 0.f, 5.f) * LightScale : 0.f;
    const bool bEruptionMega = EruptionLightScale > 0.f && BridgeQuality::MegaLights() && CVarEruptionMegaLights.GetValueOnGameThread() != 0;
    LastJetClock = Clock;
    for (int32 I = 0; I < 2; ++I)
    {
        FEruption& J = Jets[I];
        const bool bEnabled = Limit && Surface && !Tiles.IsEmpty();
        if (!bEnabled) J.bSelected = false;
        J.Fade = bEnabled ? FMath::Clamp(J.Fade + (J.bSelected ? 2.f : -3.f) * Step, 0.f, 1.f) : 0.f;
        FLinearColor Hotspot(0,0,0,0);
        if (J.Mesh.IsValid())
        {
            const double D = FVector::Distance(EyeMC, J.Origin);
            const float Fade = J.Fade * float(FMath::SmoothStep(.7, 2.4, D) * (1. - FMath::SmoothStep(28., 42., D)));
            // Derive independent event parameters from world location and
            // game time. A pause or a mesh rebuild cannot reroll a live jet.
            const double Period = 7.5 + double(J.Phase) * .31;
            const double Now = double(Clock) + J.Phase;
            const int32 Cycle = FMath::FloorToInt(Now / Period);
            const FIntVector Block(FMath::FloorToInt(J.Origin.X), FMath::FloorToInt(J.Origin.Y), FMath::FloorToInt(J.Origin.Z));
            const uint32 Key = VentHash(Block) ^ (uint32(Cycle) * 0x9e3779b9u);
            auto Random = [Key](int32 Stream)
            {
                return float(VentHash(FIntVector(int32(Key), Stream, 347)) >> 8) * (1.f / 16777216.f);
            };
            const float T = float(Now - Cycle * Period) - Random(0) * 1.32f;
            // Stratified random azimuth: avoid consecutive nearly parallel
            // bursts without storing a mutable history per unloaded vent.
            const uint32 Turn = VentHash(Block) + uint32(Cycle) * 0x61c88647u;
            const float Azimuth = 2.f * UE_PI * (float(Turn >> 8) / 16777216.f + .285f * (Random(1) - .5f));
            const float Tilt = .17f + .26f * Random(2);
            const float Duration = 1.45f + 1.05f * Random(3);
            const float Strength = .59f + .41f * Random(4);
            const float Seed = Random(5) * 6.2831853f;
            const float SidePulse = Random(6);
            const FVector2f Axis(FMath::Cos(Azimuth) * Tilt, FMath::Sin(Azimuth) * Tilt);
            const float U = (T - .52f) / Duration;
            const float Pulse = FMath::SmoothStep(.12f, .95f, T) * (1.f - FMath::SmoothStep(.68f, 1.84f, U));
            const float Heat = Strength * Fade * Pulse * (.79f + .13f * FMath::Sin(U * 11.f + Seed)
                + .08f * FMath::Sin(U * 21.f - Seed));
            const FVector Pos = BridgeWire::ToUnreal(J.Origin.X, J.Origin.Y, J.Origin.Z);
            const bool bVisible = Fade > .002f && T > .12f && T < Duration + 3.35f;
            if (bVisible)
            {
                const FLinearColor Vent(T, J.Scale * Strength, Fade, Seed);
                const FLinearColor Impulse(Axis.X, Axis.Y, Duration, SidePulse);
                const bool bContinuous = J.Mesh->IsVisible() && J.LastEvent == Cycle;
                J.Mesh->SetWorldLocation(Pos * BridgeWire::BlockSize);
                J.Material->SetVectorParameterValue(TEXT("Fountain"), Vent);
                J.Material->SetVectorParameterValue(TEXT("Impulse"), Impulse);
                J.Material->SetVectorParameterValue(TEXT("PreviousFountain"), bContinuous ? J.PreviousVent : Vent);
                J.Material->SetVectorParameterValue(TEXT("PreviousImpulse"), bContinuous ? J.PreviousImpulse : Impulse);
                J.Material->SetScalarParameterValue(TEXT("VisibleGain"), LightScale * VisibleRadianceScale());
                if (J.LastEvent != Cycle && CVarLavaDebugStats.GetValueOnGameThread())
                {
                    UE_LOG(LogMinecraftLavaLighting, Display, TEXT("LavaBurst %s event=%d yaw=%.1f tilt=%.1f duration=%.2f strength=%.2f"),
                        *J.Origin.ToString(), Cycle, FMath::RadiansToDegrees(Azimuth),
                        FMath::RadiansToDegrees(FMath::Atan(Tilt)), Duration, Strength);
                }
                J.PreviousVent = Vent;
                J.PreviousImpulse = Impulse;
                J.LastEvent = Cycle;
            }
            if (J.Mesh->IsVisible() != bVisible) J.Mesh->SetVisibility(bVisible);
            const float Power = Heat * J.Scale * EruptionLightScale;
            if (Power > .001f)
            {
                if (!J.Light.IsValid()) CreateEruptionLight(J);
                J.Light->SetSpecularScale(FBridgeProxySpecular::Read().Scale(.38f));
                if (J.Light->CastShadows != bEruptionMega) J.Light->SetCastShadows(bEruptionMega);
                const bool bRouteMega = bEruptionMega && !BridgeUseGlassDeferredLights();
                if (J.Light->bAllowMegaLights != bRouteMega)
                {
                    J.Light->bAllowMegaLights = bRouteMega;
                    J.Light->MarkRenderStateDirty();
                }
                J.Light->SetIndirectLightingIntensity(bEruptionMega ? .35f : 0.f);
                const float Lift = J.Scale * Strength * Pulse * FMath::SmoothStep(.4f, 1.5f, T);
                const float VerticalBlocks = bEruptionMega ? FMath::Max(.45f, .31f + 1.65f * Lift) : (.31f + 1.65f * Lift);
                const FVector Centroid(Axis.X * 2.35f * Lift, Axis.Y * 2.35f * Lift, VerticalBlocks);
                J.Light->SetWorldLocation((Pos + Centroid) * BridgeWire::BlockSize);
                J.Light->SetAttenuationRadius(380.f + 550.f * J.Scale);
                J.Light->SetLightColor(FLinearColor(1.f, .041f + .128f * Pulse, .008f + .013f * Pulse));
                J.Light->SetIntensity(28500.f * Power);
            }
            if (J.Light.IsValid() && J.Light->IsVisible() != (Power > .001f)) J.Light->SetVisibility(Power > .001f);
            Hotspot = FLinearColor(FMath::Fmod(Pos.X, 1024.), FMath::Fmod(Pos.Y, 1024.), Pos.Z, Heat);
        }
        if (Surface) Surface->SetVectorParameterValue(I ? TEXT("VentB") : TEXT("VentA"), Hotspot);
    }
}
