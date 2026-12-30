#include "BridgeFluidHabitat.h"
#include "BridgeFluidMaterial.h"

#include "BridgeFluidHabitatModel.h"
#include "BridgeFluidTopology.h"
#include "BridgeQuality.h"
#include "BridgeViewer.h"
#include "Components/LocalFogVolumeComponent.h"
#include "Engine/Texture2D.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "ProceduralMeshComponent.h"
#include "Misc/CommandLine.h"
#include "Misc/FileHelper.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include <atomic>

namespace BridgeHabitat
{
    static TAutoConsoleVariable<int32> Enabled(TEXT("mc.Water.Habitat"),0,
        TEXT("Enable near vanilla water habitats. Requires negotiation before world entry. 0 = legacy."));
    static TAutoConsoleVariable<float> Optics(TEXT("mc.Water.Habitat.Optics"),1.f,
        TEXT("0..1 local bed and climate extinction and wind fetch."));
    static TAutoConsoleVariable<int32> Ice(TEXT("mc.Water.Habitat.Ice"),1,TEXT("Connected ice edges and shards."));
    static TAutoConsoleVariable<int32> Debris(TEXT("mc.Water.Habitat.Debris"),1,TEXT("Batch-render floating fragments."));
    static TAutoConsoleVariable<int32> Sediment(TEXT("mc.Water.Habitat.Sediment"),1,TEXT("Disturb confirmed shallow mud and sand."));
    static TAutoConsoleVariable<int32> Mist(TEXT("mc.Water.Habitat.Mist"),0,TEXT("One local low-sun wet-weather mist volume."));
    static TAutoConsoleVariable<int32> Audit(TEXT("mc.Water.Habitat.Audit"),0,TEXT("1: counters and evidence; 2: include fragment tracks."));
    static const FName InfoName(TEXT("HabitatInfo")), FieldName(TEXT("HabitatField")), ControlName(TEXT("HabitatControl"));

    static bool CaptureRequested()
    {
#if !UE_BUILD_SHIPPING
        static const bool bCapture=FParse::Param(FCommandLine::Get(),TEXT("BridgeHabitatAudit"));
        return bCapture;
#else
        return false;
#endif
    }

