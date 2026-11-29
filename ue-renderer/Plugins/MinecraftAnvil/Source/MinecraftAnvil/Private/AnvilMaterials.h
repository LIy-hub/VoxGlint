#pragma once

#include "MinecraftAnvil.h"
#include "Misc/StringBuilder.h"

namespace MinecraftAnvil
{
enum class ETint : uint8 { None, Grass, Foliage, Water };

struct FBlockMaterial
{
    FLinearColor LinearRGBA = FLinearColor::White;
    float Roughness = 0.9f;
    float Emissive = 0;
    ETint Tint = ETint::None;
    bool bIsWater = false;
    bool bIsOpaque = true;
    bool bIsAir = false;
    bool bIsFineDetail = false;
};

struct FBiomeColors
{
    FLinearColor Grass;
    FLinearColor Foliage;
    FLinearColor Water;
};

struct FStateProperty
{
    FAnsiStringView Name;
    FAnsiStringView Value;
};

class FMaterialTable
{
public:
    bool LoadOverrides(const FString& Path, FString& OutError);
    FBlockMaterial ResolveBlock(FAnsiStringView Name, TArrayView<FStateProperty> Properties);
    FBiomeColors ResolveBiome(FAnsiStringView Name) const;
    static FBiomeColors DefaultBiome();

    uint64 OverridesHash = 0;

private:
    TArray<ANSICHAR> OverrideKeys;
    TMap<FAnsiStringView, FBlockMaterial> Blocks;
    TMap<FAnsiStringView, FBiomeColors> Biomes;
    TAnsiStringBuilder<256> StateKey;
};
}
