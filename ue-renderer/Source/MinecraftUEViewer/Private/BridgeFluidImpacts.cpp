#include "BridgeFluidImpacts.h"
#include "BridgeImpactSequence.h"

#include "BridgeFluidImpactModel.h"
#include "BridgeFluidTopology.h"
#include "BridgeVoxelData.h"
#include "Components/LocalFogVolumeComponent.h"
#include "DynamicMeshBuilder.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "Materials/MaterialInterface.h"
#include "PrimitiveSceneProxy.h"
#include "RenderingThread.h"
#include "SceneManagement.h"
#include "SceneView.h"

#if !UE_BUILD_SHIPPING
#include "Algo/AllOf.h"
#include "HAL/FileManager.h"
#include "Misc/CommandLine.h"
#include "Misc/FileHelper.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "UnrealClient.h"
#endif

namespace
{
using namespace McImpact;
TAutoConsoleVariable<int32> CVarImpacts(TEXT("mc.Fluid.Impacts"), 0,
    TEXT("Replace legacy surface Niagara with batched water impacts. Requires P3 surface particles and layered topology."));
TAutoConsoleVariable<int32> CVarSheets(TEXT("mc.Fluid.Impacts.Crowns"), 1, TEXT("Curved impact sheets and rolled rims."));
TAutoConsoleVariable<int32> CVarDrops(TEXT("mc.Fluid.Impacts.Drops"), 1, TEXT("Ballistic drops and pixel spray."));
TAutoConsoleVariable<int32> CVarMist(TEXT("mc.Fluid.Impacts.Mist"), 1, TEXT("0 off, 1 lit wisps, 2 also use bounded atmospheric volumes."));
TAutoConsoleVariable<int32> CVarBubbles(TEXT("mc.Fluid.Impacts.Bubbles"), 1, TEXT("Entrained bubbles, independent of MC columns."));
TAutoConsoleVariable<int32> CVarReturns(TEXT("mc.Fluid.Impacts.Returns"), 1, TEXT("One-generation water re-entry ripples."));
TAutoConsoleVariable<int32> CVarTrace(TEXT("mc.Fluid.Impacts.Trace"), 0, TEXT("Per-frame diagnostics for correctness runs only."));

Vec MC(const FVector& V) { return {V.X, V.Y, V.Z}; }
FVector Position(Vec P) { return FVector(P.Z, -P.X, P.Y) * BridgeWire::BlockSize; }

// The coarse and refined meshes share their first 12 vertices. Refine only
// drops that subtend a visible angle. No per-frame subdivision or edge map.
struct FDropSphere
{
    static constexpr float A = .5257311f, B = .8506508f;
    FVector3f Points[42] = {
        {-A,B,0},{A,B,0},{-A,-B,0},{A,-B,0},{0,-A,B},{0,A,B},
        {0,-A,-B},{0,A,-B},{B,0,-A},{B,0,A},{-B,0,-A},{-B,0,A}};
    static constexpr uint8 Coarse[] = {
        0,11,5, 0,5,1, 0,1,7, 0,7,10, 0,10,11, 1,5,9, 5,11,4, 11,10,2, 10,7,6, 7,1,8,
        3,9,4, 3,4,2, 3,2,6, 3,6,8, 3,8,9, 4,9,5, 2,4,11, 6,2,10, 8,6,7, 9,8,1};
    uint8 Fine[240]{};

    FDropSphere()
    {
        uint8 Edges[12][12]{};
        int32 Cursor = 0;
        uint8 Count = 12;
        const auto Midpoint = [&](uint8 I, uint8 J)
        {
            if (!Edges[I][J])
            {
                Points[Count] = (Points[I] + Points[J]).GetSafeNormal();
                Edges[I][J] = Edges[J][I] = Count++;
            }
            return Edges[I][J];
        };
        for (int32 I = 0; I < UE_ARRAY_COUNT(Coarse); I += 3)
        {
            const uint8 X = Coarse[I], Y = Coarse[I+1], Z = Coarse[I+2];
            const uint8 XY = Midpoint(X,Y), YZ = Midpoint(Y,Z), ZX = Midpoint(Z,X);
            for (uint8 K : {X,XY,ZX, XY,Y,YZ, ZX,YZ,Z, XY,YZ,ZX}) Fine[Cursor++] = K;
        }
        check(Count == UE_ARRAY_COUNT(Points) && Cursor == UE_ARRAY_COUNT(Fine));
    }
};

struct FImpactPacket
{
    TArray<FDynamicMeshVertex> Vertices;
    TArray<uint32> Indices;
    FVector Anchor;

    void QuadVertices(const Quad& Q, Shape Type, double Phase)
    {
        const uint32 N = Vertices.Num();
        for (int32 K = 0; K < 4; ++K)
        {
            const FVector Prev = Position(Q.Previous[K] - Q.P[K]);
            const FVector2f UV(float(K == 1 || K == 2 ? Q.U1 : Q.U0), float(K > 1 ? Q.V1 : Q.V0));
            FDynamicMeshVertex& V = Vertices.Emplace_GetRef(FVector3f(Position(Q.P[K]) - Anchor), UV,
                FColor(255,255,255,uint8(Sat(Q.Opacity) * 255.)));
            V.TextureCoordinate[1] = FVector2f(float(Prev.X), float(Prev.Y));
            V.TextureCoordinate[2] = FVector2f(float(Prev.Z), 0.f);
            V.TextureCoordinate[3] = FVector2f(float(Phase), float(Type));
        }
        Indices.Append({N, N+1, N+2, N, N+2, N+3});
    }

