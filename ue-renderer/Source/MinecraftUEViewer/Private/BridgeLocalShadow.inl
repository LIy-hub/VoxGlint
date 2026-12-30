#if WITH_EDITOR
namespace McLocalShadow
{
    const TCHAR* CubeFile = TEXT("ShadowProjectionPixelShader.usf");
    const TCHAR* VelocityFile = TEXT("TemporalSuperResolution/TSRDilateVelocity.usf");
    const TCHAR* ProjectionFile = TEXT("VirtualShadowMaps/VirtualShadowMapProjection.usf");
    const TCHAR* CompositeFile = TEXT("VirtualShadowMaps/VirtualShadowMapProjectionComposite.usf");

    static bool ReadShader(const FString& Source, const TCHAR* File, const TCHAR* Fingerprint, FString& Out)
    {
        if (!FFileHelper::LoadFileToString(Out, *(Source / File))) return false;
        Out.ReplaceInline(TEXT("\r\n"), TEXT("\n"));
        return FMD5::HashAnsiString(*Out).Equals(Fingerprint, ESearchCase::IgnoreCase);
    }

    static void WriteShader(const FString& Mirror, const TCHAR* File, const FString& Code)
    {
        const FString Path = Mirror / File;
        FString Old;
        if (FFileHelper::LoadFileToString(Old,*Path) && Code == Old) return;
        IFileManager::Get().MakeDirectory(*FPaths::GetPath(Path), true);
        if (!FFileHelper::SaveStringToFile(Code, *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
            UE_LOG(LogTemp, Fatal, TEXT("Cannot prepare local shadow shader %s"),File);
    }

    static void Patch(FString& Code, const TCHAR* Pattern, const TCHAR* Replacement)
    {
        if (Code.ReplaceInline(Pattern,Replacement,ESearchCase::CaseSensitive) != 1)
            UE_LOG(LogTemp, Fatal, TEXT("Local shadow integration mismatch at %s"),Pattern);
    }

    static void InstallCube(const FString& Mirror, FString& Pixel, FString& Filter)
    {
        // Scope the specialization to the point-light projection pass. Other
        // readers of the shared engine include keep their original kernels.
        const TCHAR* Ring = TEXT("UNROLL for(int i = 0; i < 29; ++i)");
        Patch(Filter, Ring,
            TEXT("\n#if !SHADING_PATH_MOBILE && !FORWARD_SHADING && !SUBPIXEL_SHADOW\n")
            TEXT("        float Marker = McShadowMarker();\n")
            TEXT("        [branch] if (Marker == 73523.f && InvShadowmapResolution <= (1.f / 512.f))\n")
            TEXT("        {\n")
            TEXT("            float Ratio = rcp(1024.f * InvShadowmapResolution);\n")
            TEXT("            float Bias = -(DepthBias * Ratio + SlopeDepthBias) / ShadowPosition.w;\n")
            TEXT("            return McCompactCubePCF(InShadowDepthCubeTexture, InShadowDepthCubeTextureSampler,\n")
            TEXT("                NormalizedLightVector, SideVector, UpVector, CompareDistance, Bias, Ratio);\n")
            TEXT("        }\n")
            TEXT("        [branch] if (Marker == 73522.f || Marker == 73523.f)\n")
            TEXT("        {\n")
            TEXT("            float Visibility;\n")
            TEXT("            [branch] if (McUniformCubePCF(InShadowDepthCubeTexture, InShadowDepthCubeTextureSampler,\n")
            TEXT("                NormalizedLightVector, CubeFaceIndex, InvShadowmapResolution,\n")
            TEXT("                CompareDistance, ShadowDepthBias, Visibility)) return Visibility;\n")
            TEXT("        }\n")
            TEXT("#endif\n")
            TEXT("        UNROLL for(int i = 0; i < 29; ++i)"));
        Patch(Pixel, TEXT("#include \"ShadowProjectionCommon.ush\""),
            TEXT("#define MC_VSM_READER 0\n")
            TEXT("#include \"/MinecraftUEViewer/Private/McLocalShadow.ush\"\n")
            TEXT("#include \"/MinecraftUEViewer/Private/McCubeShadow.ush\"\n")
            TEXT("#include \"McCubeProjectionCommon.ush\""));
        WriteShader(Mirror, TEXT("McCubeProjectionCommon.ush"), Filter);
        WriteShader(Mirror, CubeFile, Pixel);
    }

    static void Install(FString& Projection, FString& Composite, FString& Pixel, FString& Cluster, FString& Velocity)
    {
        Patch(Velocity, TEXT("#include \"TSRDepthVelocityAnalysis.ush\""),
            TEXT("#include \"TSRDepthVelocityAnalysis.ush\"\n#include \"/MinecraftUEViewer/Private/McLightMotion.ush\""));
        Patch(Velocity, TEXT("IsMovingMask = select(bHasPixelAnimation, tsr_half(1.0), IsMovingMask);"),
            TEXT("IsMovingMask = select(bHasPixelAnimation || McAnimatedLighting(TranslatedWorldPosition), tsr_half(1.0), IsMovingMask);"));
        // The one-pass texture is still produced for hair, debugging, and ordinary views.
        // In the opted-in view every light looks up its own VSM when shading the receiver.
        Patch(Projection,TEXT("#include \"../Common.ush\""),
            TEXT("#include \"../Common.ush\"\n#define MC_VSM_READER 0\n#include \"/MinecraftUEViewer/Private/McLocalShadow.ush\""));
        Patch(Projection,TEXT("const FCulledLightsGridHeader LightGridHeader = VirtualShadowMapGetLightsGridHeader(LocalPixelPos, SceneDepth);"),
            TEXT("#if !VISUALIZE_OUTPUT\n")
            TEXT("        [branch] if (!bIsHairInput && McUseLocalShadow())\n")
            TEXT("        {\n")
            TEXT("            OutShadowMaskBits[PixelPos] = InitializePackedShadowMask();\n")
            TEXT("            return;\n")
            TEXT("        }\n")
            TEXT("#endif\n")
            TEXT("        const FCulledLightsGridHeader LightGridHeader = VirtualShadowMapGetLightsGridHeader(LocalPixelPos, SceneDepth);"));
        const TCHAR* Include = TEXT("#define MC_VSM_READER 1\n#include \"/MinecraftUEViewer/Private/McLocalShadow.ush\"\n");
        const TCHAR* MaskInclude = TEXT("#include \"VirtualShadowMaps/VirtualShadowMapMaskBitsCommon.ush\"");
        const FString Reader = FString(MaskInclude) + TEXT("\n") + Include;
        Patch(Pixel, MaskInclude, *Reader);
        Patch(Cluster, MaskInclude, *Reader);
        Patch(Pixel,TEXT("float ShadowMask = GetVirtualShadowMapMaskForLight("),
            TEXT("[branch] if (McUseLocalShadow())\n")
            TEXT("        {\n")
            TEXT("#if SUBSTRATE_GBUFFER_FORMAT==1\n")
            TEXT("            float3 N = SubstrateUnpackTopLayerData(Substrate.TopLayerTexture.Load(uint3(InputParams.PixelPos,0))).WorldNormal;\n")
            TEXT("#else\n")
            TEXT("            float3 N = GetGBufferDataUint(uint2(InputParams.PixelPos),true).WorldNormal;\n")
            TEXT("#endif\n")
            TEXT("            return McLocalVisibility(VirtualShadowMapId,TranslatedWorldPosition,SceneDepth,N).xxxx;\n")
            TEXT("        }\n")
            TEXT("        float ShadowMask = GetVirtualShadowMapMaskForLight("));
        Patch(Cluster,TEXT("LightAttenuation = GetVirtualShadowMapMaskForLight("),
            TEXT("#if !USE_HAIR_LIGHTING\n")
            TEXT("            [branch] if (McUseLocalShadow())\n")
            TEXT("            {\n")
            TEXT("#if SUBSTRATE_GBUFFER_FORMAT==1\n")
            TEXT("                float3 N = SubstrateUnpackTopLayerData(Substrate.TopLayerTexture.Load(uint3(PixelPos,0))).WorldNormal;\n")
            TEXT("#else\n")
            TEXT("                float3 N = ScreenSpaceData.GBuffer.WorldNormal;\n")
            TEXT("#endif\n")
            TEXT("                LightAttenuation = McLocalVisibility(LocalLight.Internal.VirtualShadowMapId,TranslatedWorldPosition,SceneDepth,N).xxxx;\n")
            TEXT("            }\n")
            TEXT("            else\n")
            TEXT("#endif\n")
            TEXT("            LightAttenuation = GetVirtualShadowMapMaskForLight("));
        const FString CompositeInclude = FString(TEXT("#include \"VirtualShadowMapMaskBitsCommon.ush\"\n")) + Include;
        Patch(Composite,TEXT("#include \"VirtualShadowMapMaskBitsCommon.ush\""),*CompositeInclude);
        // SV_Position.z belongs to the fullscreen triangle. Reconstruct each
        // receiver from the depth texture, keeping sky lanes finite for quad
        // derivatives and excluding them from the shadow lookup.
        Patch(Composite,TEXT("float ShadowMask = GetVirtualShadowMapMaskForLight("),
            TEXT("[branch] if (McUseLocalShadow())\n")
            TEXT("    {\n")
            TEXT("        float3 Receiver = SvPositionToTranslatedWorld(float4(SvPosition.xy, DeviceZ > 0.f ? DeviceZ : 1.f, 1.f));\n")
            TEXT("        float3 N = cross(ddy(Receiver),ddx(Receiver));\n")
            TEXT("        if (DeviceZ <= 0.f) { OutShadowMask = 1.f; return; }\n")
            TEXT("        N *= rsqrt(max(dot(N,N),1.e-14f));\n")
            TEXT("        OutShadowMask = EncodeLightAttenuation(McLocalVisibility(CompositeVirtualShadowMapId,Receiver,SceneDepth,N).xxxx);\n")
            TEXT("        return;\n")
            TEXT("    }\n")
            TEXT("    float ShadowMask = GetVirtualShadowMapMaskForLight("));
    }
}
#endif
