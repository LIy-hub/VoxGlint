#include "AnvilMaterials.h"

#include "AnvilRead.h"
#include "Dom/JsonObject.h"
#include "Hash/xxhash.h"
#include "Misc/FileHelper.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeWave1AnvilGlassTest, "MinecraftUEViewer.Wave1.AnvilGlass",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBridgeWave1AnvilGlassTest::RunTest(const FString&)
{
    MinecraftAnvil::FMaterialTable Materials;
    const auto CheckGlass = [this, &Materials](FAnsiStringView Block, const TCHAR* Label, uint8 Alpha)
    {
        const auto Material = Materials.ResolveBlock(Block, {});
        TestEqual(FString(Label) + TEXT(" emissive"), Material.Emissive, 0.0f);
        TestTrue(FString(Label) + TEXT(" translucent alpha"), Material.LinearRGBA.A < 0.9f);
        TestEqual(FString(Label) + TEXT(" alpha byte"), FMath::RoundToInt(Material.LinearRGBA.A * 255.0f), int32(Alpha));
    };
    CheckGlass("minecraft:tinted_glass", TEXT("Tinted glass"), 170);
    CheckGlass("minecraft:red_stained_glass", TEXT("Red stained glass"), 155);
    CheckGlass("minecraft:blue_stained_glass_pane", TEXT("Blue stained glass pane"), 155);
    CheckGlass("minecraft:glass", TEXT("Plain glass"), 115);
    return true;
}
#endif