    void Droplet(const Sprite& S, bool bRefine)
    {
        const uint32 N = Vertices.Num();
        const FVector3f Origin(Position(S.Origin) - Anchor);
        // +/- 7.94 cm rest radius at 1/16 cm precision. Corner is transported
        // in linear vertex color. UVs remain 32-bit even for the velocity pass.
        const float R = FMath::Clamp(float(S.Radius * 1600.), 1.f, 127.f);
        static const FDropSphere Sphere;
        const int32 PointCount = bRefine ? UE_ARRAY_COUNT(Sphere.Points) : 12;
        const auto Pack = [R](float X) { return uint8(128 + FMath::RoundToInt32(R * X)); };
        for (int32 I = 0; I < PointCount; ++I)
        {
            const FVector3f& D = Sphere.Points[I];
            const FColor C(Pack(D.X), Pack(D.Y), Pack(D.Z), uint8(Sat(S.Opacity) * 255.));
            FDynamicMeshVertex& V = Vertices.Emplace_GetRef(Origin, FVector2f::ZeroVector, C);
            V.TextureCoordinate[1] = FVector2f(float(S.Velocity.Z), float(-S.Velocity.X));
            V.TextureCoordinate[2] = FVector2f(float(S.Velocity.Y), float(S.Age));
            V.TextureCoordinate[3] = FVector2f(float(S.PreviousAge), float(Shape::Drop));
        }
        const uint8* Faces = bRefine ? Sphere.Fine : Sphere.Coarse;
        const int32 Size = bRefine ? UE_ARRAY_COUNT(Sphere.Fine) : UE_ARRAY_COUNT(Sphere.Coarse);
        for (int32 I = 0; I < Size; ++I) Indices.Add(N + Faces[I]);
    }

    static void Billboard(Vec P, Vec Eye, double Radius, Vec* Out)
    {
        const Vec Ray = (Eye - P).Unit();
        const Vec Right = std::abs(Ray.Y) < .9999 ? Vec{Ray.Z, 0., -Ray.X}.Unit() : Vec{1., 0., 0.};
        const Vec Up{Ray.Y * Right.Z, Ray.Z * Right.X - Ray.X * Right.Z, -Ray.Y * Right.X};
        Out[0] = P - (Right + Up) * Radius;
        Out[1] = P + (Right - Up) * Radius;
        Out[2] = P + (Right + Up) * Radius;
        Out[3] = P + (Up - Right) * Radius;
    }

    void Build(const Model& Sim, Vec Eye, Vec LastEye)
    {
        Anchor = Position(Eye);
        const int32 Num = int32(Sim.Sheets.size() + Sim.Sprites.size());
        const auto Near = [Eye](const Sprite& S)
        {
            return (S.P - Eye).Squared() < S.Radius * S.Radius * 40000.;
        };
        int32 Refined = 0;
        for (const auto& S : Sim.Sprites) Refined += int32(S.Type == Shape::Drop && Near(S));
        Vertices.Reserve(Num * 4 + Sim.Stats.Bodies * 8 + Refined * 30);
        Indices.Reserve(Num * 6 + Sim.Stats.Bodies * 54 + Refined * 180);
        struct FItem { double Depth; int32 Index; };
        TArray<FItem, TInlineAllocator<96>> Order;
        Order.Reserve(Num);
        for (int32 I = 0; I < int32(Sim.Sheets.size()); ++I)
        {
            const auto& P = Sim.Sheets[I].P;
            Order.Add({((P[0] + P[1] + P[2] + P[3]) * .25 - Eye).Squared(), -I - 1});
        }
        for (int32 I = 0; I < int32(Sim.Sprites.size()); ++I)
            Order.Add({(Sim.Sprites[I].P - Eye).Squared(), I});
#if !UE_BUILD_SHIPPING
        if (const int32 Mask = McImpactSequence::DrawMask(); Mask >= 0)
        {
            int32 Counts[4] = {};
            Order.RemoveAll([&](const FItem& Item)
            {
                const auto Type = Item.Index < 0 ? Shape::Sheet : Sim.Sprites[Item.Index].Type;
                const int32 Kind = Type == Shape::Sheet ? 0 : Type == Shape::Drop ? 1 : Type == Shape::Pixel ? 2 : 3;
                if (!(Mask & (1 << Kind))) return true;
                ++Counts[Kind];
                return false;
            });
            McImpactSequence::Packet(Counts[0], Counts[1], Counts[2], Counts[3]);
        }
#endif
        Order.Sort([](const FItem& A, const FItem& B) { return A.Depth > B.Depth; });
        for (const FItem& Item : Order)
        {
            if (Item.Index < 0)
            {
                const Quad& Q = Sim.Sheets[-Item.Index - 1];
                // The sign selects the aerated plunge fan. Magnitude is
                // normalized age for both continuous falls and single entries.
                QuadVertices(Q, Q.Type, Q.Plunge ? -Q.Age : Q.Age);
            }
            else
            {
                const Sprite& S = Sim.Sprites[Item.Index];
                if (S.Type == Shape::Drop) Droplet(S, Near(S));
                else
                {
                    Quad Q;
                    Billboard(S.P, Eye, S.Radius, Q.P);
                    Billboard(S.Previous, LastEye, S.Radius, Q.Previous);
                    Q.Opacity = S.Opacity;
                    QuadVertices(Q, S.Type, Noise(S.Seed));
                }
            }
        }
    }
};
}

