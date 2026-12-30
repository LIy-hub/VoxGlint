// Asynchronous demand affects admission only. Missing entries trace the complete scene.
class FMcGlassFeedbackCS final : public FGlobalShader
{
    DECLARE_GLOBAL_SHADER(FMcGlassFeedbackCS);
    SHADER_USE_PARAMETER_STRUCT(FMcGlassFeedbackCS, FGlobalShader);
    BEGIN_SHADER_PARAMETER_STRUCT(FParameters,)
        SHADER_PARAMETER_STRUCT_REF(FViewUniformShaderParameters, View)
        SHADER_PARAMETER_RDG_TEXTURE(Texture2D, GlassDepth)
        SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<float4>, GlassSamples)
        SHADER_PARAMETER(FVector3f, RelativeEye)
        SHADER_PARAMETER(FIntVector4, GlassRect)
    END_SHADER_PARAMETER_STRUCT()
    static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& P)
    {
        return IsFeatureLevelSupported(P.Platform, ERHIFeatureLevel::SM5) && IsUsingGBuffers(P.Platform);
    }
};
IMPLEMENT_GLOBAL_SHADER(FMcGlassFeedbackCS, "/MinecraftUEViewer/Private/McGlassFeedback.usf", "GatherCS", SF_Compute);

namespace GlassSparse
{
    constexpr int32 PageLimit = 16384;
    constexpr int32 MaxLights = 64;
    struct FPlan
    {
        FIntRect Faces[6];
        int32 Source;
        int32 Pages = 0;
        float Score = 0;
        explicit FPlan(int32 I) : Source(I)
        {
            for (auto& R : Faces) R = FIntRect(128,128,0,0);
        }
    };

    static int32 Cost(const TArray<FBridgeGlassSun::FCostNode>& Tree, FVector3f O, FVector3f Delta)
    {
        const FVector3f Inv = Delta.Reciprocal();
        int32 Work = 0;
        for (int32 I = 0, Steps = 0; I < Tree.Num() && Steps < 48; ++Steps)
        {
            const auto& Node = Tree[I];
            if (FMath::LineBoxIntersection(Node.Bounds, O, O + Delta, Delta, Inv))
            {
                Work += Node.Leaf ? 5 : 1;
                ++I;
            }
            else
            {
                if (!I) return 0;
                ++Work;
                I = Node.Escape;
            }
        }
        return Work;
    }

    static FIntRect Decode(FVector4f Packed)
    {
        const int32 W = int32(Packed.Z) & 255;
        const int32 H = int32(Packed.Z) >> 8;
        return FIntRect(Packed.X, Packed.Y, Packed.X + W, Packed.Y + H);
    }
}

