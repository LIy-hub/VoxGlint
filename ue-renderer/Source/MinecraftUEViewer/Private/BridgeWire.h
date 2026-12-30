#pragma once

#include "CoreMinimal.h"

namespace BridgeWire
{
    constexpr int32 Port = 39182;
    constexpr uint32 Magic = 0x4D435545;
    constexpr uint32 Version = 30;
    constexpr int32 ResetPayloadBytes = 16;
    constexpr int32 ControlShmBytes = 32;
    constexpr int32 VisualEffectsShmBytes = 24;
    constexpr int32 TerrainShmBytes = 25;
    constexpr int32 TerrainShmBatchedBytes = TerrainShmBytes + 8;
    constexpr int32 TerrainEditBatchHeaderBytes = 14;
    constexpr int32 TerrainEditColumnBytes = 16;
    constexpr int32 CameraPayloadBytes = 89;
    enum class ELocalPlayerView : uint8
    {
        None, FirstPerson, World
    };
    constexpr int32 MaxHeight = 1024;
    constexpr int32 MaxViewDistance = 32;
    constexpr int32 MaxChunks = (2 * MaxViewDistance + 1) * (2 * MaxViewDistance + 1);
    constexpr int32 TerrainLayers = 6;
    constexpr int32 SectionHeaderBytes = 12 + TerrainLayers * 4;
    constexpr int32 SectionVertexBytes = 25;
    constexpr int32 SectionQuadBytes = 1 + 4 * SectionVertexBytes;
    constexpr uint8 GeometricNormal = 6;
    constexpr uint8 FaceIndexMask = 0x07;
    constexpr uint8 FaceEmissionMask = 0x38;
    constexpr uint8 FaceVegetationFlag = 0x80;
    constexpr int32 MaxSectionVertices = 1024 * 1024;
    constexpr int32 SectionWaterHeaderBytes = 8;
    constexpr int32 WaterFaceBytes = 16;
    constexpr int32 ShoreSegmentBytes = 17;
    constexpr int32 MaxShoreSegmentsPerQuad = 2;
    constexpr int32 ChunkWaterGridBytes = 12 + 256 * 4;
    constexpr int32 EnvironmentStateBytes = 72;
    constexpr int32 EnvironmentStateExtendedBytes = 80;
    constexpr int32 ChunkPrecipitationBytes = 12 + 256 * 2;
    constexpr uint16 PrecipHeightMask = 2047;
    constexpr uint16 PrecipValidBit = 1u << 14;
    constexpr uint8 WeatherCapabilityKnown = 1u << 0;
    constexpr uint8 WeatherCapabilityAllowed = 1u << 1;
    constexpr uint8 WeatherRaining = 1u << 2;
    constexpr uint8 CameraSkyLightKnown = 1u << 4;
    constexpr uint8 CameraSkyLightZero = 1u << 5;
    constexpr int32 CameraSkyLightBandShift = 6;
    constexpr uint8 WeatherThundering = 1u << 3;

    inline uint8 PrecipType(uint16 Cell) { return uint8((Cell >> 12) & 3u); }
    inline uint8 PrecipClimate(uint16 Cell) { return uint8(((Cell >> 11) & 1u) | ((Cell >> 14) & 2u)); }

    inline bool IsKnownPrecipColumn(uint16 Cell, int32 WorldHeight)
    {
        return (Cell & PrecipValidBit) != 0 && PrecipType(Cell) != 3 && (Cell & PrecipHeightMask) <= WorldHeight;
    }