// The render thread owns the current immutable packet. Commands capture the
// stream, never the component, registry, or pointers into the GT snapshot.
struct FMcImpactStream
{
    TUniquePtr<FImpactPacket> Packet;
};

namespace
{
class FImpactProxy final : public FPrimitiveSceneProxy
{
    TSharedPtr<FMcImpactStream, ESPMode::ThreadSafe> Stream;
    UMaterialInterface* Material;
    FMaterialRelevance Relevance;

public:
    explicit FImpactProxy(const UMcFluidImpactComponent& C)
        : FPrimitiveSceneProxy(&C), Stream(C.Stream), Material(C.GetMaterial(0)),
          Relevance(Material->GetRelevance_Concurrent(GetScene().GetShaderPlatform())) {}

    SIZE_T GetTypeHash() const override
    {
        static int32 Type;
        return reinterpret_cast<SIZE_T>(&Type);
    }
    uint32 GetMemoryFootprint() const override { return sizeof(*this) + GetAllocatedSize(); }
    FPrimitiveViewRelevance GetViewRelevance(const FSceneView* View) const override
    {
        FPrimitiveViewRelevance R;
        R.bDynamicRelevance = true;
        R.bDrawRelevance = IsShown(View);
        R.bRenderInMainPass = ShouldRenderInMainPass();
        Relevance.SetPrimitiveViewRelevance(R);
        return R;
    }

    void GetDynamicMeshElements(const TArray<const FSceneView*>& Views, const FSceneViewFamily& Family,
        uint32 VisibilityMap, FMeshElementCollector& Collector) const override
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_GatherFluidImpacts);
        const FImpactPacket* Data = Stream->Packet.Get();
        if (!Data || Data->Indices.IsEmpty()) return;
        FDynamicMeshBuilderSettings Settings;
        Settings.CastShadow = false;
        Settings.bReceivesDecals = false;
        Settings.bUseSelectionOutline = false;
        Settings.bDisableBackfaceCulling = true;
        for (int32 I = 0; I < Views.Num(); ++I)
        {
            if (!(VisibilityMap & (1u << I))) continue;
            FDynamicMeshBuilder Builder(Family.GetFeatureLevel(), 4);
            Builder.AddVertices(Data->Vertices);
            Builder.AddTriangles(Data->Indices);
            // Both transforms use today's origin. The previous WPO is an
            // explicit world-space delta, so camera movement is applied once.
            const FMatrix Transform = FTranslationMatrix(Data->Anchor);
            Builder.GetMesh(Transform, Transform, Material->GetRenderProxy(), SDPG_World, Settings, nullptr, I, Collector);
        }
    }
};
}

UMcFluidImpactComponent::UMcFluidImpactComponent()
{
    SetMobility(EComponentMobility::Movable);
    SetCollisionEnabled(ECollisionEnabled::NoCollision);
    SetGenerateOverlapEvents(false);
    SetCanEverAffectNavigation(false);
    SetCastShadow(false);
    SetReceivesDecals(false);
    bVisibleInRayTracing = false;
    bAffectDistanceFieldLighting = false;
    bAffectDynamicIndirectLighting = false;
    bUseAsOccluder = false;
}

FPrimitiveSceneProxy* UMcFluidImpactComponent::CreateSceneProxy()
{
    return Stream && GetMaterial(0) ? new FImpactProxy(*this) : nullptr;
}

FBoxSphereBounds UMcFluidImpactComponent::CalcBounds(const FTransform& LocalToWorld) const
{
    // 48 m source domain + 16 m recenter hysteresis + ballistic margin.
    return FBoxSphereBounds(LocalToWorld.GetLocation(), FVector(8000.), 13857.);
}

namespace
{
#if !UE_BUILD_SHIPPING
// Read-only scene evidence, apart from the explicit "mute" ablation which
// suppresses all local consumers without touching P3 or persistent options.
struct FImpactAudit
{
    FString Directory, Label, Capture;
    bool bMuted = false, bShot = false;
    int32 Entries = 0, Wakes = 0, Wrong = 0;
    double Speed = 0., FirstEntry = -1.;

    int32 TopGroup = 0, LowerGroup = 0, PlayerEntries = 0;
    int32 RestoreFalls = -1;
    float Rain = 0.f;
    double HullX = 0., HullZ = 0.;

    FImpactAudit()
    {
        if (FParse::Param(FCommandLine::Get(), TEXT("BridgeImpactsAudit")))
            FParse::Value(FCommandLine::Get(), TEXT("BridgeRippleProbe="), Directory);
    }

