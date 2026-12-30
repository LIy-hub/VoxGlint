#if WITH_DEV_AUTOMATION_TESTS

#include "BridgeVoxelData.h"
#include "BridgeVoxelLighting.h"
#include "Misc/AutomationTest.h"
#if VOXGLINT_GI_DELEGATE
#include "BridgeVoxelShaders.h"
#include "Math/Float16Color.h"
#include "RenderGraphBuilder.h"
#include "RenderingThread.h"
#include "RHIGPUReadback.h"
#endif

namespace
{
    TArray<uint8> TestSection(uint8 Blue = 42)
    {
        // First cell is a bottom slab, remaining 4095 cells contain only sky light.
        return {0x56, 0x58, 0x47, 0x31, 0, 2, 0, 4,
            0, 1, 0x80, 0, 0, 0, 15, 255, 0, 0, 0, 15,
            0x40, 0x96, 0x48, Blue, 0, 0, 0, 1, 0, 0, 0, 0, 0, 128, 64, 128};
    }

    constexpr auto VoxelTestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext |
        EAutomationTestFlags::EngineFilter;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelSectionTest, "MinecraftUEViewer.VoxelGI.SectionValidation", VoxelTestFlags)

bool FVoxelSectionTest::RunTest(const FString&)
{
    using namespace BridgeVoxel;
    TArray<uint8> Volume = TestSection();
    if (!TestTrue(TEXT("Accepts VXG1 big endian runs and shape"), Validate(Volume))) return false;
    TArray<uint32> Expanded;
    Expand(Volume, Expanded);
    TestEqual(TEXT("Decoded cell count plus bounded auxiliary payload"), Expanded.Num(), Cells + 4);
    TestEqual(TEXT("Shape reference"), Expanded[0], Shape);
    TestEqual(TEXT("Last sky value"), Expanded[Cells - 1], 15u);
    TestEqual(TEXT("Shape top"), Expanded.Last(), 0x00804080u);
    TArray<uint8> Lit = TestSection();
    Lit[11] = 0x0d; // bit 19 and 0xb4 << 11
    Lit[12] = 0xa0;
    if (!TestTrue(TEXT("Lit shape reuses offset zero"), Validate(Lit))) return false;
    Expand(Lit, Expanded);
    TestEqual(TEXT("Light and offset are disjoint"), Expanded[0], Shape | ShapeLight | (0xb4u << ShapeLightShift));
    FWindow Window;
    Window.Commit(FIntVector::ZeroValue, MoveTemp(Lit));
    TestFalse(TEXT("Lit slab cannot certify impact clearance"), Window.SampleLight(FVector(.5,.8,.5), false).IsSet());
    TestTrue(TEXT("Air remains available for impact clearance"), Window.SampleLight(FVector(1.5,.8,.5), false).IsSet());
    TestEqual(TEXT("Sample light while standing on a lower slab"), Window.SampleLight(FVector(.5,.8,.5)).Get(0), uint8(0xb4));

    for (int32 N = 0; N < Volume.Num(); ++N)
        TestFalse(TEXT("Truncated section"), Validate(MakeArrayView(Volume.GetData(), N)));
    for (const TPair<int32, uint8> Invalid : {TPair<int32, uint8>{0, 0}, {5, 0}, {6, 9}, {9, 0},
        {9, 2}, {10, 0xc0}, {11, 0x18}, {12, 8}, {13, 1}, {13, 4}, {15, 254}, {16, 0x10}, {20, 0x80}, {27, 0},
        {27, 33}, {28, 1}, {30, 64}, {33, 129}})
    {
        auto Broken = Volume;
        Broken[Invalid.Key] = Invalid.Value;
        TestFalse(FString::Printf(TEXT("Reject corrupt byte %d=%d"), Invalid.Key, Invalid.Value), Validate(Broken));
    }
    Volume.Add(0);
    TestFalse(TEXT("Rejects trailing data"), Validate(Volume));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCaveDaylightTest, "MinecraftUEViewer.VoxelGI.CaveDaylight", VoxelTestFlags)

bool FCaveDaylightTest::RunTest(const FString&)
{
    using namespace BridgeVoxel;
    const auto Uniform = [](uint8 High, uint8 Low) -> TArray<uint8>
    {
        return {0x56, 0x58, 0x47, 0x31, 0, 1, 0, 0, 16, 0, High, 0, 0, Low};
    };
    FWindow Window;
    const FVector Eye(-24.5, 8.5, 8.5);
    const auto Visible = [&]()
    {
        return Window.SeesDaylight(Eye, FVector(1,0,0), FVector(0,0,1), FVector(0,0.6,0));
    };
    Window.Commit({-2,0,0}, Uniform(0, 0xf0));
    Window.Commit({0,0,0}, Uniform(0, 15));
    TestFalse(TEXT("Missing section blocks sight"), Visible());
    Window.Commit({-1,0,0}, Uniform(0x40, 0));
    TestFalse(TEXT("Rock between eye and daylight"), Visible());
    Window.Commit({-1,0,0}, Uniform(0, 0));
    TestTrue(TEXT("Daylight across negative section boundary"), Visible());
    TestFalse(TEXT("Facing away from the exit"), Window.SeesDaylight(Eye,
        FVector(-1,0,0), FVector(0,0,-1), FVector(0,0.6,0)));
    Window.Commit({0,0,0}, Uniform(0, 0xfe));
    TestFalse(TEXT("Block light and indirect sky alone do not open the sky"), Visible());
    Window.Commit({-1,0,1}, Uniform(0, 15));
    Window.Commit({-2,0,1}, Uniform(0, 15));
    TestTrue(TEXT("Off-axis opening"), Visible());
    Window.Reset();
    TestFalse(TEXT("Reset cannot retain an opening"), Visible());
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelWindowTest, "MinecraftUEViewer.VoxelGI.RollingWindow", VoxelTestFlags)