    constexpr int32 LightningStrikeBytes = 40;
    constexpr int32 SectionLightsHeaderBytes = 18;
    constexpr int32 SectionLightBytes = 7;
    constexpr int32 MaxSectionLights = 16 * 16 * 16;
    constexpr int32 MaxMaterialPatches = 32;
    constexpr int32 MaterialPatchBytes = 23;
    constexpr int32 MaterialSampleBytes = 24;
    constexpr int32 SectionGlassHeaderBytes = 24;
    constexpr int32 GlassMaterialBytes = 16;
    constexpr int32 GlassBoxBytes = 28;
    constexpr int32 MaxGlassPartEntries = 4096;
    constexpr int32 MaxGlassParts = 256;
    constexpr int32 MaxMaterialLightBytes = SectionLightsHeaderBytes + MaxSectionLights *
        (SectionLightBytes + 5 + MaxMaterialPatches * (MaterialPatchBytes + MaterialSampleBytes));
    constexpr int32 MaxSectionFrame = 1 + SectionHeaderBytes + SectionWaterHeaderBytes + MaxSectionVertices / 4 *
        (SectionQuadBytes + MaxShoreSegmentsPerQuad * ShoreSegmentBytes);
    constexpr int32 MaxFrame = 1024 * 1024; // Transport frames exclude section bodies.
    constexpr int32 MaxAtlasEdge = 16384;
    constexpr int32 MaxAtlasMips = 15;
    constexpr int32 AtlasRowsHeaderBytes = 12;
    constexpr int32 AtlasSpriteBoundsHeaderBytes = 16;
    constexpr int32 AtlasSpriteBoundsEntryBytes = 8;
    constexpr int32 MaxAtlasSprites = (MaxFrame - 1 - AtlasSpriteBoundsHeaderBytes) / AtlasSpriteBoundsEntryBytes;
    constexpr int32 AtlasPacketBytes = 256 * 1024;
    constexpr int32 AtlasPatchHeaderBytes = 10;
    constexpr int32 AtlasPatchRegionBytes = 10;
    constexpr int32 MaxAtlasPatchRegions = 256;
    constexpr int32 MaxUiEdge = 8192;
    constexpr int32 MaxUiPixels = 4096 * 4096;
    constexpr int32 UiSlots = 3;
    constexpr int32 UiSlotBytes = MaxUiPixels * 4;
    constexpr int32 UiNoticeBytes = 30;
    constexpr int32 GpuUiOfferBytes = 37;
    constexpr int32 MaxBlockCoordinate = 32000000;
    constexpr int32 MaxChunkCoordinate = MaxBlockCoordinate / 16;
    constexpr double BlockSize = 100.0;
    constexpr int32 CrackStages = 10;
    constexpr int32 CrackTextureEdge = 16;
    constexpr int32 CrackTextureBytes = CrackTextureEdge * CrackTextureEdge * 4;
    constexpr uint8 ClearCrackStage = 255;
    constexpr int32 CrackVertexBytes = 20;
    constexpr int32 MaxCrackVertices = 8192;
    constexpr int32 DynamicTextureHeaderBytes = 16;
    constexpr int32 DynamicMeshHeaderBytes = 19;
    constexpr int32 DynamicMeshSpecialExtBytes = 5;
    constexpr int32 DynamicBatchHeaderBytes = 11;
    constexpr int32 DynamicInstanceBytes = 52;
    constexpr int32 DynamicVertexBytes = 30;
    constexpr uint8 DynamicBeaconEmission = 4;
    constexpr uint8 DynamicEmissionFullbright = 5;
    constexpr uint8 DynamicEmissionLightMax = 6;
    constexpr uint8 DynamicMaxEmission = DynamicEmissionLightMax;
    constexpr uint8 DynamicNoShadow = 1u << 4;
    constexpr uint8 DynamicTextSurface = 1u << 5;
    constexpr uint8 DynamicSortLayerShift = 6;
    constexpr uint8 DynamicShaderStandard = 0;
    constexpr uint8 DynamicShaderEndPortal = 1;
    constexpr uint8 DynamicShaderEndGateway = 2;
    constexpr uint8 DynamicShaderAdditive = 3;
    constexpr uint8 DynamicShaderUnlit = 4;
    constexpr uint8 DynamicShaderSubmergedItem = 5;
    constexpr uint8 DynamicShaderMax = DynamicShaderSubmergedItem;
    constexpr int32 BeaconBeamHeaderBytes = 18;
    constexpr int32 BeaconSegmentBytes = 6;
    constexpr int32 BeaconTailBlocks = 2048;
    constexpr int32 MaxDynamicTextures = 2048;
    constexpr int64 MaxDynamicTexturePixels = 64ll * 1024ll * 1024ll;
    constexpr int64 MaxDynamicScenePixels = 256ll * 1024ll * 1024ll;
    constexpr int32 MaxDynamicPartVertices = 8192;
    constexpr int32 MaxDynamicWorldVertices = 32768;
    constexpr int32 MaxDynamicHandVertices = 8192;
    constexpr int32 MaxDynamicLocalPlayerVertices = 8192;
    constexpr int32 MaxParticleVertices = 65536;
    constexpr float MaxParticleLocalPosition = 4096.0f;
    constexpr uint8 BlendMasked = 0;
    constexpr uint8 BlendAlpha = 1;
    constexpr uint8 BlendAddAlpha = 2;
    constexpr uint8 BlendPremultiplied = 3;
    constexpr uint8 BlendAdd = 4;
    constexpr uint8 ParticleBlendMask = 7;
    constexpr uint8 ParticleNoDepthTest = 8;
    constexpr int32 MaxDynamicInstances = 512;
    constexpr uint32 DynamicWhite = 0;
    constexpr uint32 DynamicBlockAtlas = 1;
    // Reserved AtlasPatch targets, outside the dynamic texture ID space.
    constexpr uint32 AnimatedNormalAtlas = 0xfffffffeu;
    constexpr uint32 AnimatedPbrAtlas = 0xffffffffu;
    constexpr int32 DynamicWorld = 0;
    constexpr int32 DynamicHand = 1;
    constexpr int32 DynamicLocalPlayer = 2;
    constexpr int32 DynamicParticles = 3;
    constexpr int32 DynamicSpaceCount = 4;
    constexpr int32 InputBaseSize = 69;
    constexpr int32 InputViewportGenerationOffset = 69; // Including the four-byte length prefix.
    constexpr int32 MaxTerrainReleases = 32;
    constexpr int32 ReleasedUiSlotsOffset = 25;
    constexpr int32 InputEventSize = 6;
    constexpr int32 MaxInputEventsPerFrame = 64;
    constexpr int32 MaxInputFrameBytes = 4 + InputBaseSize + InputEventSize * MaxInputEventsPerFrame + MaxTerrainReleases * 8;
    constexpr int32 MaxPendingInputEvents = 512;
    constexpr int32 MaxFileDropBytes = 32 * 1024;
    constexpr int32 MaxDroppedFiles = 32;
    constexpr int32 MaxFilePathBytes = 4096;
    constexpr float MaxMouseDelta = 16384.0f;
    constexpr int32 PointerScale = 8192;
    constexpr float MaxWheelDelta = 512.0f;
    constexpr uint8 ScrollHorizontal = 1;
    constexpr uint8 ScrollScreen = 2;
    constexpr int32 ClipmapSettingsBytes = 8;
    constexpr int32 LodContractRequestBytes = 12;
    constexpr int32 LodClientNearStateBytes = 18;
    constexpr int32 DirtyChunkHeaderBytes = 9;
    constexpr int32 MaxDirtyChunkBatch = 256;
    constexpr int32 MaxDirtyDimensionBytes = 256;
    constexpr int32 RuntimePresentationBytes = 5;
    constexpr int32 MaxClipmapMaterialQueryBytes = 16 * 1024;
    constexpr int32 ClipmapMaterialQueryHeaderBytes = 10;
    constexpr int32 MaxClipmapQueryBlocks = 128;
    constexpr int32 MaxClipmapQueryBiomes = 128;
    constexpr int32 MaxClipmapKeyBytes = 256;
    constexpr int32 MaxClipmapMaterialReplyBytes = 256 * 1024;
    constexpr int32 ClipmapMaterialReplyHeaderBytes = 12;
    constexpr int32 ClipmapBlockReplyFixedBytes = 10;
    constexpr int32 ClipmapBiomeReplyFixedBytes = 10;
    constexpr int32 MaxClipmapReplyBlocks = 512;
    constexpr int32 MaxClipmapReplyBiomes = 1024;
    constexpr int32 ApiLightsHeaderBytes = 6;
    constexpr int32 ApiLightRecordBytes = 52;
    constexpr int32 MaxApiLights = 256;
    constexpr int32 PerfCaptureControlBytes = 8;
    constexpr int32 PerfCaptureResultHeaderBytes = 22;
    constexpr int32 MaxPerfCaptureResultBytes = 22 + 4096;
    constexpr int32 ExtendedMaxDynamicWorldVertices = 131072;
    constexpr int32 ExtendedMaxDynamicInstances = 2048;
    constexpr float ExtendedMaxDynamicScale = 64.0f;