    void Begin(const BridgeFluid::FFrame& View, TConstArrayView<BridgeFluid::FContact> Contacts)
    {
        const FString Request = Directory / TEXT("impact-request.txt");
        if (FPaths::FileExists(Request))
        {
            FString Raw;
            TArray<FString> Parts;
            if (FFileHelper::LoadFileToString(Raw, *Request) && Raw.ParseIntoArrayWS(Parts) == 2 &&
                Parts[0].Len() <= 48 && Algo::AllOf(Parts[0], [](TCHAR C){ return FChar::IsAlnum(C); }) &&
                (Parts[1] == TEXT("mute") || Parts[1] == TEXT("full") || Parts[1] == TEXT("crest") ||
                 Parts[1] == TEXT("bubble") || Parts[1] == TEXT("spray") || Parts[1] == TEXT("wake") ||
                 Parts[1] == TEXT("player") || Parts[1] == TEXT("stress") || Parts[1] == TEXT("storm")) &&
                IFileManager::Get().Delete(*Request))
            {
                Label = Parts[0];
                Capture = Parts[1];
                // Only an explicit non-shipping audit may arm the waterfall producer.
                // The next non-storm window restores the value it found.
                if (auto* Falls = IConsoleManager::Get().FindConsoleVariable(TEXT("mc.Fluid.Falls")))
                {
                    if (Capture == TEXT("storm") && RestoreFalls < 0)
                    {
                        RestoreFalls = Falls->GetInt();
                        if (!RestoreFalls) Falls->Set(1, ECVF_SetByConsole);
                    }
                    else if (Capture != TEXT("storm") && RestoreFalls >= 0)
                    {
                        if (!RestoreFalls) Falls->Set(0, ECVF_SetByConsole);
                        RestoreFalls = -1;
                    }
                }
                bMuted = Capture == TEXT("mute");
                bShot = false;
                FirstEntry = -1.;
            }
        }
        if (Capture == TEXT("stress") || Capture == TEXT("storm"))
        {
            TopGroup = View.Topology->Get({3, 0}, 0).Group;
            LowerGroup = View.Topology->Get({3, 0}, 1).Group;
            Rain = View.Rain;
        }
        Entries = Wakes = Wrong = PlayerEntries = 0;
        Speed = HullX = HullZ = 0.;
        for (const auto& C : Contacts)
        {
            if (C.Kind == BridgeFluid::EContact::Wake && C.bHull)
            {
                HullX = C.Velocity.X;
                HullZ = C.Velocity.Z;
            }
            if (FMath::Abs(C.Position.X - 3.5) > 2.6 || FMath::Abs(C.Position.Z - .5) > .8 ||
                FMath::Abs(C.Position.Y - 151.875) > .25) continue;
            if (C.Kind == BridgeFluid::EContact::Entry || C.Kind == BridgeFluid::EContact::Drop)
            {
                ++Entries;
                PlayerEntries += C.bPlayer;
                Speed = FMath::Max(Speed, -C.Velocity.Y);
            }
            if (C.Kind == BridgeFluid::EContact::Wake) ++Wakes;
            Wrong += C.Group != WaterResponse::Group || C.Layer != 0;
        }
    }

    void Write(const Frame& F, const Model* Sim = nullptr, int32 Components = 0, int32 Verts = 0, int32 Queries = 0)
    {
        if (Label.IsEmpty()) return;
        const Counts D = Sim ? Sim->Stats : Counts{};
        double MaxCrown = 0., Deepest = 0.;
        if (Sim)
        {
            for (const Quad& Q : Sim->Sheets)
                for (const Vec& P : Q.P) MaxCrown = FMath::Max(MaxCrown, P.Y - 151.875);
            for (const Sprite& P : Sim->Sprites)
                if (P.Type == Shape::Bubble) Deepest = FMath::Max(Deepest, 151.875 - P.P.Y);
            for (const Return& R : Sim->Waves)
                Wrong += R.Group != WaterResponse::Group || R.Layer != 0 || FMath::Abs(R.P.Y - 151.875) > .02;
        }
        const bool bStress = Capture == TEXT("stress") || Capture == TEXT("storm");
        FString Detail;
        if (bStress)
        {
            int32 TopReturns = 0, LowerReturns = 0, Crossed = 0;
            if (Sim)
            {
                for (const Return& R : Sim->Waves)
                {
                    // Both beds extend past all accepted trajectories at the test centre.
                    if (R.Layer == 0) ++TopReturns;
                    else ++LowerReturns;
                    Crossed += R.Group != WaterResponse::Group || R.Layer != R.SourceLayer ||
                        FMath::Abs(R.P.Y - R.SourceP.Y) > .02;
                }
            }
            Detail = FString::Printf(TEXT(" top=%d lower=%d rain=%.4f direct=%d players=%d playerlost=%d ")
                TEXT("bodies=%d bodylost=%d hulls=%d hull=%d items=%d rains=%d rainmade=%d rainlost=%d ")
                TEXT("falls=%d fallmade=%d limited=%d evicted=%d clipped=%d topreturns=%d lowreturns=%d crossed=%d hx=%.3f hz=%.3f ")
                TEXT("playermesh=%d hullmesh=%d itemmesh=%d fallmesh=%d rainmesh=%d"),
                TopGroup, LowerGroup, Rain, PlayerEntries, D.Offered[int(Source::Player)], D.Removed[int(Source::Player)],
                D.Offered[int(Source::Body)], D.Removed[int(Source::Body)], D.Offered[int(Source::Hull)],
                D.Started[int(Source::Hull)], D.Offered[int(Source::Item)], D.Offered[int(Source::Rain)],
                D.Started[int(Source::Rain)], D.Removed[int(Source::Rain)], D.Offered[int(Source::Fall)],
                D.Started[int(Source::Fall)], D.Limited, D.Evicted, D.Clipped, TopReturns, LowerReturns, Crossed, HullX, HullZ,
                D.Drawn[int(Source::Player)], D.Drawn[int(Source::Hull)], D.Drawn[int(Source::Item)],
                D.Drawn[int(Source::Fall)], D.Drawn[int(Source::Rain)]);
        }
        if ((bStress ? PlayerEntries : Entries) && FirstEntry < 0.) FirstEntry = F.Time;
        if (!bShot && !FScreenshotRequest::IsScreenshotRequested() &&
            ((Capture == TEXT("crest") && D.Sheets && D.Bodies && F.Time - FirstEntry >= .18) ||
             (bMuted && FirstEntry >= 0. && F.Time - FirstEntry >= .18) ||
             (Capture == TEXT("player") && F.Wet && D.Bubbles && FirstEntry >= 0.) ||
             (Capture == TEXT("storm") && FirstEntry >= 0. && F.Time - FirstEntry >= .15 && F.Wet &&
              D.Drawn[int(Source::Player)]) ||
             (Capture == TEXT("bubble") && D.Bubbles && F.Wet && Deepest > .15) ||
             (Capture == TEXT("spray") && D.Pixels) ||
             (Capture == TEXT("wake") && Wakes && (D.Sheets || D.Pixels))))
        {
            FScreenshotRequest::RequestScreenshot(Directory / (Label + TEXT(".png")), false, false);
            bShot = true;
        }
        UE_LOG(LogTemp, Display,
            TEXT("ImpactAudit stage=%s t=%.4f muted=%d wet=%d entries=%d speed=%.3f wakes=%d wrong=%d ")
            TEXT("accepted=%d player=%d body=%d wake=%d item=%d sheets=%d crown=%.4f drops=%d pixels=%d ")
            TEXT("bubbles=%d deepest=%.4f hits=%d merged=%d returns=%d active=%d components=%d vertices=%d queries=%d shot=%d%s"),
            *Label, F.Time, int32(bMuted), int32(F.Wet), Entries, Speed, Wakes, Wrong,
            D.Accepted, D.Started[int(Source::Player)], D.Started[int(Source::Body)], D.Started[int(Source::Wake)],
            D.Started[int(Source::Item)], D.Sheets, MaxCrown, D.Bodies, D.Pixels, D.Bubbles, Deepest,
            D.Returned, D.Merged, D.Waves, int32(Sim && Sim->Active()), Components, Verts, Queries, int32(bShot), *Detail);
    }
};
#endif

// Frame-local memoization is also a bound on voxel decompression work. A valid
// MC air-light sample above a covered pool proves at most one extra cell per
// probe. A missing section never extends the initial clearance.
struct FImpactGrid
{
    const BridgeFluid::FFrame& FrameData;
    TMap<FIntVector, Surface> Cache;
    int32 Queries = 0, Probes = 0, Limited = 0;
    explicit FImpactGrid(const BridgeFluid::FFrame& InFrame) : FrameData(InFrame) {}

