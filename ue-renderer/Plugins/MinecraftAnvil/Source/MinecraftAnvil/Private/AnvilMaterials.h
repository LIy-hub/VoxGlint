#pragma once

#include "AnvilDynamicMaterials.h"
#include "Misc/StringBuilder.h"

namespace MinecraftAnvil
{
struct FStateProperty
{
    FAnsiStringView Name;
    FAnsiStringView Value;
};

class FMaterialTable
{
public:
    void BeginColumn(FIntPoint At) { Column = At; bUsedDynamic = false; }
    bool LoadOverrides(const FString& Path, FString& OutError);
    FBlockMaterial ResolveBlock(FAnsiStringView Name, TArrayView<FStateProperty> Properties);
    FBiomeColors ResolveBiome(FAnsiStringView Name) const;
    static FBiomeColors DefaultBiome();

    uint64 OverridesHash = 0;
    TSharedPtr<FDynamicMaterialRegistry, ESPMode::ThreadSafe> Dynamic;
    mutable bool bUsedDynamic = false;

private:
    TArray<ANSICHAR> OverrideKeys;
    TMap<FAnsiStringView, FBlockMaterial> Blocks;
    TMap<FAnsiStringView, FBiomeColors> Biomes;
    TAnsiStringBuilder<256> StateKey;
    FIntPoint Column = FIntPoint::ZeroValue;
};
}
