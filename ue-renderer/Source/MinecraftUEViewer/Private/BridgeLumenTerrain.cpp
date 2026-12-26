#include "BridgeLumenTerrain.h"

#include "Components/InstancedStaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "Engine/Texture2D.h"
#include "GameFramework/Actor.h"
#include "HAL/IConsoleManager.h"
#include "Materials/MaterialInterface.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "TextureResource.h"
#if WITH_DEV_AUTOMATION_TESTS
#include "Engine/World.h"
#include "Misc/AutomationTest.h"
#endif

namespace
{
    TAutoConsoleVariable<int32> CVarLumenTerrainProxy(TEXT("mcue.Lumen.TerrainProxy"), 1,
        TEXT("Voxel-derived Software Lumen terrain occluder & bounce proxy: 0 = off, 1 = auto (Software Lumen only), 2 = force on."));
    TAutoConsoleVariable<int32> CVarLumenTerrainProxyRadius(TEXT("mcue.Lumen.TerrainProxyRadius"), 5,
        TEXT("Horizontal residency radius in chunks for Software Lumen terrain proxy boxes."));

    // Half-open integer bounds over section centers at 16 * Key + 8.
    struct FSectionWindow
    {
        FIntVector Min, End;

        static FSectionWindow Make(const FVector& Center, int32 RadiusChunks, bool bResident)
        {
            const double Horizontal = (RadiusChunks + int32(bResident)) * 16.0;
            const FVector Extent(Horizontal, bResident ? 80.0 : 64.0, Horizontal);
            const FVector Lower = (Center - Extent - FVector(8.0)) / 16.0;
            const FVector Upper = (Center + Extent - FVector(8.0)) / 16.0;
            return {{FMath::CeilToInt32(Lower.X), FMath::CeilToInt32(Lower.Y), FMath::CeilToInt32(Lower.Z)},
                {FMath::FloorToInt32(Upper.X) + 1, FMath::FloorToInt32(Upper.Y) + 1, FMath::FloorToInt32(Upper.Z) + 1}};
        }

        bool Contains(const FIntVector& Key) const
        {
            return Key.X >= Min.X && Key.X < End.X && Key.Y >= Min.Y && Key.Y < End.Y && Key.Z >= Min.Z && Key.Z < End.Z;
        }

        FSectionWindow Intersect(const FSectionWindow& Other) const
        {
            return {Min.ComponentMax(Other.Min), End.ComponentMin(Other.End)};
        }

        int32 Volume() const
        {
            const FIntVector Size = (End - Min).ComponentMax(FIntVector::ZeroValue);
            return Size.X * Size.Y * Size.Z;
        }

        template <typename F>
        void ForEachDifference(const FSectionWindow& Shared, F&& Visit) const
        {
            const auto VisitBox = [&Visit](const FSectionWindow& Box)
            {
                for (int32 Z = Box.Min.Z; Z < Box.End.Z; ++Z)
                for (int32 Y = Box.Min.Y; Y < Box.End.Y; ++Y)
                for (int32 X = Box.Min.X; X < Box.End.X; ++X)
                    Visit(FIntVector(X, Y, Z));
            };
            if (Shared.Volume() == 0)
            {
                VisitBox(*this);
                return;
            }
            FSectionWindow Remaining = *this;
            for (int32 Axis = 0; Axis < 3; ++Axis)
            {
                FSectionWindow Lower = Remaining, Upper = Remaining;
                Lower.End[Axis] = Shared.Min[Axis];
                Upper.Min[Axis] = Shared.End[Axis];
                if (Lower.Volume() > 0) VisitBox(Lower);
                if (Upper.Volume() > 0) VisitBox(Upper);
                Remaining.Min[Axis] = Shared.Min[Axis];
                Remaining.End[Axis] = Shared.End[Axis];
            }
        }
    };

    bool SameProxyBoxes(TConstArrayView<McTerrain::FLumenProxyBox> Left, TConstArrayView<McTerrain::FLumenProxyBox> Right)
    {
        if (Left.Num() != Right.Num()) return false;
        for (int32 I = 0; I < Left.Num(); ++I)
        {
            const McTerrain::FLumenProxyBox& A = Left[I];
            const McTerrain::FLumenProxyBox& B = Right[I];
            if (A.MinX != B.MinX || A.MinY != B.MinY || A.MinZ != B.MinZ ||
                A.MaxX != B.MaxX || A.MaxY != B.MaxY || A.MaxZ != B.MaxZ ||
                A.RepUV != B.RepUV || A.Tint != B.Tint)
            {
                return false;
            }
        }
        return true;
    }