    Surface operator()(int X, int Z, int Group, int Y)
    {
        ++Queries;
        if (Group != WaterResponse::Group) return {};
        const FIntVector Key(X,Y,Z);
        if (const Surface* S = Cache.Find(Key)) return *S;
        if (Cache.Num() >= 512) { ++Limited; return {}; }
        Surface Result;
        for (int32 Slot = 0; Slot < 2; ++Slot)
        {
            const auto S = FrameData.Topology->Get({X, Z}, Slot);
            const double H = double(FrameData.MinY) + S.Height64() / 64.;
            if (S.Group != Group || Level(H) != Y) continue;
            const double Depth = ((S.Cell >> 17) & 31u) + H - Y - 1.;
            if (Depth < .015) break;
            const bool bSky = (S.Cell & (1u << 28)) != 0;
            const bool bGuarded = (S.Cell & (1u << 30)) != 0;
            double Ceiling = bSky ? Y + 8. : bGuarded ? Y + 1. : Y + 3.;
            if (!bSky && bGuarded && FrameData.Voxels)
            {
                for (int32 Above = 1; Above <= 2 && Probes < 48; ++Above)
                {
                    ++Probes;
                    if (!FrameData.Voxels->SampleLight(FVector(X + .5, Y + Above + .5, Z + .5), false).IsSet()) break;
                    Ceiling += 1.;
                }
            }
            Result = {H, Depth, Ceiling, Group, S.Open, Slot, S.History};
            break;
        }
        Cache.Add(Key, Result);
        return Result;
    }
};

bool ConvertWaterContact(FImpactGrid& Grid, const BridgeFluid::FContact& C, Event& E)
{
    using Kind = BridgeFluid::EContact;
    const auto& F = Grid.FrameData;
    if (C.Kind == Kind::Exit || C.Kind == Kind::Bubble || C.Kind == Kind::Secondary ||
        !WaterResponse::Accepts(C.Group, C.Layer, C.Revision, C.SourceGroup, C.SourceLayer,
            C.SourceRevision, F.Revision, C.Kind == Kind::Waterfall || C.Kind == Kind::Fountain) ||
        C.Position.ContainsNaN() || (C.SourceGroup && C.SourcePosition.ContainsNaN()) ||
        C.Velocity.ContainsNaN() || C.Position.GetAbsMax() > BridgeWire::MaxBlockCoordinate ||
        !FMath::IsFinite(C.Depth) || !FMath::IsFinite(C.Radius) || !FMath::IsFinite(C.Strength) ||
        C.Strength <= 0.f || C.Radius <= 0.f || FVector::DistSquared(C.Position, F.Eye) > 48. * 48.)
        return false;
    if (C.SourceGroup)
    {
        if (C.SourcePosition.GetAbsMax() > BridgeWire::MaxBlockCoordinate) return false;
        const auto Src = F.Topology->Get({Cell(C.SourcePosition.X), Cell(C.SourcePosition.Z)}, C.SourceLayer);
        if (Src.Group != C.SourceGroup || std::abs(F.MinY + Src.Height64() / 64. - C.SourcePosition.Y) > .016)
            return false;
    }
    E.Key = C.Id;
    E.P = MC(C.Position);
    const Surface S = Grid(Cell(E.P.X), Cell(E.P.Z), C.Group, Level(E.P.Y));
    if (!S.Group || S.Layer != C.Layer || std::abs(S.Y - E.P.Y) > .016) return false;
    E.P.Y = S.Y;
    E.History = S.History;
    E.V = MC(C.Velocity.GetClampedToMaxSize(36.));
    E.Group = C.Group;
    E.Layer = C.Layer;
    E.Revision = C.Revision;
    E.Radius = std::clamp(double(C.Radius), .03, 2.);
    E.Depth = C.Depth > 0.f ? std::min(double(C.Depth), S.Depth) : S.Depth;
    E.Power = std::min(double(C.Strength), 8.);
    E.Continuous = C.bContinuous;
    E.EntryAge = C.EntryAge;
    E.Direct = C.bPlayer;
    if (C.Kind == Kind::Waterfall || C.Kind == Kind::Fountain)
    {
        E.Kind = Source::Fall;
        if (C.HalfSpan.ContainsNaN() || C.HalfSpan.SizeSquared() > .25f) return false;
        E.HalfSpan = {C.HalfSpan.X, 0., C.HalfSpan.Y};
    }
    else if (C.Kind == Kind::Rain) E.Kind = Source::Rain;
    else if (C.Kind == Kind::Wake) E.Kind = C.bHull ? Source::Hull : Source::Wake;
    else if (C.bPlayer) E.Kind = Source::Player;
    else if (C.Kind == Kind::Drop || C.Radius < .20f) E.Kind = Source::Item;
    else E.Kind = Source::Body;
    if (F.Velocity && (E.Kind == Source::Fall || E.Kind == Source::Player || E.Kind == Source::Body))
    {
        FVector2D Local;
        if (F.Velocity(C.Position, C.Group, Local) && !Local.ContainsNaN())
        {
            E.Drift = {Local.X, 0., Local.Y};
            E.Drift = E.Drift * (1. / std::max(1., E.Drift.Length() / 2.5));
        }
    }
    return true;
}
}

