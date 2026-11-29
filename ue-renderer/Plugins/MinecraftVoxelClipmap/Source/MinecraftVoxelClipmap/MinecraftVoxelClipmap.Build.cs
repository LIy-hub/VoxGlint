using UnrealBuildTool;

public class MinecraftVoxelClipmap : ModuleRules
{
    public MinecraftVoxelClipmap(ReadOnlyTargetRules Target) : base(Target)
    {
        PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
        PublicDependencyModuleNames.AddRange(new[] { "Core", "CoreUObject", "Engine" });
        PrivateDependencyModuleNames.AddRange(new[] { "ImageCore", "Projects", "RenderCore", "Renderer", "RHI", "MinecraftAnvil" });
    }
}
