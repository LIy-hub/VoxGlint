#include "BridgeProxySpecular.h"

#include "HAL/IConsoleManager.h"

namespace
{
    TAutoConsoleVariable<int32> CVarProxySpecularLegacy(TEXT("mcue.Lighting.ProxySpecularLegacy"), 0,
        TEXT("Restore legacy highlights from local lighting proxies and the water lightning glint for comparison. ")
        TEXT("Explicit API lights, sky lights, emissive geometry and manual surface overrides are unchanged."));
}

FBridgeProxySpecular FBridgeProxySpecular::Read()
{
    return {CVarProxySpecularLegacy.GetValueOnGameThread() != 0};
}

#if WITH_DEV_AUTOMATION_TESTS
#include "Components/PointLightComponent.h"
#include "Components/SpotLightComponent.h"
#include "Misc/AutomationTest.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeProxySpecularTest, "MinecraftUEViewer.Lighting.ProxySpecular",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBridgeProxySpecularTest::RunTest(const FString&)
{
    const FBridgeProxySpecular Current{false}, Legacy{true};
    TestEqual(TEXT("Held lights have no analytic highlight"), Current.Scale(), 0.f);
    TestEqual(TEXT("Legacy held lights keep UE's default"), Legacy.Scale(), 1.f);
    for (const float Value : {0.f, .04f, .10f, .12f, .38f, .55f, 1.f})
    {
        TestEqual(TEXT("No residual highlight from proxy shape"), Current.WithOverride(-1.f, Value), 0.f);
        TestEqual(TEXT("Comparison restores individual light scale"), Legacy.WithOverride(-1.f, Value), Value);
        TestEqual(TEXT("Surface override remains available"), Current.WithOverride(Value, .55f), Value);
    }
    TestEqual(TEXT("Bounded proxy override"), Current.WithOverride(5.f, .12f), 1.f);
    TestEqual(TEXT("No point glint added to water"), Current.WaterStrike(false, .6f), 0.f);
    TestEqual(TEXT("Legacy native water glint"), Legacy.WaterStrike(false, .6f), .6f);
    TestEqual(TEXT("Fab never duplicates its glint"), Legacy.WaterStrike(true, .6f), 0.f);
    for (bool bMega : {false, true})
    {
        TestEqual(TEXT("LOD handoff stays free of proxy highlights"), Current.Cluster(bMega), 0.f);
        TestEqual(TEXT("LOD comparison follows the old path"), Legacy.Cluster(bMega), bMega ? .14f : .04f);
    }
    for (bool bSpot : {false, true})
    {
        UPointLightComponent* Pooled = bSpot ? NewObject<USpotLightComponent>() : NewObject<UPointLightComponent>();
        Pooled->SetMobility(EComponentMobility::Movable);
        Pooled->SetDiffuseScale(.75f);
        for (uint32 Id : {0x80000001u, 0xc0000001u})
        {
            Pooled->SetSpecularScale(Current.Api(Id));
            TestEqual(TEXT("Automatic entity and particle lights"), Pooled->SpecularScale, 0.f);
            TestEqual(TEXT("Diffuse level retained"), Pooled->DiffuseScale, .75f);
            TestTrue(TEXT("Reflected walls still receive the light"), !!Pooled->bAffectReflection);
            Pooled->SetSpecularScale(Current.Api(0x7fffffffu));
            TestEqual(TEXT("Explicit API light reusing a slot"), Pooled->SpecularScale, 1.f);
            TestEqual(TEXT("Legacy automatic light"), Legacy.Api(Id), 1.f);
        }
    }
    return true;
}
#endif