    bool CanRecaptureProxyAlbedo()
    {
        static const IConsoleVariable* EnableInvalidation = IConsoleManager::Get().FindConsoleVariable(
            TEXT("r.LumenScene.SurfaceCache.CardCaptureEnableInvalidation"));
        return EnableInvalidation && EnableInvalidation->GetInt() != 0;
    }

    FLinearColor SampleBoxAlbedo(const McTerrain::FLumenProxyBox& Box, const FColor* Pixels, int32 SizeX, int32 SizeY)
    {
        FLinearColor Base(0.26f, 0.23f, 0.22f, 1.0f);
        if (Pixels && SizeX > 0 && SizeY > 0)
        {
            const int32 PX = FMath::Clamp(int32(Box.RepUV.X * SizeX), 0, SizeX - 1);
            const int32 PY = FMath::Clamp(int32(Box.RepUV.Y * SizeY), 0, SizeY - 1);
            Base = FLinearColor::FromSRGBColor(Pixels[int64(PY) * SizeX + PX]);
        }
        const FLinearColor Tint(Box.Tint.R / 255.0f, Box.Tint.G / 255.0f, Box.Tint.B / 255.0f, 1.0f);
        return FLinearColor(
            FMath::Clamp(Base.R * Tint.R, 0.03f, 0.90f),
            FMath::Clamp(Base.G * Tint.G, 0.03f, 0.90f),
            FMath::Clamp(Base.B * Tint.B, 0.03f, 0.90f),
            1.0f);
    }
}

FBridgeLumenTerrain::FBridgeLumenTerrain(AActor* InOwner)
    : OwnerActor(InOwner)
{
}

FBridgeLumenTerrain::~FBridgeLumenTerrain()
{
    Reset();
}

int32 FBridgeLumenTerrain::GetProxyMode()
{
    return CVarLumenTerrainProxy.GetValueOnGameThread();
}