    enum class EMessage : uint8
    {
        Reset = 1,
        SectionMesh = 2,
        DropChunk = 3,
        AtlasRows = 6,
        Input = 8,
        InputAvailability = 9,
        Ui = 10,
        World = 11,
        Window = 12,
        Close = 13,
        WindowMode = 14,
        SceneReady = 15,
        VideoSettings = 16,
        CrackAtlas = 17,
        CrackUpdate = 18,
        FileDrop = 20,
        ControlShm = 21,
        GpuUi = 23,
        EnvironmentState = 24,
        SectionLights = 25,
        NormalAtlasRows = 27,
        PbrAtlasRows = 28,
        DynamicTextureRows = 29,
        DynamicMesh = 30,
        InstanceBatch = 31,
        AtlasPatch = 32,
        AtlasReference = 33,
        AtlasUse = 34,
        ChunkPrecipitation = 35,
        LightningStrike = 36,
        ChunkWaterGrid = 37,
        TerrainShm = 38,
        ChunkWaterBubbles = 39,
        SectionGlass = 40,
        DynamicTextureEvict = 41,
        BeaconBeam = 42,
        TerrainEditBatch = 43,
        ClipmapSettings = 44,
        VisualEffectsShm = 45,
        LodContractRequest = 46,
        LodClientNearState = 47,
        DirtyChunkBatch = 48,
        ClipmapBlockTextures = 49,
        RuntimePresentation = 50,
        ClipmapMaterialQuery = 51,
        ClipmapMaterialReply = 52,
        ApiLights = 53,
        PerfCaptureControl = 54,
        PerfCaptureResult = 55,
        ExternalLodShm = 56,
        WaterBodies = 57,
        AtlasSpriteBounds = 58,
        TerrainHeightBegin = 59,
        TerrainHeightRows = 60,
        TerrainHeightCommit = 61,
        TerrainHeightAbort = 62,
        ChunkWaterHabitat = 63
    };

    enum class EPresentationCommand : uint8 { Prepare = 1, Grant, Detach, Released, Exit };

    enum class EAtlasCacheStatus : uint8 { None, Rejected, Ready, Preparing };

    enum class ETerrainAtlas : uint8 { Albedo, Normal, Pbr, Count };

    enum class EDimension : uint8
    {
        Overworld,
        Nether,
        End,
        Other
    };

    enum class ECameraMedium : uint8
    {
        Other,
        Underwater,
        InLava,
        PowderSnow
    };

    enum class ENetherBiome : uint8
    {
        Unknown = 0,
        Wastes = 1,
        CrimsonForest = 2,
        WarpedForest = 3,
        SoulSandValley = 4,
        BasaltDeltas = 5
    };

    constexpr uint8 NetherFlagFireResistance = 1u << 0;