    // Build the lookup only when the local patch changes. A visible top face must be from
    // the same terrain revision as the grid. Never search the full world or query Java.
    static void Rebuild(FModel& Model, const TMap<FIntPoint,FTile>& Tiles, const BridgeFluid::FFrame& Frame, FIntPoint Origin)
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_HabitatRebuild);
        const auto& T = *Frame.Topology;
        TArray<FSite> Patch;
        Patch.SetNum(Cells);
        for (const auto& Pair : Tiles)
        {
            const FIntPoint Base = Pair.Key * 16 - Origin;
            if (Base.X <= -16 || Base.Y <= -16 || Base.X >= Width || Base.Y >= Width) continue;
            const auto* Snapshot = T.Chunks.Find(Pair.Key);
            if (!Snapshot) continue;
            for (int32 Section=0; Section<Snapshot->Tokens.Num(); ++Section)
            {
                const uint64 Token = Snapshot->Tokens[Section];
                if (!Token) continue;
                const FIntVector Key(Pair.Key.X,T.FirstSection+Section,Pair.Key.Y);
                const auto* Faces = T.Faces.Find(Key);
                if (!Faces || T.Committed.FindRef(Key) != Token) continue;
                for (const auto& Face : *Faces)
                {
                    int32 I = Face.Local & 255;
                    const int32 X = Base.X + (I & 15), Z = Base.Y + (I >> 4);
                    if (X<0 || Z<0 || X>=Width || Z>=Width) continue;
                    const int32 Y = Section*16 + (Face.Local >> 8);
                    const int32 H = Y*64 + (int32(Face.Corners[0])+Face.Corners[3]+1)/2;
                    for (int32 L=0; L<2; ++L)
                    {
                        const auto& Layer = L ? Snapshot->Lower : Snapshot->Top;
                        if (Layer.IsEmpty()) continue;
                        const auto& S = Layer[I];
                        if (!FWaterAdapter::Accept(S.Group) || (S.Height64()-1)/64 != Y || FMath::Abs(S.Height64()-H)>1) continue;
                        const Word Source = Pair.Value.Data[I + L*256];
                        if (!(Source & Free)) continue;
                        FSite& Out = Patch[X + Z*Width + L*Plane];
                        Out.Source = Source;
                        Out.Token = Token;
                        Out.History = S.History;
                        Out.Group = S.Group;
                        if (!Out.Current(T.Committed.FindRef(Key))) { Out = {}; continue; }
                        Out.H64 = S.Height64();
                        Out.Depth = float((S.Cell >> 17)&31) - 1 + float(Out.H64 - Y*64)/64.f;
                        Out.Preset = uint8((S.Cell >> 22)&15);
                        Out.Open = S.Open;
                        Out.bAllowGeometry = L==0 && !(S.Cell & (1u<<30));
                        for (int32 K=0; K<4; ++K) Out.Corners[K] = Face.Corners[K];
                        break;
                    }
                }
            }
        }
        Model.Rebuild(Frame.Scene,Origin.X,Origin.Y,[&](int X,int Z,int L)
        {
            return Patch[(X-Origin.X)+(Z-Origin.Y)*Width+Plane*L];
        });
    }

    static int32 UpdateMotion(FModel& M, const BridgeFluid::FFrame& Frame)
    {
        // Query live velocities only for active consumers. The callback has frame-local lifetime.
        int32 Missing = 0;
        auto ReadVelocity = [&](int I, double X, double Z, float& VX, float& VZ)
        {
            const FCell& C = M.Grid[I];
            FVector2D V;
            const double Y = Frame.MinY + C.Height(float(X-M.X(I)),float(Z-M.Z(I)));
            if (Frame.Velocity && Frame.Velocity(FVector(X,Y,Z),C.Group,V) && !V.ContainsNaN())
            {
                VX = FMath::Clamp(float(V.X),-4.f,4.f);
                VZ = FMath::Clamp(float(V.Y),-4.f,4.f);
            }
            else
            {
                // A missing transport sample must not revive the previous velocity. Independent
                // wind and bed diffusion can still act within the validated wet region.
                ++Missing;
                VX = VZ = 0;
            }
        };
        auto CenterVelocity = [&](int I)
        {
            ReadVelocity(I,M.X(I)+.5,M.Z(I)+.5,M.Grid[I].VX,M.Grid[I].VZ);
        };
        if (M.bHasSilt)
        {
            for (int N=0; N<M.WetCount; ++N)
            {
                int I = M.Wet[N];
                if (M.Grid[I].Silt <= 0) continue;
                CenterVelocity(I);
                for (int J : M.Grid[I].To)
                    if (J >= 0 && M.Grid[J].Silt == 0) CenterVelocity(J);
            }
        }
        if (M.SpawnClock + Frame.Dt >= .19999f)
        {
            for (int N=0; N<M.SourceCount; ++N)
            {
                const int I = M.Sources[N];
                if (M.Grid[I].Ice > 0) CenterVelocity(I);
            }
        }
        for (int N=0; N<M.FloatCount; ++N)
        {
            auto& F = M.Floats[N];
            for (const int J : M.Grid[F.At].To)
                if (J>=0) CenterVelocity(J);
            F.FlowAt=F.At;
            ReadVelocity(F.At,F.X,F.Z,F.FlowX,F.FlowZ);
        }
        return Missing;
    }

    struct FPatch
    {
        TStrongObjectPtr<UTexture2D> Atlas;
        FLinearColor Info = FLinearColor::Transparent, Control = FLinearColor::Transparent;
        bool bDirty = true;
        uint64 Uploaded = 0;
        TSharedRef<std::atomic_int,ESPMode::ThreadSafe> InFlight = MakeShared<std::atomic_int,ESPMode::ThreadSafe>(0);
        uint32 BackPressure = 0;
        void Publish(const FModel& M, int32 MinY, float OpticalWeight, const FWeather& Weather)
        {
            Control = FLinearColor(OpticalWeight,Weather.bIce ? 1.f : 0.f,Weather.Sun,Weather.Precipitation);
            if (OpticalWeight <= 0 && !Weather.bIce && !M.bHasSilt)
            {
                Clear();
                return;
            }
            if (!bDirty) return;
            TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_HabitatUpload);
            if (!Atlas)
            {
                Atlas.Reset(UTexture2D::CreateTransient(Width,Width*2,PF_A32B32G32R32F));
                if (!ensure(Atlas.IsValid())) return;
                Atlas->SRGB = false;
                Atlas->Filter = TF_Nearest;
                Atlas->AddressX = Atlas->AddressY = TA_Clamp;
                Atlas->NeverStream = true;
                Atlas->UpdateResource();
            }
            if (!Atlas->GetResource()) return;
            if (InFlight->load(std::memory_order_relaxed) >= 3)
            {
                // Never display an old atlas at a new origin or spend CPU time waiting on the GPU.
                Info.A = 0;
                ++BackPressure;
                return;
            }
            auto* Pixels = new TArray<FVector4f>;
            Pixels->SetNumZeroed(Cells);
            for (int N=0; N<M.WetCount; ++N)
            {
                const int I = M.Wet[N];
                const FCell& C = M.Grid[I];
                // 24-bit integers are exactly representable in R32F. No hardware interpolation
                // across stacked water or blocked edges. Decode taps manually in McFluidHabitat.
                const uint32 Bits = uint32(C.EdgeCode) | (C.IceEdges()<<8) |
                    ((C.Source & Snow) ? 4096u : 0u) | (uint32(FMath::Clamp(FMath::RoundToInt(C.Depth*16),0,511))<<13);
                const uint32 Values = uint32(FMath::RoundToInt(C.Ice*255)) |
                    (uint32(FMath::RoundToInt(C.Silt*255))<<8) | (uint32(FMath::RoundToInt(C.Fetch*255))<<16);
                (*Pixels)[I] = FVector4f(float(C.H64),float(Bits),C.Optic,float(Values));
            }
            auto* Rect = new FUpdateTextureRegion2D(0,0,0,0,Width,Width*2);
            InFlight->fetch_add(1,std::memory_order_relaxed);
            Atlas->UpdateTextureRegions(0,1,Rect,Width*sizeof(FVector4f),sizeof(FVector4f),
                reinterpret_cast<uint8*>(Pixels->GetData()),
                [Pixels,Pending=InFlight](uint8*,const FUpdateTextureRegion2D* Region)
                {
                    delete Pixels;
                    delete Region;
                    Pending->fetch_sub(1,std::memory_order_relaxed);
                });
            Uploaded += Cells*sizeof(FVector4f);
            Info = FLinearColor(float(M.X0),float(M.Z0),float(MinY),1.f);
            bDirty = false;
        }
        void Clear()
        {
            Info = FLinearColor::Transparent;
            Atlas.Reset();
            bDirty = true;
        }
    };

    struct FBatch
    {
        TStrongObjectPtr<UProceduralMeshComponent> Mesh;
        TStrongObjectPtr<UMaterialInstanceDynamic> Material;
        TArray<FVector> Verts, Normals;
        TArray<FVector2D> UV, DeltaXY, Detail;
        TArray<FColor> Colors;
        TArray<int32> Tris;
        TMap<Word,FVector> Centers;
        FVector Anchor = FVector::ZeroVector;
        bool bMissingAsset = false;
        uint64 Uploaded = 0;

        void Destroy()
        {
            if (Mesh.IsValid()) Mesh->DestroyComponent();
            Mesh.Reset();
            Material.Reset();
            Centers.Empty();
            Verts.Empty(); Normals.Empty(); UV.Empty(); DeltaXY.Empty(); Detail.Empty(); Colors.Empty(); Tris.Empty();
        }
        bool Ensure(UWorld& World, FVector Origin)
        {
            if (bMissingAsset) return false;
            if (Mesh.IsValid()) return true;
            auto* Base = LoadObject<UMaterialInterface>(nullptr,TEXT("/Game/Bridge/M_McFluidHabitat.M_McFluidHabitat"));
            if (!Base)
            {
                UE_LOG(LogTemp,Warning,TEXT("Habitat: fragment material unavailable; disabling debris for this scene."));
                bMissingAsset = true;
                return false;
            }
            Anchor = Origin;
            Mesh.Reset(NewObject<UProceduralMeshComponent>(&World));
            Material.Reset(UMaterialInstanceDynamic::Create(Base,Mesh.Get()));
            Mesh->SetWorldLocation(Anchor);
            Mesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
            Mesh->SetCanEverAffectNavigation(false);
            Mesh->SetVisibleInRayTracing(false);
            Mesh->SetCastShadow(false);
            Mesh->SetReceivesDecals(false);
            Mesh->SetMaterial(0,Material.Get());
            Mesh->RegisterComponentWithWorld(&World);
            return true;
        }
        void SyncWater(UMaterialInstanceDynamic& Water)
        {
            if (!Material) return;
            // Read the same geometry displacement once in the debris vertex shader. No GPU readback.
            for (FName Name : {FName(TEXT("WaterGrid")),FName(TEXT("WaterField")),FName(TEXT("WaterRipple")),
                FName(TEXT("WaterRippleTopology")),FName(TEXT("DisplacementFoamTex")),FName(TEXT("WaterHandoffSections"))})
                if (auto* Texture = Water.K2_GetTextureParameterValue(Name)) Material->SetTextureParameterValue(Name,Texture);
            for (FName Name : {FName(TEXT("WaterGridInfo")),FName(TEXT("WaterRippleInfo")),FName(TEXT("WaterHandoffInfo"))})
                Material->SetVectorParameterValue(Name,Water.K2_GetVectorParameterValue(Name));
            for (FName Name : {FName(TEXT("WindStrength")),FName(TEXT("WaterWpoEnabled")),
                FName(TEXT("WaterRippleLayers")),FName(TEXT("WaterSimReady"))})
                Material->SetScalarParameterValue(Name,Water.K2_GetScalarParameterValue(Name));
        }
        void Draw(UWorld& World, const FModel& M, const BridgeFluid::FFrame& Frame, float SnowWeight)
        {
            if (M.FloatCount == 0 || bMissingAsset)
            {
                if (Mesh) Destroy();
                return;
            }
            TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_HabitatFragments);
            Verts.Reset(); Normals.Reset(); UV.Reset(); DeltaXY.Reset(); Detail.Reset(); Tris.Reset(); Colors.Reset();
            static const FColor Palette[] = {
                FColor(113,192,235), FColor(90,124,24), FColor(249,132,161),
                FColor(77,43,18), FColor(55,68,16), FColor(222,238,254)};
            static const FVector2D Ring[] = {
                {-.82,-.28},{-.32,-.78},{.48,-.68},{.85,-.28},{.69,.47},{.12,.89},{-.55,.62},{-.55,.19}};
            const FVector Origin(M.Z0*100.,-M.X0*100.,Frame.MinY*100.);
            if (!Ensure(World,Origin)) return;
            // Keep local positions precise on long boating paths.
            if (FVector::DistSquared(Anchor,Origin) > 12800.*12800.)
            {
                Anchor = Origin;
                Mesh->SetWorldLocation(Anchor,false,nullptr,ETeleportType::TeleportPhysics);
                Centers.Reset();
            }
            TMap<Word,FVector> Next;
            Next.Reserve(M.FloatCount);
            float Coverage = 0;
            for (int N=0; N<M.FloatCount; ++N)
            {
                const auto& F = M.Floats[N];
                const auto& C = M.Grid[F.At];
                const bool bIce = F.Kind == EKind::Ice;
                const float LocalX = float(F.X-M.X(F.At)), LocalZ = float(F.Z-M.Z(F.At));
                const double Y = Frame.MinY + C.Height(LocalX,LocalZ);
                const FVector Center(F.Z*100.,-F.X*100.,Y*100.);
                const float D2 = float(FVector::DistSquared(Frame.Eye,FVector(F.X,Y,F.Z)));
                const float Size2 = F.Radius*F.Radius / FMath::Max(.01f,D2);
                const float Weight = Saturate(F.Age*12.f) * Saturate((F.Life-F.Age)*4.f)
                    * (1 - FMath::SmoothStep(12.f,18.f,FMath::Sqrt(D2))) * FMath::SmoothStep(.000001f,.000009f,Size2)
                    * FMath::SmoothStep(.05f,.38f,D2);
                // Projected solid angle proxy; independent of camera rotation and conservative near the eye.
                if (Weight < .01f || Coverage + Weight*Size2 > .07f) continue;
                Coverage += Weight*Size2;
                const FVector* Last = Centers.Find(F.Seed);
                const FVector Delta = Last ? *Last - Center : FVector::ZeroVector;
                Next.Add(F.Seed,Center);
                const float Thickness = bIce && F.Radius>.05f && Frame.Tier>=2 && D2<81.f ? F.Radius*14.f : 0;
                const float Depth = bIce ? .62f+Thickness*.42f : .44f;
                const int Count = Thickness>0 ? 8 : 4;
                int32 Start = Verts.Num();
                float S, K;
                FMath::SinCos(&S,&K,F.Angle);
                const float Shade = .79f+.21f*Unit(F.Seed+7);
                const float WidthScale = F.Kind==EKind::Bark ? .28f : bIce ? 1.f : .64f;
                for (int Side=0; Side<(Thickness>0 ? 2 : 1); ++Side)
                for (int I=0; I<Count; ++I)
                {
                    const auto& P = Ring[I*(8/Count)];
                    const float U = float(P.X) * (.85f+.15f*Unit(F.Seed+I+9)), V = float(P.Y)*WidthScale;
                    const float X = F.Radius*(K*U-S*V), Z = F.Radius*(S*U+K*V);
                    int J = F.At;
                    const int AX = int(std::floor(F.X+X)) - M.X(J);
                    if (AX) J = M.Grid[J].To[AX>0 ? 1 : 0];
                    if (J < 0) J = F.At;
                    const int AZ = int(std::floor(F.Z+Z)) - M.Z(J);
                    if (AZ) J = M.Grid[J].To[AZ>0 ? 3 : 2];
                    if (J < 0) J = F.At;
                    const auto& Surface = M.Grid[J];
                    const float Level = Surface.Height(float(F.X+X-M.X(J)),float(F.Z+Z-M.Z(J)));
                    Verts.Add(FVector((F.Z+Z)*100.,-(F.X+X)*100.,(Frame.MinY+double(Level))*100.+Depth-Side*Thickness)-Anchor);
                    Normals.Add(FVector(Side ? Z : .04*Z,Side ? -X : -.04*X,Side ? -.04 : 1.).GetSafeNormal());
                    UV.Emplace(.5+.5*P.X,.5+.5*P.Y);
                    DeltaXY.Emplace(Delta.X,Delta.Y);
                    Detail.Emplace(Delta.Z,(bIce ? 1. : 0.) + (Surface.bAllowGeometry ? 2. : 0.));
                    FLinearColor Color = FLinearColor::FromSRGBColor(Palette[int(F.Kind)]);
                    if (bIce && (C.Source & Snow)) Color = FMath::Lerp(Color,FLinearColor::White,.42f*SnowWeight);
                    Color *= Shade*(Side ? .52f : 1.f);
                    Color.A = Weight * (bIce ? .76f : .95f);
                    Colors.Add(Color.ToFColor(false));
                }
                for (int I=1; I<Count-1; ++I)
                {
                    Tris.Append({Start,Start+I+1,Start+I});
                    if (Thickness>0) Tris.Append({Start+Count,Start+Count+I,Start+Count+I+1});
                }
                if (Thickness>0)
                    for (int I=0; I<Count; ++I)
                    {
                        const int A = Start+I, B = Start+(I+1)%Count;
                        Tris.Append({A,B,B+Count,A,B+Count,A+Count});
                    }
                // A single weak optical ring marks inferred first contact. Never feed this
                // approximation back into P3 or create a second falling MC particle.
                if ((F.Kind == EKind::Petal || F.Kind == EKind::Leaf) && Frame.Tier >= 2 &&
                    F.Age < .38f && D2 < 42.f)
                {
                    const float Radius = F.Radius + .42f*F.Age;
                    if (LocalX < Radius || LocalX > 1-Radius || LocalZ < Radius || LocalZ > 1-Radius) continue;
                    const int32 Base = Verts.Num();
                    constexpr int Samples = 10;
                    for (int I=0; I<Samples; ++I)
                    {
                        float A, B;
                        FMath::SinCos(&A,&B,I*(2.f*UE_PI/Samples));
                        for (int L=0; L<2; ++L)
                        {
                            const float R=Radius-L*.011f;
                            const float X=A*R, Z=B*R;
                            const double Level=Frame.MinY+C.Height(LocalX+X,LocalZ+Z);
                            Verts.Add(FVector((F.Z+Z)*100.,-(F.X+X)*100.,Level*100.+.22)-Anchor);
                            Normals.Add(FVector(.05*A,.05*B,1.).GetSafeNormal());
                            UV.Emplace(.5,.5);
                            DeltaXY.Emplace(Delta.X,Delta.Y);
                            Detail.Emplace(Delta.Z,C.bAllowGeometry ? 3. : 1.);
                            Colors.Add(FColor(128,173,191,uint8(51*Weight*(1-F.Age/.38f))));
                        }
                        int A0=Base+2*I, B0=Base+2*((I+1)%Samples);
                        Tris.Append({A0,B0,B0+1,A0,B0+1,A0+1});
                    }
                }
            }
            Centers = MoveTemp(Next);
            Mesh->SetVisibility(!Verts.IsEmpty());
            if (Verts.IsEmpty()) return;
            const auto* Existing = Mesh->GetProcMeshSection(0);
            const bool bReuse = Existing && Existing->ProcVertexBuffer.Num() == Verts.Num() &&
                Existing->ProcIndexBuffer.Num() == Tris.Num() &&
                !FMemory::Memcmp(Existing->ProcIndexBuffer.GetData(),Tris.GetData(),Tris.Num()*sizeof(int32));
            if (bReuse) Mesh->UpdateMeshSection(0,Verts,Normals,UV,DeltaXY,Detail,{},Colors,{});
            else Mesh->CreateMeshSection(0,Verts,Tris,Normals,UV,DeltaXY,Detail,{},Colors,{},false);
            Uploaded += Verts.Num()*sizeof(FProcMeshVertex) + (bReuse ? 0 : Tris.Num()*sizeof(int32));
        }
    };

    struct FVeil
    {
        TStrongObjectPtr<ULocalFogVolumeComponent> Volume;
        int X=0, Z=0, H=0;
        uint64 SiteToken=0;
        uint16 SiteHistory=0;
        float Moisture=0, LastSun=0, RisingFor=0;
        void Clear()
        {
            if (Volume.IsValid()) Volume->DestroyComponent();
            Volume.Reset();
        }
        void Update(UWorld& World, const BridgeFluid::FFrame& Frame, const FWeather& W, const FModel& M, bool bWaterfall)
        {
            // A single budget slot. Never stack another volume over waterfall spray.
            float Step = FMath::Clamp(Frame.Dt,0.f,.2f);
            Moisture = FMath::Max(W.Precipitation,Moisture*FMath::Exp(-Step*.026f));
            if (W.Sun > LastSun) RisingFor = 5;
            else RisingFor = FMath::Max(0.f,RisingFor-Step);
            LastSun = W.Sun;
            if (!Mist.GetValueOnGameThread() || Frame.Tier<2 || Frame.bWet || bWaterfall ||
                W.Sun<.04f || W.Sun>.38f || RisingFor<=0 || Moisture<.26f ||
                W.WX*W.WX + W.WZ*W.WZ > .14f)
            {
                Clear();
                return;
            }
            auto Suitable = [&](int I)
            {
                if (I<0 || !(M.Grid[I].Source & Rain)) return false;
                for (int D : M.Grid[I].To)
                {
                    if (D<0 || !(M.Grid[D].Source & Sky)) return false;
                    for (int J : M.Grid[D].To) if (J<0 || !(M.Grid[J].Source & Sky)) return false;
                }
                return true;
            };
            const int OldIndex=Volume ? M.Find(X,Z,H) : -1;
            if (Volume && (FMath::Abs(Frame.Eye.X-X)>13 || FMath::Abs(Frame.Eye.Z-Z)>13 ||
                !Suitable(OldIndex) || M.Grid[OldIndex].Token!=SiteToken ||
                M.Grid[OldIndex].History!=SiteHistory)) Clear();
            if (Volume) return;
            for (int N=0; N<M.WetCount; ++N)
            {
                const int I=M.Wet[N];
                double DXEye=Frame.Eye.X-M.X(I), DZEye=Frame.Eye.Z-M.Z(I);
                if (DXEye*DXEye+DZEye*DZEye > 9*9 || !Suitable(I)) continue;
                X=M.X(I); Z=M.Z(I); H=M.Grid[I].Level(); SiteToken=M.Grid[I].Token;
                SiteHistory=M.Grid[I].History;
                Volume.Reset(NewObject<ULocalFogVolumeComponent>(&World));
                Volume->SetWorldLocation(FVector((Z+.5)*100.,-(X+.5)*100.,Frame.MinY*100.+M.Grid[I].H64*1.5625+12.));
                Volume->SetRelativeScale3D(FVector(118./ULocalFogVolumeComponent::GetBaseVolumeSize()));
                Volume->RadialFogExtinction=.17f*Moisture;
                Volume->HeightFogExtinction=.25f;
                Volume->HeightFogFalloff=180.f;
                Volume->FogAlbedo=FLinearColor(.61f,.70f,.74f);
                Volume->FogPhaseG=.26f;
                Volume->RegisterComponentWithWorld(&World);
                break;
            }
        }
    };
}