struct FBridgeFluidImpacts::FState
{
    Model Simulation;
    std::vector<Event> Input;
    TStrongObjectPtr<UMcFluidImpactComponent> Batch;
    TMap<FIntVector, TStrongObjectPtr<ULocalFogVolumeComponent>> Fog;
    uint32 Scene = 0;
    uint64 ReturnId = 0;
    Vec LastEye;
    double LastTime = -1.;
    bool bSubmitted = false;

    ~FState()
    {
        if (Batch.IsValid()) Batch->DestroyComponent();
        for (auto& Pair : Fog) if (Pair.Value.IsValid()) Pair.Value->DestroyComponent();
    }

    void UpdateFog(UWorld& World, FImpactGrid& Grid, const Frame& F)
    {
        TArray<FIntVector, TInlineAllocator<4>> Active;
        if (!F.Wet && F.Tier >= 2 && CVarMist.GetValueOnGameThread() >= 2)
        {
            for (const Event& E : Input)
            {
                if (Active.Num() >= (F.Tier >= 3 ? 4 : 2)) break;
                if (E.Kind != Source::Fall || !E.Continuous || E.Power < .95 ||
                    E.V.Y > -12. || (E.P - F.Eye).Squared() > 32. * 32.) continue;
                const FIntVector Key(Cell(E.P.X), Level(E.P.Y), Cell(E.P.Z));
                if (Active.ContainsByPredicate([&](FIntVector Other)
                    { return Key.Y == Other.Y && FMath::Abs(Key.X - Other.X) < 2 && FMath::Abs(Key.Z - Other.Z) < 2; }))
                    continue;
                Surface S;
                constexpr double Radius = .80;
                const Vec Center = E.P + Vec{0., Radius + .15, 0.};
                if (!Clear(Grid, E, Center, Center, Radius, S)) continue;
                Active.Add(Key);
                auto& Entry = Fog.FindOrAdd(Key);
                if (!Entry.IsValid())
                {
                    Entry.Reset(NewObject<ULocalFogVolumeComponent>(&World));
                    Entry->SetMobility(EComponentMobility::Movable);
                    Entry->SetWorldLocation(Position(Center));
                    Entry->SetWorldScale3D(FVector(100. * Radius / ULocalFogVolumeComponent::GetBaseVolumeSize()));
                    Entry->RadialFogExtinction = .47f;
                    Entry->HeightFogExtinction = .38f;
                    Entry->HeightFogFalloff = 155.f;
                    Entry->FogPhaseG = .39f;
                    Entry->FogAlbedo = FLinearColor(.59f, .70f, .76f);
                    Entry->FogEmissive = FLinearColor::Black;
                    Entry->RegisterComponentWithWorld(&World);
                }
                else Entry->SetWorldLocation(Position(Center));
            }
        }
        for (auto It = Fog.CreateIterator(); It; ++It)
        {
            if (Active.Contains(It.Key())) continue;
            if (It.Value().IsValid()) It.Value()->DestroyComponent();
            It.RemoveCurrent();
        }
    }