    struct FEnvironmentState
    {
        uint32 Scene = 0;
        EDimension Dimension = EDimension::Overworld;
        ECameraMedium Medium = ECameraMedium::Other;
        uint8 MoonPhase = 0;
        uint8 Flags = 0;
        float SunAngle = 0.0f;
        float GlobalRain = 0.0f;
        float Thunder = 0.0f;
        float LocalRain = 0.0f;
        float LocalSnow = 0.0f;
        float SkyFlash = 0.0f;
        FColor SkyColor = FColor::White;
        FVector3f FogRgb = FVector3f::ZeroVector;
        bool bFluidAppearance = false;
        FVector3f FluidTransmission = FVector3f::ZeroVector;
        uint16 FluidSettings = 0;
        float GameTimeSec = 0.0f;
        float NightVision = 0.0f;
        float Blindness = 0.0f;
        float Darkness = 0.0f;
        float BossFog = 0.0f;
        uint8 HeldLightLevel = 0;
        uint8 HeldLightSide = 0;
        uint16 HeldLightKelvin = 0;
        ENetherBiome NetherBiome = ENetherBiome::Unknown;
        uint8 NetherFlags = 0;
        float FireResistance = 0.0f;
    };

    struct FLightningStrike
    {
        uint32 EntityId = 0;
        FVector PositionMC = FVector::ZeroVector;
        uint32 Seed = 0;
        float RemainingSeconds = 0.0f;
        float TotalSeconds = 0.0f;
        bool bUdwVisual = false;
    };

    struct FEmitterFootprint
    {
        uint32 UV[4]{};
        uint8 Mode = 0;
        bool operator==(const FEmitterFootprint& Other) const
        {
            return Mode == Other.Mode && FMemory::Memcmp(UV, Other.UV, sizeof(UV)) == 0;
        }
        friend uint32 GetTypeHash(const FEmitterFootprint& Key)
        {
            return HashCombineFast(HashCombineFast(Key.UV[0], Key.UV[1]),
                HashCombineFast(HashCombineFast(Key.UV[2], Key.UV[3]), Key.Mode));
        }
    };

    struct FEmitterPatch
    {
        FVector3f Center, Normal, WidthAxis; // Block-local Minecraft coordinates.
        float Width, Height, Power;
        FColor Color;
        FEmitterFootprint Footprint;
        FColor SampleTint = FColor::White;
        float SampleArea = 0;

        bool IsCenteredPoint() const { return Width == 0 && Normal.Y > 0.99f; }
    };

    struct FSectionLight
    {
        FIntVector Block;
        FColor Color;
        uint8 Level; // Nominal radius in blocks at one light level per block.
        uint8 Flags;
        bool bMaterial = false;
        TArray<FEmitterPatch> Patches;
        bool bLava = false;
        float SurfaceShare = 1.f;
    };

    enum class EInputMode : uint8
    {
        Unavailable,
        Gameplay,
        Screen,
        Text,
        Keyboard
    };

    enum class ETerrainFiltering : uint8
    {
        None,
        Rgss,
        Anisotropic
    };

    enum class EInputAction : uint8
    {
        Release,
        Press,
        Repeat,
        Character,
        PointerMove,
        PointerDown,
        PointerUp,
        GameplayDown,
        GameplayUp,
        Scroll
    };

    struct FInputEvent
    {
        EInputAction Action;
        uint32 Value;
        uint8 Flags; // GLFW modifiers for buttons and keys, axis and mode for scroll.
    };

    inline bool IsUiSize(int32 Width, int32 Height)
    {
        return Width > 0 && Height > 0 && Width <= MaxUiEdge && Height <= MaxUiEdge && Width * Height <= MaxUiPixels;
    }

    inline uint32 ReadBigEndian(const uint8* Data)
    {
        return (uint32(Data[0]) << 24) | (uint32(Data[1]) << 16) | (uint32(Data[2]) << 8) | Data[3];
    }

    inline void WriteBigEndian(uint8* Data, uint32 Value)
    {
        Data[0] = uint8(Value >> 24);
        Data[1] = uint8(Value >> 16);
        Data[2] = uint8(Value >> 8);
        Data[3] = uint8(Value);
    }

    inline void WriteFloat(uint8* Data, float Value)
    {
        uint32 Bits;
        FMemory::Memcpy(&Bits, &Value, sizeof(Bits));
        WriteBigEndian(Data, Bits);
    }

    // Handlers validate payload sizes before advancing this reader.
    struct FReader
    {
        const uint8* Data;

        uint8 Byte()
        {
            return *Data++;
        }

        uint16 U16()
        {
            const uint16 Value = (uint16(Data[0]) << 8) | Data[1];
            Data += 2;
            return Value;
        }

        uint32 U32()
        {
            const uint32 Value = ReadBigEndian(Data);
            Data += 4;
            return Value;
        }

        int32 I32()
        {
            return static_cast<int32>(U32());
        }

        uint64 U64()
        {
            const uint64 High = U32();
            return (High << 32) | U32();
        }

        int64 I64()
        {
            return static_cast<int64>(U64());
        }

        float Float()
        {
            const uint32 Bits = U32();
            float Value;
            FMemory::Memcpy(&Value, &Bits, sizeof(Value));
            return Value;
        }

        double Double()
        {
            const uint64 High = U32();
            const uint64 Bits = (High << 32) | U32();
            double Value;
            FMemory::Memcpy(&Value, &Bits, sizeof(Value));
            return Value;
        }
    };