namespace MinecraftAnvil
{
namespace
{
FLinearColor SrgbColor(uint32 RGB, uint8 Alpha = 255)
{
    return FLinearColor::FromSRGBColor(FColor(uint8(RGB >> 16), uint8(RGB >> 8), uint8(RGB), Alpha));
}

FBlockMaterial Material(uint32 RGB, float Roughness = 0.9f, bool bOpaque = true,
    ETint Tint = ETint::None, float Emissive = 0, uint8 Alpha = 255)
{
    return {SrgbColor(RGB, Alpha), Roughness, Emissive, Tint, Tint == ETint::Water, bOpaque, false};
}

FBiomeColors Biome(uint32 Grass, uint32 Foliage, uint32 Water = 0x3f76e4)
{
    return {SrgbColor(Grass), SrgbColor(Foliage), SrgbColor(Water)};
}

struct FDyeColor
{
    FAnsiStringView Name;
    uint32 Concrete;
    uint32 Terracotta;
};

constexpr FDyeColor DyeColors[] = {
    {"white", 0xcfd5d6, 0xd1b2a1}, {"orange", 0xe06100, 0xa25426},
    {"magenta", 0xa9309f, 0x96586d}, {"light_blue", 0x2489c7, 0x716d8a},
    {"yellow", 0xf1af15, 0xba8524}, {"lime", 0x5ea818, 0x677535},
    {"pink", 0xd6658f, 0xa14e4e}, {"gray", 0x36393d, 0x392a23},
    {"light_gray", 0x7d7d73, 0x876b62}, {"cyan", 0x157788, 0x565b5b},
    {"purple", 0x641f9c, 0x764556}, {"blue", 0x2c2e8f, 0x4a3b5b},
    {"brown", 0x603b1f, 0x4d3323}, {"green", 0x495b24, 0x4c532a},
    {"red", 0x8e2121, 0x8f3d2e}, {"black", 0x15171a, 0x251610}
};

FBlockMaterial VanillaMaterial(FAnsiStringView Name, bool bLit)
{
    if (Name == "air" || Name == "cave_air" || Name == "void_air" || Name == "structure_void")
    {
        return {FLinearColor::Transparent, 1, 0, ETint::None, false, false, true};
    }
    if (Name == "redstone_lamp" || Name == "furnace" || Name == "blast_furnace" || Name == "smoker")
    {
        return bLit ? Material(0xc77b3b, 0.75f, true, ETint::None, 0.87f) : Material(0x65564b);
    }
    if (Name.EndsWith("copper_bulb"))
    {
        return bLit ? Material(0xec9b59, 0.55f, true, ETint::None, 0.67f) : Material(0x95624b, 0.55f);
    }

    static const TMap<FAnsiStringView, FBlockMaterial> Exact = {
        {"water", Material(0xffffff, 0.16f, false, ETint::Water, 0, 155)},
        {"bubble_column", Material(0xffffff, 0.16f, false, ETint::Water, 0, 155)},
        {"kelp", Material(0xffffff, 0.16f, false, ETint::Water, 0, 155)},
        {"kelp_plant", Material(0xffffff, 0.16f, false, ETint::Water, 0, 155)},
        {"seagrass", Material(0xffffff, 0.16f, false, ETint::Water, 0, 155)},
        {"tall_seagrass", Material(0xffffff, 0.16f, false, ETint::Water, 0, 155)},
        {"lava", Material(0xff6b18, 0.55f, false, ETint::None, 1)},
        {"grass_block", Material(0xffffff, 0.92f, true, ETint::Grass)},
        {"short_grass", Material(0xffffff, 0.9f, false, ETint::Grass)},
        {"tall_grass", Material(0xffffff, 0.9f, false, ETint::Grass)},
        {"fern", Material(0xffffff, 0.9f, false, ETint::Grass)},
        {"large_fern", Material(0xffffff, 0.9f, false, ETint::Grass)},
        {"birch_leaves", Material(0xffffff, 0.85f, false, ETint::Birch)},
        {"spruce_leaves", Material(0xffffff, 0.85f, false, ETint::Spruce)},
        {"lily_pad", Material(0xffffff, 0.85f, false, ETint::LilyPad)},
        {"cherry_leaves", Material(0xeac2d5, 0.85f, false)},
        {"pale_oak_leaves", Material(0x7b8175, 0.85f, false)},
        {"dirt", Material(0x866043)}, {"coarse_dirt", Material(0x775439)},
        {"rooted_dirt", Material(0x90674d)}, {"dirt_path", Material(0x94744a)},
        {"podzol", Material(0x695039)}, {"mycelium", Material(0x74636d)},
        {"mud", Material(0x3d3a3e)}, {"clay", Material(0xa1a6b5)},
        {"stone", Material(0x7e7e7e)}, {"cobblestone", Material(0x797979)},
        {"andesite", Material(0x868785)}, {"granite", Material(0x977269)},
        {"diorite", Material(0xb7b7b7)}, {"tuff", Material(0x6d6d63)},
        {"calcite", Material(0xdedfd9)}, {"deepslate", Material(0x535257)},
        {"cobbled_deepslate", Material(0x4e4e53)}, {"bedrock", Material(0x515151)},
        {"gravel", Material(0x878384)}, {"sand", Material(0xdacfa0)},
        {"red_sand", Material(0xbd6421)}, {"terracotta", Material(0x9e644b)},
        {"snow_block", Material(0xf1f7f8)}, {"snow", Material(0xf1f7f8, 0.92f, false)},
        {"powder_snow", Material(0xe8f1f6, 0.92f, false)},
        {"ice", Material(0x91b8fb, 0.29f, false, ETint::None, 0, 200)},
        {"packed_ice", Material(0x8baff0, 0.35f)}, {"blue_ice", Material(0x729dfa, 0.3f)},
        {"moss_block", Material(0x596e2c)}, {"moss_carpet", Material(0x596e2c, 0.92f, false)},
        {"netherrack", Material(0x6e3333)}, {"end_stone", Material(0xdcdca0)},
        {"basalt", Material(0x505155)}, {"blackstone", Material(0x302b35)},
        {"soul_sand", Material(0x514034)}, {"soul_soil", Material(0x4c392d)},
        {"obsidian", Material(0x201b30)}, {"crying_obsidian", Material(0x382055, 0.72f, true, ETint::None, 0.67f)},
        {"glowstone", Material(0xa87957, 0.8f, true, ETint::None, 1)},
        {"shroomlight", Material(0xe79b57, 0.82f, true, ETint::None, 1)},
        {"sea_lantern", Material(0xafdbd5, 0.48f, true, ETint::None, 1)},
        {"magma_block", Material(0x8b3c22, 0.88f, true, ETint::None, 0.2f)},
        {"bricks", Material(0x986153)}, {"stone_bricks", Material(0x7a7975)},
        {"mossy_stone_bricks", Material(0x74775e)}, {"cracked_stone_bricks", Material(0x71716e)},
        {"polished_deepslate", Material(0x4a4b4e)}, {"deepslate_bricks", Material(0x47474a)},
        {"deepslate_tiles", Material(0x3c3c3e)}, {"smooth_stone", Material(0xa2a2a2)},
        {"polished_blackstone", Material(0x38343f)},
        {"pale_oak_planks", Material(0xdad3cc)}, {"birch_planks", Material(0xc3b27a)},
        {"spruce_planks", Material(0x755535)}, {"dark_oak_planks", Material(0x49361f)},
        {"mangrove_planks", Material(0x75403c)}, {"cherry_planks", Material(0xe2b3ac)},
        {"quartz_block", Material(0xe8e4db)}, {"smooth_quartz", Material(0xe8e4db)},
        {"quartz_bricks", Material(0xe4dfd5)}, {"quartz_pillar", Material(0xe9e4da)},
        {"tinted_glass", Material(0x5e5261, 0.2f, false, ETint::None, 0, 170)},
        {"torch", Material(0xf3c16a, 0.82f, false, ETint::None, 0.93f)},
        {"wall_torch", Material(0xf3c16a, 0.82f, false, ETint::None, 0.93f)},
        {"lantern", Material(0xf3a547, 0.55f, false, ETint::None, 1)},
        {"soul_lantern", Material(0x58cbe6, 0.55f, false, ETint::None, 0.67f)},
        {"glow_lichen", Material(0x83908c, 0.95f, false, ETint::None, 0.47f)},
        {"vine", Material(0xffffff, 0.87f, false, ETint::Foliage)},
        {"cactus", Material(0x527b30, 0.85f, false)},
        {"sugar_cane", Material(0x9dbb59, 0.87f, false)},
        {"bamboo", Material(0x769833, 0.87f, false)}
    };
    if (const FBlockMaterial* Match = Exact.Find(Name))
    {
        return *Match;
    }
    if (Name.EndsWith("_leaves"))
    {
        return Material(0xffffff, 0.87f, false, ETint::Foliage);
    }
    const auto Dye = [](FAnsiStringView Prefix) -> const FDyeColor*
    {
        for (const FDyeColor& Entry : DyeColors)
        {
            if (Entry.Name == Prefix) { return &Entry; }
        }
        return nullptr;
    };
    for (FAnsiStringView Suffix : {FAnsiStringView("_concrete"), FAnsiStringView("_concrete_powder"),
        FAnsiStringView("_wool"), FAnsiStringView("_terracotta"), FAnsiStringView("_glazed_terracotta"),
        FAnsiStringView("_stained_glass"), FAnsiStringView("_stained_glass_pane")})
    {
        if (!Name.EndsWith(Suffix)) { continue; }
        if (const FDyeColor* Entry = Dye(Name.LeftChop(Suffix.Len())))
        {
            if (Suffix == "_stained_glass" || Suffix == "_stained_glass_pane")
            {
                FBlockMaterial Glass = Material(Entry->Concrete, 0.2f, false, ETint::None, 0, 155);
                Glass.LinearRGBA = FMath::Lerp(Glass.LinearRGBA, SrgbColor(0x9eb4c5, 155), 0.32f);
                return Glass;
            }
            return Material(Suffix == "_terracotta" || Suffix == "_glazed_terracotta" ? Entry->Terracotta : Entry->Concrete);
        }
    }
    if (Name.EndsWith("glass") || Name.EndsWith("glass_pane"))
    {
        return Material(0xaebfce, 0.17f, false, ETint::None, 0, 115);
    }
    if (Name.EndsWith("_log") || Name.EndsWith("_stem") || Name.EndsWith("_wood"))
    {
        return Material(0x6d5538);
    }
    if (Name.EndsWith("sandstone"))
    {
        return Material(Name.Contains("red_") ? 0xbd6a2a : 0xd9ce9c);
    }
    if (Name.EndsWith("_ore"))
    {
        return Material(Name.StartsWith("deepslate_") ? 0x58535a : 0x868183);
    }
    if (Name.EndsWith("_slab") || Name.EndsWith("_stairs") || Name.EndsWith("_wall"))
    {
        if (Name.Contains("quartz")) { return Material(0xe8e4db, 0.85f, false); }
        if (Name.Contains("deepslate")) { return Material(0x505154, 0.85f, false); }
        if (Name.Contains("blackstone")) { return Material(0x38343f, 0.85f, false); }
        if (Name.Contains("stone_brick")) { return Material(0x7a7975, 0.85f, false); }
        return Material(0x8e8a83, 0.85f, false);
    }
    if (Name.EndsWith("_flower") || Name.EndsWith("_sapling") || Name.EndsWith("_mushroom") ||
        Name.EndsWith("_tulip") || Name.EndsWith("_roots") || Name.EndsWith("_vines"))
    {
        return Material(0x78974d, 0.87f, false);
    }
    if (Name.EndsWith("_fence") || Name.EndsWith("_gate") || Name.EndsWith("_door") ||
        Name.EndsWith("_trapdoor") || Name.EndsWith("_sign") || Name.EndsWith("_button") ||
        Name.EndsWith("_pressure_plate") || Name.EndsWith("_carpet"))
    {
        return Material(0xa18a66, 0.85f, false);
    }
    return Material(Name.EndsWith("_planks") ? 0xaa8b58 : 0x87837c);
}

bool ReadColor(const FJsonObject& Object, const TCHAR* Field, FLinearColor& Result)
{
    FString Value;
    if (!Object.TryGetStringField(Field, Value))
    {
        return false;
    }
    Value.RemoveFromStart(TEXT("#"));
    if (Value.Len() != 6)
    {
        return false;
    }
    for (const TCHAR Digit : Value)
    {
        if (!FChar::IsHexDigit(Digit))
        {
            return false;
        }
    }
    Result = FLinearColor::FromSRGBColor(FColor::FromHex(Value));
    return true;
}

bool ReadMaterial(const FJsonObject& Object, FBlockMaterial& Result)
{
    const TArray<TSharedPtr<FJsonValue>>* Colors = nullptr;
    if (!Object.TryGetArrayField(TEXT("linearRGBA"), Colors) || Colors->Num() != 4 ||
        !Object.TryGetNumberField(TEXT("roughness"), Result.Roughness) ||
        !Object.TryGetNumberField(TEXT("emissive"), Result.Emissive) ||
        !Object.TryGetBoolField(TEXT("isOpaque"), Result.bIsOpaque) ||
        !Object.TryGetBoolField(TEXT("isWater"), Result.bIsWater))
    {
        return false;
    }
    const auto IsUnit = [](double Value) { return Value >= 0.0 && Value <= 1.0; };
    if (!IsUnit(Result.Roughness) || !IsUnit(Result.Emissive))
    {
        return false;
    }
    for (int32 Index = 0; Index < 4; ++Index)
    {
        double Component;
        if (!(*Colors)[Index]->TryGetNumber(Component) || !IsUnit(Component))
        {
            return false;
        }
        Result.LinearRGBA.Component(Index) = float(Component);
    }
    if (Object.HasField(TEXT("isAir")) && !Object.TryGetBoolField(TEXT("isAir"), Result.bIsAir))
    {
        return false;
    }
    if (Object.HasField(TEXT("tint")))
    {
        FString Tint;
        if (!Object.TryGetStringField(TEXT("tint"), Tint)) { return false; }
        if (Tint == TEXT("grass")) { Result.Tint = ETint::Grass; }
        else if (Tint == TEXT("foliage")) { Result.Tint = ETint::Foliage; }
        else if (Tint == TEXT("water")) { Result.Tint = ETint::Water; }
        else if (Tint != TEXT("none")) { return false; }
    }
    return true;
}
}

bool FMaterialTable::LoadOverrides(const FString& Path, FString& OutError)
{
    FSharedReadFile File;
    const FFileStamp Stamp = File.Open(Path);
    if (Stamp.State != EFileState::Open || Stamp.Size == 0 || Stamp.Size > 1024 * 1024)
    {
        OutError = FString::Printf(TEXT("Cannot open material overrides (expected 1 byte to 1 MiB): %s"), *Path);
        return false;
    }

    TArray<uint8> Data;
    Data.SetNumUninitialized(int32(Stamp.Size));
    if (!File.ReadAt(0, Data.GetData(), Data.Num()) || !(File.GetStamp() == Stamp))
    {
        OutError = FString::Printf(TEXT("Could not read a stable material override file: %s"), *Path);
        return false;
    }

    FString Json;
    FFileHelper::BufferToString(Json, Data.GetData(), Data.Num());
    TSharedPtr<FJsonObject> Root;
    if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Json), Root) || !Root.IsValid())
    {
        OutError = FString::Printf(TEXT("Invalid material override JSON: %s"), *Path);
        return false;
    }

    // ASCII keys are at most as large as their source JSON. Reserve once so views stay valid.
    OverrideKeys.Reserve(Data.Num());
    const auto ReadTable = [this, &Root, &OutError](const TCHAR* Field, auto& Table, auto ReadEntry)
    {
        if (!Root->HasField(Field))
        {
            return true;
        }
        const TSharedPtr<FJsonObject>* Entries = nullptr;
        if (!Root->TryGetObjectField(Field, Entries))
        {
            OutError = FString::Printf(TEXT("Material override field '%s' must be an object"), Field);
            return false;
        }
        for (const auto& Pair : (*Entries)->Values)
        {
            const FStringView Key(*Pair.Key, Pair.Key.Len());
            typename std::remove_reference_t<decltype(Table)>::ValueType Rule;
            const TSharedPtr<FJsonObject>* Entry = nullptr;
            if (!Pair.Value->TryGetObject(Entry) || !ReadEntry(**Entry, Rule) || Key.IsEmpty() ||
                Key.Len() > OverrideKeys.Max() - OverrideKeys.Num())
            {
                OutError = FString::Printf(TEXT("Invalid %s override for '%.*s'"), Field, Key.Len(), Key.GetData());
                return false;
            }
            const int32 Start = OverrideKeys.Num();
            for (TCHAR Char : Key)
            {
                if (Char < 33 || Char > 126)
                {
                    OutError = FString::Printf(TEXT("Invalid non-ASCII or whitespace in override key '%.*s'"), Key.Len(), Key.GetData());
                    return false;
                }
                OverrideKeys.Add(ANSICHAR(Char));
            }
            Table.Add(FAnsiStringView(OverrideKeys.GetData() + Start, Key.Len()), Rule);
        }
        return true;
    };
    if (!ReadTable(TEXT("blocks"), Blocks, ReadMaterial) ||
        !ReadTable(TEXT("biomes"), Biomes, [](const FJsonObject& Object, FBiomeColors& Colors)
        {
            return ReadColor(Object, TEXT("grass"), Colors.Grass) && ReadColor(Object, TEXT("foliage"), Colors.Foliage) &&
                ReadColor(Object, TEXT("water"), Colors.Water);
        }))
    {
        return false;
    }
    OverridesHash = FXxHash64::HashBuffer(Data.GetData(), Data.Num()).Hash;
    return true;
}

