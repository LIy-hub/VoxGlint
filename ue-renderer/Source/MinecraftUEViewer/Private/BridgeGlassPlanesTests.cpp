#include "BridgeGlassPlanes.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeGlassPlanesTest, "MinecraftUEViewer.Glass.LitePlanes",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FBridgeGlassPlanesTest::RunTest(const FString&)
{
    using namespace McGlassPlanes;
    const FVector3f Green(.1f,.8f,.1f), Red(.9f,.1f,.05f);
    FWindows Windows;
    TArray<FVector4f> Meta;
    constexpr int32 Pitch = 66;
    const FVector4f Sentinel(5.f, 10.f, 15.f, 20.f);
    auto Clear = [&]()
    {
        Meta.Reset();
        Meta.SetNumZeroed(Pitch * 36);
        Meta[0] = Meta[35 * Pitch] = Sentinel;
    };
    // Match the shader's two 32-cell scanlines per texture row.
    auto Cell = [&](int32 Slot, int32 U, int32 V) -> FVector4f
    {
        const int32 Row = 1 + Slot * 17;
        const FVector4f& Layout = Meta[Row * Pitch + 1];
        U -= int32(Layout.X);
        V -= int32(Layout.Y);
        if (U < 0 || U >= 32 || V < 0 || V >= 32) return FVector4f(ForceInit);
        return Meta[(Row + 1 + V / 2) * Pitch + (V % 2) * 32 + U];
    };

    // X-normal panes on both sides of a section boundary. Leave a whole
    // empty column and another pane with an opening inside its cell.
    const FBoxTint Panes[] = {
        {{-.5625f,14.f,-1.f}, {-.4375f,16.f,1.f}, Green},
        {{-.5625f,16.f,-1.f}, {-.4375f,17.f,1.f}, Red},
        {{-.5625f,18.125f,-1.f}, {-.4375f,18.75f,1.f}, Green}
    };
    const FLight Lights[] = {
        {{30,16,0}, 2}, {{3,16,0}, 8}, {{3,16,0}, 9}, {{-3,16,0}, 10}, {{5,16,0}, 12}
    };
    Windows.Build(Panes);
    TestEqual(TEXT("Short buffers are rejected"), Windows.Pack(Lights, Meta), 0);
    Clear();
    TestEqual(TEXT("Two distinct in-range lights"), Windows.Pack(Lights, Meta), 2);
    TestTrue(TEXT("Other passes own the outer rows"), Meta[0] == Sentinel && Meta[35*Pitch] == Sentinel);
    TestTrue(TEXT("First slot skips distant light"), Meta[Pitch] == FVector4f(Lights[1].Pos, 0.f));
    TestTrue(TEXT("Second slot skips co-located light"), Meta[18*Pitch] == FVector4f(Lights[3].Pos, 0.f));
    TestEqual(TEXT("Signed plane position"), Meta[Pitch+1].Z, -.5f);
    for (int32 Slot = 0; Slot < 2; ++Slot)
    {
        TestTrue(TEXT("Left of seam"), Cell(Slot,15,-1) == FVector4f(Green,1.f));
        TestTrue(TEXT("Right of seam"), Cell(Slot,16,0) == FVector4f(Red,1.f));
        TestEqual(TEXT("Do not bridge missing column"), Cell(Slot,17,0).W, 0.f);
        TestEqual(TEXT("Clip partial pane to [8,48)/64"), Cell(Slot,18,0).W, float(1 + 8 + (16 << 12)));
    }

    const FBoxTint Cube[] = {{{-1.f,-1.f,-1.f}, {0.f,0.f,0.f}, Red}};
    Windows.Build(Cube);
    for (int32 Axis = 0; Axis < 3; ++Axis)
    {
        Clear();
        FLight Source[] = {{{-.5f,-.5f,-.5f}, 5.f}};
        Source[0].Pos[Axis] = 2.f;
        TestEqual(TEXT("A single block works on every axis"), Windows.Pack(Source, Meta), 1);
        TestEqual(TEXT("Face follows the light"), Meta[Pitch].W, float(Axis));
        TestTrue(TEXT("Negative coordinate cell"), Cell(0,-1,-1) == FVector4f(Red,1.f));
        TestEqual(TEXT("No stale geometry from the previous build"), Cell(0,14,0).W, 0.f);
    }
    Windows.Build({});
    Clear();
    TestEqual(TEXT("Last pane removed"), Windows.Pack(Lights, Meta), 0);
    return true;
}
#endif
