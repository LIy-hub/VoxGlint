#include "BridgeViewer.h"
#include "BridgeWeatherQuery.h"
#include "BridgeWeatherWriter.h"
#include "Engine/Texture2D.h"
#if WITH_DEV_AUTOMATION_TESTS
#include "Engine/World.h"
#include "Misc/AutomationTest.h"
#endif

ABridgeViewer::FWeatherSceneRead ABridgeViewer::ReadWeatherScene() const
{
    if (Height == 0) return {};
    return {true, SceneState.Serial(), Environment};
}

ABridgeViewer::FWeatherColumnRead ABridgeViewer::ReadWeatherColumn(int32 BlockX, int32 BlockZ) const
{
    const uint16 Cell = GetPrecipColumnCode(BlockX, BlockZ);
    return {Cell, Cell != 0 ? MinY + int32(Cell & BridgeWire::PrecipHeightMask) : 0};
}

uint16 ABridgeViewer::ReadWeatherColumnCode(int32 BlockX, int32 BlockZ) const
{
    return GetPrecipColumnCode(BlockX, BlockZ);
}

FMinecraftPrecipitationGrid ABridgeViewer::ReadWeatherGrid() const
{
    return PrecipGrid.ReadWeatherGrid();
}

bool ABridgeViewer::ReadWeatherSurface(FIntPoint Column, int32& TopY,
    EMinecraftPrecipitation& Type, bool& bOpenWater) const
{
    uint8 RawType = 0;
    if (!SamplePrecipColumn(Column.X, Column.Y, TopY, RawType))
    {
        return false;
    }

    Type = static_cast<EMinecraftPrecipitation>(1u + RawType);
    constexpr uint32 OpenSurface = 7u << 26;
    const uint32 Water = WaterGrid.Column(Column);
    const int32 WaterTopY = MinY + int32(Water & 2047u) + (((Water >> 11) & 63u) != 0);
    bOpenWater = (Water & OpenSurface) == OpenSurface && WaterTopY >= TopY;
    return true;
}

uint8 ABridgeViewer::ReadWeatherNearbyMask(FIntPoint Center, int32 RadiusInBlocks) const
{
    return GetNearbyPrecipitationMask(Center, RadiusInBlocks);
}


// The binding is installed only by the original native Viewer lifecycle.
// A stale EndPlay must not clear a newer viewer's weak source.
void FBridgeWeatherWriter::Bind(UMinecraftWeatherSubsystem& Weather, ABridgeViewer& Viewer)
{
    using FColumnRead = UMinecraftWeatherSubsystem::FColumnRead;
    if (Weather.Bridge.Get() != &Viewer)
    {
        Weather.ResetMinecraftWorld(false);
    }
    Weather.ReadSource = {
        [](const UObject& Object, FMinecraftWeatherSnapshot Snapshot)
        {
            const auto Scene = static_cast<const ABridgeViewer&>(Object).ReadWeatherScene();
            if (!Scene.bHasWorld) return Snapshot;
            Snapshot.bHasWorld = true;
            Snapshot.SceneSerial = Scene.Serial;
            if (!Scene.State) return Snapshot;
            return BridgeWeatherQuery::Classify(*Scene.State, Snapshot);
        },
        [](const UObject& Object, int32 X, int32 Z)
        {
            const auto Column = static_cast<const ABridgeViewer&>(Object).ReadWeatherColumn(X, Z);
            return FColumnRead{Column.Code, Column.TopY};
        },
        [](const UObject& Object, int32 X, int32 Z)
        {
            return static_cast<const ABridgeViewer&>(Object).ReadWeatherColumnCode(X, Z);
        },
        [](const UObject& Object)
        {
            return static_cast<const ABridgeViewer&>(Object).ReadWeatherGrid();
        },
        [](const UObject& Object, FIntPoint Column, int32& TopY, EMinecraftPrecipitation& Type, bool& bOpenWater)
        {
            return static_cast<const ABridgeViewer&>(Object).ReadWeatherSurface(Column, TopY, Type, bOpenWater);
        },
        [](const UObject& Object, FIntPoint Center, int32 Radius)
        {
            return static_cast<const ABridgeViewer&>(Object).ReadWeatherNearbyMask(Center, Radius);
        }
    };
    Weather.Bridge = &Viewer;
}