bool FVoxelWindowTest::RunTest(const FString&)
{
    using namespace BridgeVoxel;
    FWindow Window;
    FWindowUpdate Update;
    const FIntVector Left(-4,-1,-1), Right(4,-1,-1), Center(0,0,0);
    Window.Commit(Left, TestSection());
    Window.Commit(Center, TestSection());
    Window.Commit(Right, TestSection(8));
    TestFalse(TEXT("Opaque shape has no air light"), Window.SampleLight(FVector::ZeroVector).IsSet());
    TestEqual(TEXT("Air light in negative section"), Window.SampleLight(FVector(-63.5,-.25,-.25)).Get(0), uint8(15));
    TestFalse(TEXT("Absent section is unknown"), Window.SampleLight(FVector(18,0,0)).IsSet());
    if (!TestTrue(TEXT("Initial upload"), Window.Prepare(FVector::ZeroVector, 1, Update))) return false;
    TestEqual(TEXT("Window origin in blocks"), Update.Origin, FIntVector(-64,-48,-64));
    TestEqual(TEXT("Right is outside initially"), Update.Resident, 2);
    TestEqual(TEXT("Upload only resident pages"), Update.Uploads.Num(), 2);
    const int32 LeftPage = (2 * Edge + 3) * Edge;
    const uint32 Base = Update.Pages[LeftPage].BasePlusOne;
    TestTrue(TEXT("Negative y wraps to slot 5"), Base == 1u + ((5 * Edge + 7) * Edge + 4) * PageWords);
    Window.Commit(Center, TestSection());
    TestFalse(TEXT("Unchanged remesh does not invalidate"), Window.Prepare(FVector::ZeroVector, 2, Update));
    TestTrue(TEXT("Previous uploads are not repeated"), Update.Uploads.IsEmpty());
    const FVector Moved(16,0,0);
    TestTrue(TEXT("Cross section boundary"), Window.Prepare(Moved, 3, Update));
    TestEqual(TEXT("Just the entering section is uploaded"), Update.Uploads.Num(), 1);
    TestEqual(TEXT("Reuses evicted slot"), Update.Pages[LeftPage + 7].BasePlusOne, Base);
    TestEqual(TEXT("Center retains its stamp outside edit radius"), Update.Pages[(3 * Edge + 4) * Edge + 3].Changed, 1u);
    Window.Commit(Center, TestSection(72));
    TestTrue(TEXT("Single block changed"), Window.Prepare(Moved, 4, Update));
    TestEqual(TEXT("Only the edited page is uploaded"), Update.Uploads.Num(), 1);
    TestEqual(TEXT("Invalidates nearby lighting"), Update.Pages[(3 * Edge + 4) * Edge + 4].Changed, 4u);
    TestEqual(TEXT("Keeps distant lighting"), Update.Pages[LeftPage + 7].Changed, 3u);
    Window.Remove(Right);
    TestTrue(TEXT("Unloading updates only indices"), Window.Prepare(Moved, 5, Update));
    TestEqual(TEXT("Unloaded page now empty"), Update.Pages[LeftPage + 7].BasePlusOne, 0u);
    TestEqual(TEXT("No needless upload on removal"), Update.Uploads.Num(), 0);
    Window.Invalidate();
    TestTrue(TEXT("After disabling and resuming"), Window.Prepare(Moved, 6, Update));
    TestEqual(TEXT("Resident pages rebuilt"), Update.Uploads.Num(), 1);
    Window.Reset();
    Window.Prepare(Moved, 7, Update);
    TestEqual(TEXT("World change releases old data"), Update.Resident, 0);

    // The low and high faces share physical slots. A departing section
    // affects its *old* neighbors, not those of the empty cell replacing it.
    for (const FIntVector& Axis : {FIntVector(1,0,0), FIntVector(0,1,0), FIntVector(0,0,-1)})
    {
        Window.Reset();
        const int32 Radius = (Axis.Y ? Height : Edge) / 2;
        const FIntVector Leaving = Axis * (Axis.Z ? 1 - Radius : -Radius);
        const FIntVector Entering = Leaving + Axis * (Radius * 2);
        const FIntVector Behind = Leaving + Axis;
        const FIntVector Ahead = Entering - Axis;
        const auto Stamp = [&](FIntVector Section)
        {
            const FIntVector P = Section - Update.Origin / 16;
            return Update.Pages[(P.Y * Edge + P.Z) * Edge + P.X].Changed;
        };
        Window.Commit(Leaving, TestSection());
        Window.Commit(Behind, TestSection());
        Window.Commit(Ahead, TestSection());
        Window.Prepare(FVector::ZeroVector, 10, Update);
        Window.Prepare(FVector(Axis) * 16, 11, Update);
        TestEqual(TEXT("A departing page invalidates the trailing edge"), Stamp(Behind), 11u);
        TestEqual(TEXT("An empty incoming page preserves unrelated history"), Stamp(Ahead), 10u);
        TestEqual(TEXT("Moving into air uploads nothing"), Update.Uploads.Num(), 0);
        // Repeat with actual geometry at both ends of the reused slot.
        Window.Prepare(FVector::ZeroVector, 12, Update);
        Window.Commit(Entering, TestSection(8));
        Window.Prepare(FVector(Axis) * 16, 13, Update);
        TestEqual(TEXT("Replacing a page invalidates the outgoing edge"), Stamp(Behind), 13u);
        TestEqual(TEXT("Replacing a page invalidates the incoming edge"), Stamp(Ahead), 13u);
        TestEqual(TEXT("Both edges share just one upload"), Update.Uploads.Num(), 1);
    }
    return true;
}

#if VOXGLINT_GI_DELEGATE
namespace
{
    class FMcVoxelTraceTestCS final : public FGlobalShader
    {
        DECLARE_GLOBAL_SHADER(FMcVoxelTraceTestCS);
        SHADER_USE_PARAMETER_STRUCT(FMcVoxelTraceTestCS, FGlobalShader);
        BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
            SHADER_PARAMETER_STRUCT_INCLUDE(FMcVoxelGrid, Grid)
            SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, Samples)
            SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<float4>, Results)
            SHADER_PARAMETER(uint32, SampleCount)
        END_SHADER_PARAMETER_STRUCT()
        static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& P)
        {
            return FMcVoxelIrradianceCS::ShouldCompilePermutation(P);
        }
    };
    IMPLEMENT_GLOBAL_SHADER(FMcVoxelTraceTestCS, "/MinecraftUEViewer/Private/McVoxelTest.usf", "TraceTestCS", SF_Compute);

    template<typename T>
    void VoxelReadback(FRHICommandListImmediate& Commands, FRDGBuilder& Graph, FRDGBufferRef Output, int32 Count, TArray<T>& Result)
    {
        FRHIGPUBufferReadback Readback(TEXT("VoxelTest.Readback"));
        const uint32 Bytes = Count * sizeof(T);
        AddEnqueueCopyPass(Graph, &Readback, Output, Bytes);
        Graph.Execute();
        Commands.SubmitAndBlockUntilGPUIdle();
        if (Readback.IsReady())
        {
            Result.Append(static_cast<const T*>(Readback.Lock(Bytes)), Count);
            Readback.Unlock();
        }
    }

    FMcVoxelGrid TestGrid(FRDGBuilder& Graph, const TArray<uint32>& Cells, uint32 Changed = 1)
    {
        TArray<BridgeVoxel::FPage> Pages;
        Pages.SetNumZeroed(BridgeVoxel::PageCount);
        Pages[0] = {1, Changed};
        if (Cells.Num() > BridgeVoxel::PageWords) Pages[1] = {BridgeVoxel::PageWords + 1, Changed};
        FMcVoxelGrid Grid{};
        Grid.VoxelPages = Graph.CreateSRV(CreateStructuredBuffer(Graph, TEXT("VoxelTest.Pages"), Pages));
        Grid.VoxelCells = Graph.CreateSRV(CreateStructuredBuffer(Graph, TEXT("VoxelTest.Cells"), Cells));
        return Grid;
    }

    void TraceGrid(FRHICommandListImmediate& Commands, FRDGBuilder& Graph, const FMcVoxelGrid& Grid,
        const TArray<FVector4f>& Samples, TArray<FVector4f>& Results)
    {
        FRDGBufferRef Output = Graph.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(16, Samples.Num()), TEXT("VoxelTest.Output"));
        auto* P = Graph.AllocParameters<FMcVoxelTraceTestCS::FParameters>();
        P->Grid = Grid;
        P->Samples = Graph.CreateSRV(CreateStructuredBuffer(Graph, TEXT("VoxelTest.Samples"), Samples));
        P->Results = Graph.CreateUAV(Output);
        P->SampleCount = Samples.Num() / 2;
        FComputeShaderUtils::AddPass(Graph, RDG_EVENT_NAME("VoxelTraceTest"),
            TShaderMapRef<FMcVoxelTraceTestCS>(GetGlobalShaderMap(GMaxRHIFeatureLevel)), P,
            FIntVector(FMath::DivideAndRoundUp(Samples.Num(), 64), 1, 1));
        VoxelReadback(Commands, Graph, Output, Samples.Num(), Results);
    }

    void TraceVoxelSamples(const TArray<uint32>& Data, const TArray<FVector4f>& Samples, TArray<FVector4f>& Results)
    {
        ENQUEUE_RENDER_COMMAND(VoxelTraceTest)([&](FRHICommandListImmediate& Commands)
        {
            FRDGBuilder Graph(Commands);
            TraceGrid(Commands, Graph, TestGrid(Graph, Data), Samples, Results);
        });
        FlushRenderingCommands();
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelSamplingTest, "MinecraftUEViewer.VoxelGI.GPU.Directions", VoxelTestFlags)

