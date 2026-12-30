#include "BridgeDynamic.h"
#include "BridgeAdoptionTrace.h"

#include "BridgeQuality.h"
#include "BridgeShmProtocol.h"
#include "BridgeViewer.h"
#include "BridgeWaterParticles.h"

#include "Camera/CameraActor.h"
#include "Camera/CameraComponent.h"
#include "Engine/Texture2D.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "ProceduralMeshComponent.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#endif

DEFINE_LOG_CATEGORY_STATIC(LogMinecraftDynamic, Log, All);

BridgeDynamic::FLimits BridgeDynamic::Limits(int32 Space, uint64 Capabilities)
{
    using namespace BridgeWire;
    switch (Space)
    {
    case DynamicWorld:
        if (Capabilities & BridgeShm::CapExtendedDynamicLimits)
            return {ExtendedMaxDynamicWorldVertices, ExtendedMaxDynamicInstances, ExtendedMaxDynamicScale};
        return {MaxDynamicWorldVertices, MaxDynamicInstances, 16.0f};
    case DynamicParticles: return {MaxParticleVertices, MaxDynamicInstances, 16.0f};
    case DynamicLocalPlayer: return {MaxDynamicLocalPlayerVertices, MaxDynamicInstances, 16.0f};
    default: return {MaxDynamicHandVertices, MaxDynamicInstances, 16.0f};
    }
}

namespace
{
    using namespace BridgeWire;
    using namespace BridgeDynamic;

    FVector ToDynamicSpace(int32 Space, double X, double Y, double Z)
    {
        // View vertices use Minecraft's OpenGL camera basis (+X right, +Y up, -Z forward).
        return Space == DynamicHand ? FVector(-Z, X, Y) : ToUnreal(X, Y, Z);
    }

    bool Within(double Value, double Limit)
    {
        return FMath::Abs(Value) <= Limit;
    }

    bool ValidBlend(int32 Space, uint8 Blend)
    {
        if (Space != DynamicParticles)
        {
            const uint8 Emission = (Blend >> 1) & 7u;
            return Emission <= DynamicMaxEmission;
        }
        return (Blend & ~(ParticleBlendMask | ParticleNoDepthTest)) == 0 && (Blend & ParticleBlendMask) <= BlendAdd;
    }

    enum EDynamicBaseMaterial : int32
    {
        DynBaseMasked = 0,
        DynBaseTranslucent = 1,
        DynBaseHandMasked = 2,
        DynBaseTextMasked = 3,
        DynBaseHandTextMasked = 4,
        DynBaseEndPortal = 5,
        DynBaseAdditive = 6,
        DynBaseUnlitMasked = 7,
        DynBaseUnlitTranslucent = 8,
        DynBaseHandTranslucent = 9,
        DynBaseSubmergedItem = 10
    };

    static_assert(BridgeWire::MaxDynamicTextures + 2 <= 0x0fffu);

    uint64 MaterialKey(int32 Space, uint32 Texture, uint32 SecondaryTexture, uint8 ShaderKind, uint8 Blend)
    {
        return (uint64(ShaderKind) << 36) | (uint64(SecondaryTexture & 0x0fffu) << 24) |
            (uint64(Space & 0x0fu) << 20) | (uint64(Texture & 0x0fffu) << 8) | uint64(Blend);
    }

    uint32 SpaceId(uint64 Key)
    {
        return uint32((Key >> 20) & 0x0fu);
    }

    uint32 TextureId(uint64 Key)
    {
        return uint32((Key >> 8) & 0x0fffu);
    }

    uint32 SecondaryTextureId(uint64 Key)
    {
        return uint32((Key >> 24) & 0x0fffu);
    }

    uint8 ShaderKindId(uint64 Key)
    {
        return uint8((Key >> 36) & 0xffu);
    }

    uint8 BlendFlags(uint64 Key)
    {
        return uint8(Key & 0xffu);
    }

    bool UsesTexture(uint64 Key, uint32 Id)
    {
        return TextureId(Key) == Id || SecondaryTextureId(Key) == Id;
    }

    bool IsEndPortalShader(uint8 ShaderKind)
    {
        return ShaderKind == DynamicShaderEndPortal || ShaderKind == DynamicShaderEndGateway;
    }

    bool ShouldCastDynamicShadow(int32 Space, uint8 Blend, uint8 ShaderKind)
    {
        return ShaderKind == DynamicShaderStandard && Space != DynamicHand && Space != DynamicParticles &&
            (Blend & BlendAlpha) == 0 && (Blend & DynamicNoShadow) == 0;
    }

    enum class EDynamicReflection : uint8 { None, Source, MaskedCopy };

    EDynamicReflection DynamicReflection(uint64 Key)
    {
        const uint32 Space = SpaceId(Key);
        if (Space != DynamicWorld && Space != DynamicLocalPlayer) return EDynamicReflection::None;
        const uint8 Shader = ShaderKindId(Key);
        const uint8 Blend = BlendFlags(Key);
        if ((Blend & DynamicTextSurface) || (Shader != DynamicShaderStandard &&
            Shader != DynamicShaderSubmergedItem && Shader != DynamicShaderUnlit))
            return EDynamicReflection::None;
        if (!(Blend & BlendAlpha)) return EDynamicReflection::Source;

        // Opaque Lumen rays skip the translucent eye/energy overlay. Retain the original
        // UVs, alpha and emission in a masked hit material. Avoid turning arbitrary
        // translucent objects (e.g. invisible mobs) into solid silhouettes.
        const bool bEmitter = ((Blend >> 1) & 7u) != 0 || Shader == DynamicShaderUnlit;
        const bool bPlayerEquipment = Space == DynamicLocalPlayer && !(Blend & DynamicNoShadow);
        return bEmitter || bPlayerEquipment ? EDynamicReflection::MaskedCopy : EDynamicReflection::None;
    }

    bool CanTraceDynamicPart(bool bHardware, bool bReflections, bool bCastShadow, EDynamicReflection Reflection,
        int32 Range, int32 Parts, int32 Budget)
    {
        return bHardware && Range > 0 && Parts < Budget &&
            (bCastShadow || (bReflections && Reflection != EDynamicReflection::None));
    }

    void SelectReflectionInstances(const TArray<FInstance>& Instances, const FVector& Eye, double RangeSquared,
        TArray<FInstance>& Selected)
    {
        Selected.Reset();
        for (const FInstance& Instance : Instances)
        {
            if (FVector::DistSquared(Instance.Position, Eye) <= RangeSquared)
                Selected.Add(Instance);
        }
    }

    int32 DynamicSortPriority(int32 Space, uint8 Blend)
    {
        if (Space == DynamicParticles)
        {
            return (Blend & ParticleNoDepthTest) != 0 ? 1 : 0;
        }
        const int32 Base = Space == DynamicHand ? 10 : 0;
        return Base + int32((Blend >> DynamicSortLayerShift) & 3u);
    }

    void BuildIndices(TArray<int32>& Indices, int32 Topology, int32 Count)
    {
        if (Topology == 3)
        {
            Indices.Reserve(Count);
            for (int32 I = 0; I < Count; ++I)
            {
                Indices.Add(I);
            }
        }
        else if (Topology == 4)
        {
            Indices.Reserve(Count / 4 * 6);
            for (int32 I = 0; I < Count; I += 4)
            {
                Indices.Append({I, I + 1, I + 2, I, I + 2, I + 3});
            }
        }
        else
        {
            Indices.Reserve((Count - 2) * 3);
            for (int32 I = 2; I < Count; ++I)
            {
                if (Topology == 6)
                {
                    Indices.Append({0, I - 1, I});
                }
                else if ((I & 1) == 0)
                {
                    Indices.Append({I - 2, I - 1, I});
                }
                else
                {
                    Indices.Append({I - 1, I - 2, I});
                }
            }
        }
    }

    // The particle stream can contain unrelated single bubbles, fishing
    // particles and other atlases. Hold only a co-located, paired emission.
    struct FWaterBirthBurst
    {
        FBridgeWaterArrival Arrival;
        int32 Splashes = 0;
        int32 Bubbles = 0;

        bool Contains(const FVector& P) const
        {
            const FVector D = P - Arrival.Center;
            // Column heights and native fluid heights use different quantization.
            return FMath::Abs(D.Z) <= BridgeWire::BlockSize / 32.0 &&
                FMath::Max(FMath::Abs(D.X), FMath::Abs(D.Y)) <= Arrival.HalfWidth;
        }