bool FBridgeLumenTerrain::EnsureAssets()
{
    if (!OwnerActor) return false;
    if (!CubeMesh.IsValid())
    {
        CubeMesh.Reset(LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube")));
    }
    if (!ProxyMaterial.IsValid())
    {
        ProxyMaterial.Reset(LoadObject<UMaterialInterface>(nullptr, TEXT("/Game/Bridge/M_McTerrainLumenProxy.M_McTerrainLumenProxy")));
    }
    if (!CubeMesh.IsValid() || !ProxyMaterial.IsValid()) return false;

    return true;
}

void FBridgeLumenTerrain::CommitSection(const FIntVector& Section, TConstArrayView<McTerrain::FLumenProxyBox> Boxes, UTexture2D* AlbedoAtlas)
{
    if (Boxes.IsEmpty())
    {
        RemoveSection(Section);
        return;
    }

    FTexture2DMipMap* Mip = nullptr;
    if (AlbedoAtlas)
    {
        if (FTexturePlatformData* PlatformData = AlbedoAtlas->GetPlatformData();
            PlatformData && !PlatformData->Mips.IsEmpty())
        {
            FTexture2DMipMap& Mip0 = PlatformData->Mips[0];
            if (Mip0.BulkData.IsBulkDataLoaded() &&
                Mip0.BulkData.GetBulkDataSize() == int64(Mip0.SizeX) * Mip0.SizeY * sizeof(FColor))
            {
                Mip = &Mip0;
            }
        }
    }

    FSectionEntry& Entry = Sections.FindOrAdd(Section);
    const bool bAtlasReadable = Mip != nullptr;
    // Identical boxes keep the last sample unless the atlas has become readable since then.
    if (SameProxyBoxes(Entry.SourceBoxes, Boxes) && Entry.SampledAtlas == AlbedoAtlas &&
        (Entry.bSampledAtlasPixels || !bAtlasReadable))
    {
        return;
    }

    const FColor* Pixels = nullptr;
    int32 SizeX = 0, SizeY = 0;
    if (Mip)
    {
        SizeX = Mip->SizeX;
        SizeY = Mip->SizeY;
        Pixels = static_cast<const FColor*>(Mip->BulkData.LockReadOnly());
    }

    PrepareScratch.Reset(Boxes.Num());
    const FVector SectionBaseMC(Section * 16);
    const double ScaleUnit = BridgeWire::BlockSize / 100.0;
    for (const McTerrain::FLumenProxyBox& Box : Boxes)
    {
        const FVector LocalCenterMC(
            0.5 * (double(Box.MinX) + double(Box.MaxX)),
            0.5 * (double(Box.MinY) + double(Box.MaxY)),
            0.5 * (double(Box.MinZ) + double(Box.MaxZ)));
        const FVector SizeMC(
            FMath::Max(1.0, double(Box.MaxX) - double(Box.MinX)),
            FMath::Max(1.0, double(Box.MaxY) - double(Box.MinY)),
            FMath::Max(1.0, double(Box.MaxZ) - double(Box.MinZ)));
        const FVector WorldCenterMC = SectionBaseMC + LocalCenterMC;
        const FVector CenterUE = BridgeWire::ToUnreal(WorldCenterMC.X, WorldCenterMC.Y, WorldCenterMC.Z) * BridgeWire::BlockSize;
        // BridgeWire::ToUnreal swaps (X, Y, Z)_mc -> (Z, -X, Y)_ue; scale is always positive.
        const FVector ScaleUE(SizeMC.Z * ScaleUnit, SizeMC.X * ScaleUnit, SizeMC.Y * ScaleUnit);

        FPreparedBox Prepared;
        Prepared.LocalTransform = FTransform(FQuat::Identity, CenterUE, ScaleUE);
        Prepared.Albedo = SampleBoxAlbedo(Box, Pixels, SizeX, SizeY);
        PrepareScratch.Add(Prepared);
    }

    if (Mip) Mip->BulkData.Unlock();

    bool bGeometryChanged = Entry.Boxes.Num() != PrepareScratch.Num();
    bool bAlbedoChanged = false;
    if (!bGeometryChanged)
    {
        for (int32 I = 0; I < PrepareScratch.Num(); ++I)
        {
            if (!Entry.Boxes[I].LocalTransform.Equals(PrepareScratch[I].LocalTransform))
            {
                bGeometryChanged = true;
                break;
            }
            bAlbedoChanged |= Entry.Boxes[I].Albedo != PrepareScratch[I].Albedo;
        }
    }
    Entry.SourceBoxes = Boxes;
    Entry.SampledAtlas = AlbedoAtlas;
    Entry.bSampledAtlasPixels = bAtlasReadable;
    if (!bGeometryChanged && !bAlbedoChanged) return;
    Swap(Entry.Boxes, PrepareScratch);
    Entry.bDirty = true;
    Entry.bGeometryDirty |= bGeometryChanged;
    DirtySections.Add(Section);
}

void FBridgeLumenTerrain::RemoveSection(const FIntVector& Section)
{
    FSectionEntry* Entry = Sections.Find(Section);
    if (!Entry) return;
    ReleaseComponent(*Entry);
    DirtySections.Remove(Section);
    Sections.Remove(Section);
}

void FBridgeLumenTerrain::ReleaseComponent(FSectionEntry& Entry)
{
    if (UInstancedStaticMeshComponent* Comp = Entry.Component.Get())
    {
        TotalInstances -= Comp->GetInstanceCount();
        Comp->DestroyComponent();
        Entry.Component.Reset();
    }
    Entry.bResident = false;
}

void FBridgeLumenTerrain::ApplySectionInstances(FSectionEntry& Entry, bool bShouldBeResident)
{
    if (!bShouldBeResident)
    {
        ReleaseComponent(Entry);
        return;
    }
    if (!Entry.bDirty && Entry.bResident) return;

    TArray<float, TInlineAllocator<72>> CustomData;
    CustomData.Reserve(Entry.Boxes.Num() * 3);
    for (const FPreparedBox& Box : Entry.Boxes)
    {
        CustomData.Add(Box.Albedo.R);
        CustomData.Add(Box.Albedo.G);
        CustomData.Add(Box.Albedo.B);
    }
    if (UInstancedStaticMeshComponent* Current = Entry.Component.Get();
        Current && !Entry.bGeometryDirty && CanRecaptureProxyAlbedo() &&
        Current->SetCustomData(0, Entry.Boxes.Num() - 1, MakeArrayView(CustomData)))
    {
        // A material-only edit can recapture the existing cards without dropping the occluder.
        Current->InvalidateLumenSurfaceCache();
        Entry.bDirty = false;
        return;
    }

    // Keep Lumen card captures local to one section. A single world-sized
    // primitive makes each capture consider thousands of unrelated cubes.
    ReleaseComponent(Entry);
    UInstancedStaticMeshComponent* Comp = NewObject<UInstancedStaticMeshComponent>(OwnerActor);
    Comp->SetupAttachment(OwnerActor->GetRootComponent());
    Comp->SetMobility(EComponentMobility::Movable);
    Comp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
    Comp->SetCanEverAffectNavigation(false);
    Comp->SetGenerateOverlapEvents(false);
    Comp->SetStaticMesh(CubeMesh.Get());
    Comp->SetMaterial(0, ProxyMaterial.Get());
    Comp->SetNumCustomDataFloats(3);
    // Populate Software Lumen Global Distance Field & Surface Cache without drawing in main pass or VSM shadows.
    Comp->SetHiddenInGame(true);
    Comp->SetAffectIndirectLightingWhileHidden(true);
    Comp->SetCastShadow(true);
    Comp->bCastHiddenShadow = false;
    Comp->bAffectDistanceFieldLighting = true;
    Comp->SetVisibility(true);
    {
        TArray<FTransform, TInlineAllocator<24>> Transforms;
        Transforms.Reserve(Entry.Boxes.Num());
        for (const FPreparedBox& Box : Entry.Boxes)
        {
            Transforms.Add(Box.LocalTransform);
        }
        const auto Ids = Comp->AddInstancesById(Transforms, false, false);
        Comp->SetCustomDataById(Ids, MakeArrayView(CustomData));
        TotalInstances += Ids.Num();
    }
    Entry.Component.Reset(Comp);
    Comp->RegisterComponent();
    Entry.bResident = true;
    Entry.bDirty = false;
    Entry.bGeometryDirty = false;
}

void FBridgeLumenTerrain::ClearAllInstances()
{
    for (auto& Pair : Sections)
    {
        ReleaseComponent(Pair.Value);
    }
    TotalInstances = 0;
}

void FBridgeLumenTerrain::Update(const FVector& CameraPositionMC, bool bSoftwareLumenActive)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftUpdateLumenTerrainProxy);

    const int32 Mode = GetProxyMode();
    const bool bShouldEnable = Mode == 2 || (Mode == 1 && bSoftwareLumenActive);
    if (!bShouldEnable)
    {
        if (bEnabled)
        {
            ClearAllInstances();
            bEnabled = false;
            bHasWindow = false;
        }
        return;
    }

    if (!EnsureAssets()) return;
    if (!bEnabled)
    {
        bEnabled = true;
        bHasWindow = false;
    }

    const int32 RadiusChunks = FMath::Clamp(CVarLumenTerrainProxyRadius.GetValueOnGameThread(), 2, 10);
    const bool bMoved = !bHasWindow || FVector::DistSquared(CameraPositionMC, WindowCenterMC) >= 64.0;
    if (!bMoved && WindowRadiusChunks == RadiusChunks && DirtySections.IsEmpty()) return;
    const FVector NextCenter = bMoved ? CameraPositionMC : WindowCenterMC;
    const FSectionWindow Enter = FSectionWindow::Make(NextCenter, RadiusChunks, false);
    const FSectionWindow Exit = FSectionWindow::Make(NextCenter, RadiusChunks, true);
    if (bMoved || WindowRadiusChunks != RadiusChunks)
    {
        const FSectionWindow OldEnter = FSectionWindow::Make(WindowCenterMC, WindowRadiusChunks, false);
        const FSectionWindow OldExit = FSectionWindow::Make(WindowCenterMC, WindowRadiusChunks, true);
        const FSectionWindow SharedEnter = Enter.Intersect(OldEnter);
        const FSectionWindow SharedExit = Exit.Intersect(OldExit);
        const int32 CandidateCount = Enter.Volume() - SharedEnter.Volume() + OldExit.Volume() - SharedExit.Volume();
        if (!bHasWindow || CandidateCount >= Sections.Num())
        {
            for (const auto& Pair : Sections)
            {
                const bool bResident = Pair.Value.bResident;
                if ((bResident ? Exit : Enter).Contains(Pair.Key) != bResident) DirtySections.Add(Pair.Key);
            }
        }
        else
        {
            // Only new entry slabs and the previous exit fringe can change residency.
            Enter.ForEachDifference(SharedEnter, [this](const FIntVector& Key)
            {
                if (const FSectionEntry* Entry = Sections.Find(Key); Entry && !Entry->bResident) DirtySections.Add(Key);
            });
            OldExit.ForEachDifference(SharedExit, [this](const FIntVector& Key)
            {
                if (const FSectionEntry* Entry = Sections.Find(Key); Entry && Entry->bResident) DirtySections.Add(Key);
            });
        }
        WindowCenterMC = NextCenter;
        WindowRadiusChunks = RadiusChunks;
        bHasWindow = true;
    }

    for (const FIntVector& Key : DirtySections)
    {
        FSectionEntry* Entry = Sections.Find(Key);
        if (!Entry) continue;
        ApplySectionInstances(*Entry, (Entry->bResident ? Exit : Enter).Contains(Key));
    }
    DirtySections.Reset();
}