bool FVoxelSamplingTest::RunTest(const FString&)
{
    if (!FBridgeVoxelLighting::Supported())
    {
        AddInfo(TEXT("Direction tests require deferred SM5 or above."));
        return true;
    }
    // Exercise the production shader on whole aligned tiles across a sequence wrap.
    constexpr int32 TileSamples = 64 * 64;
    constexpr int32 RayCounts[] = {1, 2, 3, 8};
    TArray<FVector4f> Samples, Results;
    for (const int32 Rays : RayCounts)
    for (int32 Tile = 0; Tile < 64; ++Tile)
    for (int32 Pixel = 0; Pixel < 64; ++Pixel)
    for (int32 I = 0; I < Rays; ++I)
    {
        Samples.Emplace((Tile % 8) * 8 + Pixel % 8, (Tile / 8) * 8 + Pixel / 8, 4064 + Tile, Rays);
        Samples.Emplace(0, 0, 0, 3 + I);
    }
    TArray<uint32> Empty;
    Empty.SetNumZeroed(BridgeVoxel::PageWords);
    TraceVoxelSamples(Empty, Samples, Results);
    if (!TestEqual(TEXT("Read every sampled direction"), Results.Num(), Samples.Num())) return false;
    int32 Index = 0;
    for (const int32 Rays : RayCounts)
    {
        const int32 Count = Rays * TileSamples;
        FVector Mean = FVector::ZeroVector;
        double Cosine2 = 0, GlossU = 0, GlossV = 0, PeakTilt = 0;
        FVector2D TileSum = FVector2D::ZeroVector;
        for (int32 J = 0; J < Count; ++J)
        {
            const FVector4f D = Results[Index++], UV = Results[Index++];
            if (!FMath::IsNearlyEqual(D.W, 1.f, .001f) || D.Y < 0 ||
                !FMath::IsNearlyEqual(D.Y * D.Y, UV.X, .001f) ||
                !(UV.X >= 0 && UV.X < 1 && UV.Y >= 0 && UV.Y < 1 && UV.Z >= 0 && UV.Z < 1 && UV.W >= 0 && UV.W < 1) ||
                (Rays == 3 && FMath::FloorToInt(3.f * UV.Y) != J % 3))
            {
                AddError(FString::Printf(TEXT("Invalid %d-ray sample %d: %s, %s"), Rays, J, *D.ToString(), *UV.ToString()));
                return false;
            }
            Mean += FVector(D.X, D.Y, D.Z);
            Cosine2 += D.Y * D.Y;
            TileSum += FVector2D(D.X, D.Z);
            if ((J + 1) % (64 * Rays) == 0)
            {
                PeakTilt = FMath::Max(PeakTilt, TileSum.Size() / (64 * Rays));
                TileSum = FVector2D::ZeroVector;
            }
            GlossU += UV.Z;
            GlossV += UV.W;
        }
        Mean /= double(Count);
        // Opposite errors in neighboring tiles can cancel in the global mean.
        if (Rays == 3) TestTrue(TEXT("No strongly directional 8x8 diffuse tiles"), PeakTilt < .08);
        // Integral of cos(theta)/pi over a hemisphere is one. Its first
        // two moments along the normal are 2/3 and 1/2, with no side bias.
        TestTrue(FString::Printf(TEXT("%d rays preserve cosine weighting"), Rays),
            Mean.Equals(FVector(0, 2. / 3., 0), .012) && FMath::Abs(Cosine2 / Count - .5) < .012);
        TestTrue(TEXT("Glossy square remains centered"),
            FMath::Abs(GlossU / Count - .5) < .012 && FMath::Abs(GlossV / Count - .5) < .012);
    }
    AddInfo(FString::Printf(TEXT("%d hemisphere directions checked."), Results.Num() / 2));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelPageTest, "MinecraftUEViewer.VoxelGI.GPU.PageReuse", VoxelTestFlags)

bool FVoxelPageTest::RunTest(const FString&)
{
    if (!FBridgeVoxelLighting::Supported())
    {
        AddInfo(TEXT("Page reuse readback requires deferred SM5 or above."));
        return true;
    }
    using namespace BridgeVoxel;
    TArray<FVector4f> Expected, Results;
    ENQUEUE_RENDER_COMMAND(VoxelPageTest)([&](FRHICommandListImmediate& Commands)
    {
        FWindow Source;
        FMcVoxelPagePool Pool;
        // Two distinct bytes identify a page. Probe its first and last cell,
        // including empty slots in the initial frame and after a diagonal scroll.
        auto Section = [](int32 Id) -> TArray<uint8>
        {
            return {0x56, 0x58, 0x47, 0x31, 0, 2, 0, 0, 0, 1, 0, 0, 0, uint8(Id),
                15, 255, 0, 0, 0, uint8(Id >> 8)};
        };
        auto LocalPage = [](int32 I) { return FIntVector(I % Edge, I / (Edge * Edge), (I / Edge) % Edge); };
        const FIntVector Center(124993, -4, -37503);
        const FIntVector First = Center - FIntVector(Edge / 2, Height / 2, Edge / 2);
        uint32 Frame = 0;
        auto Advance = [&](FIntVector Camera)
        {
            FWindowUpdate Delta;
            if (Source.Prepare(FVector(Camera * 16), ++Frame, Delta)) Pool.Receive(MoveTemp(Delta));
        };
        auto Draw = [&]()
        {
            FRDGBuilder Graph(Commands);
            FMcVoxelGrid Grid{};
            Pool.Upload(Graph, Grid);
            TArray<FVector4f> Samples;
            for (int32 I = 0; I < PageCount; ++I)
            for (int32 Corner : {0, 15})
            {
                const FVector3f P = FVector3f(LocalPage(I) * 16) + FVector3f(Corner + .5f);
                Samples.Emplace(P, .25f);
                Samples.Emplace(1, 0, 0, 1);
                const TOptional<uint8> Light = Source.SampleLight(FVector(Grid.GridMin) + FVector(P));
                Expected.Emplace(0, 0, 0, .25f);
                Expected.Emplace(1, 1, 1, Light.IsSet() ? float(Light.GetValue()) : 256.f);
            }
            TraceGrid(Commands, Graph, Grid, Samples, Results);
        };
        Advance(Center);
        Draw();
        for (int32 I = 0; I < PageCount; ++I) Source.Commit(First + LocalPage(I), Section(I + 1));
        Advance(Center);
        Draw();
        const FIntVector Moved = Center + FIntVector(1, 1, 1);
        Advance(Moved);
        Draw();
        // No view between these two ticks. Keep edits to different slots and
        // let the last edit to any one slot win, even when it is a removal.
        Source.Commit(Center, Section(500));
        Source.Commit(Center + FIntVector(4, 0, 0), Section(501));
        Advance(Moved);
        Source.Remove(Center);
        Source.Commit(Moved, Section(502));
        Advance(Moved);
        Draw();
        Draw(); // reuse the external RDG buffers with no new upload
    });
    FlushRenderingCommands();
    if (!TestEqual(TEXT("All rolling-window probes"), Results.Num(), 5 * PageCount * 4)) return false;
    for (int32 I = 0; I < Results.Num(); ++I)
    {
        if (!Results[I].Equals(Expected[I], .0001f))
        {
            AddError(FString::Printf(TEXT("View %d page %d corner %d: got %s expected %s"),
                I / (4 * PageCount), (I / 4) % PageCount, (I / 2) % 2,
                *Results[I].ToString(), *Expected[I].ToString()));
            return false;
        }
    }
    AddInfo(FString::Printf(TEXT("%d rolling-window rays checked against CPU sections."), Results.Num() / 2));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelTraceTest, "MinecraftUEViewer.VoxelGI.GPU.BlockIntervals", VoxelTestFlags)

