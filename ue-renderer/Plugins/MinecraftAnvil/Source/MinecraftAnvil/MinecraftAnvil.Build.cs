using UnrealBuildTool;

public class MinecraftAnvil : ModuleRules
{
    public MinecraftAnvil(ReadOnlyTargetRules Target) : base(Target)
    {
        PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
        PrivateDependencyModuleNames.AddRange(new[] { "Core", "Json" });
        PublicDependencyModuleNames.Add("Core");
        AddEngineThirdPartyPrivateStaticDependencies(Target, "zlib", "xxhash");
    }
}