    void Draw(UWorld& World, UMaterialInterface& ImpactMaterial, const Frame& F, int32& Verts, int32& Indices)
    {
        const bool bVisible = !Simulation.Sheets.empty() || !Simulation.Sprites.empty();
        if (!bVisible && !bSubmitted) return;
        if (!Batch.IsValid())
        {
            Batch.Reset(NewObject<UMcFluidImpactComponent>(&World));
            Batch->Stream = MakeShared<FMcImpactStream, ESPMode::ThreadSafe>();
            Batch->SetMaterial(0, &ImpactMaterial);
            Batch->SetWorldLocation(Position(F.Eye));
            Batch->RegisterComponentWithWorld(&World);
        }
        TUniquePtr<FImpactPacket> Packet;
        if (bVisible)
        {
            if (FVector::DistSquared(Batch->GetComponentLocation(), Position(F.Eye)) > 1600. * 1600.)
                Batch->SetWorldLocation(Position(F.Eye));
            Packet = MakeUnique<FImpactPacket>();
            Packet->Build(Simulation, F.Eye, LastTime >= 0. ? LastEye : F.Eye);
            Verts = Packet->Vertices.Num();
            Indices = Packet->Indices.Num();
        }
        ENQUEUE_RENDER_COMMAND(McSubmitFluidImpacts)(
            [Dest = Batch->Stream, NewData = MoveTemp(Packet)](FRHICommandListImmediate&) mutable
            {
                Dest->Packet = MoveTemp(NewData);
            });
        bSubmitted = bVisible;
    }
};

FBridgeFluidImpacts::FBridgeFluidImpacts() = default;

FBridgeFluidImpacts::~FBridgeFluidImpacts() = default;

bool FBridgeFluidImpacts::ReplacesParticle(const FVector& WorldPosition, bool bBubble) const
{
    if (!State || !State->Batch.IsValid()) return false;
    const FVector P = WorldPosition / BridgeWire::BlockSize;
    return State->Simulation.Replaces({-P.Y, P.Z, P.X}, bBubble);
}

bool FBridgeFluidImpacts::CanTimeWaterBurst()
{
    return CVarImpacts.GetValueOnGameThread() && CVarSheets.GetValueOnGameThread() &&
        CVarDrops.GetValueOnGameThread() && CVarBubbles.GetValueOnGameThread();
}

bool FBridgeFluidImpacts::Enabled()
{
    if (CVarImpacts.GetValueOnGameThread() == 0) return false;
    if (!bTriedMaterial)
    {
        bTriedMaterial = true;
        Material.Reset(LoadObject<UMaterialInterface>(nullptr, TEXT("/Game/Bridge/M_McFluidImpact.M_McFluidImpact"),
            nullptr, LOAD_NoWarn));
        UE_CLOG(!Material.IsValid(), LogTemp, Warning,
            TEXT("mc.Fluid.Impacts unavailable: M_McFluidImpact missing; using legacy surface particles."));
    }
    return Material.IsValid();
}

void FBridgeFluidImpacts::Reset()
{
    State.Reset();
    if (CVarImpacts.GetValueOnGameThread() == 0)
    {
        bTriedMaterial = false;
        Material.Reset();
    }
}

void FBridgeFluidImpacts::Tick(UWorld& World, const BridgeFluid::FFrame& In,
    TConstArrayView<BridgeFluid::FContact> Contacts,
    TFunctionRef<void(const BridgeFluid::FContact&)> Secondary)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_FluidImpacts);
    if (!Enabled() || !In.Topology || !In.Topology->bLinked || In.Tier < 0 || !FMath::IsFinite(In.Time) ||
        !FMath::IsFinite(In.Dt) || In.Eye.ContainsNaN())
    {
        Reset();
        return;
    }
    if (In.bReset || (State && (In.Scene != State->Scene || In.Time < State->LastTime))) Reset();
#if !UE_BUILD_SHIPPING
    static FImpactAudit Audit;
    const bool bAudit = !Audit.Directory.IsEmpty();
    if (bAudit) Audit.Begin(In, Contacts);
    if (!bAudit && !State && Contacts.IsEmpty()) return;
#else
    if (!State && Contacts.IsEmpty()) return;
#endif
    Frame F;
    F.Eye = MC(In.Eye);
    F.Time = In.Time;
    F.Dt = FMath::Max(In.Dt, 0.f);
    F.Tier = FMath::Clamp(In.Tier, 0, 4);
    F.Wet = In.bWet;
    F.Sheets = CVarSheets.GetValueOnGameThread() != 0;
    F.Drops = CVarDrops.GetValueOnGameThread() != 0;
    F.Bubbles = CVarBubbles.GetValueOnGameThread() != 0;
    F.Mist = CVarMist.GetValueOnGameThread() > 0;
    F.Feedback = F.Drops && CVarReturns.GetValueOnGameThread() != 0;
    if (!In.Wind.ContainsNaN())
    {
        F.Wind = {In.Wind.X, 0., In.Wind.Y};
        F.Wind = F.Wind * (1. / std::max(1., F.Wind.Length() / 6.));
    }
#if !UE_BUILD_SHIPPING
    if (bAudit && Audit.bMuted) F.Sheets = F.Drops = F.Bubbles = F.Mist = F.Feedback = false;