void FBridgeLumenTerrain::Reset()
{
    ClearAllInstances();
    Sections.Reset();
    DirtySections.Reset();
    PrepareScratch.Reset();
    bHasWindow = false;
}

int32 FBridgeLumenTerrain::ResidentSectionCount() const
{
    int32 Count = 0;
    for (const auto& Pair : Sections)
    {
        if (Pair.Value.bResident) ++Count;
    }
    return Count;
}

#if WITH_DEV_AUTOMATION_TESTS
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeLumenTerrainWindowTest, "MinecraftUEViewer.NearBridge.LumenTerrain.WindowDelta",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBridgeLumenTerrainWindowTest::RunTest(const FString&)
{
    const FVector Origin(-24.0, -8.0, 40.0);
    for (const FVector Shift : {FVector(8.0, 0.0, 0.0), FVector(-24.125, 16.0, 20.25), FVector(0.0, 35.5, 0.0),
        FVector(720.0, -300.0, 720.0), FVector::ZeroVector})
    for (const int32 Radius : {4, 5, 6})
    {
        const FVector NextCenter = Origin + Shift;
        const FSectionWindow OldEnter = FSectionWindow::Make(Origin, 5, false);
        const FSectionWindow OldExit = FSectionWindow::Make(Origin, 5, true);
        const FSectionWindow Enter = FSectionWindow::Make(NextCenter, Radius, false);
        const FSectionWindow Exit = FSectionWindow::Make(NextCenter, Radius, true);
        TSet<FIntVector> NewCandidates, ExitCandidates;
        const auto Collect = [&](const FSectionWindow& From, const FSectionWindow& Other, TSet<FIntVector>& Keys)
        {
            const FSectionWindow Shared = From.Intersect(Other);
            int32 Calls = 0;
            From.ForEachDifference(Shared, [&](const FIntVector& Key) { Keys.Add(Key); ++Calls; });
            TestEqual(TEXT("Slabs emit each section at most once"), Calls, Keys.Num());
            TestEqual(TEXT("Slabs emit exactly the difference in volume"), Calls, From.Volume() - Shared.Volume());
        };
        Collect(Enter, OldEnter, NewCandidates);
        Collect(OldExit, Exit, ExitCandidates);
        const auto OriginalContains = [](FVector Center, FIntVector Key, int32 R, bool bResident)
        {
            const FVector Delta = (FVector(Key * 16 + FIntVector(8)) - Center).GetAbs();
            return FMath::Max(Delta.X, Delta.Z) <= (R + int32(bResident)) * 16.0
                && Delta.Y <= (bResident ? 80.0 : 64.0);
        };
        for (const FVector Center : {Origin, NextCenter})
        {
            const FIntVector Grid(FMath::FloorToInt32(Center.X / 16),
                FMath::FloorToInt32(Center.Y / 16), FMath::FloorToInt32(Center.Z / 16));
            for (int32 Z = -8; Z <= 8; ++Z)
            for (int32 Y = -7; Y <= 7; ++Y)
            for (int32 X = -8; X <= 8; ++X)
            {
                const FIntVector Key = Grid + FIntVector(X, Y, Z);
                const bool bNew = OriginalContains(NextCenter, Key, Radius, false) && !OriginalContains(Origin, Key, 5, false);
                const bool bLeft = OriginalContains(Origin, Key, 5, true) && !OriginalContains(NextCenter, Key, Radius, true);
                if (bNew != NewCandidates.Contains(Key) || bLeft != ExitCandidates.Contains(Key))
                {
                    AddError(FString::Printf(TEXT("Window differed from full scan at %s"), *Key.ToString()));
                    return false;
                }
            }
        }
    }
    return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeLumenTerrainHandoffTest, "MinecraftUEViewer.NearBridge.LumenTerrain.SectionHandoff",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBridgeLumenTerrainHandoffTest::RunTest(const FString&)
{
    UWorld* World = UWorld::CreateWorld(EWorldType::Game, false);
    {
        AActor* Owner = World->SpawnActor<AActor>();
        FBridgeLumenTerrain Terrain(Owner);
        const FIntVector Key(0, 0, 0), Fringe(5, 0, 0);
        const FVector Eye(8.0, 8.0, 8.0);
        McTerrain::FLumenProxyBox Box{0, 0, 0, 4, 4, 4};
        const auto Commit = [&](const FIntVector& Section)
        {
            Terrain.CommitSection(Section, MakeArrayView(&Box, 1), nullptr);
        };
        Commit(Key);
        Commit(Fringe);
        // Make an ordinary one-chunk move use the fringe path, not the sparse-map fallback.
        for (int32 X = 32; X < 416; ++X) Commit(FIntVector(X, 0, 0));
        Terrain.Update(Eye, true);
        const auto* First = Terrain.Sections.FindChecked(Key).Component.Get();
        if (TestNotNull(TEXT("Initial terrain proxy exists"), First))
        {
            Commit(Key);
            TestFalse(TEXT("Identical remesh does not dirty the proxy"), Terrain.Sections.FindChecked(Key).bDirty);
            Terrain.Update(Eye, true);
            TestTrue(TEXT("Identical remesh keeps the primitive"), Terrain.Sections.FindChecked(Key).Component.Get() == First);
            Box.Tint = FColor(110, 150, 200);
            Commit(Key);
            Terrain.Update(Eye, true);
            auto* Tinted = Terrain.Sections.FindChecked(Key).Component.Get();
            if (TestNotNull(TEXT("Tinted proxy remains resident"), Tinted))
            {
                TestEqual(TEXT("Primitive identity changes only if manual card recapture is disabled"), Tinted == First,
                    CanRecaptureProxyAlbedo());
                TestEqual(TEXT("Tint reaches the component's custom data"), Tinted->PerInstanceSMCustomData[0], 0.26f * (110 / 255.0f));
            }
            Box.MaxX = 8;
            Commit(Key);
            Terrain.Update(Eye, true);
            TestTrue(TEXT("New coverage rebuilds the primitive"), Terrain.Sections.FindChecked(Key).Component.Get() != Tinted);
        }
        Terrain.Update(Eye + FVector(-16, 0, 0), true);
        TestTrue(TEXT("Resident edge geometry survives at the exit limit"), Terrain.Sections.FindChecked(Fringe).bResident);
        Terrain.Update(Eye + FVector(-24, 0, 0), true);
        TestFalse(TEXT("Edge proxy is removed once outside exit limit"), Terrain.Sections.FindChecked(Fringe).bResident);
        Terrain.Update(Eye + FVector(-8, 0, 0), true);
        TestFalse(TEXT("Missing edge proxy does not re-enter in the hysteresis band"), Terrain.Sections.FindChecked(Fringe).bResident);
        Terrain.Update(Eye, true);
        TestTrue(TEXT("Returning to the entry limit restores coverage"), Terrain.Sections.FindChecked(Fringe).bResident);
        Terrain.RemoveSection(Key);
        TestEqual(TEXT("Unload immediately retires its instance"), Terrain.ActiveInstanceCount(), 1);
        Terrain.Update(Eye, false);
        TestEqual(TEXT("Disabling software Lumen clears residency"), Terrain.ActiveInstanceCount(), 0);
        Terrain.Update(Eye, true);
        TestEqual(TEXT("Re-enable at the same camera restores remaining geometry"), Terrain.ActiveInstanceCount(), 1);
        Terrain.Reset();
        TestEqual(TEXT("Scene reset leaves no active instances"), Terrain.ActiveInstanceCount(), 0);
    }
    World->DestroyWorld(false);
    return !HasAnyErrors();
}
#endif