FBlockMaterial FMaterialTable::ResolveBlock(FAnsiStringView Name, TArrayView<FStateProperty> Properties)
{
    const FBlockMaterial* Exact = nullptr;
    if (!Blocks.IsEmpty() && !Properties.IsEmpty())
    {
        Properties.Sort([](const FStateProperty& A, const FStateProperty& B) { return A.Name.Compare(B.Name) < 0; });
        StateKey.Reset();
        StateKey << Name << '[';
        for (int32 Index = 0; Index < Properties.Num(); ++Index)
        {
            if (Index != 0) { StateKey << ','; }
            StateKey << Properties[Index].Name << '=' << Properties[Index].Value;
        }
        StateKey << ']';
        Exact = Blocks.Find(StateKey.ToView());
    }

    bool bLit = false;
    bool bWaterlogged = false;
    bool bDoubleSlab = false;
    bool bSnowy = false;
    FAnsiStringView AxisValue;
    for (const FStateProperty& Property : Properties)
    {
        bLit |= Property.Name == "lit" && Property.Value == "true";
        bWaterlogged |= Property.Name == "waterlogged" && Property.Value == "true";
        bDoubleSlab |= Property.Name == "type" && Property.Value == "double";
        bSnowy |= Property.Name == "snowy" && Property.Value == "true";
        if (Property.Name == "axis") AxisValue = Property.Value;
    }
    const auto ApplyWaterlogging = [bWaterlogged](FBlockMaterial& Material)
    {
        if (!bWaterlogged) return;
        Material.bIsWater = true;
        Material.bIsOpaque = false;
        Material.VisualIndex = FColumnVisualInfo::InvalidIndex;
    };
    if (Exact)
    {
        FBlockMaterial Result = *Exact;
        ApplyWaterlogging(Result);
        return Result;
    }
    const auto ResolveVisual = [&]() -> uint16
    {
        if (!Name.StartsWith("minecraft:")) return FColumnVisualInfo::InvalidIndex;
        int32 Idx = INDEX_NONE;
        if (bSnowy)
        {
            StateKey.Reset();
            StateKey << Name << "[snowy=true]";
            Idx = FindCanonicalBlockVisualIndex(StateKey.ToView());
        }
        if (Idx == INDEX_NONE && (AxisValue == "x" || AxisValue == "z"))
        {
            StateKey.Reset();
            StateKey << Name << "[axis=" << AxisValue << ']';
            Idx = FindCanonicalBlockVisualIndex(StateKey.ToView());
        }
        if (Idx == INDEX_NONE && bLit)
        {
            StateKey.Reset();
            StateKey << Name << "[lit=true]";
            Idx = FindCanonicalBlockVisualIndex(StateKey.ToView());
        }
        if (Idx == INDEX_NONE) Idx = FindCanonicalBlockVisualIndex(Name);
        return Idx != INDEX_NONE ? uint16(Idx) : FColumnVisualInfo::InvalidIndex;
    };
    if (const FBlockMaterial* Override = Blocks.Find(Name))
    {
        FBlockMaterial Result = *Override;
        ApplyWaterlogging(Result);
        if (!Result.bIsWater && !Result.bIsAir) Result.VisualIndex = ResolveVisual();
        return Result;
    }
    const bool bVanillaNamespace = Name.StartsWith("minecraft:");
    FBlockMaterial Result = bVanillaNamespace ? VanillaMaterial(Name.RightChop(10), bLit) : Material(0x87837c);
    if (Dynamic && (!bVanillaNamespace || Result.LinearRGBA == SrgbColor(0x87837c)))
    {
        bUsedDynamic = true;
        FBlockMaterial Resolved;
        if (Dynamic->FindBlock(FDynamicMaterialRegistry::NormalizeBlockKey(Name, bLit, bSnowy, bWaterlogged), Column, Resolved))
        {
            ApplyWaterlogging(Resolved);
            return Resolved;
        }
    }
    if (bSnowy && (Name == "minecraft:grass_block" || Name == "minecraft:podzol" || Name == "minecraft:mycelium"))
    {
        Result.LinearRGBA = SrgbColor(0xeef4f6);
        Result.Tint = ETint::None;
    }
    Result.bIsOpaque |= bDoubleSlab && Name.EndsWith("_slab");
    ApplyWaterlogging(Result);
    if (Name.StartsWith("minecraft:") && !Result.bIsOpaque && !Result.bIsWater && !Result.bIsAir)
    {
        const FAnsiStringView Block = Name.RightChop(10);
        Result.bIsFineDetail = Block == "short_grass" || Block == "tall_grass"
            || Block == "fern" || Block == "large_fern" || Block == "vine" || Block == "glow_lichen"
            || Block.EndsWith("_flower") || Block.EndsWith("_sapling") || Block.EndsWith("_torch")
            || Block == "torch" || Block == "poppy" || Block == "dandelion" || Block == "dead_bush";
    }
    if (!Result.bIsWater && !Result.bIsAir && !Result.bIsFineDetail)
    {
        Result.VisualIndex = ResolveVisual();
    }
    return Result;
}