        void Observe(const FVector& P, bool bBubble)
        {
            if (Contains(P)) ++(bBubble ? Bubbles : Splashes);
        }

        bool Waiting(const FVector& P) const
        {
            return Splashes >= 2 && Bubbles >= 2 && Contains(P);
        }
    };

    void UpdateComponent(UProceduralMeshComponent& Component, const FSpace& Space, const TArray<FInstance>& Instances,
        const FVector& Origin, bool bSetOrigin = true,
        TFunctionRef<bool(const FVector&, bool)> ReplacesParticle = [](const FVector&, bool) { return false; },
        TConstArrayView<FBridgeWaterArrival> Arrivals = {})
    {
        TArray<FVector> Positions;
        TArray<FVector> Normals;
        TArray<FVector2D> UVs;
        TArray<FVector2D> Light;
        TArray<FVector2D> Overlay;
        TArray<FVector2D> Glint;
        TArray<FColor> Colors;
        TArray<FProcMeshTangent> Tangents;
        TArray<int32> Indices;
        int32 VertexCount = 0;
        int32 IndexCount = 0;
        for (const FInstance& Instance : Instances)
        {
            const FMesh& Mesh = Space.Meshes.FindChecked(Instance.Mesh);
            VertexCount += Mesh.Vertices.Num();
            IndexCount += Mesh.Indices.Num();
        }
        Positions.Reserve(VertexCount);
        Normals.Reserve(VertexCount);
        UVs.Reserve(VertexCount);
        Light.Reserve(VertexCount);
        Overlay.Reserve(VertexCount);
        Glint.Reserve(VertexCount);
        Colors.Reserve(VertexCount);
        Tangents.Reserve(VertexCount);
        Indices.Reserve(IndexCount);
        for (const FInstance& Instance : Instances)
        {
            const FMesh& Mesh = Space.Meshes.FindChecked(Instance.Mesh);
            const int32 Base = Positions.Num();
            const FVector Offset = Instance.Position - Origin;
            for (const FVertex& Vertex : Mesh.Vertices)
            {
                Positions.Add(Instance.Rotation.RotateVector(FVector(Vertex.Position) * Instance.Scale) + Offset);
                const FVector Normal = Instance.Rotation.RotateVector(FVector(Vertex.Normal));
                Normals.Add(Normal);
                const FVector Axis = FMath::Abs(Normal.Z) < 0.9 ? FVector::UpVector : FVector::ForwardVector;
                Tangents.Emplace(FVector::CrossProduct(Axis, Normal).GetSafeNormal(), false);
                UVs.Emplace(Vertex.UV);
                Light.Emplace((Vertex.Light & 0x0f) / 15.0, (Vertex.Light >> 4) / 15.0);
                Overlay.Emplace((Vertex.Overlay & 0x0f) / 15.0, (Vertex.Overlay >> 4) < 8 ? 1.0 : 0.0);
                Glint.Emplace(Vertex.Glint / 255.0, 0.0);
                Colors.Add(Vertex.Color);
            }
            if (!Mesh.bWaterSprites)
            {
                for (int32 Index : Mesh.Indices) Indices.Add(Base + Index);
                continue;
            }
            // The particle snapshot may interleave atlas sprites of many types.
            // Keep ordering and vertex attributes intact for all surviving quads.
            check(Mesh.Indices.Num() == Mesh.Vertices.Num() / 4 * 6);
            const auto WaterMark = [&](int32 I) -> uint8
            {
                const uint8 Mark = Mesh.Vertices[I].Overlay;
                return (Mark == BridgeShm::SplashParticle || Mark == BridgeShm::BubbleParticle) &&
                    Mesh.Vertices[I + 1].Overlay == Mark && Mesh.Vertices[I + 2].Overlay == Mark &&
                    Mesh.Vertices[I + 3].Overlay == Mark ? Mark : 0;
            };
            const auto QuadCenter = [&](int32 I) -> FVector
            {
                const int32 J = Base + I;
                return Origin + .25 * (Positions[J] + Positions[J + 1] + Positions[J + 2] + Positions[J + 3]);
            };
            TArray<FWaterBirthBurst, TInlineAllocator<4>> Bursts;
            if (!Arrivals.IsEmpty())
            {
                for (const FBridgeWaterArrival& Arrival : Arrivals) Bursts.Add({Arrival});
                for (int32 I = 0; I < Mesh.Vertices.Num(); I += 4)
                {
                    const uint8 Mark = WaterMark(I);
                    if (!Mark) continue;
                    const FVector Center = QuadCenter(I);
                    for (FWaterBirthBurst& Burst : Bursts) Burst.Observe(Center, Mark == BridgeShm::BubbleParticle);
                }
            }
            for (int32 I = 0; I < Mesh.Vertices.Num(); I += 4)
            {
                if (const uint8 Mark = WaterMark(I))
                {
                    const FVector Center = QuadCenter(I);
                    const bool bCull = ReplacesParticle(Center, Mark == BridgeShm::BubbleParticle);
                    const bool bWait = !bCull && Bursts.ContainsByPredicate(
                        [&Center](const FWaterBirthBurst& B) { return B.Waiting(Center); });
#if !UE_BUILD_SHIPPING
                    static const bool bAuditSprites = FParse::Param(FCommandLine::Get(), TEXT("BridgeWaterSpriteTrace"));
                    UE_CLOG(bAuditSprites, LogMinecraftDynamic, Display, TEXT("WaterSprite kind=%u center=%s replaced=%d waiting=%d"),
                        uint32(Mark), *Center.ToString(), int32(bCull), int32(bWait));
#endif
                    if (bCull || bWait) continue;
                }
                for (int32 K = 0; K < 6; ++K) Indices.Add(Base + Mesh.Indices[I / 4 * 6 + K]);
            }
        }
        if (bSetOrigin)
        {
            Component.SetRelativeLocation(Origin);
        }
        if (Indices.IsEmpty())
        {
            Component.ClearMeshSection(0);
            return;
        }
        const FProcMeshSection* Existing = Component.GetProcMeshSection(0);
        if (Existing && Existing->ProcVertexBuffer.Num() == Positions.Num() &&
            Existing->ProcIndexBuffer.Num() == Indices.Num() &&
            FMemory::Memcmp(Existing->ProcIndexBuffer.GetData(), Indices.GetData(), Indices.Num() * sizeof(int32)) == 0)
        {
            Component.UpdateMeshSection(0, Positions, Normals, UVs, Light, Overlay, Glint, Colors, Tangents);
        }
        else
        {
            Component.CreateMeshSection(0, Positions, Indices, Normals, UVs, Light, Overlay, Glint, Colors, Tangents, false);
        }
    }
}

bool BridgeDynamic::FWorldPlayback::Advance(double SampleAt, double ReceivedAt, double Now)
{
    const bool bHasClock = SampleAt > 0;
    const double Source = bHasClock ? SampleAt : ReceivedAt;
    const double Gap = Source - PreviousSample;
    const bool bContinuous = PreviousSample > 0 && bHasClock == bTimed && Gap > 0 && Gap < 0.2 &&
        Now - Source < 0.2 && Now - Deadline < 0.2;
    // World capture targets 30 Hz. Cover a sampling interval and modest scheduling
    // jitter. Change the playout delay slowly so a late batch cannot stall the next one.
    const double Desired = FMath::Clamp(0.045 + (Now - Source), 0.045, 0.075);
    Delay = bContinuous ? Delay + FMath::Clamp((Desired - Delay) * 0.1, -0.001, 0.001) : Desired;
    if (bContinuous && LastPresentedAt > Deadline)
    {
        // The old endpoint was already held on screen. Spend up to the remaining
        // buffer budget on recovery instead of traversing the gap in one frame.
        const double Recovery = LastPresentedAt + Gap * 0.5 - Source;
        Delay = FMath::Max(Delay, FMath::Min(Recovery, 0.075));
    }
    const double Next = Source + Delay;
    const bool bOrdered = bContinuous && Next > Deadline;
    Deadline = Next;
    PreviousSample = Source;
    bTimed = bHasClock;
    return bOrdered;
}

void BridgeDynamic::FRigidMotion::Push(const FInstance& Pose, const FWorldPlayback& Clock, bool bContinuous)
{
    // Never charge time already spent holding the previous pose to the new segment.
    const double Start = FMath::Max(TargetAt, Clock.LastPresentedAt);
    if (bContinuous && Clock.Deadline > Start)
    {
        Count = FMath::Min(Count + 1, int32(UE_ARRAY_COUNT(History)));
        for (int32 I = Count - 1; I > 0; --I) History[I] = History[I - 1];
        History[0] = {To.Position, To.Rotation, To.Scale, Start};
    }
    else
    {
        Count = 0;
    }
    To = Pose;
    TargetAt = Clock.Deadline;
}