struct FBridgeFluidHabitat::FStorage
{
    TMap<FIntPoint,BridgeHabitat::FTile> Tiles;
    TUniquePtr<BridgeHabitat::FModel> Model;
    BridgeHabitat::FPatch Patch;
    BridgeHabitat::FBatch Batch;
    BridgeHabitat::FVeil Veil;
    TArray<TWeakObjectPtr<UMaterialInstanceDynamic>> Bound;
    uint64 Revision=0;
    uint16 LastHistorySerial=0;
    bool bDirty=true;
    TOptional<FIntPoint> EmptyOrigin;
    double LastAudit=-1;
    double NextField=0;
    float PreviousSnow=0;
    TArray<uint64> Seen;
#if !UE_BUILD_SHIPPING
    int32 CaptureMode=2;
    double NextPoll=0;
    bool bSample=false;
    void PollCapture()
    {
        bSample=false;
        if (!BridgeHabitat::CaptureRequested()) return;
        const double Now=FPlatformTime::Seconds();
        if (Now<NextPoll) return;
        NextPoll=Now+.4;
        bSample=true;
        FString Directory;
        if (!FParse::Value(FCommandLine::Get(),TEXT("BridgeWaterP2CaptureDir="),Directory)) return;
        const FString Path=FPaths::Combine(Directory,TEXT("habitat-mode.txt"));
        FString Value;
        if (FPaths::FileExists(Path) && FFileHelper::LoadFileToString(Value,*Path))
        {
            Value.TrimStartAndEndInline();
            if (Value==TEXT("off")) CaptureMode=0;
            else if (Value==TEXT("optics")) CaptureMode=1;
            else if (Value==TEXT("full")) CaptureMode=2;
            else UE_LOG(LogTemp,Warning,TEXT("Habitat: rejected audit mode"));
        }
    }
    void Sample(const BridgeFluid::FFrame& Frame) const
    {
        using namespace BridgeHabitat;
        if (!bSample || !Frame.Topology) return;
        const FIntPoint Pos(FMath::FloorToInt(Frame.Eye.X),FMath::FloorToInt(Frame.Eye.Z));
        const auto* Tile=Tiles.Find(FIntPoint(Pos.X>>4,Pos.Y>>4));
        const int32 Local=(Pos.X&15)+16*(Pos.Y&15);
        int32 Shards=0, Leaves=0, Petals=0, Litter=0, SnowCount=0;
        // Count categories only on the probed surface and within eight blocks. The global
        // allocation counters below still include all fragments and both water layers.
        const int32 Probe=Model ? Model->Address(Pos.X,Pos.Y,0) : -1;
        if (Probe>=0 && Model->Grid[Probe].Active())
            for (int32 N=0; N<Model->FloatCount; ++N)
            {
                const auto& Fragment=Model->Floats[N];
                if (Model->Grid[Fragment.At].Level()!=Model->Grid[Probe].Level() ||
                    FMath::Square(Fragment.X-Frame.Eye.X)+FMath::Square(Fragment.Z-Frame.Eye.Z)>64.) continue;
                const auto Kind=Fragment.Kind;
                Shards+=Kind==EKind::Ice;
                Leaves+=Kind==EKind::Leaf;
                Petals+=Kind==EKind::Petal;
                Litter+=Kind==EKind::Litter;
                SnowCount+=Kind==EKind::Snowflake;
            }
        for (int32 L=0; L<2; ++L)
        {
            const auto Surface=Frame.Topology->Get(Pos,L);
            const int32 I=Model ? Model->Address(Pos.X,Pos.Y,L) : -1;
            const FCell Empty;
            const auto& C=I>=0 ? Model->Grid[I] : Empty;
            UE_LOG(LogTemp,Display,TEXT("HabitatState mode=%d rev=%llu x=%d z=%d layer=%d group=%d source=%u valid=%d preset=%d depth=%.3f ice=%.3f optical=%.4f silt=%.5f rain=%.4f shards=%d leaves=%d petals=%d litter=%d snow=%d floats=%d wet=%d atlas=%d mesh=%d mist=%d kicks=%d"),
                CaptureMode,Frame.Revision,Pos.X,Pos.Y,L,int32(Surface.Group),Tile ? Tile->Data[Local+L*256] : 0u,
                int32(C.Active()),int32(C.Preset),C.Depth,C.Ice,C.Optic,C.Silt,Frame.Rain,Shards,Leaves,Petals,Litter,SnowCount,
                Model ? Model->FloatCount : 0,Model ? Model->WetCount : 0,Patch.Atlas ? 1 : 0,
                Batch.Mesh ? 1 : 0,Veil.Volume ? 1 : 0,Model ? Model->Counts.Injections : 0);
        }
    }
#endif
    void Clear()
    {
        for (auto& Target : Bound)
            if (auto* Mat=Target.Get())
            {
                Mat->SetVectorParameterValue(BridgeHabitat::InfoName,FLinearColor::Transparent);
                BridgeFluid::RestoreTexture(*Mat,BridgeHabitat::FieldName);
            }
        Bound.Empty();
        Batch.Destroy();
        Patch.Clear();
        Veil.Clear();
        Veil.Moisture=Veil.LastSun=Veil.RisingFor=0;
        Model.Reset();
        Seen.Empty();
        EmptyOrigin.Reset();
        bDirty=true;
        PreviousSnow=0;
        NextField=0;
    }
};