FBiomeColors FMaterialTable::DefaultBiome()
{
    return Biome(0x91bd59, 0x77ab2f);
}

FBiomeColors FMaterialTable::ResolveBiome(FAnsiStringView Name) const
{
    if (const FBiomeColors* Override = Biomes.Find(Name))
    {
        return *Override;
    }
    static const TMap<FAnsiStringView, FBiomeColors> Exact = {
        {"minecraft:swamp", Biome(0x6a7039, 0x6a7039, 0x617b64)},
        {"minecraft:mangrove_swamp", Biome(0x6a7039, 0x8db127, 0x3a7a6a)},
        {"minecraft:desert", Biome(0xbfb755, 0xaea42a)},
        {"minecraft:savanna", Biome(0xbfb755, 0xaea42a)},
        {"minecraft:badlands", Biome(0x90814d, 0x9e814d)},
        {"minecraft:wooded_badlands", Biome(0x90814d, 0x9e814d)},
        {"minecraft:eroded_badlands", Biome(0x90814d, 0x9e814d)},
        {"minecraft:jungle", Biome(0x59c93c, 0x30bb0b)},
        {"minecraft:bamboo_jungle", Biome(0x59c93c, 0x30bb0b)},
        {"minecraft:sparse_jungle", Biome(0x64c73f, 0x3eb80f)},
        {"minecraft:dark_forest", Biome(0x507a32, 0x59ae30)},
        {"minecraft:pale_garden", Biome(0x778272, 0x878d76, 0x76889d)},
        {"minecraft:forest", Biome(0x79c05a, 0x59ae30)},
        {"minecraft:taiga", Biome(0x86b783, 0x68a464)},
        {"minecraft:cherry_grove", Biome(0xb6db61, 0xb6db61, 0x5db7ef)},
        {"minecraft:warm_ocean", Biome(0x91bd59, 0x77ab2f, 0x43d5ee)},
        {"minecraft:lukewarm_ocean", Biome(0x91bd59, 0x77ab2f, 0x45adf2)},
        {"minecraft:deep_lukewarm_ocean", Biome(0x91bd59, 0x77ab2f, 0x45adf2)},
        {"minecraft:cold_ocean", Biome(0x80b497, 0x60a17b, 0x3d57d6)},
        {"minecraft:deep_cold_ocean", Biome(0x80b497, 0x60a17b, 0x3d57d6)},
        {"minecraft:frozen_ocean", Biome(0x80b497, 0x60a17b, 0x3938c9)},
        {"minecraft:deep_frozen_ocean", Biome(0x80b497, 0x60a17b, 0x3938c9)},
        {"minecraft:frozen_river", Biome(0x80b497, 0x60a17b, 0x3938c9)}
    };
    const FBiomeColors* Match = Exact.Find(Name);
    const FBiomeColors Fallback = Match ? *Match :
        (Name.StartsWith("minecraft:snowy_") ? Biome(0x80b497, 0x60a17b) : DefaultBiome());
    if (Dynamic)
    {
        FBiomeColors Colors;
        bool bNeedsVerification = false;
        const bool bFound = Dynamic->FindBiome(FString(Name.Len(), Name.GetData()), Column, Colors, &bNeedsVerification);
        bUsedDynamic |= !Name.StartsWith("minecraft:") || bNeedsVerification || (bFound && Colors != Fallback);
        if (bFound) return Colors;
    }
    return Fallback;
}