bool FVoxelTraceTest::RunTest(const FString&)
{
    if (!FBridgeVoxelLighting::Supported())
    {
        AddInfo(TEXT("Block intervals require deferred SM5 or above."));
        return true;
    }
    using namespace BridgeVoxel;
    constexpr uint32 Wall = Occupied | 0x112233;
    TArray<uint32> Data;
    Data.SetNumZeroed(PageWords * 2);
    Data[2] = Shape;
    Data[Cells] = Wall;
    Data[Cells + 1] = 1;
    Data[Cells + 2] = 0;
    Data[Cells + 3] = 0x804080; // half slab
    Data[4] = Wall;
    Data[16 + 2] = Shape + 4;
    Data[Cells + 4] = Occupied | 0x108040ff;
    Data[Cells + 5] = 1;
    Data[Cells + 6] = 0x000030;
    Data[Cells + 7] = 0x808050; // pane occupies [3/8,5/8)
    Data[16 + 4] = Wall;
    Data[32 + 2] = Occupied | 0x108040ff;
    Data[32 + 4] = Wall;
    Data[PageWords] = Wall;
    Data[4 * 16 + 1] = Wall; // merely touches the ray's corner
    Data[5 * 16 + 1] = Wall;
    Data[6 * 16 + 2] = Shape + 8;
    Data[Cells + 8] = Occupied | 0x13ff8000;
    Data[Cells + 9] = 1;
    Data[Cells + 10] = 0x000038;
    Data[Cells + 11] = 0x808048;
    Data[6 * 16 + 4] = Wall;
    Data[7 * 16 + 2] = Occupied | 0x1aff8000;
    Data[7 * 16 + 4] = Wall;
    Data[8 * 16] = 0xff;
    Data[8 * 16 + 1] = 0xb7;
    Data[9 * 16 + 1] = 0x1f;
    Data[9 * 16 + 2] = Shape | ShapeLight | (0xb0u << ShapeLightShift);
    Data[9 * 16 + 3] = Wall;
    const FVector4f Clear(1,1,1,1);
    const struct
    {
        const TCHAR* Name;
        FVector4f Origin;
        FVector4f D;
        FVector4f FaceDistance;
        FVector4f TransmissionHit;
    } Cases[] = {
        {TEXT("Slab bottom"), FVector4f(.5,.2f,.5,8), FVector4f(1,0,0,0), FVector4f(-1,0,0,1.5), Clear},
        {TEXT("Slab upper half is open"), FVector4f(.5,.75,.5,8), FVector4f(1,0,0,0), FVector4f(-1,0,0,3.5), Clear},
        {TEXT("Ray parallel to the top"), FVector4f(.5,.5,.5,8), FVector4f(1,0,0,0), FVector4f(-1,0,0,3.5), Clear},
        {TEXT("Hit a shape inside a cell"), FVector4f(2.5,1.75,.5,8), FVector4f(0,-1,0,0), FVector4f(0,1,0,1.25), Clear},
        {TEXT("Start on a negative-going boundary"), FVector4f(4,.25,.5,8), FVector4f(-1,0,0,0), FVector4f(1,0,0,1), Clear},
        {TEXT("Cross a page boundary"), FVector4f(14.5,.5,.5,8), FVector4f(1,0,0,0), FVector4f(-1,0,0,1.5), Clear},
        {TEXT("Cross missing and empty cells toward -X"), FVector4f(40.5,.5,.5,32), FVector4f(-1,0,0,0),
            FVector4f(1,0,0,23.5), Clear},
        {TEXT("Cross missing and empty cells toward slab"), FVector4f(2.5,24.5,.5,32), FVector4f(0,-1,0,0),
            FVector4f(0,1,0,24), Clear},
        {TEXT("Range ends at boundary"), FVector4f(14.5,.5,.5,1.5), FVector4f(1,0,0,0), FVector4f(0,0,0,1.5), FVector4f(1,1,1,0)},
        {TEXT("Do not hit corner-only cells"), FVector4f(.5,.5,4.5,8), FVector4f(1,0,1,0), FVector4f(-1,0,0,.70710678f), Clear},
        {TEXT("Partial tint"), FVector4f(.5,.5,1.5,8), FVector4f(1,0,0,0), FVector4f(-1,0,0,3.5),
            FVector4f(FMath::Pow(128.f/255.f,.25f),FMath::Pow(64.f/255.f,.25f),1,1)},
        {TEXT("Full tint"), FVector4f(.5,.5,2.5,8), FVector4f(1,0,0,0), FVector4f(-1,0,0,3.5), FVector4f(128.f/255.f,64.f/255.f,1,1)},
        {TEXT("1/8 reference pane and exact zero"), FVector4f(.5,.5,6.5,8), FVector4f(1,0,0,0),
            FVector4f(-1,0,0,3.5), FVector4f(1,128.f/255.f,0,1)},
        {TEXT("Four-block reference thickness"), FVector4f(.5,.5,7.5,8), FVector4f(1,0,0,0),
            FVector4f(-1,0,0,3.5), FVector4f(1,FMath::Pow(128.f/255.f,.25f),0,1)},
        {TEXT("Grid exit does not wrap"), FVector4f(.5,.5,3.5,8), FVector4f(-1,0,0,0), FVector4f(0,0,0,8), FVector4f(1,1,1,0)},
        {TEXT("Dark far wall"), FVector4f(.5,.5,.5,0), FVector4f(0,0,0,2), FVector4f(0,0,0,0), FVector4f(1,1,1,0)},
        {TEXT("Full daylight"), FVector4f(.5,.5,8.5,0), FVector4f(0,0,0,2), FVector4f(0,0,0,0), Clear},
        {TEXT("Separate sky from block light"), FVector4f(1.5,.5,8.5,0), FVector4f(0,0,0,2),
            FVector4f(0,0,0,0), FVector4f(1,1,1,49.f/225.f)},
        {TEXT("Unknown page uses local exposure"), FVector4f(40.5,.5,.5,0), FVector4f(0,0,0,2),
            FVector4f(0,0,0,0), FVector4f(1,1,1,.25)},
        {TEXT("Solid cells do not encode sky"), FVector4f(4.5,.5,.5,0), FVector4f(0,0,0,2),
            FVector4f(0,0,0,0), FVector4f(1,1,1,.25)},
        {TEXT("No sunlight above a lit slab in a cave"), FVector4f(2.5,.75,9.5,0), FVector4f(0,0,0,2),
            FVector4f(0,0,0,0), FVector4f(1,1,1,0)},
        {TEXT("Surface within the same lower slab cell"), FVector4f(2.5,.75,9.5,2), FVector4f(0,-1,0,1),
            FVector4f(0,1,0,.25), FVector4f(1,1,1,176)},
        {TEXT("Empty half lights the adjacent wall"), FVector4f(1.5,.75,9.5,3), FVector4f(1,0,0,1),
            FVector4f(-1,0,0,1.5), FVector4f(1,1,1,176)},
        {TEXT("Outer slab face keeps incoming light"), FVector4f(1.5,.25,9.5,3), FVector4f(1,0,0,1),
            FVector4f(-1,0,0,.5), FVector4f(1,1,1,31)},
    };
    TArray<FVector4f> Samples, Results;
    for (const auto& Case : Cases)
    {
        Samples.Add(Case.Origin);
        Samples.Add(Case.D);
    }
    TraceVoxelSamples(Data, Samples, Results);
    if (!TestEqual(TEXT("Read back every ray"), Results.Num(), Samples.Num())) return false;
    int32 Index = 0;
    for (const auto& Case : Cases)
    {
        const auto Face = Results[Index++], Tint = Results[Index++];
        if (!Face.Equals(Case.FaceDistance, .0002f) || !Tint.Equals(Case.TransmissionHit, .0002f))
            AddError(FString::Printf(TEXT("%s: face/distance=%s tint/hit=%s"), Case.Name, *Face.ToString(), *Tint.ToString()));
    }
    return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelAirLightTest, "MinecraftUEViewer.VoxelGI.GPU.AirLight", VoxelTestFlags)