FBridgeFluidHabitat::FBridgeFluidHabitat() = default;
FBridgeFluidHabitat::~FBridgeFluidHabitat() { Reset(); }

bool FBridgeFluidHabitat::Requested()
{
    using namespace BridgeHabitat;
    return CaptureRequested() || FWaterAdapter::Requested(Enabled.GetValueOnAnyThread()!=0,
        BridgeQuality::PresetTier(),Optics.GetValueOnAnyThread(),
        Ice.GetValueOnAnyThread()!=0,Debris.GetValueOnAnyThread()!=0,Sediment.GetValueOnAnyThread()!=0,Mist.GetValueOnAnyThread()!=0);
}

void FBridgeFluidHabitat::Reset()
{
    if (Storage) Storage->Clear();
    Storage.Reset();
}

void FBridgeFluidHabitat::DropChunk(FIntPoint Chunk)
{
    if (Storage && Storage->Tiles.Remove(Chunk)) Storage->bDirty=true;
}

void FBridgeFluidHabitat::Replace(FIntPoint Chunk, BridgeHabitat::FTile&& Tile)
{
    if (!Storage) Storage=MakeUnique<FStorage>();
    Storage->Tiles.Add(Chunk,MoveTemp(Tile));
    Storage->bDirty=true;
}

bool ABridgeViewer::ApplyChunkWaterGrid(BridgeWire::FReader Reader, int32 Size)
{
    FIntPoint Updated;
    if (!WaterGrid.ReceiveChunk(Reader, Size, SceneState.Serial(), Height, &Updated)) return false;
    // An accepted grid without companion data revokes any previous observations.
    if (bSceneFluidHabitat) FluidHabitat.DropChunk(Updated);
    return true;
}

