// Game-thread snapshot for the bounded projection paths. No replacement lights or BVH.
#include "BridgeGlassPlanes.h"

struct FBridgeGlassLiteCache
{
    TSharedPtr<FBridgeGlassLiteData, ESPMode::ThreadSafe> Data;
    TWeakPtr<FBridgeGlassSun, ESPMode::ThreadSafe> SentTo;
    McGlassPlanes::FWindows Windows;
    TArray<FVector4f> LastLights;
    FVector LastAnchor = FVector::ZeroVector;
    FVector3f LastSun = FVector3f::ZeroVector;
    uint64 Version = 0;
    int32 Mode = 0;
};

void FBridgeGlassLighting::PrepareLite(int32 Mode, const FVector& AbsoluteCamera)
{
    if (!Mode || Sections.IsEmpty())
    {
        Lite.Reset();
        return;
    }
    // Hysteresis keeps a camera on a tile boundary from ping-ponging the map.
    if (Lite && Lite->Version == Revision && Lite->Mode == Mode &&
        (Lite->Data->AbsoluteCm - AbsoluteCamera).GetAbsMax() <= 5.0 * BlockCm) return;

    Lite = MakeShared<FBridgeGlassLiteCache>();
    Lite->Version = Revision;
    Lite->Mode = Mode;
    Lite->Data = MakeShared<FBridgeGlassLiteData, ESPMode::ThreadSafe>();
    auto& Data = *Lite->Data;
    Data.AbsoluteCm = AbsoluteCamera.GridSnap(8.0 * BlockCm);
    const FVector Center = Data.AbsoluteCm / BlockCm;
    const float Reach = Mode == 2 ? 48.f : 64.f;
    const FBox3f Bounds(FVector3f(-Reach), FVector3f(Reach));
    struct FNearby
    {
        FVector3f Offset;
        const TArray<FVolume>* Source;
        float Distance;
    };
    TArray<FNearby> Nearby;
    const FIntVector Middle(FMath::FloorToInt(-Center.Y / 16.), FMath::FloorToInt(Center.Z / 16.),
        FMath::FloorToInt(Center.X / 16.));
    const int32 Radius = int32(Reach) / 16 + 1;
    for (int32 Y = -Radius; Y <= Radius; ++Y)
    for (int32 Z = -Radius; Z <= Radius; ++Z)
    for (int32 X = -Radius; X <= Radius; ++X)
    {
        const FIntVector Key = Middle + FIntVector(X, Y, Z);
        const auto* Source = Sections.Find(Key);
        if (!Source) continue;
        const FVector3f Offset(BridgeWire::ToUnreal(Key) * 16.0 - Center);
        Nearby.Add({Offset, Source, (Offset + FVector3f(8,-8,8)).SizeSquared()});
    }
    Nearby.StableSort([](const FNearby& A, const FNearby& B) { return A.Distance < B.Distance; });
    constexpr int32 Limit = 16384;
    TArray<McGlassPlanes::FBoxTint> Boxes;
    const auto Transmit = [](float K) { return K < 0.f ? 0.f : FMath::Exp2(-K); };
    bool bClipped = false;
    for (const FNearby& Area : Nearby)
    {
        for (const FVolume& V : *Area.Source)
        {
            const FVector3f Lo = V.Min + Area.Offset, Hi = V.Max + Area.Offset;
            if (!Bounds.Intersect(FBox3f(Lo, Hi))) continue;
            if (Data.Vertices.Num() >= Limit * 3) { bClipped = true; break; }
            // A fixed one-block reference makes thin panes legible. No chord length calculation.
            const FVector3f T(Transmit(V.Extinction.X), Transmit(V.Extinction.Y), Transmit(V.Extinction.Z));
            Data.Vertices.Emplace(Lo, 0.f);
            Data.Vertices.Emplace(Hi, 0.f);
            Data.Vertices.Emplace(T, 0.f);
            if (Mode == 3) Boxes.Add({Lo, Hi, T});
        }
        if (bClipped) break;
    }
    if (Mode == 3) Lite->Windows.Build(Boxes);
    UE_LOG(LogMinecraftGlassLighting, Verbose, TEXT("GlassLite mode=%d proxies=%d clipped=%d revision=%llu"),
        Mode, Data.Vertices.Num()/3, int32(bClipped), Revision);
}

void FBridgeGlassLighting::PublishLite(const FVector& CameraCm, const FVector& OriginCm,
    const UDirectionalLightComponent& Sun, TConstArrayView<ULocalLightComponent*> Lights)
{
    const FVector RelativeCm = Lite->Data->AbsoluteCm - OriginCm;
    const FVector3f Dir = Sun.IsVisible() ? FVector3f(-Sun.GetForwardVector()).GetSafeNormal() : FVector3f::ZeroVector;
    TArray<FVector4f> Sources;
    if (Lite->Mode == 3)
    {
        const bool bMega = BridgeQuality::MegaLights();
        const auto Add = [&](const FVector& Pos, double Radius)
        {
            if ((Pos - CameraCm).SizeSquared() <= FMath::Square(32. * BlockCm))
                Sources.Emplace(FVector3f((Pos - RelativeCm) / BlockCm), float(Radius / BlockCm));
        };
        for (const FSphere& Light : ProjectedApiLights) Add(Light.Center, Light.W);
        for (const auto* Light : Lights)
            if (Light->Intensity > 0.f && Light->IsVisible() && Light->CastShadows &&
                !(bMega && Light->bAllowMegaLights) && Light->IsA<UPointLightComponent>())
                Add(Light->GetComponentLocation(), Light->AttenuationRadius);
        const FVector3f Eye((CameraCm - RelativeCm) / BlockCm);
        Sources.StableSort([Eye](const FVector4f& A, const FVector4f& B)
        {
            return (FVector3f(A) - Eye).SizeSquared() < (FVector3f(B) - Eye).SizeSquared();
        });
        if (Sources.Num() > 32) Sources.SetNum(32, EAllowShrinking::No);
    }
    const bool bNew = Lite->SentTo.Pin() != GlassSun;
    const bool bLocal = bNew || Sources != Lite->LastLights;
    if (!bLocal && Lite->LastSun == Dir && Lite->LastAnchor == RelativeCm) return;
    TArray<FVector4f> Meta;
    if (bLocal)
    {
        Meta.SetNumZeroed(66 * (Lite->Mode == 3 ? 36 : 2));
        TArray<McGlassPlanes::FLight, TInlineAllocator<32>> Candidates;
        for (const auto& Light : Sources) Candidates.Add({FVector3f(Light), Light.W});
        Meta[0].W = float(Lite->Windows.Pack(Candidates, Meta));
        UE_LOG(LogMinecraftGlassLighting, Verbose, TEXT("GlassLite mode=%d sources=%d planes=%d"),
            Lite->Mode, Sources.Num(), int32(Meta[0].W));
        Lite->LastLights = MoveTemp(Sources);
    }
    Lite->SentTo = GlassSun;
    Lite->LastSun = Dir;
    Lite->LastAnchor = RelativeCm;
    ENQUEUE_RENDER_COMMAND(PublishGlassLite)([State = GlassSun, Data = Lite->Data, Meta = MoveTemp(Meta),
        Dir, RelativeCm](FRHICommandListImmediate&) mutable
    {
        State->PublishLite(Data, MoveTemp(Meta), Dir, RelativeCm);
    });
}