    bool DecodeAtlasSpriteBounds(FReader Reader, int32 Size, uint32 Scene, FIntPoint& OutSize,
        int32& OutMips, TArray<FIntRect>& OutBounds);

    struct FClipmapMaterialQuery
    {
        uint32 WorldSerial = 0;
        uint32 RequestId = 0;
        TArray<FString> Blocks;
        TArray<FString> Biomes;
    };

    struct FClipmapBlockReply
    {
        FString Key;
        uint8 Status = 0;
        FColor Color = FColor::Transparent;
        uint8 Roughness = 0, Emissive = 0, TintKind = 0, Flags = 0;
    };

    struct FClipmapBiomeReply
    {
        FString Key;
        uint8 Status = 0;
        FColor Grass = FColor::Black, Foliage = FColor::Black, Water = FColor::Black;
    };

    struct FClipmapMaterialReply
    {
        uint32 WorldSerial = 0;
        uint32 RequestId = 0;
        TArray<FClipmapBlockReply> Blocks;
        TArray<FClipmapBiomeReply> Biomes;
    };

    struct FApiLightRecord
    {
        uint32 LightId = 0;
        uint8 Kind = 0, Flags = 0;
        FColor Color = FColor::Black;
        uint8 InnerConeHalfDeg = 0;
        FVector PositionMC = FVector::ZeroVector;
        float IntensityLumens = 0, RadiusBlocks = 0, SourceRadiusCm = 0;
        int8 DirX = 0, DirY = 0, DirZ = 0;
        uint8 OuterConeHalfDeg = 0;
        uint16 VolumetricScaleFixed = 0;

        bool HasFiniteValues() const
        {
            return FMath::IsFinite(PositionMC.X) && FMath::IsFinite(PositionMC.Y) && FMath::IsFinite(PositionMC.Z)
                && FMath::IsFinite(IntensityLumens) && FMath::IsFinite(RadiusBlocks) && FMath::IsFinite(SourceRadiusCm);
        }
    };

    struct FApiLights
    {
        uint32 WorldSerial = 0;
        TArray<FApiLightRecord> Lights;
    };

    struct FPerfCaptureControl
    {
        uint32 RequestId = 0;
        uint8 Command = 0, Flags = 0;
        uint16 FrameCount = 0;
    };

    struct FPerfCaptureResult
    {
        uint32 RequestId = 0;
        uint8 Status = 0, Mode = 0;
        uint16 CapturedFrames = 0;
        float AvgFrameMs = 0, P95FrameMs = 0, AvgGpuMs = 0;
        FString Path;

        bool HasFiniteValues() const
        {
            return FMath::IsFinite(AvgFrameMs) && FMath::IsFinite(P95FrameMs) && FMath::IsFinite(AvgGpuMs);
        }
    };

    namespace Wave1Detail
    {
        inline FColor ReadRgb(FReader& Reader)
        {
            FColor Color = FColor::Black;
            Color.R = Reader.Byte();
            Color.G = Reader.Byte();
            Color.B = Reader.Byte();
            return Color;
        }

        inline bool IsUtf8(const uint8* Data, int32 Size)
        {
            for (int32 At = 0; At < Size;)
            {
                const uint8 Lead = Data[At++];
                if (Lead == 0) return false;
                if (Lead < 0x80) continue;
                if (Lead < 0xc2 || Lead > 0xf4) return false;
                const int32 Tail = Lead < 0xe0 ? 1 : Lead < 0xf0 ? 2 : 3;
                if (Size - At < Tail) return false;
                const uint8 First = Data[At];
                if ((Lead == 0xe0 && First < 0xa0) || (Lead == 0xed && First > 0x9f)
                    || (Lead == 0xf0 && First < 0x90) || (Lead == 0xf4 && First > 0x8f)) return false;
                for (int32 I = 0; I < Tail; ++I)
                {
                    if ((Data[At++] & 0xc0) != 0x80) return false;
                }
            }
            return true;
        }

        inline bool ReadText(FReader& Reader, int32& Remaining, int32 MinBytes, int32 MaxBytes, FString& Text)
        {
            if (Remaining < 2) return false;
            const int32 Bytes = Reader.U16();
            Remaining -= 2;
            if (Bytes < MinBytes || Bytes > MaxBytes || Bytes > Remaining || !IsUtf8(Reader.Data, Bytes)) return false;
            const FUTF8ToTCHAR Converted(reinterpret_cast<const ANSICHAR*>(Reader.Data), Bytes);
            Text = FString(Converted.Length(), Converted.Get());
            Reader.Data += Bytes;
            Remaining -= Bytes;
            return true;
        }

        struct FWriter
        {
            TArray<uint8> Bytes{0, 0, 0, 0};