bool FVoxelAirLightTest::RunTest(const FString&)
{
    if (!FBridgeVoxelLighting::Supported())
    {
        AddInfo(TEXT("Air light readback requires deferred SM5 or above."));
        return true;
    }
    using namespace BridgeVoxel;
    // Empty cells still carry different block and sky light. A range-limited miss
    // must return the last cell the ray actually traversed, even in an empty tile.
    auto Sample = [](int32 X, int32 Y, int32 Z) { return uint32(X + Y * 17 + Z * 61) & 255u; };
    TArray<uint32> Data;
    Data.SetNumZeroed(PageWords * 2);
    for (int32 Y = 0; Y < 16; ++Y)
    for (int32 Z = 0; Z < 16; ++Z)
    for (int32 X = 0; X < 32; ++X)
        Data[(X >> 4) * PageWords + Y * 256 + Z * 16 + (X & 15)] = Sample(X,Y,Z);

    TArray<FVector4f> Samples, Results;
    TArray<uint32> Expected;
    auto Ray = [&](FVector3f From, FVector3f To, FIntVector Last)
    {
        Samples.Add(FVector4f(From, (To - From).Size()));
        Samples.Add(FVector4f(To - From, 1));
        Expected.Add(Sample(Last.X, Last.Y, Last.Z));
    };
    Ray({.5,.5,.5}, {8,.5,.5}, {7,0,0});
    Ray({31,.5,.5}, {16,.5,.5}, {16,0,0});
    Ray({.5,.5,.5}, {20,.5,.5}, {19,0,0});
    FRandomStream Random(1741);
    for (int32 I = 0; I < 2048; ++I)
    {
        const FIntVector Last(Random.RandRange(0,31), Random.RandRange(0,15), Random.RandRange(0,15));
        FVector3f From(Random.FRandRange(.01f,31.99f), Random.FRandRange(.01f,15.99f), Random.FRandRange(.01f,15.99f));
        const FVector3f To(Last.X + Random.FRandRange(.01f,.99f), Last.Y + Random.FRandRange(.01f,.99f),
            Last.Z + Random.FRandRange(.01f,.99f));
        Ray(From, To, Last);
    }
    TraceVoxelSamples(Data, Samples, Results);
    if (!TestEqual(TEXT("Every air ray returned"), Results.Num(), Samples.Num())) return false;
    for (int32 I = 0; I < Expected.Num(); ++I)
        if (Results[2 * I + 1].W != float(Expected[I]))
            return TestEqual(FString::Printf(TEXT("Last light on ray %d"), I), Results[2 * I + 1].W, float(Expected[I]));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRayReferenceTest, "MinecraftUEViewer.VoxelGI.GPU.RayReference", VoxelTestFlags)

bool FVoxelRayReferenceTest::RunTest(const FString&)
{
    if (!FBridgeVoxelLighting::Supported())
    {
        AddInfo(TEXT("Ray reference requires deferred SM5 or above."));
        return true;
    }
    using namespace BridgeVoxel;
    // The CPU examines every box analytically. It does not visit cells in DDA order,
    // use the page table, or decode the GPU's shape records.
    struct FPrimitive { FVector Lo, Hi; bool bGlass; };
    TArray<FPrimitive> Boxes;
    TArray<uint32> Data;
    Data.SetNumZeroed(PageWords * 2);
    constexpr uint32 Wall = Occupied | 0x22aa99;
    for (int32 Page = 0; Page < 2; ++Page)
    {
        const uint32 Records[] = {
            Wall, 2, 0x000000, 0x804080, 0x004040, 0x808080, // step
            Occupied | 0x108040ff, 1, 0x00003f, 0x808040, // 1/128 pane
            Occupied | 0x108040ff, 1, 0x000030, 0x808050  // 1/4 pane
        };
        FMemory::Memcpy(Data.GetData() + Page * PageWords + Cells, Records, sizeof(Records));
    }
    for (int32 Y = 1; Y < 15; ++Y)
    for (int32 Z = 1; Z < 15; ++Z)
    {
        auto Place = [&](int32 X, uint32 Word)
        {
            Data[(X >> 4) * PageWords + (Y << 8) + (Z << 4) + (X & 15)] = Word;
            return FVector(X, Y, Z);
        };
        const FVector A = Place(15, Shape | 6u), B = Place(16, Shape | 10u);
        Boxes.Add({A + FVector(63./128.,0,0), A + FVector(.5,1,1), true});
        Boxes.Add({B + FVector(.375,0,0), B + FVector(.625,1,1), true});
        if ((Y + Z) % 3 == 0)
        {
            const FVector S = Place((Y & 1) ? 11 : 23, Shape);
            Boxes.Add({S, S + FVector(1,.5,1), false});
            Boxes.Add({S + FVector(.5,.5,0), S + FVector(1,1,1), false});
        }
        if ((Y ^ Z) & 1)
        {
            const FVector W = Place(27, Wall);
            Boxes.Add({W, W + FVector(1,1,1), false});
        }
    }

    FRandomStream Random(73051);
    TArray<FVector4f> Samples, Expected, Results;
    int32 Hits = 0, Attenuated = 0;
    for (int32 I = 0; I < 1536; ++I)
    {
        const float Y = Random.FRandRange(.1f, 15.9f), Z = Random.FRandRange(.1f, 15.9f);
        const float Dy = Random.FRandRange(-.37f, .37f), Dz = Random.FRandRange(-.37f, .37f);
        const float Range = Random.FRandRange(6.f, 35.f);
        const FVector O(I & 1 ? 31.75 : .25, Y, Z);
        const FVector R(I & 1 ? -1 : 1, Dy == 0 ? .1f : Dy, Dz == 0 ? .1f : Dz);
        const FVector D = R.GetSafeNormal();
        Samples.Add(FVector4f(FVector3f(O), Range));
        Samples.Add(FVector4f(FVector3f(R), 0));
        double Closest = Range, Glass = 0;
        FVector3f Normal = FVector3f::ZeroVector;
        // First find the closest opaque intersection. Integrate only glass in front of it.
        for (bool bGlass : {false, true})
        for (const FPrimitive& Box : Boxes)
        {
            if (Box.bGlass != bGlass) continue;
            const FVector First = (Box.Lo - O) / D, Last = (Box.Hi - O) / D;
            const FVector Lo = First.ComponentMin(Last), Hi = First.ComponentMax(Last);
            const double Start = FMath::Max(0., Lo.GetMax()), End = FMath::Min(Closest, Hi.GetMin());
            if (End <= Start) continue;
            if (bGlass) Glass += End - Start;
            else
            {
                Closest = Start;
                const int32 Axis = Start == Lo.X ? 0 : Start == Lo.Y ? 1 : 2;
                Normal = FVector3f::ZeroVector;
                Normal[Axis] = D[Axis] > 0 ? -1.f : 1.f;
            }
        }
        Hits += Closest < Range;
        Attenuated += Glass > 0.;
        Expected.Add(FVector4f(Normal, float(Closest)));
        Expected.Emplace(float(FMath::Pow(128./255., Glass)), float(FMath::Pow(64./255., Glass)), 1.f, Closest < Range ? 1.f : 0.f);
    }
    TraceVoxelSamples(Data, Samples, Results);
    if (!TestEqual(TEXT("Every reference ray returned"), Results.Num(), Expected.Num())) return false;
    TestTrue(TEXT("Fixture exercises hits, misses and partial transmission"), Hits > 200 && Hits < 1300 && Attenuated > 300);
    for (int32 I = 0; I < Expected.Num(); ++I)
        if (!Results[I].Equals(Expected[I], .0005f))
        {
            AddError(FString::Printf(TEXT("Ray %d %s got %s expected %s"), I / 2, I % 2 ? TEXT("transmission") : TEXT("normal/distance"),
                *Results[I].ToString(), *Expected[I].ToString()));
            return false;
        }
    AddInfo(FString::Printf(TEXT("1536 reference rays, %d hits, %d with glass transmission."), Hits, Attenuated));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelIrradianceTest, "MinecraftUEViewer.VoxelGI.GPU.IrradianceReuse", VoxelTestFlags)