namespace
{
struct FCanonicalVisualTable
{
    TArray<FString> Storage;
    TArray<FAnsiString> AnsiKeys;
    TArray<FCanonicalBlockVisualProps> Props;
    TMap<FAnsiStringView, int32> Lookup;

    void AddKey(const ANSICHAR* Key)
    {
        if (AnsiKeys.Num() >= MaxCanonicalBlockVisuals) return;
        const FAnsiStringView View(Key);
        if (Lookup.Contains(View)) return;
        const int32 Index = AnsiKeys.Add(FAnsiString(Key));
        FAnsiStringView Base = View;
        bool bLit = false, bSnowy = false;
        int32 Bracket = INDEX_NONE;
        if (View.FindChar('[', Bracket))
        {
            const FAnsiStringView State = View.RightChop(Bracket);
            bLit = State.Contains("lit=true");
            bSnowy = State.Contains("snowy=true");
            Base = View.Left(Bracket);
        }
        FBlockMaterial Mat = Base.StartsWith("minecraft:") ? VanillaMaterial(Base.RightChop(10), bLit) : Material(0x87837c);
        if (bSnowy && (Base == "minecraft:grass_block" || Base == "minecraft:podzol" || Base == "minecraft:mycelium"))
        {
            Mat.LinearRGBA = SrgbColor(0xeef4f6);
            Mat.Tint = ETint::None;
        }
        const FColor Packed = Mat.LinearRGBA.ToFColor(false);
        FCanonicalBlockVisualProps P;
        P.LinearAlbedoRGB8 = uint32(Packed.R) | (uint32(Packed.G) << 8) | (uint32(Packed.B) << 16);
        P.Roughness = uint8(FMath::RoundToInt(FMath::Clamp(Mat.Roughness, 0.0f, 1.0f) * 255.0f));
        P.bVegetation = Mat.Tint == ETint::Grass || Mat.Tint == ETint::Foliage
            || Mat.Tint == ETint::Spruce || Mat.Tint == ETint::Birch || Mat.Tint == ETint::LilyPad;
        P.bEmissive = Mat.Emissive > 0.0f;
        Props.Add(P);
        // Lookup populated after array stabilizes so views never dangle.
    }