BridgeDynamic::FInstance BridgeDynamic::FRigidMotion::Sample(double Now) const
{
    if (!Count || Now >= TargetAt) return To;
    // Mesh lifetime belongs to the latest complete snapshot. Never resurrect
    // retired vertices when interpolating through an older root transform.
    FInstance Result = To;
    double End = TargetAt;
    for (int32 I = 0; I < Count; ++I)
    {
        const FPoseKey& Key = History[I];
        if (Now >= Key.At)
        {
            const double Alpha = (Now - Key.At) / (End - Key.At);
            Result.Position = FMath::Lerp(Key.Position, Result.Position, Alpha);
            Result.Rotation = FQuat::Slerp(Key.Rotation, Result.Rotation, Alpha);
            Result.Scale = FMath::Lerp(Key.Scale, Result.Scale, float(Alpha));
            break;
        }
        Result.Position = Key.Position;
        Result.Rotation = Key.Rotation;
        Result.Scale = Key.Scale;
        End = Key.At;
    }
    return Result;
}

void ABridgeViewer::LoadDynamicMaterials() { DynamicAssets.LoadMaterials(); }

void FBridgeDynamicAssets::LoadMaterials()
{
    static const TCHAR* Paths[] = {
        TEXT("/Game/Bridge/M_McDynamicMasked.M_McDynamicMasked"),
        TEXT("/Game/Bridge/M_McDynamicTranslucent.M_McDynamicTranslucent"),
        TEXT("/Game/Bridge/M_McDynamicHandMasked.M_McDynamicHandMasked"),
        TEXT("/Game/Bridge/M_McDynamicTextMasked.M_McDynamicTextMasked"),
        TEXT("/Game/Bridge/M_McDynamicHandTextMasked.M_McDynamicHandTextMasked"),
        TEXT("/Game/Bridge/M_McEndPortal.M_McEndPortal"),
        TEXT("/Game/Bridge/M_McDynamicAdditive.M_McDynamicAdditive"),
        TEXT("/Game/Bridge/M_McDynamicUnlitMasked.M_McDynamicUnlitMasked"),
        TEXT("/Game/Bridge/M_McDynamicUnlitTranslucent.M_McDynamicUnlitTranslucent")
    };
    for (const TCHAR* Path : Paths)
    {
        UMaterialInterface* Material = LoadObject<UMaterialInterface>(nullptr, Path);
        DynamicMaterialBases.Add(Material);
        if (Material)
        {
            Material->EnsureIsComplete();
        }
        else
        {
            UE_LOG(LogMinecraftDynamic, Error, TEXT("Could not load Minecraft dynamic material %s."), Path);
        }
    }
    // Optional translucent hand material with first-person dark-floor lift (falls back cleanly to DynBaseTranslucent).
    UMaterialInterface* HandTranslucent = LoadObject<UMaterialInterface>(nullptr,
        TEXT("/Game/Bridge/M_McDynamicHandTranslucent.M_McDynamicHandTranslucent"), nullptr, LOAD_NoWarn | LOAD_Quiet);
    if (HandTranslucent)
    {
        HandTranslucent->EnsureIsComplete();
    }
    DynamicMaterialBases.Add(HandTranslucent);
    UMaterialInterface* SubmergedItem = LoadObject<UMaterialInterface>(nullptr,
        TEXT("/Game/Bridge/M_McDynamicSubmergedItem.M_McDynamicSubmergedItem"));
    DynamicMaterialBases.Add(SubmergedItem);
    if (SubmergedItem)
    {
        SubmergedItem->EnsureIsComplete();
    }
    else
    {
        UE_LOG(LogMinecraftDynamic, Error, TEXT("Could not load the Minecraft submerged item material."));
    }
    // Two copies of the material modes, with normal depth testing and with depth testing disabled.
    const TCHAR* ParticleModes[] = {TEXT("Masked"), TEXT("Alpha"), TEXT("Additive"), TEXT("Premultiplied")};
    for (const TCHAR* Suffix : {TEXT(""), TEXT("Overlay")})
    {
        for (const TCHAR* Mode : ParticleModes)
        {
            const FString Name = FString::Printf(TEXT("M_McParticle%s%s"), Mode, Suffix);
            const FString Path = FString::Printf(TEXT("/Game/Bridge/%s.%s"), *Name, *Name);
            UMaterialInterface* Material = LoadObject<UMaterialInterface>(nullptr, *Path);
            ParticleMaterialBases.Add(Material);
            if (Material)
            {
                Material->EnsureIsComplete();
            }
            else
            {
                UE_LOG(LogMinecraftDynamic, Error, TEXT("Could not load Minecraft particle material %s."), *Path);
            }
        }
    }
}

bool ABridgeViewer::ApplyDynamicTextureRows(BridgeWire::FReader Reader, int32 Size)
{
    using namespace BridgeWire;
    if (Size < DynamicTextureHeaderBytes)
    {
        return false;
    }
    if (Reader.U32() != SceneState.Serial() || Height == 0)
    {
        return true;
    }
    const uint32 Id = Reader.U32();
    const int32 Width = Reader.U16();
    const int32 TexHeight = Reader.U16();
    const int32 First = Reader.U16();
    const int32 Rows = Reader.U16();
    if (Id <= DynamicBlockAtlas || Id >= MaxDynamicTextures + 2)
    {
        return false;
    }
    if (Size == DynamicTextureHeaderBytes && Width == 0 && TexHeight == 0 && First == 0 && Rows == 0)
    {
        return DynamicAssets.AbortTexture(Id);
    }
    const int64 PixelCount = int64(Width) * TexHeight;
    const int64 RowBytes = int64(Width) * Rows * 4;
    if (Width < 1 || Width > MaxAtlasEdge ||
        TexHeight < 1 || TexHeight > MaxAtlasEdge || PixelCount > MaxDynamicTexturePixels ||
        Rows < 1 || First + Rows > TexHeight || RowBytes > AtlasPacketBytes ||
        Size != DynamicTextureHeaderBytes + RowBytes)
    {
        return false;
    }
    return DynamicAssets.ApplyTextureRows(Id, Width, TexHeight, First, Rows, RowBytes, Reader.Data,
        [Id](uint64 Key, UMaterialInstanceDynamic* Material, UTexture2D* Texture)
        {
            const uint8 Kind = ShaderKindId(Key);
            if (TextureId(Key) == Id)
            {
                Material->SetTextureParameterValue(
                    IsEndPortalShader(Kind) ? TEXT("EndSkyTexture") : TEXT("DynamicTexture"), Texture);
            }
            if (SecondaryTextureId(Key) == Id && IsEndPortalShader(Kind))
            {
                Material->SetTextureParameterValue(TEXT("EndPortalTexture"), Texture);
            }
        }, [this, Id, Width, TexHeight]()
        {
            UE_CLOG(bTrace, LogMinecraftDynamic, Verbose, TEXT("Dynamic texture scene=%u id=%u %dx%d."),
                SceneState.Serial(), Id, Width, TexHeight);
        });
}

bool ABridgeViewer::ApplyDynamicTextureEvict(BridgeWire::FReader Reader, int32 Size)
{
    using namespace BridgeWire;
    if (Size != 2 * sizeof(uint32))
    {
        return false;
    }
    if (Reader.U32() != SceneState.Serial() || Height == 0)
    {
        return true;
    }
    const uint32 Id = Reader.U32();
    if (Id <= DynamicBlockAtlas || Id >= MaxDynamicTextures + 2)
    {
        return false;
    }
    return DynamicAssets.EvictTexture(Id, UsesTexture, SpaceId, [this, Id]()
        {
            UE_CLOG(bTrace, LogMinecraftDynamic, Verbose, TEXT("Dynamic texture evicted scene=%u id=%u pixels=%lld."),
                SceneState.Serial(), Id, DynamicAssets.TexturePixels());
        });
}