bool ABridgeViewer::ApplyChunkWaterHabitat(BridgeWire::FReader Reader, int32 Size)
{
    // Validate the whole replacement before touching either map. ApplyChunkWaterGrid also
    // validates the terrain token mask, water fields, scene, world bounds and capacity.
    if (!bSceneFluidHabitat || !WaterGrid.HasLinkedFlow()) return false;
    BridgeHabitat::FTile Tile;
    int32 Bytes=0;
    if (!Tile.Decode(Reader.Data,Size,Bytes)) return false;
    const BridgeWire::FReader Grid{Reader.Data+6};
    auto Check=Grid;
    if (Check.U32()!=SceneState.Serial() || Height<=0 || Height>BridgeWire::MaxHeight) return false;
    const int32 X=Check.I32(), Z=Check.I32();
    TArray<uint32> Cells;
    Cells.SetNumUninitialized(256);
    for (auto& Cell : Cells) Cell=Check.U32();
    BridgeFluid::FChunk Snapshot;
    if (!Snapshot.Decode(Check,Bytes-BridgeWire::ChunkWaterGridBytes,Cells,Height,true)) return false;
    for (int32 I=0; I<512; ++I)
    {
        const uint32 Evidence=Tile.Data[I];
        if (!Evidence) continue;
        const auto& Plane = I<256 ? Snapshot.Top : Snapshot.Lower;
        if (Plane.IsEmpty()) return false;
        const auto& S=Plane[I&255];
        if (!BridgeHabitat::FWaterAdapter::Accept(S.Group) || ((Evidence & BridgeHabitat::Sky) && !(S.Cell & (1u<<28))) ||
            ((Evidence & 7) && (S.Cell & (1u<<31)))) return false;
    }
    // The sampler sends only 5x5 near chunks. During camera motion old entries can still
    // be in flight. Never retain more evidence than the whole 19x19 water grid.
    if (FluidHabitat.Storage && FluidHabitat.Storage->Tiles.Num() >= 19*19 &&
        !FluidHabitat.Storage->Tiles.Contains(FIntPoint(X,Z))) return false;
    if (!ApplyChunkWaterGrid(Grid,Bytes)) return false;
    FluidHabitat.Replace({X,Z},MoveTemp(Tile));
    return true;
}

