using System;
using System.Collections.Generic;
using System.IO;
using UnrealBuildTool;

public class MinecraftUEViewer : ModuleRules
{
    public MinecraftUEViewer(ReadOnlyTargetRules Target) : base(Target)
    {
        PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
        bUseUnity = false; // Bridge implementation files have translation-unit-local helpers and namespace imports.
        PublicDependencyModuleNames.AddRange(new[] { "Core", "CoreUObject", "Engine" });
        PrivateDependencyModuleNames.AddRange(new[]
        {
            "InputCore", "Sockets", "ProceduralMeshComponent",
            "ApplicationCore", "Slate", "SlateCore", "RenderCore", "Renderer", "RHI", "ImageCore", "Niagara", "AssetRegistry"
        });
        PrivateIncludePaths.Add(System.IO.Path.Combine(EngineDirectory, "Source/Runtime/Renderer/Internal"));
        if (Target.bBuildEditor)
        {
            PrivateDependencyModuleNames.AddRange(new[] { "UnrealEd", "NiagaraShader" });
            PrivateIncludePaths.Add(System.IO.Path.Combine(EngineDirectory, "Plugins/FX/Niagara/Source/Niagara/Internal"));
            PrivateIncludePaths.Add(System.IO.Path.Combine(EngineDirectory, "Plugins/FX/Niagara/Source/NiagaraShader/Internal"));
        }
        if (Target.Platform == UnrealTargetPlatform.Win64)
        {
            PrivateDependencyModuleNames.AddRange(new[] { "D3D12RHI", "MinecraftVoxelClipmap" });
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
        AddOptionalGraphicsPlugin(Target, EnabledGraphicsPlugins, "XeSS", "MCUE_WITH_XESS", "XeSSBlueprint", "XeFGBlueprint", "XeFGRHI");
        AddOptionalGraphicsPlugin(Target, EnabledGraphicsPlugins, "FSR", "MCUE_WITH_FSR", "FFXFrameInterpolation", "FFXShared");
        AddOptionalGraphicsPlugin(Target, EnabledGraphicsPlugins, "StreamlineDLSSG", "MCUE_WITH_DLSSG",
            "StreamlineDLSSGBlueprint", "StreamlineReflexBlueprint");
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