bool ABridgeViewer::ApplyDynamicMesh(BridgeWire::FReader Reader, int32 Size)
{
    using namespace BridgeWire;
    if (Size < DynamicMeshHeaderBytes)
    {
        return false;
    }
    if (Reader.U32() != SceneState.Serial() || Height == 0)
    {
        return true;
    }
    const uint8 Space = Reader.Byte();
    const uint32 Id = Reader.U32();
    const uint32 Texture = Reader.U32();
    const uint8 Blend = Reader.Byte();
    const uint8 WireTopology = Reader.Byte();
    const bool bParticleKinds = WireTopology == BridgeShm::ParticleKindQuads;
    if (bParticleKinds && (Space != DynamicParticles || !(DynamicCapabilities & BridgeShm::CapWaterParticleKinds)))
        return false;
    const uint8 Topology = bParticleKinds ? 4 : WireTopology;
    const uint32 Count = Reader.U32();
    if (Space >= DynamicSpaceCount || Id == 0 || Topology < 3 || Topology > 6 || !ValidBlend(Space, Blend) ||
        Count < 3 || Count > MaxDynamicPartVertices || (Topology <= 4 && Count % Topology != 0) ||
        (Texture == DynamicBlockAtlas && !AtlasAssets.Read(int32(ETerrainAtlas::Albedo)).IsComplete()) ||
        (Texture > DynamicBlockAtlas && !DynamicAssets.HasTexture(Texture)))
    {
        return false;
    }
    const int32 BaseSize = DynamicMeshHeaderBytes + int32(Count) * DynamicVertexBytes;
    const bool bHasSpecialExt = Size == BaseSize + DynamicMeshSpecialExtBytes;
    if (Size != BaseSize && !bHasSpecialExt)
    {
        return false;
    }
    uint8 ShaderKind = DynamicShaderStandard;
    uint32 SecondaryTexture = DynamicWhite;
    if (bHasSpecialExt)
    {
        ShaderKind = Reader.Byte();
        SecondaryTexture = Reader.U32();
        if (Space == DynamicParticles || ShaderKind > DynamicShaderMax ||
            (ShaderKind == DynamicShaderSubmergedItem && (Space != DynamicWorld || (Blend & BlendAlpha) != 0 ||
                SecondaryTexture != DynamicWhite || !(DynamicCapabilities & BridgeShm::CapWaterBodies))) ||
            (SecondaryTexture == DynamicBlockAtlas && !AtlasAssets.Read(int32(ETerrainAtlas::Albedo)).IsComplete()) ||
            (SecondaryTexture > DynamicBlockAtlas && !DynamicAssets.HasTexture(SecondaryTexture)))
        {
            return false;
        }
    }
    const auto Limits = BridgeDynamic::Limits(Space, DynamicCapabilities);
    if (!DynamicAssets.CanAddMesh(Space, Id, int32(Count), Limits.Instances, Limits.Vertices))
    {
        return false;
    }
    BridgeDynamic::FMesh Mesh;
    Mesh.MaterialKey = MaterialKey(Space, Texture, SecondaryTexture, ShaderKind, Blend);
    Mesh.Vertices.Reserve(Count);
    const float PositionLimit = Space == DynamicParticles ? MaxParticleLocalPosition : 128.0f;
    for (uint32 I = 0; I < Count; ++I)
    {
        const float X = Reader.Float();
        const float Y = Reader.Float();
        const float Z = Reader.Float();
        const float U = Reader.Float();
        const float V = Reader.Float();
        const uint8 R = Reader.Byte();
        const uint8 G = Reader.Byte();
        const uint8 B = Reader.Byte();
        const uint8 A = Reader.Byte();
        const int8 Nx = int8(Reader.Byte());
        const int8 Ny = int8(Reader.Byte());
        const int8 Nz = int8(Reader.Byte());
        const uint8 Light = Reader.Byte();
        const uint8 Overlay = Reader.Byte();
        if (bParticleKinds && (Overlay == BridgeShm::SplashParticle || Overlay == BridgeShm::BubbleParticle))
            Mesh.bWaterSprites = true;
        const uint8 Glint = Reader.Byte();
        if (!Within(X, PositionLimit) || !Within(Y, PositionLimit) || !Within(Z, PositionLimit) ||
            !Within(U, 1024) || !Within(V, 1024))
        {
            return false;
        }
        const FVector Normal = ToDynamicSpace(Space, Nx, Ny, Nz).GetSafeNormal(UE_SMALL_NUMBER, FVector::UpVector);
        const FVector3f Position(ToDynamicSpace(Space, X, Y, Z) * BlockSize);
        Mesh.Bounds += Position;
        Mesh.Vertices.Add({Position, FVector3f(Normal), FVector2f(U, V), FColor(R, G, B, A), Light, Overlay, Glint});
    }
    BuildIndices(Mesh.Indices, Topology, Count);
    DynamicAssets.AddMesh(Space, Id, MoveTemp(Mesh), int32(Count));
    return true;
}

bool ABridgeViewer::ApplyInstanceBatch(BridgeWire::FReader Reader, int32 Size)
{
    using namespace BridgeWire;
    if (Size < DynamicBatchHeaderBytes)
    {
        return false;
    }
    if (Reader.U32() != SceneState.Serial() || Height == 0)
    {
        return true;
    }
    const uint8 Space = Reader.Byte();
    const float Fov = Reader.Float();
    const int32 Count = Reader.U16();
    const auto Limits = BridgeDynamic::Limits(Space, DynamicCapabilities);
    const int32 BaseBytes = DynamicBatchHeaderBytes + Count * DynamicInstanceBytes;
    const bool bTimed = (DynamicCapabilities & BridgeShm::CapFrameTiming) && Size == BaseBytes + FBridgePerfCommand::StampBytes;
    if (Space >= DynamicSpaceCount || Count > Limits.Instances ||
        (!bTimed && Size != BaseBytes) ||
        (Space == DynamicHand ? !(Fov > 0.1f && Fov < 179.0f) : Fov != 0.0f))
    {
        return false;
    }
    const auto& State = DynamicAssets.ReadSpace(Space);
    BridgeDynamic::FBatch Batch;
    Batch.VerticalFov = Fov;
    Batch.ReceivedAt = FPlatformTime::Seconds();
    Batch.Instances.Reserve(Count);
    TSet<uint32> Referenced;
    TSet<uint32> TrackedParts;
    int32 RenderVertices = 0;
    for (int32 I = 0; I < Count; ++I)
    {
        const uint32 Id = Reader.U32();
        const uint32 PartId = Reader.U32();
        const double X = Reader.Double();
        const double Y = Reader.Double();
        const double Z = Reader.Double();
        const float Qx = Reader.Float();
        const float Qy = Reader.Float();
        const float Qz = Reader.Float();
        const float Qw = Reader.Float();
        const float Scale = Reader.Float();
        const auto* Mesh = State.Meshes.Find(Id);
        const double Limit = Space == DynamicWorld || Space == DynamicParticles ? MaxBlockCoordinate : 128.0;
        float LengthSq = Qx * Qx + Qy * Qy + Qz * Qz + Qw * Qw;
        if (!Mesh || (PartId && (Space != DynamicWorld || PartId == BridgeDynamic::BakedPoseFlag || TrackedParts.Contains(PartId))) ||
            !Within(X, Limit) || !Within(Y, Limit) || !Within(Z, Limit) ||
            !Within(LengthSq - 1.0f, 0.01f) || !Limits.AcceptsScale(Scale))
        {
            return false;
        }
        RenderVertices += Mesh->Vertices.Num();
        if (RenderVertices > Limits.Vertices)
        {
            return false;
        }
        // Both basis changes are reflections. A quaternion's vector part transforms as an axial vector.
        const FVector Q = -ToDynamicSpace(Space, Qx, Qy, Qz);
        Batch.Instances.Add({Id, PartId, ToDynamicSpace(Space, X, Y, Z) * BlockSize,
            FQuat(Q.X, Q.Y, Q.Z, Qw).GetNormalized(), Scale});
        if (PartId)
        {
            TrackedParts.Add(PartId);
        }
        Referenced.Add(Id);
    }
    if (bTimed) Batch.CaptureStamp = PerfCapture.ReadStamp(Reader, Space == DynamicWorld ? &Batch.SampleAt : nullptr);
    DynamicAssets.ReplaceBatch(Space, MoveTemp(Batch), Referenced,
        [this, Space, Count](const BridgeDynamic::FBatch& Incoming, const BridgeDynamic::FBatch* Previous)
        {
            if (Space == BridgeWire::DynamicWorld && PerfCapture.Tracks(Incoming.CaptureStamp))
                PerfCapture.Mark(FBridgePerfCommand::EStage::WorldReceived, SceneState.Serial(), Incoming.CaptureStamp.Counter, Count);
            if (Space == BridgeWire::DynamicWorld && Previous && PerfCapture.Tracks(Previous->CaptureStamp))
                PerfCapture.Mark(FBridgePerfCommand::EStage::WorldReplaced, SceneState.Serial(), Previous->CaptureStamp.Counter, Incoming.CaptureStamp.Counter);
        });
    return true;
}