            explicit FWriter(EMessage Type) { Byte(uint8(Type)); }
            void Byte(uint8 Value) { Bytes.Add(Value); }
            void U16(uint16 Value) { Byte(uint8(Value >> 8)); Byte(uint8(Value)); }
            void U32(uint32 Value)
            {
                const int32 Offset = Bytes.AddUninitialized(4);
                WriteBigEndian(Bytes.GetData() + Offset, Value);
            }
            void Float(float Value)
            {
                const int32 Offset = Bytes.AddUninitialized(4);
                WriteFloat(Bytes.GetData() + Offset, Value);
            }
            void Double(double Value)
            {
                uint64 Bits;
                FMemory::Memcpy(&Bits, &Value, sizeof(Bits));
                U32(uint32(Bits >> 32));
                U32(uint32(Bits));
            }
            void Rgb(const FColor& Color) { Byte(Color.R); Byte(Color.G); Byte(Color.B); }

            bool Text(const FString& Value, int32 MinBytes, int32 MaxBytes)
            {
                if (Value.Len() > MaxBytes) return false;
                const FTCHARToUTF8 Utf8(*Value, Value.Len());
                const auto* Data = reinterpret_cast<const uint8*>(Utf8.Get());
                if (Utf8.Length() < MinBytes || Utf8.Length() > MaxBytes || !IsUtf8(Data, Utf8.Length())) return false;
                U16(uint16(Utf8.Length()));
                if (Utf8.Length()) Bytes.Append(Data, Utf8.Length());
                return true;
            }

            TArray<uint8> Finish(int32 MaxPayload)
            {
                if (Bytes.Num() - 5 > MaxPayload) return {};
                WriteBigEndian(Bytes.GetData(), uint32(Bytes.Num() - 4));
                return MoveTemp(Bytes);
            }
        };
    }

    inline bool DecodeClipmapMaterialQuery(FReader Reader, int32 Size, FClipmapMaterialQuery& Out)
    {
        using namespace Wave1Detail;
        if (Size < ClipmapMaterialQueryHeaderBytes || Size > MaxClipmapMaterialQueryBytes) return false;
        FClipmapMaterialQuery Query;
        Query.WorldSerial = Reader.U32();
        Query.RequestId = Reader.U32();
        const int32 Blocks = Reader.Byte(), Biomes = Reader.Byte();
        if (Blocks > MaxClipmapQueryBlocks || Biomes > MaxClipmapQueryBiomes) return false;
        int32 Remaining = Size - ClipmapMaterialQueryHeaderBytes;
        Query.Blocks.SetNum(Blocks);
        Query.Biomes.SetNum(Biomes);
        for (TArray<FString>* Keys : {&Query.Blocks, &Query.Biomes})
        {
            for (FString& Key : *Keys)
            {
                if (!ReadText(Reader, Remaining, 1, MaxClipmapKeyBytes, Key)) return false;
            }
        }
        if (Remaining != 0) return false;
        Out = MoveTemp(Query);
        return true;
    }

    inline TArray<uint8> EncodeClipmapMaterialQuery(const FClipmapMaterialQuery& Query)
    {
        if (Query.Blocks.Num() > MaxClipmapQueryBlocks || Query.Biomes.Num() > MaxClipmapQueryBiomes) return {};
        Wave1Detail::FWriter Writer(EMessage::ClipmapMaterialQuery);
        Writer.U32(Query.WorldSerial);
        Writer.U32(Query.RequestId);
        Writer.Byte(uint8(Query.Blocks.Num()));
        Writer.Byte(uint8(Query.Biomes.Num()));
        for (const TArray<FString>* Keys : {&Query.Blocks, &Query.Biomes})
        {
            for (const FString& Key : *Keys)
            {
                if (!Writer.Text(Key, 1, MaxClipmapKeyBytes)) return {};
            }
        }
        return Writer.Finish(MaxClipmapMaterialQueryBytes);
    }

    inline bool DecodeClipmapMaterialReply(FReader Reader, int32 Size, FClipmapMaterialReply& Out)
    {
        using namespace Wave1Detail;
        if (Size < ClipmapMaterialReplyHeaderBytes || Size > MaxClipmapMaterialReplyBytes) return false;
        FClipmapMaterialReply Reply;
        Reply.WorldSerial = Reader.U32();
        Reply.RequestId = Reader.U32();
        const int32 Blocks = Reader.U16(), Biomes = Reader.U16();
        int32 Remaining = Size - ClipmapMaterialReplyHeaderBytes;
        if (Blocks > MaxClipmapReplyBlocks || Biomes > MaxClipmapReplyBiomes
            || Remaining < Blocks * (3 + ClipmapBlockReplyFixedBytes) + Biomes * (3 + ClipmapBiomeReplyFixedBytes)) return false;
        Reply.Blocks.SetNum(Blocks);
        Reply.Biomes.SetNum(Biomes);
        for (FClipmapBlockReply& Block : Reply.Blocks)
        {
            if (!ReadText(Reader, Remaining, 1, MaxClipmapKeyBytes, Block.Key) || Remaining < ClipmapBlockReplyFixedBytes) return false;
            Block.Status = Reader.Byte();
            Block.Color = ReadRgb(Reader);
            Block.Color.A = Reader.Byte();
            Block.Roughness = Reader.Byte();
            Block.Emissive = Reader.Byte();
            Block.TintKind = Reader.Byte();
            Block.Flags = Reader.Byte();
            if (Reader.Byte() != 0) return false;
            Remaining -= ClipmapBlockReplyFixedBytes;
        }
        for (FClipmapBiomeReply& Biome : Reply.Biomes)
        {
            if (!ReadText(Reader, Remaining, 1, MaxClipmapKeyBytes, Biome.Key) || Remaining < ClipmapBiomeReplyFixedBytes) return false;
            Biome.Status = Reader.Byte();
            Biome.Grass = ReadRgb(Reader);
            Biome.Foliage = ReadRgb(Reader);
            Biome.Water = ReadRgb(Reader);
            Remaining -= ClipmapBiomeReplyFixedBytes;
        }
        if (Remaining != 0) return false;
        Out = MoveTemp(Reply);
        return true;
    }

