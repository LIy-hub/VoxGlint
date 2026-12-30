#include "BridgeRippleProbe.h"

#if !UE_BUILD_SHIPPING
#include "BridgeFluidTopology.h"
#include "BridgeWaterSim.h"
#include "HAL/FileManager.h"
#include "Math/Float16Color.h"
#include "Misc/CommandLine.h"
#include "Misc/FileHelper.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "RenderingThread.h"
#include "RHICommandList.h"
#include "TextureResource.h"

namespace
{
    bool ReadHeight(UTexture* Texture, int32 Size, int32 Layers, TArray<FFloat16Color>& Pixels)
    {
        FTextureResource* Resource = Texture ? Texture->GetResource() : nullptr;
        if (!Resource) return false;
        ENQUEUE_RENDER_COMMAND(ReadMinecraftRipples)(
            [Resource, Size, Layers, &Pixels](FRHICommandListImmediate& Cmd)
            {
                FRHITexture* Source = Resource->TextureRHI.GetReference();
                if (Source && Source->GetDesc().Format == PF_FloatRGBA && Source->GetDesc().Extent == FIntPoint(Size, Size * Layers))
                    Cmd.ReadSurfaceFloatData(Source, FIntRect(0,0,Size,Size * Layers), Pixels, FReadSurfaceDataFlags(RCM_MinMax));
            });
        FlushRenderingCommands();
        return Pixels.Num() == Size * Size * Layers;
    }

    bool Identifier(const FString& String)
    {
        if (String.IsEmpty() || String.Len() > 80) return false;
        for (TCHAR C : String) if (!FChar::IsAlnum(C) && C != '_' && C != '-') return false;
        return true;
    }
}