UMaterialInstanceDynamic* FBridgeDynamicAssets::GetDynamicMaterial(AActor& Host, uint64 Key,
    TFunctionRef<UTexture2D*()> BlockAtlas, TFunctionRef<float()> PortalClock,
    TFunctionRef<void(UMaterialInstanceDynamic&,bool)> ApplyLightFallback)
{
    if (UMaterialInstanceDynamic* Existing = FindMaterial(Key))
    {
        return Existing;
    }
    using namespace BridgeWire;
    const uint32 Space = SpaceId(Key);
    const uint8 RawBlend = BlendFlags(Key);
    const uint8 ShaderKind = ShaderKindId(Key);
    const uint32 Blend = Space == DynamicParticles ? (RawBlend & ParticleBlendMask) : (RawBlend & BlendAlpha);
    const bool bOverlay = Space == DynamicParticles && (RawBlend & ParticleNoDepthTest) != 0;
    const int32 ParticleMode = Blend == BlendAdd ? BlendAddAlpha : Blend;
    const bool bHasHandTranslucent = DynamicMaterialBases.IsValidIndex(DynBaseHandTranslucent) &&
        DynamicMaterialBases[DynBaseHandTranslucent] != nullptr;
    int32 DynamicMode = Blend == BlendAlpha
        ? (Space == DynamicHand && bHasHandTranslucent ? DynBaseHandTranslucent : DynBaseTranslucent)
        : (Space == DynamicHand ? DynBaseHandMasked : DynBaseMasked);
    if (Space != DynamicParticles)
    {
        if (IsEndPortalShader(ShaderKind))
        {
            if (DynamicMaterialBases.IsValidIndex(DynBaseEndPortal) && DynamicMaterialBases[DynBaseEndPortal])
            {
                DynamicMode = DynBaseEndPortal;
            }
        }
        else if (ShaderKind == DynamicShaderAdditive)
        {
            if (DynamicMaterialBases.IsValidIndex(DynBaseAdditive) && DynamicMaterialBases[DynBaseAdditive])
            {
                DynamicMode = DynBaseAdditive;
            }
        }
        else if (ShaderKind == DynamicShaderUnlit)
        {
            const int32 Preferred = Blend == BlendAlpha ? DynBaseUnlitTranslucent : DynBaseUnlitMasked;
            if (DynamicMaterialBases.IsValidIndex(Preferred) && DynamicMaterialBases[Preferred])
            {
                DynamicMode = Preferred;
            }
        }
        else if (ShaderKind == DynamicShaderSubmergedItem)
        {
            DynamicMode = DynBaseSubmergedItem;
        }
        else if (Blend == BlendMasked && (RawBlend & DynamicTextSurface) != 0)
        {
            const int32 Preferred = Space == DynamicHand ? DynBaseHandTextMasked : DynBaseTextMasked;
            if (DynamicMaterialBases.IsValidIndex(Preferred) && DynamicMaterialBases[Preferred])
            {
                DynamicMode = Preferred;
            }
        }
    }
    UMaterialInterface* MaterialBase = Space == DynamicParticles
        ? ParticleMaterialBases[ParticleMode + (bOverlay ? 4 : 0)] : DynamicMaterialBases[DynamicMode];
    if (!MaterialBase)
    {
        return nullptr;
    }
    auto* Material = UMaterialInstanceDynamic::Create(MaterialBase, &Host);
    auto ResolveTexture = [this, &BlockAtlas](uint32 Id) -> UTexture2D*
    {
        if (Id == BridgeWire::DynamicWhite)
        {
            return nullptr;
        }
        return Id == BridgeWire::DynamicBlockAtlas
            ? BlockAtlas()
            : FindTexture(Id);
    };
    const uint32 Id = TextureId(Key);
    const uint32 SecondaryId = SecondaryTextureId(Key);
    if (IsEndPortalShader(ShaderKind) && DynamicMode == DynBaseEndPortal)
    {
        if (UTexture2D* SkyTex = ResolveTexture(Id))
        {
            Material->SetTextureParameterValue(TEXT("EndSkyTexture"), SkyTex);
        }
        if (UTexture2D* PortalTex = ResolveTexture(SecondaryId))
        {
            Material->SetTextureParameterValue(TEXT("EndPortalTexture"), PortalTex);
        }
        Material->SetScalarParameterValue(TEXT("PortalLayers"),
            ShaderKind == DynamicShaderEndGateway ? 16.0f : 15.0f);
        Material->SetScalarParameterValue(TEXT("PortalTime"), PortalClock());
        AddMaterial(Key, Material);
        return Material;
    }
    if (ShaderKind == DynamicShaderStandard || ShaderKind == DynamicShaderSubmergedItem)
    {
        ApplyLightFallback(*Material, Space == DynamicParticles);
        if (Space != DynamicParticles)
        {
            Material->SetScalarParameterValue(TEXT("BlockEmissionMode"), float((RawBlend >> 1) & 7u));
        }
    }
    if (Space == DynamicParticles && Blend == BlendAdd)
    {
        Material->SetScalarParameterValue(TEXT("AdditiveUsesAlpha"), 0.0f);
    }
    if (UTexture2D* Texture = ResolveTexture(Id))
    {
        Material->SetTextureParameterValue(TEXT("DynamicTexture"), Texture);
        if (Id == BridgeWire::DynamicBlockAtlas)
        {
            Material->SetScalarParameterValue(TEXT("PointSampleBlockAtlas"), 1.0f);
        }
    }
    AddMaterial(Key, Material);
    return Material;
}

void ABridgeViewer::UpdateDynamicLighting()
{
    DynamicAssets.UpdateLighting([this](UMaterialInstanceDynamic& Material, bool Packed)
    {
        ApplyLightFallback(Material, Packed);
    });
}

void FBridgeDynamicAssets::UpdateLighting(TFunctionRef<void(UMaterialInstanceDynamic&,bool)> ApplyLightFallback)
{
    VisitMaterials([&ApplyLightFallback](uint64 Key, UMaterialInstanceDynamic* Material)
    {
        const uint8 Shader = ShaderKindId(Key);
        if (Shader == BridgeWire::DynamicShaderStandard || Shader == BridgeWire::DynamicShaderSubmergedItem)
        {
            ApplyLightFallback(*Material, SpaceId(Key) == BridgeWire::DynamicParticles);
        }
    });
}

void ABridgeViewer::PresentDynamicMeshes()
{
    TRACE_CPUPROFILER_EVENT_SCOPE(MinecraftDynamicMeshes);
    using namespace BridgeWire;
    using namespace BridgeDynamic;
    if (!Camera || CameraPose.Frames() == 0)
    {
        return;
    }
    DynamicAssets.UpdatePortalTime([this]() { return WeatherSim.Climate.Clock(); });
    DynamicAssets.PresentMeshes(*this, *Camera, LocalPlayerView, HandVerticalFov, PerfCapture, bTrace,
        [this]() { return SceneState.Serial(); },
        [this]() { return AtlasAssets.Texture(int32(BridgeWire::ETerrainAtlas::Albedo)); },
        [this]() { return WeatherSim.Climate.Clock(); },
        [this](UMaterialInstanceDynamic& Material, bool Packed) { ApplyLightFallback(Material, Packed); },
        [this]() { return HandRoot ? HandRoot.Get() : static_cast<USceneComponent*>(Camera->GetCameraComponent()); },
        [this]() { return LocalPlayerRoot.Get(); },
        [this](bool bFirstPerson)
        {
            return ((bFirstPerson && (!bHasVisualEffects || bVisualHandsVisible)) ||
                bVisualItemActivationActive) && !IsShotHideHand();
        },
        [this](bool bFirstPerson) { return bFirstPerson && !bAllowFirstPersonLocalPlayer; },
        [this](const FVector& Center, bool bBubble)
        {
            return WaterParticles && WaterParticles->ReplacesParticle(Center, bBubble);
        }, WaterParticles ? WaterParticles->Arrivals() : TConstArrayView<FBridgeWaterArrival>());
}

void FBridgeDynamicAssets::UpdatePortalTime(TFunctionRef<float()> PortalClock)
{
    VisitMaterials([&PortalClock](uint64 Key, UMaterialInstanceDynamic* Material)
    {
        if (IsEndPortalShader(ShaderKindId(Key)))
        {
            Material->SetScalarParameterValue(TEXT("PortalTime"), PortalClock());
        }
    });
}