    inline TArray<uint8> EncodeClipmapMaterialReply(const FClipmapMaterialReply& Reply)
    {
        if (Reply.Blocks.Num() > MaxClipmapReplyBlocks || Reply.Biomes.Num() > MaxClipmapReplyBiomes) return {};
        Wave1Detail::FWriter Writer(EMessage::ClipmapMaterialReply);
        Writer.U32(Reply.WorldSerial);
        Writer.U32(Reply.RequestId);
        Writer.U16(uint16(Reply.Blocks.Num()));
        Writer.U16(uint16(Reply.Biomes.Num()));
        for (const FClipmapBlockReply& Block : Reply.Blocks)
        {
            if (!Writer.Text(Block.Key, 1, MaxClipmapKeyBytes)) return {};
            Writer.Byte(Block.Status);
            Writer.Rgb(Block.Color);
            Writer.Byte(Block.Color.A);
            Writer.Byte(Block.Roughness);
            Writer.Byte(Block.Emissive);
            Writer.Byte(Block.TintKind);
            Writer.Byte(Block.Flags);
            Writer.Byte(0);
        }
        for (const FClipmapBiomeReply& Biome : Reply.Biomes)
        {
            if (!Writer.Text(Biome.Key, 1, MaxClipmapKeyBytes)) return {};
            Writer.Byte(Biome.Status);
            Writer.Rgb(Biome.Grass);
            Writer.Rgb(Biome.Foliage);
            Writer.Rgb(Biome.Water);
        }
        return Writer.Finish(MaxClipmapMaterialReplyBytes);
    }

    inline bool DecodeApiLights(FReader Reader, int32 Size, FApiLights& Out)
    {
        if (Size < ApiLightsHeaderBytes) return false;
        FApiLights Frame;
        Frame.WorldSerial = Reader.U32();
        const int32 Count = Reader.U16();
        if (Count > MaxApiLights || Size != ApiLightsHeaderBytes + Count * ApiLightRecordBytes) return false;
        Frame.Lights.SetNum(Count);
        for (FApiLightRecord& Light : Frame.Lights)
        {
            Light.LightId = Reader.U32();
            Light.Kind = Reader.Byte();
            Light.Flags = Reader.Byte();
            Light.Color = Wave1Detail::ReadRgb(Reader);
            Light.InnerConeHalfDeg = Reader.Byte();
            Light.PositionMC.X = Reader.Double();
            Light.PositionMC.Y = Reader.Double();
            Light.PositionMC.Z = Reader.Double();
            Light.IntensityLumens = Reader.Float();
            Light.RadiusBlocks = Reader.Float();
            Light.SourceRadiusCm = Reader.Float();
            Light.DirX = int8(Reader.Byte());
            Light.DirY = int8(Reader.Byte());
            Light.DirZ = int8(Reader.Byte());
            Light.OuterConeHalfDeg = Reader.Byte();
            Light.VolumetricScaleFixed = Reader.U16();
            if (!Light.HasFiniteValues()) return false;
        }
        Out = MoveTemp(Frame);
        return true;
    }

    inline TArray<uint8> EncodeApiLights(const FApiLights& Frame)
    {
        if (Frame.Lights.Num() > MaxApiLights) return {};
        Wave1Detail::FWriter Writer(EMessage::ApiLights);
        Writer.U32(Frame.WorldSerial);
        Writer.U16(uint16(Frame.Lights.Num()));
        for (const FApiLightRecord& Light : Frame.Lights)
        {
            if (!Light.HasFiniteValues()) return {};
            Writer.U32(Light.LightId);
            Writer.Byte(Light.Kind);
            Writer.Byte(Light.Flags);
            Writer.Rgb(Light.Color);
            Writer.Byte(Light.InnerConeHalfDeg);
            Writer.Double(Light.PositionMC.X);
            Writer.Double(Light.PositionMC.Y);
            Writer.Double(Light.PositionMC.Z);
            Writer.Float(Light.IntensityLumens);
            Writer.Float(Light.RadiusBlocks);
            Writer.Float(Light.SourceRadiusCm);
            Writer.Byte(uint8(Light.DirX));
            Writer.Byte(uint8(Light.DirY));
            Writer.Byte(uint8(Light.DirZ));
            Writer.Byte(Light.OuterConeHalfDeg);
            Writer.U16(Light.VolumetricScaleFixed);
        }
        return Writer.Finish(ApiLightsHeaderBytes + MaxApiLights * ApiLightRecordBytes);
    }

    inline bool DecodePerfCaptureControl(FReader Reader, int32 Size, FPerfCaptureControl& Out)
    {
        if (Size != PerfCaptureControlBytes) return false;
        Out.RequestId = Reader.U32();
        Out.Command = Reader.Byte();
        Out.Flags = Reader.Byte();
        Out.FrameCount = Reader.U16();
        return true;
    }