void FBridgeFluidHabitat::Bind(UMaterialInstanceDynamic& Material)
{
    using namespace BridgeHabitat;
    if (!Storage) return;
    if (Storage->Batch.Material) Storage->Batch.SyncWater(Material);
    if (Storage->Patch.Atlas && Storage->Patch.Info.A > 0)
    {
        Storage->Bound.RemoveAllSwap([](const auto& Entry){return !Entry.IsValid();},EAllowShrinking::No);
        Storage->Bound.AddUnique(TWeakObjectPtr<UMaterialInstanceDynamic>(&Material));
        Material.SetTextureParameterValue(FieldName,Storage->Patch.Atlas.Get());
        Material.SetVectorParameterValue(InfoName,Storage->Patch.Info);
        Material.SetVectorParameterValue(ControlName,Storage->Patch.Control);
    }
    else if (Storage->Bound.Remove(TWeakObjectPtr<UMaterialInstanceDynamic>(&Material)))
    {
        Material.SetVectorParameterValue(InfoName,FLinearColor::Transparent);
        BridgeFluid::RestoreTexture(Material,FieldName);
    }
#if !UE_BUILD_SHIPPING
    // Counting the atlas allocation alone also passes with a stale cooked MID.
    if (Storage->bSample)
    {
        const auto& Patch=Storage->Patch;
        const bool Active=Patch.Atlas && Patch.Info.A>0;
        const auto Info=Material.K2_GetVectorParameterValue(InfoName);
        UTexture* Default=nullptr;
        const bool ValidBinding=Active
            ? Material.K2_GetTextureParameterValue(FieldName)==Patch.Atlas.Get() &&
                Info.Equals(Patch.Info) && Material.K2_GetVectorParameterValue(ControlName).Equals(Patch.Control)
            : Info.A==0.f && Material.GetTextureParameterDefaultValue(FHashedMaterialParameterInfo(FieldName),Default) &&
                Default && Material.K2_GetTextureParameterValue(FieldName)==Default;
        if (!ValidBinding)
            UE_LOG(LogTemp,Error,TEXT("Habitat: invalid material binding active=%d material=%s"),int32(Active),*Material.GetName());
    }
#endif
}

