#include "BridgeScenePresentation.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "BridgeLodContract.h"
#include "Misc/AutomationTest.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeTerrainWeatherBindingTest,
    "MinecraftUEViewer.SceneLifecycle.TerrainWeatherBinding",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBridgeTerrainWeatherBindingTest::RunTest(const FString& Parameters)
{
    BridgeScene::FTerrainWeatherBinding Binding;
    int32 Calls = 0;
    bool bDropletsInstalled = false;
    auto Bind = [&](bool bFab)
    {
        ++Calls;
        return BridgeScene::FWeatherTextures{bFab, bFab && bDropletsInstalled};
    };
    Binding.Reconcile(true, Bind);
    TestEqual(TEXT("An early adapter cannot access missing materials"), Calls, 0);
    Binding.PublishMaterials();
    Binding.Reconcile(true, Bind);
    TestEqual(TEXT("Ready materials receive the active backend"), Calls, 1);
    TestTrue(TEXT("Only the installed option is active"), Binding.Textures.bSnowNormal && !Binding.Textures.bGlassDroplets);
    Binding.Reconcile(true, Bind);
    TestEqual(TEXT("Missing optional texture does not cause a load per tick"), Calls, 1);
    const uint64 OldGeneration = Binding.AppliedGeneration;
    Binding.Invalidate();
    Binding.Reconcile(false, Bind);
    TestTrue(TEXT("A detached scene releases both bindings"), !Binding.bReady && Binding.AppliedGeneration == 0 &&
        !Binding.Textures.bSnowNormal && !Binding.Textures.bGlassDroplets);
    TestEqual(TEXT("A backend shutdown cannot touch the old scene"), Calls, 1);
    bDropletsInstalled = true;
    Binding.PublishMaterials();
    Binding.Reconcile(true, Bind);
    TestTrue(TEXT("Cached atlas reuse creates a fresh material generation"),
        Binding.AppliedGeneration > OldGeneration && Binding.MaterialGeneration == Binding.AppliedGeneration);
    TestTrue(TEXT("New generation retries both textures"), Binding.Textures.bSnowNormal && Binding.Textures.bGlassDroplets);
    Binding.Reconcile(false, Bind);
    TestTrue(TEXT("Switching back disables both inputs"), !Binding.Textures.bSnowNormal && !Binding.Textures.bGlassDroplets);
    Binding.PublishMaterials();
    Binding.Reconcile(false, Bind);
    Binding.Reconcile(true, Bind);
    TestTrue(TEXT("An adapter arriving after the atlas binds in its own update"), Binding.Textures.bGlassDroplets);
    TestEqual(TEXT("One call per generation or backend transition"), Calls, 5);
    return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeDimensionCapabilitiesTest,
    "MinecraftUEViewer.SceneLifecycle.DimensionCapabilities",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBridgeDimensionCapabilitiesTest::RunTest(const FString& Parameters)
{
    using namespace BridgeWire;
    FEnvironmentState State;
    State.GlobalRain = .8f;
    TestTrue(TEXT("Legacy overworld still supports rain"), BridgeScene::AllowsWeather(State));
    TestEqual(TEXT("Legacy surface rain uses the original threshold"), BridgeScene::SurfaceRain(State), .8f);
    State.Dimension = EDimension::Other;
    TestFalse(TEXT("An unknown skyless climate is not implicitly rainy"), BridgeScene::AllowsWeather(State));
    State.Flags = WeatherCapabilityKnown | WeatherCapabilityAllowed | WeatherRaining;
    TestTrue(TEXT("A skyless dimension can opt into weather"), BridgeScene::AllowsWeather(State));
    TestEqual(TEXT("Weather also reaches surface history"), BridgeScene::SurfaceRain(State), .8f);
    TestEqual(TEXT("Skyless weather ignores the overworld cloud deck"),
        BridgeScene::WeatherFade(true, true, false, 0.f, 0.f, 3.f), 1.f);
    TestEqual(TEXT("Submersion still suppresses precipitation"), BridgeScene::WeatherFade(true, false, false, 1.f, 1.f, 0.f), 0.f);
    TestEqual(TEXT("Overworld retains the altitude cutoff"), BridgeScene::WeatherFade(true, true, true, 1.f, 1.f, 3.f), 0.f);
    TestEqual(TEXT("Build limit stays below the storm cloud base"), BridgeScene::BelowCloudFade(0.48f, 1.0f), 1.f);
    TestEqual(TEXT("Cloud base cuts off local precipitation"), BridgeScene::BelowCloudFade(1.0f, 1.0f), 0.f);
    TestEqual(TEXT("Above cloud base keeps local precipitation off"), BridgeScene::BelowCloudFade(1.35f, 1.3f), 0.f);
    TestEqual(TEXT("Atmosphere weather remains full below cloud base"),
        BridgeScene::AtmosphereWeatherFade(true, 0.5f, 1.1f, 5.2f), 1.f);
    TestTrue(TEXT("Atmosphere weather attenuates inside the storm cloud deck"),
        BridgeScene::AtmosphereWeatherFade(true, 3.7f, 1.1f, 5.2f) > 0.f &&
        BridgeScene::AtmosphereWeatherFade(true, 3.7f, 1.1f, 5.2f) < 1.f);
    TestEqual(TEXT("Outer atmosphere clears weather effects"),
        BridgeScene::AtmosphereWeatherFade(true, 60.f, 1.1f, 5.2f), 0.f);
    TestEqual(TEXT("Skyless dimension disables overworld atmosphere weather fade"),
        BridgeScene::AtmosphereWeatherFade(false, 0.f, 1.1f, 5.2f), 0.f);
    State.Flags = WeatherCapabilityKnown | WeatherCapabilityAllowed;
    TestEqual(TEXT("Permission alone cannot wet the terrain"), BridgeScene::SurfaceRain(State), 0.f);
    State.Flags = WeatherCapabilityKnown | WeatherRaining;
    TestFalse(TEXT("Explicit denial wins over residual rain"), BridgeScene::AllowsWeather(State));
    State.Dimension = EDimension::Overworld;
    TestEqual(TEXT("An overworld sky cannot override denied weather"), BridgeScene::SurfaceRain(State), 0.f);
    State.Flags |= WeatherCapabilityAllowed;
    for (const EDimension Dimension : {EDimension::Nether, EDimension::End})
    {
        State.Dimension = Dimension;
        TestFalse(TEXT("Vanilla Nether and End retain their lighting model"), BridgeScene::AllowsWeather(State));
    }
    return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeOrbitVisibilityTest,
    "MinecraftUEViewer.SceneLifecycle.OrbitVisibility",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBridgeOrbitVisibilityTest::RunTest(const FString& Parameters)
{
    const TArray<FString> OptIn{TEXT("test:orbital")};
    TestTrue(TEXT("Legacy packets keep their skybox behavior"), BridgeScene::AllowsOrbit(FString(), OptIn));
    TestTrue(TEXT("Vanilla overworld supports orbit"), BridgeScene::AllowsOrbit(TEXT("minecraft:overworld"), OptIn));
    TestFalse(TEXT("A second overworld sky does not imply orbital terrain hiding"),
        BridgeScene::AllowsOrbit(TEXT("test:overworld"), OptIn));
    TestTrue(TEXT("Additional dimensions must be explicitly named"), BridgeScene::AllowsOrbit(TEXT("test:orbital"), OptIn));
#if PLATFORM_WINDOWS || PLATFORM_MAC
    FLodContractSnapshot Snapshot;
    Snapshot.SetNearCoverage(77, 77, true);
    TestEqual(TEXT("Hidden columns remain resident"), Snapshot.ResidentNearColumns, 77);
    TestEqual(TEXT("Hidden columns cannot pass a capture"), Snapshot.RenderedNearColumns, 0);
    TestEqual(TEXT("Intentional hiding has a distinct reason"), FString(Snapshot.NearCoverageBlock()), FString(TEXT("TerrainHiddenForOrbit")));
    Snapshot.SetNearCoverage(77, 70, false);
    TestEqual(TEXT("Missing terrain is reported after descent"), FString(Snapshot.NearCoverageBlock()), FString(TEXT("NearCoverageIncomplete")));
    Snapshot.SetNearCoverage(77, 77, false);
    TestTrue(TEXT("Visible complete coverage unblocks the near gate"), Snapshot.NearCoverageBlock() == nullptr);
#endif
    return !HasAnyErrors();
}

#endif
