// Reflect the submitted sprites, never the weighted center of a cluster light.
// Copy only the strongest near-field quads, retaining UVs, tints and UV3 emission.
namespace BridgeParticleReflections
{
    constexpr int32 MaxQuads = 96;
    constexpr int32 MaxBatches = 4;
    constexpr int32 MaxRange = 13;
    struct FQuad
    {
        double Score;
        uint64 Key;
        int32 Start;
        bool operator<(const FQuad& Other) const
        {
            if (Score != Other.Score) return Score > Other.Score;
            return Key != Other.Key ? Key < Other.Key : Start < Other.Start;
        }
    };

    void Gather(const FProcMeshSection& Section, uint64 Key, const FVector& Eye, double RangeSquared,
        int32& Remaining, TArray<FQuad>& Quads)
    {
        if (BlendFlags(Key) & BridgeWire::ParticleNoDepthTest) return;
        const auto& Indices = Section.ProcIndexBuffer;
        const auto& Vertices = Section.ProcVertexBuffer;
        for (int32 I = 0; I + 5 < Indices.Num() && Remaining > 0; I += 6, --Remaining)
        {
            const uint32 Start = Indices[I];
            if (Start + 3u >= uint32(Vertices.Num()) || Indices[I+1] != Start+1 || Indices[I+2] != Start+2 ||
                Indices[I+3] != Start || Indices[I+4] != Start+2 || Indices[I+5] != Start+3) continue;
            const auto* V = Vertices.GetData() + Start;
            if (V->UV3.X < 192. / 255. || V->Color.A < 48) continue;
            const double D2 = FVector::DistSquared((V[0].Position + V[2].Position) * .5, Eye);
            if (D2 >= RangeSquared) continue;
            const double Area = FVector::CrossProduct(V[1].Position - V[0].Position, V[3].Position - V[0].Position).Size();
            const double Energy = V->UV3.X * V->Color.A * FMath::Max3(V->Color.R, V->Color.G, V->Color.B);
            if (Area > 1. && Energy > 0.) Quads.Add({Energy * FMath::Min(Area, 40000.) / (D2 + 10000.), Key, int32(Start)});
        }
    }

    void AppendQuad(FProcMeshSection& Out, const FProcMeshVertex* Source, uint8 Blend)
    {
        const uint32 Base = Out.ProcVertexBuffer.Num();
        for (int32 I = 0; I < 4; ++I)
        {
            FProcMeshVertex& Vertex = Out.ProcVertexBuffer.Add_GetRef(Source[I]);
            // Masked coverage samples the original alpha. Fade intrinsic emission
            // with blended vertex alpha, except for straight additive sprites.
            if (Blend == BridgeWire::BlendAlpha || Blend == BridgeWire::BlendAddAlpha)
                Vertex.UV3.X *= Vertex.Color.A / 255.;
            Out.SectionLocalBox += Vertex.Position;
        }
        Out.ProcIndexBuffer.Append({Base, Base+1, Base+2, Base, Base+2, Base+3});
    }
}

void FBridgeDynamicAssets::PresentParticleReflections(AActor& Host, const FVector& Eye, int32 Range, int32 Budget,
    TFunctionRef<UTexture2D*()> BlockAtlas, TFunctionRef<float()> PortalClock,
    TFunctionRef<void(UMaterialInstanceDynamic&,bool)> ApplyLightFallback)
{
    using namespace BridgeParticleReflections;
    const auto& Space = ReadSpace(BridgeWire::DynamicParticles);
    Budget = FMath::Clamp(Budget, 0, MaxBatches);
    Range = Budget ? FMath::Clamp(Range, 0, MaxRange) : 0;
    if (Space.Presented.IsEmpty())
    {
        // Removed draw components have already released their attached copies.
        bReflectedParticles = false;
        ParticleReflectionRange = INDEX_NONE;
        return;
    }
    if (ParticleReflectionBatch == Space.BatchFrames && ParticleReflectionBudget == Budget &&
        ParticleReflectionRange == Range && (!Range || FVector::DistSquared(Eye, ParticleReflectionEye) < 2500.)) return;
    bReflectedParticles = false;
    ParticleReflectionBatch = Space.BatchFrames;
    ParticleReflectionBudget = Budget;
    ParticleReflectionRange = Range;
    ParticleReflectionEye = Eye;

    TArray<FQuad> Quads;
    if (Range)
    {
        int32 Remaining = 4096;
        for (const auto& Draw : Space.Presented)
        {
            if (!Remaining) break;
            auto* Source = FindDraw(Draw.Key);
            if (!Source) continue;
            if (const auto* Section = Source->GetProcMeshSection(0))
                Gather(*Section, Draw.Key, Source->GetComponentTransform().InverseTransformPosition(Eye),
                    FMath::Square(Range * BridgeWire::BlockSize), Remaining, Quads);
        }
        Quads.Sort();
    }
    TMap<uint64, FProcMeshSection> Selected;
    int32 Count = 0;
    for (const FQuad& Quad : Quads)
    {
        if (Selected.Num() >= Budget && !Selected.Contains(Quad.Key)) continue;
        const auto* Section = FindDraw(Quad.Key)->GetProcMeshSection(0);
        AppendQuad(Selected.FindOrAdd(Quad.Key), Section->ProcVertexBuffer.GetData() + Quad.Start, BlendFlags(Quad.Key));
        if (++Count == MaxQuads) break;
    }
    for (const auto& Draw : Space.Presented)
    {
        auto* Source = FindDraw(Draw.Key);
        if (!Source) continue;
        const FProcMeshSection* Section = Selected.Find(Draw.Key);
        if (!Section)
        {
            RemoveReflectionMesh(Source);
            continue;
        }
        const uint64 Key = MaterialKey(BridgeWire::DynamicParticles, TextureId(Draw.Key),
            BridgeWire::DynamicWhite, BridgeWire::DynamicShaderStandard, BridgeWire::BlendMasked);
        auto* Material = GetDynamicMaterial(Host, Key, BlockAtlas, PortalClock, ApplyLightFallback);
        if (!ensureMsgf(Material, TEXT("Missing masked particle reflection material")))
        {
            RemoveReflectionMesh(Source);
            continue;
        }
        FBridgeDynamicReflectionMesh& Entry = ReflectionMeshes.FindOrAdd(Source);
        const bool bNew = !Entry.Mesh;
        if (bNew)
        {
            Entry.Mesh = NewObject<UProceduralMeshComponent>(&Host);
            Entry.Mesh->SetupAttachment(Source);
            Entry.Mesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
            Entry.Mesh->SetCastShadow(false);
            Entry.Mesh->SetReceivesDecals(false);
            Entry.Mesh->SetHiddenInGame(true);
            Entry.Mesh->SetAffectIndirectLightingWhileHidden(true);
            Entry.Mesh->SetVisibleInRayTracing(true);
        }
        Entry.Mesh->SetMaterial(0, Material);
        Entry.Mesh->SetProcMeshSection(0, *Section);
        if (bNew) Entry.Mesh->RegisterComponent();
        bReflectedParticles = true;
    }
}