void FBridgeFluidHabitat::Tick(UWorld& World, const BridgeFluid::FFrame& Frame, TConstArrayView<BridgeFluid::FContact> Contacts, bool bWaterfallFX)
{
    using namespace BridgeHabitat;
    using BridgeFluid::EContact;
    if (!Storage) return;
    FStorage& S = *Storage;
    int32 Mode=2;
#if !UE_BUILD_SHIPPING
    S.PollCapture();
    Mode=S.CaptureMode;
#endif
    FWeather W;
    W.bIce = Ice.GetValueOnGameThread()!=0;
    W.bDebris = Mode==2 && Debris.GetValueOnGameThread()!=0 && !S.Batch.bMissingAsset;
    W.bSilt = Mode==2 && Sediment.GetValueOnGameThread()!=0 && Frame.Tier>=2;
    const float Weight = Saturate(Optics.GetValueOnGameThread());
    const int32 AuditLevel = Audit.GetValueOnGameThread();
    // P3 consumes bClearHistory before this tick. Detect the same serial wrap
    // independently so a reused serial can never revive a previous wet domain.
    if (Frame.bReset || (Frame.Topology && Frame.Topology->HistorySerial<S.LastHistorySerial)) S.Clear();
    if (Frame.Topology) S.LastHistorySerial=Frame.Topology->HistorySerial;
    if (S.Model && S.Model->Scene != Frame.Scene)
    {
        Reset();
        return;
    }
    if (Mode==0 || !Frame.Topology || !Frame.Topology->bLinked || S.Tiles.IsEmpty() ||
        !FWaterAdapter::Requested(CaptureRequested() || Enabled.GetValueOnGameThread()!=0,Frame.Tier,Weight,W.bIce,W.bDebris,W.bSilt,Mist.GetValueOnGameThread()!=0))
    {
        if (S.Model)
        {
            S.Clear();
            if (AuditLevel) UE_LOG(LogTemp,Display,TEXT("Habitat inactive: scene=%u atlas=0 model=0 fragments=0 mist=0"),Frame.Scene);
        }
#if !UE_BUILD_SHIPPING
        S.Sample(Frame);
#endif
        return;
    }
    TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftBridge_FluidHabitat);
    const double Start=AuditLevel ? FPlatformTime::Seconds() : 0;
    W.Limit = Frame.Tier>=3 ? MaxFloats : Frame.Tier>=2 ? 64 : 20;
    W.WX=FMath::Clamp(float(Frame.Wind.X),-1.f,1.f);
    W.WZ=FMath::Clamp(float(Frame.Wind.Y),-1.f,1.f);
    W.Sun=Saturate(Frame.Sun);
    W.Precipitation=Saturate(Frame.Rain);
    const FIntPoint Origin(FMath::RoundToInt(Frame.Eye.X/8.)*8-Width/2,FMath::RoundToInt(Frame.Eye.Z/8.)*8-Width/2);
    if (!S.bDirty && S.Revision==Frame.Revision && S.EmptyOrigin.IsSet() && S.EmptyOrigin.GetValue()==Origin)
    {
#if !UE_BUILD_SHIPPING
        S.Sample(Frame);
#endif
        return;
    }
    if (!S.Model) S.Model=MakeUnique<FModel>();
    auto& M = *S.Model;
    if (S.bDirty || S.Revision != Frame.Revision || Origin.X != M.X0 || Origin.Y != M.Z0)
    {
        Rebuild(M,S.Tiles,Frame,Origin);
        S.Revision=Frame.Revision;
        S.bDirty=false;
        S.Patch.bDirty=true;
    }
    if (!M.WetCount)
    {
        S.Clear();
        S.bDirty=false;
        S.EmptyOrigin=Origin;
#if !UE_BUILD_SHIPPING
        S.Sample(Frame);
#endif
        if (AuditLevel) UE_LOG(LogTemp,Display,TEXT("Habitat empty: scene=%u rev=%llu atlas=0 model=0 fragments=0 mist=0"),Frame.Scene,Frame.Revision);
        return;
    }

    S.EmptyOrigin.Reset();
    M.HullCount=0;
    // Legacy waterfall FX and fountains may occupy the same mist budget
    // without emitting a Waterfall contact in this frame.
    bool bWaterfall=bWaterfallFX;
    const bool bWasSilt=M.bHasSilt;
    int32 InvalidContacts=0;
    TArray<uint64,TInlineAllocator<32>> Consumed;
    for (const auto& Event : Contacts)
    {
        if (Event.Kind == EContact::Waterfall) bWaterfall=true;
        if (Frame.Dt<=0 || Event.Kind==EContact::Rain || Event.Kind==EContact::Secondary ||
            Event.Kind==EContact::Bubble || Event.Kind==EContact::Exit) continue;
        if (!FWaterAdapter::CurrentContact(Frame.Revision,Event.Group,Event.Layer,Event.Revision,
                Event.SourceGroup,Event.SourceLayer,Event.SourceRevision) ||
            (Event.SourceGroup && Event.SourcePosition.ContainsNaN()) || Event.Position.ContainsNaN() ||
            Event.Velocity.ContainsNaN() || !FMath::IsFinite(Event.Strength) || !FMath::IsFinite(Event.Radius))
        {
            ++InvalidContacts;
            continue;
        }
        const int32 X=FMath::FloorToInt(Event.Position.X), Z=FMath::FloorToInt(Event.Position.Z);
        const int32 I=M.Address(X,Z,Event.Layer);
        if (I<0 || !M.Grid[I].Active()) { ++InvalidContacts; continue; }
        const FCell& C=M.Grid[I];
        const float SurfaceY=Frame.MinY+C.Height(float(Event.Position.X-X),float(Event.Position.Z-Z));
        if (FMath::Abs(Event.Position.Y-SurfaceY)>.35) { ++InvalidContacts; continue; }
        if (Event.Id)
        {
            if (Consumed.Contains(Event.Id)) continue;
            Consumed.Add(Event.Id);
        }
        if (Event.bHull && W.bDebris && M.HullCount<MaxHulls)
            M.Hulls[M.HullCount++]={Event.Position.X,Event.Position.Z,I,FMath::Clamp(Event.Radius,.2f,1.5f),
                float(Event.Velocity.X),float(Event.Velocity.Z)};
        if (!W.bSilt || Event.Strength<=0) continue;
        if (!Event.bContinuous && Event.Id)
        {
            if (S.Seen.Contains(Event.Id)) continue;
            if (S.Seen.Num()>=256) S.Seen.RemoveAt(0,1,EAllowShrinking::No);
            S.Seen.Add(Event.Id);
        }
        // Only contact likely to reach this bed, never a generic storm term or deep hull wake.
        const bool bFall=Event.Kind==EContact::Waterfall || Event.Kind==EContact::Fountain;
        const float Speed=FMath::Abs(float(Event.Velocity.Y));
        const float Reach=Event.bHull ? FMath::Clamp(.18f+Event.Radius*.31f,.18f,.56f) :
            bFall ? FMath::Min(1.35f,.3f+.11f*Speed) : Event.bPlayer ? 1.08f :
            FMath::Min(.95f,Event.Radius+.08f*Speed);
        M.Inject(I,Reach,Saturate(Event.Strength)*(Event.bContinuous ? FMath::Min(.2f,Frame.Dt)*1.7f : 1.f));
    }

    const int32 OldX=M.ClimateBandX, OldZ=M.ClimateBandZ;
    const int32 MissingVelocity = Frame.Dt>0 && (M.bHasSilt || W.bDebris) ? UpdateMotion(M,Frame) : 0;
    M.Advance(Frame.Dt,W,Frame.Eye.X,Frame.Eye.Z);
    if (M.ClimateBandX!=OldX || M.ClimateBandZ!=OldZ || bWasSilt!=M.bHasSilt ||
        (M.bHasSilt && Frame.Time>=S.NextField)) S.Patch.bDirty=true;
    if (S.Patch.bDirty) S.NextField=Frame.Time+.067;
    S.PreviousSnow=FMath::FInterpTo(S.PreviousSnow,W.Precipitation,FMath::Clamp(Frame.Dt,0.f,.2f),2.f);
    S.Patch.Publish(M,Frame.MinY,Weight,W);
    S.Batch.Draw(World,M,Frame,S.PreviousSnow);
    S.Veil.Update(World,Frame,W,M,bWaterfall || Mode!=2);