void FBridgeGlassSun::PlanSparse(FRDGBuilder& Graph, FSceneView& View, FRDGTextureRef Depth)
{
    using namespace GlassSparse;
    const uint64 Frame = View.Family->FrameCounter;
    constexpr uint32 Bytes = 32 * 18 * sizeof(FVector4f);
    if (Feedback && FeedbackFrame != Frame && Feedback->IsReady())
    {
        if (const auto* Data = static_cast<const FVector4f*>(Feedback->Lock(Bytes)))
        {
            Receivers.Reset();
            for (int32 I = 0; I < 32*18; ++I)
                if (Data[I].W > 0 && !Data[I].ContainsNaN()) Receivers.Emplace(FVector3f(Data[I]));
            Feedback->Unlock();
        }
        else UE_LOG(LogTemp, Warning, TEXT("Glass depth feedback readback failed"));
        Feedback.Reset();
    }
    if (FeedbackAnchor != Anchor) Receivers.Reset();
    if (!Feedback && Candidates.Num() && Depth && (Receivers.IsEmpty() || Frame - FeedbackFrame >= 4))
    {
        FeedbackAnchor = Anchor;
        FeedbackFrame = Frame;
        auto* Buffer = Graph.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(sizeof(FVector4f), 32*18), TEXT("Glass.Demand"));
        auto* Params = Graph.AllocParameters<FMcGlassFeedbackCS::FParameters>();
        Params->View = View.ViewUniformBuffer;
        Params->GlassDepth = Depth;
        Params->GlassSamples = Graph.CreateUAV(Buffer);
        Params->RelativeEye = FVector3f((View.ViewMatrices.GetViewOrigin() - Anchor) / double(BridgeWire::BlockSize));
        const FIntRect R = static_cast<FViewInfo&>(View).ViewRect;
        Params->GlassRect = FIntVector4(R.Min.X, R.Min.Y, R.Width(), R.Height());
        FComputeShaderUtils::AddPass(Graph, RDG_EVENT_NAME("Minecraft.GlassFeedback"),
            TShaderMapRef<FMcGlassFeedbackCS>(GetGlobalShaderMap(View.GetFeatureLevel())), Params, FIntVector(4,3,1));
        Feedback = MakeUnique<FRHIGPUBufferReadback>(TEXT("Glass.DemandReadback"));
        AddEnqueueCopyPass(Graph, Feedback.Get(), Buffer, Bytes);
    }

    TArray<FPlan> Plans;
    for (int32 I = 0; I < Candidates.Num() && CostTree.Num() && Receivers.Num(); ++I)
    {
        const FVector3f Origin(Candidates[I]);
        const float R2 = FMath::Square(Candidates[I].W);
        if (CostTree[0].Bounds.ComputeSquaredDistanceToPoint(Origin) > R2) continue;
        FPlan Plan(I);
        int32 Samples = 0;
        int32 Work = 0;
        for (const FVector3f& Position : Receivers)
        {
            const FVector3f D = Position - Origin;
            const float Dist2 = D.SizeSquared();
            if (Dist2 > R2 || Dist2 < 1.e-10f) continue;
            if (!(Samples++ % 17)) Work += Cost(CostTree, Origin, D);
            const FVector3f A = D.GetAbs();
            const int32 Axis = A.X >= FMath::Max(A.Y,A.Z) ? 0 : A.Y >= A.Z ? 1 : 2;
            FIntRect& Rect = Plan.Faces[Axis * 2 + (D[Axis] < 0)];
            const float Scale = 64.f / A[Axis];
            const int32 X = FMath::Min(127, int32(64.f + D[(Axis+1)%3] * Scale));
            const int32 Y = FMath::Min(127, int32(64.f + D[(Axis+2)%3] * Scale));
            Rect.Min = Rect.Min.ComponentMin(FIntPoint(X,Y));
            Rect.Max = Rect.Max.ComponentMax(FIntPoint(X+1,Y+1));
        }
        if (!Work) continue;
        const int32 Prior = BuiltOrigins.IndexOfByKey(Origin);
        for (int32 F = 0; F < 6; ++F)
        {
            FIntRect& R = Plan.Faces[F];
            if (R.Width() <= 0) { R = FIntRect(0,0,0,0); continue; }
            // Round the padded footprint outwards to full 8x8 pages.
            const FIntRect Target = R;
            R.Min = (R.Min - FIntPoint(3,3)).ComponentMax(FIntPoint(0,0)) / 8 * 8;
            R.Max = (R.Max + FIntPoint(10,10)).ComponentMin(FIntPoint(128,128)) / 8 * 8;
            if (Prior != INDEX_NONE)
            {
                const FIntRect Old = Decode(BuiltRects[6*Prior + F]);
                if (Old.Min.X <= Target.Min.X && Old.Min.Y <= Target.Min.Y &&
                    Old.Max.X >= Target.Max.X && Old.Max.Y >= Target.Max.Y && Old.Area() <= R.Area()*2)
                    R = Old;
                else if (Old.Area() && Old.Intersect(R))
                {
                    // Keep recently visible directions on a short pan. Otherwise delayed
                    // feedback oscillates between opposite edges of the same footprint.
                    const FIntRect Both(Old.Min.ComponentMin(R.Min), Old.Max.ComponentMax(R.Max));
                    if (Both.Area() <= R.Area()*2) R = Both;
                }
            }
            Plan.Pages += R.Area() / 64;
        }
        // Estimated saved bounds and leaf tests over visible samples per page.
        // A retained origin avoids the cost of building a moving light's pages.
        Plan.Score = float(Work) * Samples / (FMath::DivideAndRoundUp(Samples, 17) * (4 + Plan.Pages));
        if (Prior != INDEX_NONE) Plan.Score *= 1.2f;
        Plans.Add(Plan);
    }
    Plans.StableSort([](const FPlan& A, const FPlan& B){ return A.Score > B.Score; });
    TArray<int32, TInlineAllocator<64>> Chosen;
    UsedPages = 0;
    for (int32 I = 0; I < Plans.Num() && Chosen.Num() < MaxLights; ++I)
    {
        if (UsedPages + Plans[I].Pages > PageLimit) continue;
        UsedPages += Plans[I].Pages;
        Chosen.Add(I);
    }
    Chosen.Sort([&](int32 A, int32 B){ return Plans[A].Source < Plans[B].Source; });
    if (UsedPages > PageCapacity || UsedPages * 4 < PageCapacity)
        PageCapacity = UsedPages ? int32(FMath::RoundUpToPowerOfTwo(uint32(FMath::Max(4,UsedPages)))) : 0;
    DeepOrigins.Reset();
    Rects.Reset();
    int32 Offset = 0;
    for (int32 I : Chosen)
    {
        DeepOrigins.Emplace(FVector3f(Candidates[Plans[I].Source]));
        for (const FIntRect& R : Plans[I].Faces)
        {
            Rects.Emplace(R.Min.X, R.Min.Y, R.Width() + 256 * R.Height(), Offset);
            Offset += R.Area() * 2;
        }
    }
}