#endif
    if (!F.AnyVisual() || (!State && Contacts.IsEmpty()))
    {
        Reset();
#if !UE_BUILD_SHIPPING
        if (bAudit) Audit.Write(F);
#endif
        return;
    }
    if (!State)
    {
        State = MakeUnique<FState>();
        State->Scene = In.Scene;
    }
    FState& S = *State;
    F.Revision = In.Revision;
    FImpactGrid Grid(In);
    S.Input.clear();
    // Validate direct interactions first even when a large producer floods the
    // shared contact stream. Secondary events can never recurse.
    for (int Pass = 0; Pass < 2; ++Pass)
    {
        for (const auto& Contact : Contacts)
        {
            if (Contact.bPlayer != (Pass == 0) || S.Input.size() >= 256) continue;
            Event E;
            if (ConvertWaterContact(Grid, Contact, E)) S.Input.push_back(E);
        }
    }
    S.Simulation.Tick(Grid, F, S.Input);
    for (const auto& W : S.Simulation.Waves)
    {
        BridgeFluid::FContact C;
        C.Kind = BridgeFluid::EContact::Secondary;
        C.Id = ++S.ReturnId;
        C.Position = FVector(W.P.X, W.P.Y, W.P.Z);
        C.Group = uint16(W.Group);
        C.SourcePosition = FVector(W.SourceP.X, W.SourceP.Y, W.SourceP.Z);
        C.SourceGroup = C.Group;
        C.SourceLayer = uint8(W.SourceLayer);
        C.SourceRevision = In.Revision;
        C.Layer = uint8(W.Layer);
        C.Revision = In.Revision;
        C.Strength = float(W.Power);
        C.Velocity.Y = -W.Power;
        C.Radius = .19f;
        C.Depth = float(Grid(Cell(W.P.X), Cell(W.P.Z), W.Group, Level(W.P.Y)).Depth);
        Secondary(C);
    }
    S.UpdateFog(World, Grid, F);
    int32 Verts = 0, Indices = 0;
    S.Draw(World, *Material.Get(), F, Verts, Indices);
#if !UE_BUILD_SHIPPING
    if (bAudit) Audit.Write(F, &S.Simulation, int32(S.Batch.IsValid()) + S.Fog.Num(), Verts, Grid.Queries);
#endif
    S.LastEye = F.Eye;
    S.LastTime = F.Time;
    const auto& D = S.Simulation.Stats;
    UE_CLOG(CVarTrace.GetValueOnGameThread() != 0, LogTemp, Display,
        TEXT("FluidImpacts t=%.4f scene=%u tier=%d input=%d requested=%d accepted=%d duplicate=%d rejected=%d ")
        TEXT("limited=%d evicted=%d sheets=%d drops=%d spray=%d bubbles=%d mist=%d fog=%d queries=%d voxels=%d ")
        TEXT("clipped=%d hits=%d merged=%d secondary=%d components=%d vertices=%d indices=%d packetBytes=%llu"),
        F.Time, In.Scene, F.Tier, Contacts.Num(), D.Requested, D.Accepted, D.Duplicate,
        D.Rejected + Contacts.Num() - int32(S.Input.size()), D.Limited + Grid.Limited, D.Evicted,
        D.Sheets, D.Bodies, D.Pixels, D.Bubbles, D.Mist, S.Fog.Num(), Grid.Queries, Grid.Probes, D.Clipped,
        D.Returned, D.Merged, D.Waves, int32(S.Batch.IsValid()) + S.Fog.Num(), Verts, Indices,
        uint64(Verts * sizeof(FDynamicMeshVertex) + Indices * sizeof(uint32)));
    if (!S.Simulation.Active() && S.Fog.IsEmpty() && S.Input.empty()) Reset();
}

#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMcWaterImpactAdmissionTest,
    "MinecraftUEViewer.SceneLifecycle.Fluid.WaterImpactAdmission",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMcWaterImpactAdmissionTest::RunTest(const FString&)
{
    BridgeFluid::FTopology Topology;
    Topology.bLinked = true;
    auto& Chunk = Topology.Chunks.Add(FIntPoint(0, 0));
    Chunk.Top.SetNumZeroed(256);
    Chunk.Lower.SetNumZeroed(256);
    Chunk.Tokens = {107, 208};
    Topology.Committed.Add(FIntVector(0, 0, 0), 107);
    Topology.Committed.Add(FIntVector(0, 1, 0), 208);
    constexpr uint32 Water = (3u << 26) | (1u << 28) | (56u << 11) | (4u << 17);
    Chunk.Top[0] = {Water | 18u, 1, 15};
    Chunk.Lower[0] = {Water | 3u, 1, 15};
    BridgeFluid::FFrame FrameData;
    FrameData.Topology = &Topology;
    FrameData.Revision = 68;
    BridgeFluid::FContact C;
    C.Kind = BridgeFluid::EContact::Waterfall;
    C.Position = FVector(.5, 3.875, .5);
    C.SourcePosition = FVector(.5, 18.875, .5);
    C.SourceGroup = C.Group = 1;
    C.Layer = 1;
    C.SourceRevision = C.Revision = FrameData.Revision;
    C.Radius = .45f;
    C.Strength = 1.f;
    C.Velocity.Y = -16.;
    C.bContinuous = true;
    const auto Admitted = [&]()
    {
        FImpactGrid Grid(FrameData);
        McImpact::Event Result;
        return ConvertWaterContact(Grid, C, Result);
    };
    TestTrue(TEXT("verified upper source and lower receiver"), Admitted());
    Topology.Committed[FIntVector(0, 1, 0)] = 209;
    TestFalse(TEXT("delayed source chunk token"), Admitted());
    Chunk.Tokens[1] = 209;
    TestTrue(TEXT("source caught up"), Admitted());
    Topology.Committed[FIntVector(0, 0, 0)] = 108;
    TestFalse(TEXT("delayed receiver chunk token"), Admitted());
    Chunk.Tokens[0] = 108;
    Chunk.Lower[0].Group = 2;
    TestFalse(TEXT("receiver replaced at same height"), Admitted());
    Chunk.Lower[0].Group = 1;
    ++FrameData.Revision;
    TestFalse(TEXT("stale event after water restored"), Admitted());
    C.SourceRevision = C.Revision = FrameData.Revision;
    TestTrue(TEXT("fresh event after water restored"), Admitted());
    C.Kind = BridgeFluid::EContact::Secondary;
    TestFalse(TEXT("no recursive splashes"), Admitted());
    return true;
}
#endif