bool FVoxelIrradianceTest::RunTest(const FString&)
{
    if (!FBridgeVoxelLighting::Supported())
    {
        AddInfo(TEXT("Probe readback requires deferred SM5 or above."));
        return true;
    }
    TArray<uint32> Results;
    // Read the same toroidal slot after each dispatch, including a full-window move.
    ENQUEUE_RENDER_COMMAND(VoxelProbeTest)([&](FRHICommandListImmediate& Commands)
    {
        FRDGBuilder Graph(Commands);
        const FRDGBufferRef Cache = Graph.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(16, 64 * 4), TEXT("VoxelTest.Cache"));
        const FRDGBufferRef Snapshot = Graph.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(16, 5 * 4), TEXT("VoxelTest.ProbeStates"));
        AddClearUAVPass(Graph, Graph.CreateUAV(Cache), 0u);
        for (int32 I = 0; I < 5; ++I)
        {
            TArray<uint32> Cells;
            Cells.Init(I == 2 ? 0u : 15u, BridgeVoxel::PageWords);
            if (I == 4) Cells[3] = BridgeVoxel::Occupied;
            auto* P = Graph.AllocParameters<FMcVoxelIrradianceCS::FParameters>();
            P->Light.Grid = TestGrid(Graph, Cells, I >= 2 ? 3 : 1);
            P->Light.Grid.GridMin = FIntVector(I >= 3 ? -64 : 0, 0, 0);
            P->Light.ProbeMin = P->Light.Grid.GridMin;
            P->Light.MaxDistance = 5;
            P->Light.SkyLightRGB = FVector3f(1,1,1);
            P->Light.SunLightRGB = FVector3f::ZeroVector;
            P->Light.ToSunMC = FVector3f(0,1,0);
            P->Light.EmissionGain = 0;
            P->Light.Sequence = I + 1;
            P->ProbePeriod = 1;
            P->ProbeRays = 4;
            P->ProbeOutput = Graph.CreateUAV(Cache);
            FComputeShaderUtils::AddPass(Graph, RDG_EVENT_NAME("VoxelProbeTest %d", I),
                TShaderMapRef<FMcVoxelIrradianceCS>(GetGlobalShaderMap(GMaxRHIFeatureLevel)), P, FIntVector(1,1,1));
            AddCopyBufferPass(Graph, Snapshot, I * 64, Cache, 3 * 64, 64);
        }
        VoxelReadback(Commands, Graph, Snapshot, 5 * 16, Results);
    });
    FlushRenderingCommands();
    if (!TestEqual(TEXT("Read probe coefficients"), Results.Num(), 80)) return false;
    const auto Mean = [&](int32 I)
    {
        float Value;
        FMemory::Memcpy(&Value, &Results[I * 16 + 4], sizeof(float));
        return Value;
    };
    TestEqual(TEXT("First sample count"), Results[3] & 63, 4u);
    TestTrue(TEXT("Open sky contributes"), Mean(0) > .1f);
    TestEqual(TEXT("Stable cell accumulates"), Results[19] & 63, 8u);
    TestEqual(TEXT("Edit restarts accumulation"), Results[35] & 63, 4u);
    TestEqual(TEXT("Dark cell cannot leak previous sky"), Mean(2), 0.f);
    TestEqual(TEXT("Recentered probe has a new signed world coordinate"), int32(Results[48]), -61);
    TestEqual(TEXT("Toroidal alias cannot reuse old irradiance"), Results[51] & 63, 4u);
    TestTrue(TEXT("Relocated probe sees sky"), Mean(3) > .1f);
    TestEqual(TEXT("Now-solid cell cleared"), Results[67], 0u);
    return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelFilterTest, "MinecraftUEViewer.VoxelGI.GPU.JointFilter", VoxelTestFlags)