    FCanonicalVisualTable()
    {
        AnsiKeys.Reserve(MaxCanonicalBlockVisuals);
        Props.Reserve(MaxCanonicalBlockVisuals);
        static constexpr const ANSICHAR* CoreKeys[] = {
            "minecraft:grass_block", "minecraft:grass_block[snowy=true]", "minecraft:dirt", "minecraft:coarse_dirt",
            "minecraft:rooted_dirt", "minecraft:dirt_path", "minecraft:podzol", "minecraft:podzol[snowy=true]",
            "minecraft:mycelium", "minecraft:mycelium[snowy=true]", "minecraft:mud", "minecraft:packed_mud",
            "minecraft:mud_bricks", "minecraft:clay", "minecraft:sand", "minecraft:red_sand", "minecraft:gravel",
            "minecraft:suspicious_sand", "minecraft:suspicious_gravel", "minecraft:moss_block", "minecraft:pale_moss_block",
            "minecraft:snow_block", "minecraft:snow", "minecraft:powder_snow", "minecraft:ice", "minecraft:packed_ice",
            "minecraft:blue_ice", "minecraft:sandstone", "minecraft:chiseled_sandstone", "minecraft:cut_sandstone",
            "minecraft:smooth_sandstone", "minecraft:red_sandstone", "minecraft:chiseled_red_sandstone",
            "minecraft:cut_red_sandstone", "minecraft:smooth_red_sandstone", "minecraft:farmland",
            "minecraft:hay_block", "minecraft:hay_block[axis=x]", "minecraft:hay_block[axis=z]",
            "minecraft:stone", "minecraft:cobblestone", "minecraft:mossy_cobblestone", "minecraft:smooth_stone",
            "minecraft:granite", "minecraft:polished_granite", "minecraft:diorite", "minecraft:polished_diorite",
            "minecraft:andesite", "minecraft:polished_andesite", "minecraft:calcite", "minecraft:tuff",
            "minecraft:polished_tuff", "minecraft:tuff_bricks", "minecraft:chiseled_tuff", "minecraft:dripstone_block",
            "minecraft:deepslate", "minecraft:cobbled_deepslate", "minecraft:polished_deepslate",
            "minecraft:deepslate_bricks", "minecraft:cracked_deepslate_bricks", "minecraft:deepslate_tiles",
            "minecraft:cracked_deepslate_tiles", "minecraft:chiseled_deepslate", "minecraft:bedrock",
            "minecraft:stone_bricks", "minecraft:mossy_stone_bricks", "minecraft:cracked_stone_bricks",
            "minecraft:chiseled_stone_bricks", "minecraft:bricks",
            "minecraft:coal_ore", "minecraft:deepslate_coal_ore", "minecraft:iron_ore", "minecraft:deepslate_iron_ore",
            "minecraft:copper_ore", "minecraft:deepslate_copper_ore", "minecraft:gold_ore", "minecraft:deepslate_gold_ore",
            "minecraft:redstone_ore", "minecraft:deepslate_redstone_ore", "minecraft:lapis_ore", "minecraft:deepslate_lapis_ore",
            "minecraft:diamond_ore", "minecraft:deepslate_diamond_ore", "minecraft:emerald_ore", "minecraft:deepslate_emerald_ore",
            "minecraft:raw_iron_block", "minecraft:raw_copper_block", "minecraft:raw_gold_block",
            "minecraft:amethyst_block", "minecraft:budding_amethyst", "minecraft:prismarine",
            "minecraft:prismarine_bricks", "minecraft:dark_prismarine", "minecraft:sea_lantern",
            "minecraft:sponge", "minecraft:wet_sponge", "minecraft:pumpkin", "minecraft:carved_pumpkin",
            "minecraft:jack_o_lantern", "minecraft:melon", "minecraft:cactus",
            "minecraft:brown_mushroom_block", "minecraft:red_mushroom_block", "minecraft:mushroom_stem",
            "minecraft:bone_block", "minecraft:bone_block[axis=x]", "minecraft:bone_block[axis=z]",
            "minecraft:azalea_leaves", "minecraft:flowering_azalea_leaves",
            "minecraft:mangrove_roots", "minecraft:muddy_mangrove_roots",
            "minecraft:bamboo_block", "minecraft:bamboo_planks", "minecraft:bamboo_mosaic",
            "minecraft:crimson_stem", "minecraft:warped_stem", "minecraft:crimson_planks", "minecraft:warped_planks",
            "minecraft:nether_wart_block", "minecraft:warped_wart_block", "minecraft:shroomlight",
            "minecraft:quartz_block", "minecraft:smooth_quartz", "minecraft:quartz_bricks",
            "minecraft:quartz_pillar", "minecraft:quartz_pillar[axis=x]", "minecraft:quartz_pillar[axis=z]",
            "minecraft:chiseled_quartz_block", "minecraft:glass", "minecraft:tinted_glass",
            "minecraft:bookshelf", "minecraft:crafting_table",
            "minecraft:furnace", "minecraft:furnace[lit=true]", "minecraft:blast_furnace", "minecraft:blast_furnace[lit=true]",
            "minecraft:smoker", "minecraft:smoker[lit=true]", "minecraft:redstone_lamp", "minecraft:redstone_lamp[lit=true]",
            "minecraft:glowstone", "minecraft:lantern", "minecraft:soul_lantern",
            "minecraft:iron_block", "minecraft:gold_block", "minecraft:diamond_block", "minecraft:emerald_block",
            "minecraft:lapis_block", "minecraft:redstone_block", "minecraft:coal_block",
            "minecraft:copper_block", "minecraft:exposed_copper", "minecraft:weathered_copper", "minecraft:oxidized_copper",
            "minecraft:cut_copper", "minecraft:exposed_cut_copper", "minecraft:weathered_cut_copper", "minecraft:oxidized_cut_copper",
            "minecraft:netherite_block", "minecraft:ancient_debris", "minecraft:obsidian", "minecraft:crying_obsidian",
            "minecraft:netherrack", "minecraft:nether_bricks", "minecraft:red_nether_bricks", "minecraft:cracked_nether_bricks",
            "minecraft:basalt", "minecraft:polished_basalt", "minecraft:smooth_basalt",
            "minecraft:blackstone", "minecraft:polished_blackstone", "minecraft:polished_blackstone_bricks", "minecraft:gilded_blackstone",
            "minecraft:soul_sand", "minecraft:soul_soil", "minecraft:magma_block",
            "minecraft:nether_quartz_ore", "minecraft:nether_gold_ore",
            "minecraft:end_stone", "minecraft:end_stone_bricks", "minecraft:purpur_block", "minecraft:purpur_pillar",
            "minecraft:slime_block", "minecraft:honey_block", "minecraft:honeycomb_block",
            "minecraft:bee_nest", "minecraft:beehive",
            "minecraft:ochre_froglight", "minecraft:verdant_froglight", "minecraft:pearlescent_froglight",
            "minecraft:sculk", "minecraft:sculk_catalyst", "minecraft:terracotta"
        };
        for (const ANSICHAR* Key : CoreKeys) AddKey(Key);

        static constexpr const ANSICHAR* Woods[] = {
            "oak", "spruce", "birch", "jungle", "acacia", "dark_oak", "mangrove", "cherry", "pale_oak"
        };
        TAnsiStringBuilder<64> Buf;
        for (const ANSICHAR* Wood : Woods)
        {
            const auto Add = [&](const ANSICHAR* Prefix, const ANSICHAR* Suffix)
            {
                Buf.Reset();
                Buf << "minecraft:" << Prefix << Wood << Suffix;
                AddKey(Buf.ToString());
            };
            Add("", "_log");
            Add("", "_log[axis=x]");
            Add("", "_log[axis=z]");
            Add("stripped_", "_log");
            Add("", "_wood");
            Add("", "_planks");
            Add("", "_leaves");
        }
        static constexpr const ANSICHAR* ColorSuffixes[] = {
            "_wool", "_concrete", "_concrete_powder", "_terracotta", "_stained_glass"
        };
        for (const FDyeColor& Dye : DyeColors)
        {
            for (const ANSICHAR* Suffix : ColorSuffixes)
            {
                Buf.Reset();
                Buf << "minecraft:" << Dye.Name << Suffix;
                AddKey(Buf.ToString());
            }
        }
        Lookup.Reserve(AnsiKeys.Num());
        for (int32 I = 0; I < AnsiKeys.Num(); ++I) Lookup.Add(FAnsiStringView(AnsiKeys[I]), I);
    }
};

const FCanonicalVisualTable& CanonicalVisualTable()
{
    static const FCanonicalVisualTable Table;
    return Table;
}
}