void FBridgeRippleProbe::Tick(FBridgeRippleFrame& Frame, FBridgeWaterSim& Sim, const BridgeFluid::FTopology& Topology, int32 MinY)
{
    static const FString Directory = []
    {
        FString Path;
        FParse::Value(FCommandLine::Get(), TEXT("BridgeRippleProbe="), Path);
        return Path;
    }();
    if (Directory.IsEmpty()) return;
    const bool bFlowAudit=FParse::Param(FCommandLine::Get(),TEXT("BridgeFlowAudit"));
    auto ProfilePulse=[this,bFlowAudit]{return bFlowAudit && Label.StartsWith(TEXT("hydro"));};
    auto IsDye=[this,bFlowAudit]{return bFlowAudit && Label.StartsWith(TEXT("dye")) && Label.Len()>3;};
    auto IsFoam=[this,bFlowAudit]{return bFlowAudit && Label.StartsWith(TEXT("froth")) && Label.Len()>5;};
    auto Locate = [this,&Topology,MinY](FPoint& Point,bool bLog)
    {
        const FVector P=Point.Position;
        const FIntPoint Block(FMath::FloorToInt(P.X),FMath::FloorToInt(P.Z));
        Point.Layer=-1;
        Point.Group=Point.Edges=0;
        double Best=.5;
        float Level=-1;
        for (int32 Layer=0;Layer<2;++Layer)
        {
            const auto S=Topology.Get(Block,Layer);
            const double Gap=FMath::Abs(S.Height64()/64.+MinY-P.Y);
            if (!S.Group || Gap>Best) continue;
            Best=Gap;
            Point.Layer=Layer;
            Point.Group=S.Group;
            Point.Edges=Topology.Edges(Block,S);
            Level=float(S.Height64())/64.f;
            if (bLog)
                UE_LOG(LogTemp,Display,TEXT("FlowColumn %s %s %d %d %d %d"),*Label,*Point.Name,
                    S.Height64()+MinY*64,S.Group,S.Open,Layer);
        }
        return Level;
    };
    if (Target > 0)
    {
        if (bActive)
        {
            TArray<FFloat16Color> Pixels;
            if (!ReadHeight(Sim.GetRippleTexture(), Size, Layers, Pixels))
            {
                UE_LOG(LogTemp, Error, TEXT("RippleProbe %s missing RGBA16F readback"), *Label);
                Target = 0;
                return;
            }
            bSeenActive = true;
            if (IsDye() || IsFoam())
            {
                double Mass=0, XSum=0, ZSum=0, Leak=0, Lower=0, Age=0, Peak=0;
                double Left=0,Right=0,Uniform=0,Contact=0;
                for (int32 I=0;I<Pixels.Num();++I)
                {
                    const double Value=Pixels[I].B.GetFloat();
                    if (Value==0) continue;
                    const double X=Origin.X+(I%Size+.5)*Dx, Z=Origin.Y+((I/Size)%Size+.5)*Dx;
                    Mass+=Value; XSum+=Value*X; ZSum+=Value*Z;
                    const FIntVector At(FMath::FloorToInt(X),I/(Size*Size),FMath::FloorToInt(Z));
                    if (!Reachable.Contains(At)) Leak+=Value;
                    if (IsDye()) Age+=Pixels[I].A.GetFloat();
                    Peak=FMath::Max(Peak,Value);
                    if (I>=Size*Size) Lower+=Value;
                    // MC block windows in the fixed QA channel. Avoid counting
                    // background chunks or disconnected bottom layers here.
                    if (X>=-2. && X<1. && Z>=-1. && Z<0.) Left+=Value;
                    if (X>=-2. && X<1. && Z>=1. && Z<2.) Right+=Value;
                    if (Z>=0. && Z<1. && X>=-4. && X<0.) Uniform+=Value;
                    if (Z>=0. && Z<1. && X>=-3. && X< -1.) Contact+=Value;
                }
                UE_LOG(LogTemp,Display,TEXT("TransportTrace %s %d %.8g %.8g %.8g %.8g %.8g %.8g %.8g"),
                    *Label,Frames,Mass,XSum,ZSum,Leak,Lower,Age,Peak);
                UE_LOG(LogTemp,Display,TEXT("TransportZones %s %d %.8g %.8g %.8g %.8g %.8g"),
                    *Label,Frames,Left,Right,Uniform,Contact,Dx);
                if (Label==TEXT("dye3camera") && (Frames==8 || Frames==42))
                    FFileHelper::SaveStringToFile(Label,*(Directory/(Frames==8 ? TEXT("turn.flag") : TEXT("return.flag"))));
                if (Label==TEXT("dye3exchange") && Points.Num()==1)
                {
                    const int32 Group=Points[0].Group;
                    UE_LOG(LogTemp,Display,TEXT("TransportGate %d %d %.8g %.8g"),Frames,Group,Mass,Age);
                    if ((Frames==5 && Group==1 && Mass>0) || (Group>1 && Frames>5 && !bSawForeign))
                    {
                        const FString Stage=Frames==5 ? TEXT("seeded") : TEXT("foreign");
                        if (Group>1) bSawForeign=true;
                        FFileHelper::SaveStringToFile(Stage,*(Directory/(Stage+TEXT(".flag"))));
                    }
                }
            }
            for (FPoint& P : Points)
            {
                if (P.Layer < 0 || P.Layer >= Layers) continue;
                const FVector2d At = (FVector2d(P.Position.X, P.Position.Z) - Origin) / Dx;
                const int32 X = FMath::FloorToInt(At.X), Z = FMath::FloorToInt(At.Y);
                if (bFlowAudit && P.Name == TEXT("focus") && X >= 0 && X < Size && Z >= 0 && Z < Size)
                    UE_LOG(LogTemp, Display, TEXT("FlowWave %s %d %d %.4f %.9g"), *Label, Frames, Layers, Origin.X,
                        Pixels[(Z + P.Layer * Size)*Size + X].A.GetFloat());
                if (ProfilePulse() && X>=0 && X<Size && Z>=0 && Z<Size)
                {
                    const auto& Pixel=Pixels[(Z+P.Layer*Size)*Size+X];
                    UE_LOG(LogTemp,Display,TEXT("ProfileTrace %s %d %s %d %.9g %.9g"),*Label,Frames,
                        *P.Name,P.Group,Pixel.A.GetFloat(),Pixel.B.GetFloat());
                }
                const int32 R = FMath::CeilToInt(0.38 / Dx);
                for (int32 J = FMath::Max(0, Z-R); J <= FMath::Min(Size-1, Z+R); ++J)
                    for (int32 I = FMath::Max(0, X-R); I <= FMath::Min(Size-1, X+R); ++I)
                    {
                        if ((FVector2d(I+0.5, J+0.5) - At).SizeSquared() * Dx * Dx > 0.38 * 0.38) continue;
                        const float H = Pixels[(J + P.Layer * Size) * Size + I].A.GetFloat();
                        if (!FMath::IsFinite(H))
                        {
                            UE_LOG(LogTemp, Error, TEXT("RippleProbe %s non-finite height"), *Label);
                            Target = 0;
                            return;
                        }
                        P.Peak = FMath::Max(FMath::Abs(H), P.Peak);
                    }
            }
        }
        if (++Frames == Target)
        {
            FString Json = FString::Printf(TEXT("{\"frames\":%d,\"layers\":%d,\"fft\":%s,\"active\":%s,\"samples\":{"),
                Frames, Layers, Sim.IsReady() ? TEXT("true") : TEXT("false"), bSeenActive ? TEXT("true") : TEXT("false"));
            for (int32 I = 0; I < Points.Num(); ++I)
            {
                const FPoint& P = Points[I];
                Json += FString::Printf(TEXT("%s\"%s\":{\"peak\":%.9g,\"group\":%d,\"layer\":%d,\"edges\":%d}"),
                    I ? TEXT(",") : TEXT(""), *P.Name, P.Peak, P.Group, P.Layer, P.Edges);
            }
            Json += TEXT("}}");
            const FString File = Directory / (Label + TEXT(".json"));
            const FString Temp = File + TEXT(".tmp");
            if (!FFileHelper::SaveStringToFile(Json, *Temp, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM) ||
                !IFileManager::Get().Move(*File, *Temp, true))
                UE_LOG(LogTemp, Error, TEXT("RippleProbe cannot publish %s"), *File);
            if (IsDye() || IsFoam()) Frame.bResetHistory=true;
            Target = 0;
            return;
        }
    }
    else
    {
        const FString Request = Directory / TEXT("wave-request.txt");
        if (!FPaths::FileExists(Request)) return;
        TArray<FString> Lines, Args;
        if (!FFileHelper::LoadFileToStringArray(Lines, *Request) || Lines.Num() < 2 || Lines.Num() > 65 ||
            Lines[0].ParseIntoArrayWS(Args) != 6 || !Identifier(Args[0])) return;
        Label = Args[0];
        if (FParse::Param(FCommandLine::Get(), TEXT("BridgeFlowAudit")))
        {
            if (Label.StartsWith(TEXT("variant")) && Label.Len()==8)
            {
                if (auto* Mode=IConsoleManager::Get().FindConsoleVariable(TEXT("mc.Fluid.ProfileWaves")))
                    Mode->Set(FMath::Clamp(int32(Label[7]-TEXT('0')),0,4),ECVF_SetByConsole);
            }
            if (Label == TEXT("original") || Label == TEXT("velocity") || Label == TEXT("gradient"))
            {
                if (auto* Mode = IConsoleManager::Get().FindConsoleVariable(TEXT("mc.WaterFlowMap")))
                    Mode->Set(Label==TEXT("original") ? 0 : Label==TEXT("velocity") ? 1 : 2, ECVF_SetByConsole);
            }
            UE_LOG(LogTemp,Display,TEXT("FlowSample %s"),*Label);
        }
        const auto Position = [](const TArray<FString>& A)
        {
            return FVector(FCString::Atod(*A[1]), FCString::Atod(*A[2]), FCString::Atod(*A[3]));
        };
        const FVector Source = Position(Args);
        const float Strength = FCString::Atof(*Args[4]);
        const int32 Count = FCString::Atoi(*Args[5]);
        if (Count < 1 || Count > 600 || !FMath::IsFinite(Strength) || FMath::Abs(Strength) > 8 ||
            Source.ContainsNaN() || Source.GetAbsMax() > 32000000) return;
        Points.Reset();
        for (int32 I = 1; I < Lines.Num(); ++I)
        {
            if (Lines[I].ParseIntoArrayWS(Args) != 4 || !Identifier(Args[0])) return;
            const FVector P = Position(Args);
            if (P.ContainsNaN() || P.GetAbsMax() > 32000000) return;
            Points.Add({Args[0], P});
        }
        if (!IFileManager::Get().Delete(*Request)) return;
        Target = Count;
        Frames = 0;
        bSeenActive = false;
        bSawForeign = false;
        for (FPoint& P : Points) Locate(P,true);
        Seed=Source;
        if (Strength != 0)
        {
            FPoint Center{TEXT("source"), Source};
            const float H = Locate(Center,true);
            const FVector2d Local = FVector2d(Source.X, Source.Z) - Frame.Domain.GetOriginMeters();
            const bool Profile=ProfilePulse() && Center.Layer>=0 && Topology.AcceptsWaves(
                Topology.Get(FIntPoint(FMath::FloorToInt(Source.X),FMath::FloorToInt(Source.Z)),Center.Layer));
            if (ProfilePulse())
            {
                Frame.bResetHistory=true;
                Frame.Impulses.Reset();
            }
            if ((Center.Group==BridgeFluid::FTopology::WaterGroup || Profile) && H >= 0 && Local.GetMin() >= 0 && Local.GetMax() < Frame.Domain.GetWidthMeters())
            {
                Frame.bResetHistory = true;
                Frame.bActive = true;
                if (IsDye() || IsFoam())
                {
                    Frame.Impulses.Reset();
                    if (!Label.Contains(TEXT("passive")))
                        Frame.Impulses.Add({FVector2f(Local), FVector2f::ZeroVector, FVector4f(.29f,0,1,H)});
                }
                else Frame.Impulses.Add({FVector2f(Local), FVector2f::ZeroVector, FVector4f(0.84f, Strength, 0, H)});
            }
            else UE_LOG(LogTemp, Warning, TEXT("RippleProbe %s source outside domain or absent"), *Label);
        }
    }
    if (Target && ProfilePulse())
    {
        if (Frames>0) Frame.Impulses.Reset();
        Frame.bActive=true;
        Frame.DeltaSeconds=.025f;
        if (Frames==12 || Frames==42)
        {
            const FString Shot=Label+FString::Printf(TEXT("-%02d"),Frames);
            FFileHelper::SaveStringToFile(Shot,*(Directory/TEXT("capture-request.txt")),FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
        }
    }
    if (Target && (IsDye() || IsFoam()))
    {
        if (Frames>0) Frame.Impulses.Reset();
        Frame.Transport=FMath::Clamp(int32(Label[IsDye() ? 3 : 5]-TEXT('0')),0,3);
        Frame.bTracer=IsDye();
        Frame.bActive=true;
        if (IsFoam() && !Label.Contains(TEXT("passive")) && (Frames==4 || Frames==22 || Frames==44))
        {
            const FString Shot=Label+FString::Printf(TEXT("-%02d"),Frames);
            FFileHelper::SaveStringToFile(Shot,*(Directory/TEXT("capture-request.txt")),FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
        }
        Frame.DeltaSeconds=Label.Contains(TEXT("fine")) ? .025f : .05f;
        // Snapshot the reachable receiver set for the readback of this exact
        // frame. A lower storage page is not by itself a different water body.
        Reachable.Reset();
        FPoint Center{TEXT("source"),Seed};
        Locate(Center,false);
        if (Center.Group==BridgeFluid::FTopology::WaterGroup)
        {
            const FIntPoint Offset[]={{-1,0},{1,0},{0,-1},{0,1}};
            TArray<FIntVector> Frontier;
            Frontier.Add(FIntVector(FMath::FloorToInt(Seed.X),Center.Layer,FMath::FloorToInt(Seed.Z)));
            Reachable.Add(Frontier[0]);
            for (int32 K=0;K<Frontier.Num();++K)
            {
                const FIntVector At=Frontier[K];
                const FIntPoint B(At.X,At.Z);
                const uint8 Edges=Topology.Edges(B,Topology.Get(B,At.Y));
                for (int32 D=0;D<4;++D)
                {
                    const int32 L=((Edges>>(2*D))&3)-1;
                    if (L<0 || L>=Frame.Layers) continue;
                    const FIntPoint Next=B+Offset[D];
                    if (FMath::Abs(Next.X-Seed.X)>48 || FMath::Abs(Next.Y-Seed.Z)>48) continue;
                    const auto S=Topology.Get(Next,L);
                    if (S.Group!=Center.Group || ((Topology.Edges(Next,S)>>(2*(D^1)))&3)!=At.Y+1) continue;
                    bool bSeen=false;
                    const FIntVector Other(Next.X,L,Next.Y);
                    Reachable.Add(Other,&bSeen);
                    if (!bSeen) Frontier.Add(Other);
                }
            }
        }
    }
    for (FPoint& P:Points) Locate(P,false);
    Origin = Frame.Domain.GetOriginMeters();
    Size = Frame.Domain.Size;
    Layers = Frame.Layers;
    Dx = Frame.Domain.GetTexelMeters();
    bActive = Frame.bActive;
}
#endif