bool FVoxelFilterTest::RunTest(const FString&)
{
    if (!FBridgeVoxelLighting::Supported())
    {
        AddInfo(TEXT("Filter readback requires deferred SM5 or above."));
        return true;
    }
    TArray<FVector4f> Results;
    ENQUEUE_RENDER_COMMAND(VoxelFilterTest)([&](FRHICommandListImmediate& Commands)
    {
        FRDGBuilder Graph(Commands);
        constexpr int32 Edge = 8;
        const FIntPoint Size(Edge, Edge);
        const auto Input = [&](const TCHAR* Name, FVector4f Fill, const TArray<TPair<int32,FVector4f>>& Changes)
        {
            TArray<FVector4f> Pixels;
            Pixels.Init(Fill, Edge * Edge);
            for (const auto& Pair : Changes) Pixels[Pair.Key] = Pair.Value;
            const FTextureRHIRef Texture = Commands.CreateTexture(FRHITextureCreateDesc::Create2D(
                Name, Edge, Edge, PF_A32B32G32R32F).SetFlags(ETextureCreateFlags::ShaderResource)
                .SetInitialState(ERHIAccess::SRVMask));
            const FUpdateTextureRegion2D Region(0, 0, 0, 0, Edge, Edge);
            Commands.UpdateTexture2D(Texture, 0, Region, Edge * sizeof(FVector4f), reinterpret_cast<const uint8*>(Pixels.GetData()));
            return RegisterExternalTexture(Graph, Texture, Name);
        };
        const auto Target = [&](const TCHAR* Name, EPixelFormat Format = PF_A32B32G32R32F)
        {
            return Graph.CreateTexture(FRDGTextureDesc::Create2D(Size, Format, FClearValueBinding::None,
                TexCreate_ShaderResource | TexCreate_UAV), Name);
        };
        const FRDGTextureRef A = Target(TEXT("VoxelTest.AccumulatedDiffuse"));
        // Use the shipping format here. Short distances beside an integer
        // history age really do round to zero on this surface.
        const FRDGTextureRef B = Target(TEXT("VoxelTest.AccumulatedSpecular"), PF_FloatRGBA);
        const FRDGTextureRef M = Target(TEXT("VoxelTest.Moments"));
        const FRDGTextureRef F = Target(TEXT("VoxelTest.FilteredDiffuse"));
        const FGlobalShaderMap* Map = GetGlobalShaderMap(GMaxRHIFeatureLevel);
        auto* P = Graph.AllocParameters<FMcVoxelTemporalCS::FParameters>();
        P->Input.InGeo = Input(TEXT("VoxelTest.Geo"), FVector4f(0,0,3,.1f), {
            {8,FVector4f(0,0,3,.62f)}, {9,FVector4f(0,0,3,.62f)}, {10,FVector4f(0,0,3,.62f)},
            {17,FVector4f(1,0,3,.1f)}, {19,FVector4f(1,0,3,.1f)}, {44,FVector4f(0,0,5,.1f)},
            {48,FVector4f(0,0,3,.62f)}, {49,FVector4f(0,0,3,.62f)}, {54,FVector4f(0,0,3,.62f)},
            {55,FVector4f(0,0,3,.62f)}, {62,FVector4f(0,0,3,.62f)}, {63,FVector4f(0,0,3,.62f)}});
        P->Input.InDiffuse = Input(TEXT("VoxelTest.Diffuse"), FVector4f(1,1,1,.5), {{42,FVector4f(2,2,2,0)}, {44,FVector4f(12,12,12,0)}});
        P->Input.InSpecular = Input(TEXT("VoxelTest.Specular"), FVector4f(1,1,1,2), {
            {9,FVector4f(0,0,0,0)}, {10,FVector4f(1,1,1,.03125)},
            {24,FVector4f(1,1,1,3)}, {32,FVector4f(1,1,1,3)}, {40,FVector4f(1,1,1,3)},
            {54,FVector4f(17,17,17,12)}});
        P->Reproject = Input(TEXT("VoxelTest.Motion"), FVector4f(0,0,3,1), {
            {1,FVector4f(0,0,3,0)}, {5,FVector4f(-1,0,3,.5)}, {6,FVector4f(12,0,3,1)}, {17,FVector4f(.5,0,2,1)},
            {24,FVector4f(4,0,3,1)}, {32,FVector4f(4,0,3,.5)}, {40,FVector4f(4,0,3,1)},
            {49,FVector4f(0,0,3,0)}});
        // Rays x=.01 and .02 meet the plane x=.03 at depths 3 and 1.5.
        P->PrevGeo = Input(TEXT("VoxelTest.PrevGeo"), FVector4f(0,0,3,.1f), {
            {8,FVector4f(0,0,3,.62f)}, {9,FVector4f(0,0,3,.62f)}, {10,FVector4f(0,0,3,.62f)},
            {2,FVector4f(0,0,4,.1f)}, {3,FVector4f(1,0,3,.1f)}, {7,FVector4f(0,0,3,.9f)},
            {17,FVector4f(1,0,3,.1f)}, {18,FVector4f(1,0,1.5,.1f)}, {19,FVector4f(1,0,4,.1f)},
            {42,FVector4f(0,0,5,.1f)},
            {48,FVector4f(0,0,3,.62f)}, {49,FVector4f(0,0,3,.62f)}, {54,FVector4f(0,0,3,.62f)},
            {55,FVector4f(0,0,3,.62f)}, {62,FVector4f(0,0,3,.62f)}});
        P->PrevDiffuse = Input(TEXT("VoxelTest.PrevDiffuse"), FVector4f(1,1,1,6), {{0,FVector4f(15,15,15,6)}});
        P->PrevSpecular = Input(TEXT("VoxelTest.PrevSpecular"), FVector4f(1,1,1,7.03125), {
            {8,FVector4f(0,0,0,7.75)}, {10,FVector4f(1,1,1,7)},
            {26,FVector4f(1,1,1,7.046875)}, {28,FVector4f(1,1,1,7.25)},
            {34,FVector4f(1,1,1,7.046875)}, {36,FVector4f(1,1,1,7.25)},
            {42,FVector4f(1,1,1,7.046875)}, {44,FVector4f(1,1,1,7.046875)},
            {4,FVector4f(1,1,1,7.25)}, {48,FVector4f(10,10,10,7.25)}, {49,FVector4f(10,10,10,7.25)}});
        P->PrevMoments = Input(TEXT("VoxelTest.PrevMoments"), FVector4f(1,1,1,1), {
            {48,FVector4f(1,1,1,2)}, {49,FVector4f(1,1,1,2)}});
        P->Rays.Ray00 = P->PrevRay00 = FVector3f(0, 0, 1);
        P->Rays.RayDx = P->PrevRayDx = FVector3f(.01f, 0, 0);
        P->Rays.RayDy = P->PrevRayDy = FVector3f(0, .01f, 0);
        P->Rays.LastSample = FVector2f(7,7);
        P->WorkSize = Size;
        P->HistoryLimit = FVector2f(10,16);
        P->HistoryValid = 1;
        P->OutDiffuse = Graph.CreateUAV(A);
        P->OutSpecular = Graph.CreateUAV(B);
        P->OutMoments = Graph.CreateUAV(M);
        FComputeShaderUtils::AddPass(Graph, RDG_EVENT_NAME("VoxelFilterTestReproject"),
            TShaderMapRef<FMcVoxelTemporalCS>(Map), P, FIntVector(1,1,1));
        auto* Q = Graph.AllocParameters<FMcVoxelSpatialCS::FParameters>();
        Q->Input.InGeo = P->Input.InGeo;
        Q->Rays = P->Rays;
        Q->Input.InDiffuse = A;
        Q->Input.InSpecular = B;
        Q->Moments = M;
        Q->WorkSize = Size;
        Q->FilterStep = 1;
        Q->OutDiffuse = Graph.CreateUAV(F);
        Q->OutSpecular = Graph.CreateUAV(Target(TEXT("VoxelTest.FilteredSpecular")));
        FComputeShaderUtils::AddPass(Graph, RDG_EVENT_NAME("VoxelFilterTestSpatial"),
            TShaderMapRef<FMcVoxelSpatialCS>(Map), Q, FIntVector(1,1,1));
        // With an eight-pixel stride on this small fixture the taps land on
        // the border, outside all three independent test points.
        const FRDGTextureRef WideD = Target(TEXT("VoxelTest.WideDiffuse"));
        const FRDGTextureRef WideS = Target(TEXT("VoxelTest.WideSpecular"));
        auto* W = Graph.AllocParameters<FMcVoxelSpatialCS::FParameters>();
        W->Input.InGeo = Q->Input.InGeo;
        W->Rays = Q->Rays;
        W->Input.InDiffuse = Input(TEXT("VoxelTest.WideInput"), FVector4f(1,1,1,5), {
            {27,FVector4f(1.2f,1.2f,1.2f,5.25)}, {28,FVector4f(1.2f,1.2f,1.2f,5)}, {29,FVector4f(12,12,12,5)}});
        W->Input.InSpecular = Input(TEXT("VoxelTest.WideMirror"), FVector4f(1,1,1,4.25), {
            {55,FVector4f(8,8,8,4)}, {62,FVector4f(0,0,0,4.75)},
            {27,FVector4f(1,2,3,4.25)}, {54,FVector4f(8,8,8,4.125)}});
        W->Moments = Input(TEXT("VoxelTest.WideMoments"), FVector4f(1,2,1,2), {{28,FVector4f(1,1,1,1)}});
        W->WorkSize = Size;
        W->FilterStep = 8;
        W->OutDiffuse = Graph.CreateUAV(WideD);
        W->OutSpecular = Graph.CreateUAV(WideS);
        FComputeShaderUtils::AddPass(Graph, RDG_EVENT_NAME("VoxelFilterTestWide"),
            TShaderMapRef<FMcVoxelSpatialCS>(Map), W, FIntVector(1,1,1));
        FRHIGPUTextureReadback ReadA(TEXT("VoxelTest.A")), ReadB(TEXT("VoxelTest.B")), ReadF(TEXT("VoxelTest.F"));
        FRHIGPUTextureReadback ReadD(TEXT("VoxelTest.WideD")), ReadS(TEXT("VoxelTest.WideS"));
        AddEnqueueCopyPass(Graph, &ReadA, A);
        AddEnqueueCopyPass(Graph, &ReadB, B);
        AddEnqueueCopyPass(Graph, &ReadF, F);
        AddEnqueueCopyPass(Graph, &ReadD, WideD);
        AddEnqueueCopyPass(Graph, &ReadS, WideS);
        Graph.Execute();
        Commands.SubmitAndBlockUntilGPUIdle();
        for (auto* Reader : {&ReadA, &ReadB, &ReadF, &ReadD, &ReadS})
        {
            if (!Reader->IsReady()) return;
            int32 Pitch = 0;
            const void* Data = Reader->Lock(Pitch);
            if (Reader == &ReadB)
            {
                const auto* Pixels = static_cast<const FFloat16Color*>(Data);
                for (int32 Y = 0; Y < Edge; ++Y)
                for (int32 X = 0; X < Edge; ++X)
                {
                    const FLinearColor Color = Pixels[Y * Pitch + X].GetFloats();
                    Results.Emplace(Color.R, Color.G, Color.B, Color.A);
                }
            }
            else
            {
                const auto* Pixels = static_cast<const FVector4f*>(Data);
                for (int32 Y = 0; Y < Edge; ++Y) Results.Append(Pixels + Y * Pitch, Edge);
            }
            Reader->Unlock();
        }
    });
    FlushRenderingCommands();
    if (!TestEqual(TEXT("Read both histories and spatial outputs"), Results.Num(), 320)) return false;
    TestEqual(TEXT("Stable diffuse ages"), Results[0].W, 7.25f);
    TestEqual(TEXT("Narrow reflections stop accumulating at six frames"), Results[64].W, 6.03125f);
    TestEqual(TEXT("An inactive lobe cannot darken a newly enabled reflection"), Results[64 + 8].W, 1.03125f);
    TestEqual(TEXT("Disabled reflection uses a representable marker"), Results[64 + 9].W, 1.75f);
    TestEqual(TEXT("FP16 near hit remains valid when its distance rounds to zero"), Results[64 + 10].W, 8.f);
    TestTrue(TEXT("Clip an isolated old flash"), FMath::IsNearlyEqual(Results[0].X, 1.f));
    TestEqual(TEXT("Keep grazing history across a steep coplanar depth gradient"), Results[17].W, 7.25f);
    TestEqual(TEXT("Reject a parallel, offset wall"), Results[19].W, 1.25f);
    // Receiver at depth 3, virtual point another 3 behind it. Its camera
    // translation is two pixels even though the surface moves four.
    TestEqual(TEXT("Track the virtual image behind a stationary mirror"), Results[64+24].W, 6.046875f);
    TestEqual(TEXT("Moving reflector keeps its velocity"), Results[64+32].W, 1.046875f);
    TestEqual(TEXT("Reject the virtual sample behind an occluder"), Results[64+40].W, 1.046875f);
    for (const int32 I : {1, 2, 3, 6})
    {
        TestEqual(TEXT("Reject edits, depth/normal changes and out-of-frame motion"), Results[I].W, 1.25f);
        TestEqual(TEXT("Reject specular too"), Results[64 + I].W, 1.03125f);
    }
    for (const int32 I : {4, 5, 7})
    {
        TestEqual(TEXT("Glossy disocclusion keeps diffuse history"), Results[I].W, 7.25f);
        TestEqual(TEXT("Glossy hit distance, motion and roughness rejection"), Results[64 + I].W, 1.03125f);
    }
    TestTrue(TEXT("Reduces isolated noise on the same plane"), Results[128 + 42].X < Results[42].X && Results[128 + 42].X > 1.f);
    TestTrue(TEXT("No spatial diffusion across a depth discontinuity"), FMath::IsNearlyEqual(Results[128 + 44].X, 12.f));
    TestTrue(TEXT("Wide pass smooths residual noise"), Results[192 + 27].X > 1.f && Results[192 + 27].X < 1.2f);
    TestEqual(TEXT("Wide pass keeps history and cache confidence"), Results[192 + 27].W, 5.25f);
    TestTrue(TEXT("Converged diffuse is unchanged"), FMath::IsNearlyEqual(Results[192 + 28].X, 1.2f));
    TestTrue(TEXT("Wide pass protects a coplanar lighting edge"), Results[192 + 29].X > 11.95f);
    TestTrue(TEXT("Wide pass preserves a sharp mirror"), Results[256 + 27].Equals(FVector4f(1,2,3,4.25), .0001f));
    TestTrue(TEXT("Rounded near hit still filters with rough neighbors"), Results[256 + 55].X > 1.f && Results[256 + 55].X < 8.f);
    TestEqual(TEXT("Inactive lobe cannot borrow reflected energy"), Results[256 + 62].X, 0.f);
    TestTrue(TEXT("A missed highlight does not erase noisy glossy history"), Results[64 + 48].X > 7 && Results[64 + 48].X < 8.5f);
    TestTrue(TEXT("A local edit drops glossy history immediately"),
        Results[64 + 49].Equals(FVector4f(1,1,1,1.03125f), .0001f));
    TestEqual(TEXT("Unrelated stochastic hit depths retain more than six frames on rough surfaces"), Results[64 + 54].W, 8.1875f);
    TestEqual(TEXT("An abrupt roughness change still rejects a broad reflection"), Results[64 + 63].W, 1.03125f);
    TestTrue(TEXT("One bright glossy sample is shared only on its surface"), Results[64 + 54].X > 1 && Results[64 + 54].X < 2 &&
        FMath::IsNearlyEqual(Results[64 + 53].X, 1.f));
    TestTrue(TEXT("Wide pass lowers variance on a rough surface without dropping the hit distance"),
        Results[256 + 54].X > 1 && Results[256 + 54].X < 8 && Results[256 + 54].W == 4.125f);
    return true;
}

#endif
#endif