#include "BridgeParticleReflections.inl"

void FBridgeDynamicAssets::PresentMeshes(AActor& Host, ACameraActor& Camera, BridgeWire::ELocalPlayerView LocalPlayerView,
    float& HandVerticalFov, FBridgePerfCommand& PerfCapture, const bool& bTrace,
    TFunctionRef<uint32()> SceneSerial,
    TFunctionRef<UTexture2D*()> BlockAtlas, TFunctionRef<float()> PortalClock,
    TFunctionRef<void(UMaterialInstanceDynamic&,bool)> ApplyLightFallback,
    TFunctionRef<USceneComponent*()> GetHandParent,
    TFunctionRef<USceneComponent*()> GetLocalPlayerRoot,
    TFunctionRef<bool(bool)> ShowHand, TFunctionRef<bool(bool)> HideLocalPlayer,
    TFunctionRef<bool(const FVector&, bool)> ReplacesWaterParticle,
    TConstArrayView<FBridgeWaterArrival> Arrivals)
{
    using namespace BridgeWire;
    using namespace BridgeDynamic;
    const double Now = FPlatformTime::Seconds();
    const bool bHardware = BridgeQuality::HardwareLighting();
    const bool bPlayerPresent = LocalPlayerView != ELocalPlayerView::None;
    const bool bFirstPerson = LocalPlayerView == ELocalPlayerView::FirstPerson;
    int32 RigidUploads = 0;
    int32 RigidTransformUpdates = 0;
    for (int32 Space = 0; Space < DynamicSpaceCount; ++Space)
    {
        auto& State = Scene.PresentSpace(Space);
        if (!State.Pending)
        {
            continue;
        }
        if (Space == DynamicWorld && PerfCapture.IsCapturing())
        {
            PerfCapture.PresentWorld(SceneSerial(), State.BatchFrames, State.Pending->CaptureStamp);
        }
        const bool bHand = Space == DynamicHand;
        const bool bLocalPlayer = Space == DynamicLocalPlayer;
        const bool bParticles = Space == DynamicParticles;
        if (bHand)
        {
            HandVerticalFov = State.Pending->VerticalFov;
        }
        TMap<uint64, TArray<FInstance>> Draws;
        TSet<uint32> ReferencedRigid;
        State.PartOrder.Reset();
        const bool bContinuous = Space == DynamicWorld &&
            State.Playback.Advance(State.Pending->SampleAt, State.Pending->ReceivedAt, Now);
        State.LastBatchAt = State.Pending->ReceivedAt;
        State.PresentedScene = SceneSerial();
        for (const FInstance& Instance : State.Pending->Instances)
        {
            const uint64 Key = State.Meshes.FindChecked(Instance.Mesh).MaterialKey;
            if (Instance.PartId == 0)
            {
                Draws.FindOrAdd(Key).Add(Instance);
                continue;
            }
            const uint32 Part = Instance.PartId;
            UProceduralMeshComponent* Component = FindRigid(Part);
            const bool bNew = !Component;
            const uint8 RawBlend = BlendFlags(Key);
            const uint8 ShaderKind = ShaderKindId(Key);
            const bool bCastShadow = ShouldCastDynamicShadow(Space, RawBlend, ShaderKind);
            const int32 SortPriority = DynamicSortPriority(Space, RawBlend);
            if (bNew)
            {
                UMaterialInstanceDynamic* Material = GetDynamicMaterial(Host, Key, BlockAtlas, PortalClock, ApplyLightFallback);
                if (!Material)
                {
                    continue;
                }
                Component = NewObject<UProceduralMeshComponent>(&Host);
                Component->SetupAttachment(Host.GetRootComponent());
                Component->SetCollisionEnabled(ECollisionEnabled::NoCollision);
                Component->SetCastShadow(bCastShadow);
                Component->bCastContactShadow = bCastShadow;
                Component->SetVisibleInRayTracing(false);
                if (ShaderKind != DynamicShaderStandard)
                {
                    Component->SetReceivesDecals(false);
                }
                if (SortPriority != 0)
                {
                    Component->SetTranslucentSortPriority(SortPriority);
                }
                Component->SetMaterial(0, Material);
                AddRigid(Part, Component);
            }
            ReferencedRigid.Add(Part);
            State.PartOrder.Add(Part);
            FRigidMotion* Existing = State.Rigid.Find(Part);
            if (!Existing || Existing->To.Mesh != Instance.Mesh || Existing->MaterialKey != Key)
            {
                // Upload one part in local coordinates. A transform-only snapshot never touches its vertices.
                const FInstance Local{Instance.Mesh, Part, FVector::ZeroVector, FQuat::Identity, 1.0f};
                UpdateComponent(*Component, State, {Local}, FVector::ZeroVector, false);
                Component->SetCastShadow(bCastShadow);
                Component->bCastContactShadow = bCastShadow;
                Component->SetReceivesDecals(ShaderKind == DynamicShaderStandard);
                Component->SetTranslucentSortPriority(SortPriority);
                Component->SetMaterial(0, GetDynamicMaterial(Host, Key, BlockAtlas, PortalClock, ApplyLightFallback));
                ++RigidUploads;
            }
            const bool bDisplaced = Existing &&
                FVector::DistSquared(Existing->To.Position, Instance.Position) > FMath::Square(4.0 * BlockSize);
            // Animated meshes can replace their vertices while their world-space root continues to interpolate.
            State.RigidSnaps += bDisplaced;
            FRigidMotion& Motion = Existing ? *Existing : State.Rigid.Add(Part);
            Motion.Push(Instance, State.Playback, Existing && bContinuous && !bDisplaced);
            Motion.MaterialKey = Key;
            if (bNew)
            {
                Component->SetRelativeTransform(FTransform(Instance.Rotation, Instance.Position, FVector(Instance.Scale)));
                Component->RegisterComponent();
                BridgeAdoptionTrace::Record(SceneSerial(), TEXT("part"), Part, TEXT("add"));
            }
        }
        if (Space == DynamicWorld)
        {
            RemoveUnreferencedRigid(ReferencedRigid, SceneSerial());
        }
        for (const auto& Previous : State.Presented)
        {
            if (!Draws.Contains(Previous.Key))
            {
                if (UProceduralMeshComponent* Component = FindDraw(Previous.Key))
                {
                    RemoveReflectionMesh(Component);
                    Component->DestroyComponent();
                    RemoveDraw(Previous.Key);
                }
            }
        }
        for (const auto& Draw : Draws)
        {
            const TArray<FInstance>* Previous = State.Presented.Find(Draw.Key);
            if (Previous && *Previous == Draw.Value)
            {
                continue;
            }
            UProceduralMeshComponent* Component = FindDraw(Draw.Key);
            if (!Component)
            {
                UMaterialInstanceDynamic* Material = GetDynamicMaterial(Host, Draw.Key, BlockAtlas, PortalClock, ApplyLightFallback);
                if (!Material)
                {
                    continue;
                }
                const uint8 DrawBlend = BlendFlags(Draw.Key);
                const uint8 DrawShader = ShaderKindId(Draw.Key);
                const bool bCastShadow = ShouldCastDynamicShadow(Space, DrawBlend, DrawShader);
                const int32 SortPriority = DynamicSortPriority(Space, DrawBlend);
                Component = NewObject<UProceduralMeshComponent>(&Host);
                USceneComponent* HandParent = GetHandParent();
                USceneComponent* Parent = bHand ? HandParent : Host.GetRootComponent();
                Component->SetupAttachment(bLocalPlayer ? GetLocalPlayerRoot() : Parent);
                Component->SetCollisionEnabled(ECollisionEnabled::NoCollision);
                Component->SetCastShadow(bCastShadow);
                Component->bCastContactShadow = bCastShadow;
                Component->SetVisibleInRayTracing(false);
                Component->SetMaterial(0, Material);
                if (bParticles || DrawShader != DynamicShaderStandard)
                {
                    Component->SetReceivesDecals(false);
                }
                if (SortPriority != 0)
                {
                    Component->SetTranslucentSortPriority(SortPriority);
                }
                if (bHand)
                {
                    const bool bShowHand = ShowHand(bFirstPerson);
                    Component->SetFirstPersonPrimitiveType(EFirstPersonPrimitiveType::FirstPerson);
                    Component->SetBoundsScale(3.0f);
                    Component->SetVisibility(bShowHand);
                }
                if (bLocalPlayer)
                {
                    const bool bHideLocalPlayer = HideLocalPlayer(bFirstPerson);
                    Component->SetCastHiddenShadow(bHideLocalPlayer && Component->CastShadow);
                    Component->SetHiddenInGame(bHideLocalPlayer);
                    Component->SetVisibility(bPlayerPresent);
                }
                Component->RegisterComponent();
                AddDraw(Draw.Key, Component);
            }
            const FVector Origin = Space == DynamicWorld || bParticles
                ? Draw.Value[0].Position.GridSnap(16.0 * BlockSize) : FVector::ZeroVector;
            UpdateComponent(*Component, State, Draw.Value, Origin, true, ReplacesWaterParticle, Arrivals);
        }
        const int32 InstanceCount = State.Pending->Instances.Num();
        if (Space == DynamicWorld && PerfCapture.Tracks(State.Pending->CaptureStamp))
        {
            const uint64 CaptureCounter = State.Pending->CaptureStamp.Counter;
            PerfCapture.Mark(FBridgePerfCommand::EStage::WorldApplied, SceneSerial(), CaptureCounter, InstanceCount);
            for (int32 Index = 0; Index < FMath::Min(InstanceCount, 8); ++Index)
            {
                const FInstance& Instance = State.Pending->Instances[Index];
                const bool bAdopted = Instance.PartId ? ReferencedRigid.Contains(Instance.PartId) :
                    HasDraw(State.Meshes.FindChecked(Instance.Mesh).MaterialKey);
                PerfCapture.Mark(bAdopted ? FBridgePerfCommand::EStage::WorldInstanceAdopted :
                    FBridgePerfCommand::EStage::WorldInstanceMissing, SceneSerial(), CaptureCounter, Index);
            }
        }
        if (bParticles && bTrace && ((InstanceCount == 0) != (State.LastInstances == 0) ||
            (InstanceCount > 0 && Now >= State.NextRigidTrace)))
        {
            UE_LOG(LogMinecraftDynamic, Display,
                TEXT("ParticleBatch scene=%u draws=%d meshes=%d vertices=%d snapshot=%u."),
                SceneSerial(), Draws.Num(), InstanceCount, State.ResidentVertices, State.BatchFrames);
            State.NextRigidTrace = Now + 1.0;
        }
        State.LastInstances = InstanceCount;
        State.Pending.Reset();
        State.Presented = MoveTemp(Draws);
    }
    auto& World = Scene.PresentSpace(DynamicWorld);
    int32 RayTracingParts = 0;
    const int32 BaseTraceRange = BridgeQuality::DynamicRayRange();
    const int32 RayTracingBudget = BridgeQuality::DynamicRayBudget();
    const bool bHardwareReflections = bHardware && BridgeQuality::HardwareReflectionsEnabled();
    const FVector Eye = Camera.GetActorLocation();
    bReflectedEmission = false;
    const auto PresentTrace = [&](UProceduralMeshComponent* Source, uint64 Key, EDynamicReflection Mode,
        const TArray<FInstance>& Instances, const FVector& Origin)
    {
        bReflectedEmission |= bHardwareReflections && Mode != EDynamicReflection::None &&
            (((BlendFlags(Key) >> 1) & 7u) != 0 || ShaderKindId(Key) == DynamicShaderUnlit);
        Source->SetVisibleInRayTracing(Mode == EDynamicReflection::Source);
        if (Mode != EDynamicReflection::MaskedCopy)
        {
            RemoveReflectionMesh(Source);
            return Mode == EDynamicReflection::Source;
        }

        // Use the ordinary dynamic material cache so texture replacement, light
        // updates and eviction see exactly the same texture IDs as the visible mesh.
        const uint64 MaskedKey = Key & ~uint64(BlendAlpha);
        UMaterialInstanceDynamic* Material = GetDynamicMaterial(Host, MaskedKey, BlockAtlas, PortalClock, ApplyLightFallback);
        if (!ensureMsgf(Material, TEXT("Missing masked dynamic reflection material for key %llu"), MaskedKey))
        {
            RemoveReflectionMesh(Source);
            return false;
        }
        FBridgeDynamicReflectionMesh& Entry = ReflectionMeshes.FindOrAdd(Source);
        const bool bCreate = !Entry.Mesh;
        if (bCreate)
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
        if (bCreate || Entry.Origin != Origin || Entry.Instances != Instances)
        {
            UpdateComponent(*Entry.Mesh, ReadSpace(SpaceId(Key)), Instances, Origin, false);
            Entry.Instances = Instances;
            Entry.Origin = Origin;
        }
        if (bCreate) Entry.Mesh->RegisterComponent();
        return true;
    };

    const bool bHideLocalPlayer = HideLocalPlayer(bFirstPerson);
    // Keep world shadow casters first when the camera is inside the player.
    // The FOV-scaled DynamicHand view model never enters the ray tracing scene.
    for (bool bShadowPass : { true, false })
    {
        for (const auto& Draw : ReadSpace(DynamicLocalPlayer).Presented)
        {
            UProceduralMeshComponent* Component = FindDraw(Draw.Key);
            if (!Component || bool(Component->CastShadow) != bShadowPass) continue;
            Component->SetCastHiddenShadow(bHideLocalPlayer && bShadowPass);
            Component->SetHiddenInGame(bHideLocalPlayer);
            Component->SetVisibility(bPlayerPresent);
            const EDynamicReflection Representation = DynamicReflection(Draw.Key);
            const bool bTracePlayer = bPlayerPresent && CanTraceDynamicPart(bHardware, bHardwareReflections,
                bShadowPass, Representation, BaseTraceRange, RayTracingParts, RayTracingBudget);
            const EDynamicReflection Mode = bTracePlayer ? Representation : EDynamicReflection::None;
            // UE's hidden-shadow bit only permits shadow rays. Hidden geometry
            // also needs indirect visibility to receive the reflection ray mask.
            Component->SetAffectIndirectLightingWhileHidden(bHideLocalPlayer && bHardwareReflections &&
                Mode == EDynamicReflection::Source);
            RayTracingParts += PresentTrace(Component, Draw.Key, Mode, Draw.Value, FVector::ZeroVector);
        }
    }
    const bool bShowHand = ShowHand(bFirstPerson);
    for (const auto& Draw : ReadSpace(DynamicHand).Presented)
    {
        if (UProceduralMeshComponent* Component = FindDraw(Draw.Key))
        {
            Component->SetVisibility(bShowHand);
        }
    }
    const int32 PlayerRayTracingParts = RayTracingParts;
    TArray<FInstance> Selected;
    for (uint32 Part : World.PartOrder)
    {
        FRigidMotion& Motion = World.Rigid.FindChecked(Part);
        UProceduralMeshComponent* Component = FindRigid(Part);
        const FInstance Pose = Motion.Sample(Now);
        const FTransform Transform(Pose.Rotation, Pose.Position, FVector(Pose.Scale));
        if (!Transform.Equals(Component->GetRelativeTransform(), UE_DOUBLE_SMALL_NUMBER))
        {
            Component->SetRelativeTransform(Transform);
            ++RigidTransformUpdates;
        }
        const double TraceRange = (BaseTraceRange + (Motion.bRayTracing ? 4.0 : 0.0)) * BlockSize;
        const EDynamicReflection Representation = DynamicReflection(Motion.MaterialKey);
        const bool bTracePart = CanTraceDynamicPart(bHardware, bHardwareReflections, Component->CastShadow,
            Representation, BaseTraceRange, RayTracingParts, RayTracingBudget) &&
            FVector::DistSquared(Pose.Position, Eye) <= FMath::Square(TraceRange);
        const EDynamicReflection Mode = bTracePart ? Representation : EDynamicReflection::None;
        if (Mode == EDynamicReflection::MaskedCopy)
        {
            // Parent transform already carries the interpolated pose, so an
            // unchanged moving part never re-uploads its reflection vertices.
            Selected.Reset();
            Selected.Add({Pose.Mesh, Part, FVector::ZeroVector, FQuat::Identity, 1.0f});
        }
        Motion.bRayTracing = PresentTrace(Component, Motion.MaterialKey, Mode, Selected, FVector::ZeroVector);
        RayTracingParts += Motion.bRayTracing;
    }
    const int32 RigidRayTracingParts = RayTracingParts - PlayerRayTracingParts;
    // Non-tracked world objects share a material draw. Filter by instance
    // position, not its grid-snapped origin, so a nearby object cannot drag
    // distant instances into the ray tracing scene.
    for (const auto& Draw : World.Presented)
    {
        UProceduralMeshComponent* Component = FindDraw(Draw.Key);
        if (!Component) continue;
        EDynamicReflection Mode = DynamicReflection(Draw.Key);
        Selected.Reset();
        if (CanTraceDynamicPart(bHardware, bHardwareReflections, false, Mode, BaseTraceRange, RayTracingParts, RayTracingBudget))
        {
            SelectReflectionInstances(Draw.Value, Eye, FMath::Square(BaseTraceRange * BlockSize), Selected);
        }
        if (Selected.IsEmpty()) Mode = EDynamicReflection::None;
        else if (Selected.Num() != Draw.Value.Num()) Mode = EDynamicReflection::MaskedCopy;
        RayTracingParts += PresentTrace(Component, Draw.Key, Mode, Selected, Component->GetRelativeLocation());
    }
    PresentParticleReflections(Host, Eye, BaseTraceRange,
        bHardwareReflections ? RayTracingBudget - RayTracingParts : 0, BlockAtlas, PortalClock, ApplyLightFallback);
    World.Playback.LastPresentedAt = Now;
    World.RigidUploads += RigidUploads;
    World.RigidTransformUpdates += RigidTransformUpdates;
    if (bTrace && Now >= World.NextRigidTrace && !World.Rigid.IsEmpty())
    {
        World.NextRigidTrace = Now + 1.0;
        int32 BakedParts = 0;
        for (const auto& Part : World.Rigid)
        {
            BakedParts += (Part.Key & BakedPoseFlag) != 0;
        }
        UE_LOG(LogMinecraftDynamic, Display,
            TEXT("RigidDynamic scene=%u parts=%d uploads=%u transformUpdates=%u rayTracingParts=%d bakedParts=%d snapMoves=%u clock=%d bufferMs=%.2f"),
            SceneSerial(), World.Rigid.Num(), World.RigidUploads, World.RigidTransformUpdates,
            RigidRayTracingParts, BakedParts, World.RigidSnaps, World.Playback.bTimed, World.Playback.Delay * 1000.0);
    }
    if (ReadSpace(DynamicHand).LastInstances > 0)
    {
        auto* CameraComponent = Camera.GetCameraComponent();
        const double TanHalfFov = FMath::Tan(FMath::DegreesToRadians(HandVerticalFov * 0.5));
        const double HalfHorizontal = FMath::Atan(TanHalfFov * CameraComponent->AspectRatio);
        CameraComponent->SetFirstPersonFieldOfView(FMath::RadiansToDegrees(2.0 * HalfHorizontal));
    }
}

