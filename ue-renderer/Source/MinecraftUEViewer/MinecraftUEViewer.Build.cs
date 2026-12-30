using System;
using System.Collections.Generic;
using System.IO;
using UnrealBuildTool;

public class MinecraftUEViewer : ModuleRules
{
    public MinecraftUEViewer(ReadOnlyTargetRules Target) : base(Target)
    {
        PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
        AddEngineThirdPartyPrivateStaticDependencies(Target, "OpenSSL");
        bUseUnity = false; // Bridge implementation files have translation-unit-local helpers and namespace imports.
        PublicDependencyModuleNames.AddRange(new[] { "Core", "CoreUObject", "Engine" });
        PrivateDependencyModuleNames.AddRange(new[]
        {
            "InputCore", "Sockets", "ProceduralMeshComponent",
            "ApplicationCore", "Slate", "SlateCore", "RenderCore", "Renderer", "RHI", "ImageCore", "Niagara", "AssetRegistry"
        });
        PrivateIncludePaths.Add(System.IO.Path.Combine(EngineDirectory, "Source/Runtime/Renderer/Internal"));
        // Installed builds may omit Renderer private headers. Never select the
        // plugin GI method unless this engine exports the hook used by VoxGlint.
        string RendererPrivate = Path.Combine(EngineDirectory, "Source/Runtime/Renderer/Private");
        bool HasGiDelegate = File.Exists(Path.Combine(RendererPrivate, "DeferredShadingRenderer.h"));
        bool HasNativeLights = File.Exists(Path.Combine(RendererPrivate, "ColoredTransmissionParameters.h"))
            && File.Exists(Path.Combine(EngineDirectory, "Shaders/Private/ColoredTransmission.ush"));
        if (HasGiDelegate || HasNativeLights) PrivateIncludePaths.Add(RendererPrivate);
        PrivateDefinitions.Add("VOXGLINT_GI_DELEGATE=" + (HasGiDelegate ? "1" : "0"));
        PrivateDefinitions.Add("VOXGLINT_NATIVE_LIGHTS=" + (HasNativeLights ? "1" : "0"));
        if (Target.Platform == UnrealTargetPlatform.Mac)
        {
            PrivateDependencyModuleNames.Add("MetalRHI");
            PrivateIncludePathModuleNames.Add("MetalCPP");
            PublicFrameworks.Add("MetalFX");
        }
        if (Target.bBuildEditor)
        {
            PrivateDependencyModuleNames.AddRange(new[] { "UnrealEd", "NiagaraShader" });
            PrivateIncludePaths.Add(System.IO.Path.Combine(EngineDirectory, "Plugins/FX/Niagara/Source/Niagara/Internal"));
            PrivateIncludePaths.Add(System.IO.Path.Combine(EngineDirectory, "Plugins/FX/Niagara/Source/NiagaraShader/Internal"));
        }
        PrivateDependencyModuleNames.AddRange(new[] { "MinecraftAnvil", "MinecraftVoxelClipmap", "Json", "Projects" });
        if (Target.Platform == UnrealTargetPlatform.Win64)
        {
            PrivateDependencyModuleNames.Add("D3D12RHI");
            PublicSystemLibraries.Add("dwmapi.lib");
        }
        var EnabledGraphicsPlugins = new HashSet<string>(Target.EnablePlugins, StringComparer.OrdinalIgnoreCase);
        if (Target.Platform == UnrealTargetPlatform.Win64 && Target.ProjectFile != null &&
            ProjectDescriptor.FromFile(Target.ProjectFile).Plugins is { } ProjectPlugins)
        {
            foreach (var Plugin in ProjectPlugins)
            {
                if (Plugin.bEnabled)
                {
                    EnabledGraphicsPlugins.Add(Plugin.Name);
                }
            }
        }
        EnabledGraphicsPlugins.ExceptWith(Target.DisablePlugins);
        AddOptionalGraphicsPlugin(Target, EnabledGraphicsPlugins, "DLSS", "MCUE_WITH_DLSS", "DLSSBlueprint");
        AddOptionalGraphicsPlugin(Target, EnabledGraphicsPlugins, "XeSS", "MCUE_WITH_XESS", "XeSSBlueprint", "XeFGBlueprint", "XeFGRHI", "XeFGCore");
        AddOptionalGraphicsPlugin(Target, EnabledGraphicsPlugins, "FSR", "MCUE_WITH_FSR", "FFXFrameInterpolation", "FFXShared");
        AddOptionalGraphicsPlugin(Target, EnabledGraphicsPlugins, "StreamlineDLSSG", "MCUE_WITH_DLSSG",
            "StreamlineDLSSGBlueprint", "StreamlineReflexBlueprint", "StreamlineCore");
    }

    private void AddOptionalGraphicsPlugin(ReadOnlyTargetRules Target, HashSet<string> Selected, string Plugin,
        string Define, params string[] Modules)
    {
        bool Enabled = Selected.Contains(Plugin) && Target.Platform == UnrealTargetPlatform.Win64 && Target.ProjectFile != null &&
            File.Exists(Path.Combine(Target.ProjectFile.Directory.FullName, "Plugins", "Upscalers", Plugin, Plugin + ".uplugin"));
        PrivateDefinitions.Add(Define + (Enabled ? "=1" : "=0"));
        if (Enabled)
        {
            PrivateDependencyModuleNames.AddRange(Modules);
        }
    }
}