int32 FindCanonicalBlockVisualIndex(FAnsiStringView Key)
{
    const int32* Found = CanonicalVisualTable().Lookup.Find(Key);
    return Found ? *Found : INDEX_NONE;
}

int32 GetCanonicalBlockVisualCount()
{
    return CanonicalVisualTable().AnsiKeys.Num();
}

FAnsiStringView GetCanonicalBlockVisualKey(int32 VisualIndex)
{
    const auto& Keys = CanonicalVisualTable().AnsiKeys;
    return Keys.IsValidIndex(VisualIndex) ? FAnsiStringView(Keys[VisualIndex]) : FAnsiStringView();
}

FCanonicalBlockVisualProps GetCanonicalBlockVisualProps(int32 VisualIndex)
{
    return VisualIndex >= GetCanonicalBlockVisualCount() && VisualIndex < MaxCanonicalBlockVisuals
        ? FDynamicMaterialRegistry::GetActiveVisualProps(VisualIndex) : GetStaticCanonicalBlockVisualProps(VisualIndex);
}

FCanonicalBlockVisualProps GetStaticCanonicalBlockVisualProps(int32 VisualIndex)
{
    const auto& Props = CanonicalVisualTable().Props;
    return Props.IsValidIndex(VisualIndex) ? Props[VisualIndex] : FCanonicalBlockVisualProps{};
}
}