void ABridgeViewer::ResetDynamicMeshes()
{
    LocalPlayerView = BridgeWire::ELocalPlayerView::None;
    DynamicAssets.Reset();
}

#if WITH_DEV_AUTOMATION_TESTS
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeDynamicReflectionTest, "MinecraftUEViewer.Dynamic.Reflections",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBridgeDynamicReflectionTest::RunTest(const FString&)
{
    using namespace BridgeWire;
    using namespace BridgeDynamic;
    const uint8 Eyes = BlendAlpha | DynamicNoShadow | (DynamicEmissionFullbright << 1) | (1u << DynamicSortLayerShift);
    const uint64 EyeKey = MaterialKey(DynamicWorld, 36, DynamicWhite, DynamicShaderStandard, Eyes);
    const uint64 MaskedKey = EyeKey & ~uint64(BlendAlpha);
    TestFalse(TEXT("Eye layer remains shadowless"), ShouldCastDynamicShadow(DynamicWorld, Eyes, DynamicShaderStandard));
    TestTrue(TEXT("Eye layer uses masked geometry"), DynamicReflection(EyeKey) == EDynamicReflection::MaskedCopy);
    TestTrue(TEXT("Reflection retains eye texture, emission and flags"),
        TextureId(MaskedKey) == 36 && BlendFlags(MaskedKey) == (Eyes & ~BlendAlpha));
    TestTrue(TEXT("Non-shadowing masked geometry is traceable"), DynamicReflection(MaskedKey) == EDynamicReflection::Source);
    TestTrue(TEXT("FOV-scaled hand excluded"), DynamicReflection(
        MaterialKey(DynamicHand, 4, 0, DynamicShaderStandard, Eyes)) == EDynamicReflection::None);
    TestTrue(TEXT("World player geometry retained"), DynamicReflection(
        MaterialKey(DynamicLocalPlayer, 4, 0, DynamicShaderStandard, BlendMasked)) == EDynamicReflection::Source);
    TestTrue(TEXT("Translucent equipment uses alpha coverage"), DynamicReflection(
        MaterialKey(DynamicLocalPlayer, 4, 0, DynamicShaderStandard, BlendAlpha)) == EDynamicReflection::MaskedCopy);
    TestTrue(TEXT("Generic translucent actor is not solidified"), DynamicReflection(
        MaterialKey(DynamicWorld, 4, 0, DynamicShaderStandard, BlendAlpha)) == EDynamicReflection::None);
    TestTrue(TEXT("Particles bypass entity handling"), DynamicReflection(
        MaterialKey(DynamicParticles, 4, 0, DynamicShaderStandard, BlendMasked)) == EDynamicReflection::None);

    const auto Overlay = DynamicReflection(EyeKey);
    TestTrue(TEXT("Shadowless eye uses reflection budget"), CanTraceDynamicPart(true, true, false, Overlay, 12, 3, 4));
    TestFalse(TEXT("Respect budget"), CanTraceDynamicPart(true, true, false, Overlay, 12, 4, 4));
    TestFalse(TEXT("Zero range disables dynamic reflection"), CanTraceDynamicPart(true, true, false, Overlay, 0, 0, 4));
    TestFalse(TEXT("No extra geometry for software only"), CanTraceDynamicPart(false, true, false, Overlay, 12, 0, 4));
    TestFalse(TEXT("Turning reflections off drops overlays"), CanTraceDynamicPart(true, false, false, Overlay, 12, 0, 4));
    TestTrue(TEXT("Shadow geometry survives reflection quality change"),
        CanTraceDynamicPart(true, false, true, EDynamicReflection::Source, 12, 0, 4));

    TArray<FInstance> Selected;
    const TArray<FInstance> Batch{
        {3, 0, FVector(80, 0, 0), FQuat::Identity, 1.f},
        {4, 0, FVector(280, 0, 0), FQuat::Identity, 1.f}
    };
    SelectReflectionInstances(Batch, FVector::ZeroVector, 80.0 * 80.0, Selected);
    TestTrue(TEXT("Range clips mixed batches by instance"), Selected.Num() == 1 && Selected[0].Mesh == 3);
    SelectReflectionInstances(Batch, FVector(280, 0, 0), 80.0 * 80.0, Selected);
    TestTrue(TEXT("Camera relocation retires old coverage"), Selected.Num() == 1 && Selected[0].Mesh == 4);
    SelectReflectionInstances(Batch, FVector(500, 0, 0), 80.0 * 80.0, Selected);
    TestTrue(TEXT("Out-of-range batch generates no geometry"), Selected.IsEmpty());
    return true;
}
#endif