    inline TArray<uint8> EncodePerfCaptureControl(const FPerfCaptureControl& Control)
    {
        Wave1Detail::FWriter Writer(EMessage::PerfCaptureControl);
        Writer.U32(Control.RequestId);
        Writer.Byte(Control.Command);
        Writer.Byte(Control.Flags);
        Writer.U16(Control.FrameCount);
        return Writer.Finish(PerfCaptureControlBytes);
    }

    inline bool DecodePerfCaptureResult(FReader Reader, int32 Size, FPerfCaptureResult& Out)
    {
        if (Size < PerfCaptureResultHeaderBytes || Size > MaxPerfCaptureResultBytes) return false;
        FPerfCaptureResult Result;
        Result.RequestId = Reader.U32();
        Result.Status = Reader.Byte();
        Result.Mode = Reader.Byte();
        Result.CapturedFrames = Reader.U16();
        Result.AvgFrameMs = Reader.Float();
        Result.P95FrameMs = Reader.Float();
        Result.AvgGpuMs = Reader.Float();
        int32 Remaining = Size - (PerfCaptureResultHeaderBytes - 2);
        if (!Result.HasFiniteValues() || !Wave1Detail::ReadText(Reader, Remaining, 0,
            MaxPerfCaptureResultBytes - PerfCaptureResultHeaderBytes, Result.Path) || Remaining != 0) return false;
        Out = MoveTemp(Result);
        return true;
    }

    inline TArray<uint8> EncodePerfCaptureResult(const FPerfCaptureResult& Result)
    {
        if (!Result.HasFiniteValues()) return {};
        Wave1Detail::FWriter Writer(EMessage::PerfCaptureResult);
        Writer.U32(Result.RequestId);
        Writer.Byte(Result.Status);
        Writer.Byte(Result.Mode);
        Writer.U16(Result.CapturedFrames);
        Writer.Float(Result.AvgFrameMs);
        Writer.Float(Result.P95FrameMs);
        Writer.Float(Result.AvgGpuMs);
        if (!Writer.Text(Result.Path, 0, MaxPerfCaptureResultBytes - PerfCaptureResultHeaderBytes)) return {};
        return Writer.Finish(MaxPerfCaptureResultBytes);
    }

    struct FDirtyChunkBatch
    {
        uint32 WorldEpoch = 0;
        FString DimensionId;
        TArray<FIntPoint> Chunks;

        bool Matches(uint32 CurrentEpoch, const FString& CurrentDimension) const
        {
            return WorldEpoch == CurrentEpoch && DimensionId.Equals(CurrentDimension, ESearchCase::CaseSensitive);
        }
    };

    inline bool DecodeDirtyChunkBatch(FReader Reader, int32 Size, FDirtyChunkBatch& Batch)
    {
        if (Size < DirtyChunkHeaderBytes) return false;
        Batch.WorldEpoch = Reader.U32();
        const uint8 Reason = Reader.Byte();
        const int32 DimensionBytes = Reader.U16();
        const int32 Count = Reader.U16();
        if (!Batch.WorldEpoch || Reason != 1 || DimensionBytes < 3 || DimensionBytes > MaxDirtyDimensionBytes
            || Count < 1 || Count > MaxDirtyChunkBatch || Size != DirtyChunkHeaderBytes + DimensionBytes + Count * 8) return false;
        int32 Separator = INDEX_NONE;
        for (int32 Index = 0; Index < DimensionBytes; ++Index)
        {
            const uint8 C = Reader.Data[Index];
            if (C == ':')
            {
                if (Separator != INDEX_NONE || Index == 0 || Index + 1 == DimensionBytes) return false;
                Separator = Index;
            }
            else if (!((C >= 'a' && C <= 'z') || (C >= '0' && C <= '9') || C == '_' || C == '-' || C == '.'
                || (Separator != INDEX_NONE && C == '/'))) return false;
        }
        if (Separator == INDEX_NONE) return false;
        const FUTF8ToTCHAR Converted(reinterpret_cast<const ANSICHAR*>(Reader.Data), DimensionBytes);
        Batch.DimensionId = FString(Converted.Length(), Converted.Get());
        Reader.Data += DimensionBytes;
        Batch.Chunks.Reset(Count);
        TSet<FIntPoint> Seen;
        for (int32 Index = 0; Index < Count; ++Index)
        {
            const int32 X = Reader.I32(), Z = Reader.I32();
            const FIntPoint Chunk(X, Z);
            if (FMath::Abs(int64(X)) > MaxChunkCoordinate || FMath::Abs(int64(Z)) > MaxChunkCoordinate
                || Seen.Contains(Chunk)) return false;
            Seen.Add(Chunk);
            Batch.Chunks.Add(Chunk);
        }
        return true;
    }

    inline FVector ToUnreal(double X, double Y, double Z)
    {
        // Minecraft south, west and up become Unreal forward, right and up.
        return FVector(Z, -X, Y);
    }

    inline FVector ToUnreal(const FIntVector& Position)
    {
        return ToUnreal(Position.X, Position.Y, Position.Z);
    }
}