#if !UE_BUILD_SHIPPING
    S.Sample(Frame);
#endif
    if (AuditLevel && (S.LastAudit<0 || Frame.Time-S.LastAudit>=1. || Frame.Time<S.LastAudit))
    {
        int32 IceCount=0, Vegetation=0, SiltCount=0;
        for (int N=0; N<M.WetCount; ++N)
        {
            const auto& C=M.Grid[M.Wet[N]];
            IceCount+=C.IceEdges()!=0;
            Vegetation+=C.Plant()!=0;
            SiltCount+=C.Silt>0;
        }
        UE_LOG(LogTemp,Display,TEXT("Habitat scene=%u rev=%llu cpuUs=%.2f rebuilds=%d wet=%d iceSources=%d plantSources=%d floats=%d births=%d blocked=%d pushed=%d silt=%d kicks=%d rejectedContacts=%d missingVelocities=%d atlasBytes=%d atlasUpload=%llu meshInput=%llu pending=%d deferred=%u mist=%d"),
            Frame.Scene,Frame.Revision,(FPlatformTime::Seconds()-Start)*1.e6,M.Counts.Rebuilds,M.WetCount,IceCount,Vegetation,
            M.FloatCount,M.Counts.Born,M.Counts.Blocked,M.Counts.Pushed,SiltCount,M.Counts.Injections,InvalidContacts,MissingVelocity,
            S.Patch.Atlas ? int32(Cells*sizeof(FVector4f)) : 0,S.Patch.Uploaded,S.Batch.Uploaded,
            S.Patch.InFlight->load(std::memory_order_relaxed),S.Patch.BackPressure,S.Veil.Volume ? 1 : 0);
        const int32 Center=M.Address(FMath::FloorToInt(Frame.Eye.X),FMath::FloorToInt(Frame.Eye.Z),0);
        for (int I=Center; I<Cells; I+=Plane)
        {
            const FCell& C=M.Grid[I];
            UE_LOG(LogTemp,Display,TEXT("Habitat sample x=%d z=%d slot=%d h64=%d group=%d valid=%d source=%08x preset=%u edges=%u depth=%.3f fetch=%.3f ice=%.3f extinction=%.3f sediment=%.4f"),
                M.X(I),M.Z(I),I/Plane,C.H64,C.Group,int(C.Active()),C.Source,uint32(C.Preset),uint32(C.EdgeCode),C.Depth,C.Fetch,C.Ice,C.Optic*Weight,C.Silt);
        }
        if (AuditLevel>1)
            for (int I=0; I<M.FloatCount; ++I)
            {
                const auto& F=M.Floats[I];
                UE_LOG(LogTemp,Display,TEXT("Habitat fragment id=%u type=%d slot=%d x=%.5f z=%.5f radius=%.3f age=%.3f"),
                    F.Seed,int32(F.Kind),F.At/Plane,F.X,F.Z,F.Radius,F.Age);
            }
        S.LastAudit=Frame.Time;
    }
}