#if WITH_DEV_AUTOMATION_TESTS
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeWaterBirthBurstTest, "MinecraftUEViewer.Water.ParticleTiming",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FBridgeWaterBirthBurstTest::RunTest(const FString&)
{
    const FVector Center(1240.0, -400.0, 15187.5);
    const FVector Near = Center + FVector(-37., 42., 1.39);
    const FVector Far = Center + FVector(0., 90., 1.39);
    const FVector Deep = Center - FVector(0., 0., 7.);
    FWaterBirthBurst Burst{{Center, 54.}};
    Burst.Observe(Near, true);
    Burst.Observe(Center, true);
    Burst.Observe(Far, false);
    Burst.Observe(Deep, false);
    TestFalse(TEXT("Isolated bubbles keep their own timing"), Burst.Waiting(Near));
    Burst.Observe(Center, false);
    TestFalse(TEXT("A stray splash does not form an entry"), Burst.Waiting(Near));
    Burst.Observe(Near, false);
    TestTrue(TEXT("A paired burst waits for the body"), Burst.Waiting(Near));
    TestFalse(TEXT("Deeper bubbles remain visible"), Burst.Waiting(Deep));
    TestFalse(TEXT("Neighbouring particles remain visible"), Burst.Waiting(Far));
    return true;
}
#endif