void FBridgeWeatherWriter::Unbind(UMinecraftWeatherSubsystem& Weather, const ABridgeViewer& Viewer)
{
    if (Weather.Bridge.Get() == &Viewer)
    {
        Weather.ResetMinecraftWorld(false);
        Weather.Bridge.Reset();
        Weather.ReadSource = {};
    }
}

void FBridgeWeatherWriter::Reset(UMinecraftWeatherSubsystem& Weather, const ABridgeViewer& Viewer, bool bHasWorld)
{
    if (Weather.Bridge.Get() == &Viewer)
    {
        Weather.ResetMinecraftWorld(bHasWorld);
    }
}

bool FBridgeWeatherWriter::RecordLightning(UMinecraftWeatherSubsystem& Weather, const ABridgeViewer& Viewer,
    uint32 Scene, uint32 EntityId, uint32 Seed, const FVector& PositionMC, float Remaining)
{
    return Weather.Bridge.Get() == &Viewer &&
        Weather.RecordLightning(Scene, EntityId, Seed, PositionMC, Remaining);
}

#if WITH_DEV_AUTOMATION_TESTS
namespace
{
    template<class T> constexpr bool CanResetWeather = requires(T& W) { W.ResetMinecraftWorld(true); };
    template<class T> constexpr bool CanInjectLightning = requires(T& W) {
        W.RecordLightning(1u, 2u, 3u, FVector::ZeroVector, 1.0f);
    };
    static_assert(!CanResetWeather<UMinecraftWeatherSubsystem>);
    static_assert(!CanInjectLightning<UMinecraftWeatherSubsystem>);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeWeatherWriterTest, "MinecraftUEViewer.Environment.WeatherWriterLifetime",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBridgeWeatherWriterTest::RunTest(const FString&)
{
    UWorld* World = UWorld::CreateWorld(EWorldType::Game, false);
    if (!TestNotNull(TEXT("Weather test world"), World)) return false;
    auto* Weather = World->GetSubsystem<UMinecraftWeatherSubsystem>();
    auto* First = World->SpawnActor<ABridgeViewer>();
    auto* Second = World->SpawnActor<ABridgeViewer>();
    if (TestNotNull(TEXT("Weather subsystem"), Weather) &&
        TestNotNull(TEXT("First viewer"), First) && TestNotNull(TEXT("Replacement viewer"), Second))
    {
        using Writer = FBridgeWeatherWriter;
        FMinecraftLightningEvent Event;
        Writer::Bind(*Weather, *First);
        Writer::Reset(*Weather, *First, true);
        TestTrue(TEXT("First event"), Writer::RecordLightning(*Weather, *First, 1, 2, 3, FVector::ZeroVector, 1.f));
        Writer::Bind(*Weather, *Second);
        TestFalse(TEXT("No event inherited at handoff"), Weather->GetLastLightningEvent(Event));
        Writer::Reset(*Weather, *Second, true);
        TestTrue(TEXT("Same IDs accepted in new world"), Writer::RecordLightning(*Weather, *Second, 1, 2, 3, FVector::ZeroVector, 1.f));
        const int64 Generation = Weather->GetWeatherSnapshot().WorldGeneration;
        Writer::Reset(*Weather, *First, true);
        Writer::Unbind(*Weather, *First);
        TestFalse(TEXT("Reject stale strike"), Writer::RecordLightning(*Weather, *First, 1, 9, 9, FVector::ZeroVector, 1.f));
        TestEqual(TEXT("No stale reset"), Weather->GetWeatherSnapshot().WorldGeneration, Generation);
        TestTrue(TEXT("Replacement event retained"), Weather->GetLastLightningEvent(Event));
        TestEqual(TEXT("Event still belongs to replacement"), Event.EntityId, int64(2));
        TestFalse(TEXT("Duplicate still suppressed"), Writer::RecordLightning(*Weather, *Second, 1, 2, 3, FVector::ZeroVector, 1.f));
        TestTrue(TEXT("Replacement still bound"), Writer::RecordLightning(*Weather, *Second, 1, 5, 6, FVector::ZeroVector, 1.f));
        Writer::Unbind(*Weather, *Second);
        TestFalse(TEXT("No event after detach"), Weather->GetLastLightningEvent(Event));
        TestFalse(TEXT("Reject detached strike"), Writer::RecordLightning(*Weather, *Second, 1, 4, 5, FVector::ZeroVector, 1.f));
    }
    World->DestroyWorld(false);
    return !HasAnyErrors();
}
#endif
