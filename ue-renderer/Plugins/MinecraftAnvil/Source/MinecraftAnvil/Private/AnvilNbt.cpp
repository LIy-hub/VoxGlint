#include "AnvilNbt.h"

namespace MinecraftAnvil
{
namespace
{
enum class ETag : uint8
{
    End, Byte, Short, Int, Long, Float, Double, ByteArray, String, List, Compound, IntArray, LongArray
};

constexpr int32 ScalarBytes(ETag Tag)
{
    switch (Tag)
    {
    case ETag::Byte: return 1;
    case ETag::Short: return 2;
    case ETag::Int: case ETag::Float: return 4;
    case ETag::Long: case ETag::Double: return 8;
    default: return 0;
    }
}

template <typename FSetIndex>
bool Unpack(FBytes Data, int32 PaletteSize, int32 MinBits, int32 Count, FSetIndex SetIndex)
{
    if (PaletteSize == 1 && Data.IsEmpty())
    {
        for (int32 Index = 0; Index < Count; ++Index)
        {
            SetIndex(Index, 0);
        }
        return true;
    }

    const int32 Bits = FMath::Max(MinBits, int32(FMath::CeilLogTwo(uint32(PaletteSize))));
    const int32 EntriesPerLong = 64 / Bits;
    const uint64 Mask = (uint64(1) << Bits) - 1;
    if (Data.Num() != FMath::DivideAndRoundUp(Count, EntriesPerLong) * 8)
    {
        return false;
    }

    int32 Index = 0;
    for (int32 Offset = 0; Offset < Data.Num(); Offset += 8)
    {
        uint64 Word = ReadBE64(Data.GetData() + Offset);
        const int32 End = FMath::Min(Index + EntriesPerLong, Count);
        for (; Index < End; ++Index, Word >>= Bits)
        {
            const int32 Value = int32(Word & Mask);
            if (Value >= PaletteSize)
            {
                return false;
            }
            SetIndex(Index, Value);
        }
    }
    return true;
}

// 26.4 saves resolved biomes per block. Older saves and the network cache store one
// value per 4x4x4 cell. Packed lengths are disjoint, even when DataVersion follows sections.
bool UnpackBiomes(FBytes Data, int32 PaletteSize, uint16 (&Samples)[64])
{
    const bool bPerBlock = Data.Num() >= SectionVoxels / 8;
    if (!bPerBlock && PaletteSize > 64) { return false; }
    int32 Count = 0;
    return Unpack(Data, PaletteSize, 1, bPerBlock ? SectionVoxels : 64,
        [&Samples, &Count, bPerBlock](int32 Index, int32 Value)
        {
            // The low two bits of each Y, Z, X nibble select the same centers as McPalettes.
            if (!bPerBlock || (Index & 0x333) == 0x222) { Samples[Count++] = uint16(Value); }
        }) && Count == 64;
}
}

// Views point into one decompressed chunk. Unused tags are skipped without allocating a tag tree.
class FChunkDecoder::FReader
{
public:
    explicit FReader(FBytes Data) : Remaining(Data) {}

    bool Next(ETag& Tag, FAnsiStringView& Name)
    {
        return ReadType(Tag) && (Tag == ETag::End || ReadString(Name));
    }

    bool ReadByte(uint8& Value)
    {
        FBytes Bytes;
        if (!Take(1, Bytes)) { return false; }
        Value = Bytes[0];
        return true;
    }

    bool ReadInt(int32& Value)
    {
        FBytes Bytes;
        if (!Take(4, Bytes)) { return false; }
        Value = int32(ReadBE32(Bytes.GetData()));
        return true;
    }

    bool ReadString(FAnsiStringView& Value)
    {
        FBytes Length;
        FBytes Text;
        if (!Take(2, Length) || !Take(ReadBE16(Length.GetData()), Text)) { return false; }
        Value = FAnsiStringView(reinterpret_cast<const ANSICHAR*>(Text.GetData()), Text.Num());
        return true;
    }

    bool ReadArray(int32 ElementBytes, FBytes& Value)
    {
        int32 Count;
        return ReadInt(Count) && Count >= 0 && Count <= Remaining.Num() / ElementBytes &&
            Take(Count * ElementBytes, Value);
    }

    bool ReadList(ETag& Element, int32& Count)
    {
        return ReadType(Element) && ReadInt(Count) && Count >= 0 && Count <= Remaining.Num() &&
            (Count == 0 || Element != ETag::End);
    }

    template <typename FReadEntry>
    bool ReadPaletted(int32 MaxEntries, FBytes& PackedData, FReadEntry ReadEntry)
    {
        bool bHasPalette = false;
        bool bHasData = false;
        ETag Tag;
        FAnsiStringView Name;
        while (Next(Tag, Name))
        {
            if (Tag == ETag::End) { return bHasPalette; }
            if (Name == "palette")
            {
                ETag Element;
                int32 Count;
                if (Tag != ETag::List || bHasPalette || !ReadList(Element, Count) ||
                    Count < 1 || Count > MaxEntries)
                {
                    return false;
                }
                bHasPalette = true;
                for (int32 Index = 0; Index < Count; ++Index)
                {
                    if (!ReadEntry(Element)) { return false; }
                }
            }
            else if (Name == "data")
            {
                if (Tag != ETag::LongArray || bHasData || !ReadArray(8, PackedData)) { return false; }
                bHasData = true;
            }
            else if (!Skip(Tag)) { return false; }
        }
        return false;
    }

    bool Skip(ETag Tag, int32 Depth = 0)
    {
        if (Depth >= 64) { return false; }
        FBytes Unused;
        if (const int32 Size = ScalarBytes(Tag)) { return Take(Size, Unused); }
        switch (Tag)
        {
        case ETag::ByteArray: return ReadArray(1, Unused);
        case ETag::IntArray: return ReadArray(4, Unused);
        case ETag::LongArray: return ReadArray(8, Unused);
        case ETag::String:
        {
            FAnsiStringView Ignored;
            return ReadString(Ignored);
        }
        case ETag::List:
        {
            ETag Element;
            int32 Count;
            if (!ReadList(Element, Count)) { return false; }
            if (const int32 Size = ScalarBytes(Element))
            {
                return Count <= Remaining.Num() / Size && Take(Count * Size, Unused);
            }
            for (int32 Index = 0; Index < Count; ++Index)
            {
                if (!Skip(Element, Depth + 1)) { return false; }
            }
            return true;
        }
        case ETag::Compound:
        {
            ETag Child;
            FAnsiStringView Name;
            while (Next(Child, Name))
            {
                if (Child == ETag::End) { return true; }
                if (!Skip(Child, Depth + 1)) { return false; }
            }
            return false;
        }
        default: return false;
        }
    }

    bool AtEnd() const { return Remaining.IsEmpty(); }

private:
    bool Take(int32 Size, FBytes& Result)
    {
        if (Size > Remaining.Num()) { return false; }
        Result = Remaining.Left(Size);
        Remaining.RightChopInline(Size);
        return true;
    }

    bool ReadType(ETag& Tag)
    {
        uint8 Id;
        if (!ReadByte(Id) || Id > uint8(ETag::LongArray)) { return false; }
        Tag = ETag(Id);
        return true;
    }

    FBytes Remaining;
};

void FChunkDecoder::AddPaletteBlock(FAnsiStringView Name, TArrayView<FStateProperty> State)
{
    const int32 Index = BlockPalette.Add(Materials.ResolveBlock(Name, State));
    const FBlockMaterial& Material = BlockPalette[Index];
    // Keep block identity independently of the optional visual/tint lookup. Untinted
    // cherry leaves are foliage, while biome-tinted grass blocks are solid ground.
    const bool bLeaves = !Material.bIsWater && !Material.bIsOpaque && Material.Emissive == 0 && Name.EndsWith("_leaves");
    BlockWords.Add(Material.bIsAir ? 0 : uint16(Index | BlockPresent
        | (Material.bIsOpaque && !Material.bIsWater ? BlockOccludes : 0)
        | (Material.bIsWater ? BlockWater : 0) | (bLeaves ? BlockLeaves : 0)));
}

bool FChunkDecoder::ReadBlock(FReader& Reader)
{
    FAnsiStringView BlockName;
    FAnsiStringView Name;
    ETag Tag;
    bool bHasProperties = false;
    Properties.Reset();

    while (Reader.Next(Tag, Name))
    {
        if (Tag == ETag::End)
        {
            if (BlockName.IsEmpty()) { return false; }
            AddPaletteBlock(BlockName, Properties);
            return true;
        }
        // Heterogeneous NBT lists wrap a bare string in a compound under the empty key.
        if (Name == "Name" || Name == "id" || Name.IsEmpty())
        {
            if (Tag != ETag::String || !BlockName.IsEmpty() || !Reader.ReadString(BlockName) ||
                BlockName.IsEmpty() || BlockName.Len() > 512) { return false; }
        }
        else if (Name == "Properties" || Name == "properties")
        {
            if (Tag != ETag::Compound || bHasProperties) { return false; }
            bHasProperties = true;
            ETag PropertyTag;
            FAnsiStringView PropertyName;
            for (;;)
            {
                if (!Reader.Next(PropertyTag, PropertyName)) { return false; }
                if (PropertyTag == ETag::End) { break; }
                FAnsiStringView Value;
                if (PropertyTag != ETag::String || Properties.Num() >= 64 || PropertyName.Len() > 128 ||
                    !Reader.ReadString(Value) || Value.Len() > 128)
                {
                    return false;
                }
                Properties.Add({PropertyName, Value});
            }
        }
        else if (!Reader.Skip(Tag)) { return false; }
    }
    return false;
}

bool FChunkDecoder::ReadSection(FReader& Reader, FDecodedChunk& Chunk, TBitArray<TInlineAllocator<8>>& Seen, bool bLegacy)
{
    BlockPalette.Reset();
    BlockWords.Reset();
    BiomePalette.Reset();
    FBytes BlockData;
    FBytes BiomeData;
    FBytes SkyLight;
    FBytes BlockLight;
    int32 SectionY = MIN_int32;
    ETag Tag;
    FAnsiStringView Name;

    for (;;)
    {
        if (!Reader.Next(Tag, Name)) { return false; }
        if (Tag == ETag::End) { break; }
        if (Name == "Y")
        {
            if (SectionY != MIN_int32) { return false; }
            if (Tag == ETag::Byte)
            {
                uint8 Y;
                if (!Reader.ReadByte(Y)) { return false; }
                SectionY = int8(Y);
            }
            else if (Tag == ETag::Int)
            {
                if (!Reader.ReadInt(SectionY)) { return false; }
            }
            else if (!Reader.Skip(Tag)) { return false; }
        }
        else if (Name == "SkyLight" || Name == "BlockLight")
        {
            if (Tag == ETag::ByteArray)
            {
                FBytes& Light = Name == "SkyLight" ? SkyLight : BlockLight;
                if (!Reader.ReadArray(1, Light)) { return false; }
                if (Light.Num() != SectionVoxels / 2) { Light = {}; }
            }
            else if (!Reader.Skip(Tag)) { return false; }
        }
        else if (Name == "block_states")
        {
            if (Tag != ETag::Compound || !BlockPalette.IsEmpty() ||
                !Reader.ReadPaletted(SectionVoxels, BlockData, [this, &Reader](ETag Element)
                {
                    if (Element == ETag::Compound) { return ReadBlock(Reader); }
                    // 26.4 can store the entire palette as a homogeneous list of block IDs.
                    FAnsiStringView Id;
                    if (Element != ETag::String || !Reader.ReadString(Id) || Id.IsEmpty() || Id.Len() > 512) { return false; }
                    AddPaletteBlock(Id, {});
                    return true;
                }))
            {
                return false;
            }
        }
        else if (bLegacy && Name == "Palette")
        {
            ETag Element;
            int32 Count;
            if (Tag != ETag::List || !BlockPalette.IsEmpty() || !Reader.ReadList(Element, Count)
                || Element != ETag::Compound || Count < 1 || Count > SectionVoxels) { return false; }
            for (int32 Index = 0; Index < Count; ++Index)
            {
                if (!ReadBlock(Reader)) { return false; }
            }
        }
        else if (bLegacy && Name == "BlockStates")
        {
            if (Tag != ETag::LongArray || !BlockData.IsEmpty() || !Reader.ReadArray(8, BlockData)) { return false; }
        }
        else if (Name == "biomes")
        {
            if (Tag != ETag::Compound || !BiomePalette.IsEmpty() ||
                !Reader.ReadPaletted(SectionVoxels, BiomeData, [this, &Reader](ETag Element)
                {
                    FAnsiStringView BiomeName;
                    if (Element != ETag::String || !Reader.ReadString(BiomeName) || BiomeName.IsEmpty() || BiomeName.Len() > 512) { return false; }
                    BiomePalette.Add(Materials.ResolveBiome(BiomeName));
                    return true;
                }))
            {
                return false;
            }
        }
        else if (!Reader.Skip(Tag)) { return false; }
    }

    if (SectionY < -128 || SectionY > 127) { return true; }
    if (Seen[SectionY + 128]) { return false; }
    Seen[SectionY + 128] = true;
    const int32 SectionIndex = SectionY - Chunk.MinSectionY;
    if (!Chunk.Sections.IsValidIndex(SectionIndex)) { return true; }

    FDecodedSection& Section = Chunk.Sections[SectionIndex];
    Section.bHasSkyLight = !SkyLight.IsEmpty();
    if (Section.bHasSkyLight)
    {
        FMemory::Memcpy(Section.Light, SkyLight.GetData(), SkyLight.Num());
    }
    static constexpr uint8 DarkSection[SectionVoxels / 2]{};
    if (!BlockLight.IsEmpty() && FMemory::Memcmp(BlockLight.GetData(), DarkSection, sizeof(DarkSection)) != 0)
    {
        Section.BlockLightNibbles.Append(BlockLight.GetData(), BlockLight.Num());
    }
    if (!BiomePalette.IsEmpty())
    {
        uint16 Samples[64];
        if (UnpackBiomes(BiomeData, BiomePalette.Num(), Samples))
        {
            // Keep byte-sized indices even when a modded per-block palette exceeds 256 entries.
            if (BiomePalette.Num() <= 256) { Section.BiomePalette = BiomePalette; }
            for (int32 Index = 0; Index < 64; ++Index)
            {
                Section.BiomeIndices[Index] = BiomePalette.Num() <= 256
                    ? uint8(Samples[Index]) : uint8(Section.BiomePalette.Add(BiomePalette[Samples[Index]]));
            }
        }
    }
    // Old worlds provide useful boundary light sections outside the 0..255 block range.
    constexpr int32 ExpandedHeightDataVersion = 2825;
    const bool bLegacyBlockHeight = bLegacy && Chunk.DataVersion < ExpandedHeightDataVersion;
    if (BlockPalette.IsEmpty() || (bLegacyBlockHeight && (SectionY < 0 || SectionY >= 16))) { return true; }

    if (BlockPalette.Num() == 1 && BlockPalette[0].bIsAir && BlockData.IsEmpty()) { return true; }
    uint16* SectionBlocks = Chunk.Blocks.GetData() + SectionIndex * SectionVoxels;
    if (!Unpack(BlockData, BlockPalette.Num(), 4, SectionVoxels, [this, &Section, SectionBlocks](int32 Index, int32 Value)
        {
            SectionBlocks[Index] = BlockWords[Value];
            Section.bHasBlocks |= SectionBlocks[Index] != 0;
        })) { return false; }
    Section.BlockPalette = BlockPalette;
    return true;
}

bool FChunkDecoder::Decode(FBytes Nbt, FIntPoint ExpectedChunk, FDecodedChunk& Chunk)
{
    Materials.BeginColumn(ExpectedChunk);
    FReader Reader(Nbt);
    ETag Tag;
    FAnsiStringView Name;
    if (!Reader.Next(Tag, Name) || Tag != ETag::Compound) { return false; }

    FMemory::Memzero(Chunk.Blocks.GetData(), Chunk.Blocks.Num() * sizeof(uint16));
    Chunk.DataVersion = 0;
    Chunk.bBeforeTerrain = false;
    for (FDecodedSection& Section : Chunk.Sections)
    {
        Section.bHasBlocks = false;
        Section.bHasSkyLight = false;
        Section.BlockLightNibbles.Reset();
        Section.BiomePalette.Reset();
    }

    return ReadChunkTags(Reader, ExpectedChunk, Chunk, false) && Reader.AtEnd();
}

bool FChunkDecoder::ReadChunkTags(FReader& Reader, FIntPoint ExpectedChunk, FDecodedChunk& Chunk, bool bLegacy)
{
    ETag Tag;
    FAnsiStringView Name;
    FBytes LegacyBiomes;
    bool bHasX = false;
    bool bHasZ = false;
    bool bHasSections = false;
    while (Reader.Next(Tag, Name))
    {
        if (Tag == ETag::End)
        {
            if (!LegacyBiomes.IsEmpty()) { ApplyLegacyBiomes(LegacyBiomes, Chunk); }
            return bHasSections || (Chunk.bBeforeTerrain && bHasX && bHasZ);
        }
        if (!bLegacy && Name == "DataVersion")
        {
            if (Tag != ETag::Int || !Reader.ReadInt(Chunk.DataVersion)) { return false; }
        }
        else if (Tag == ETag::String && (Name == "Status" || Name == "status"))
        {
            FAnsiStringView Generation;
            if (!Reader.ReadString(Generation)) return false;
            if (Generation.StartsWith("minecraft:")) Generation = Generation.RightChop(10);
            // Only recognized stages before terrain generation. A fully generated
            // air column (e.g. a void dimension) still belongs to the saved world.
            Chunk.bBeforeTerrain = Generation == "empty" || Generation == "structure_starts"
                || Generation == "structure_references" || Generation == "biomes";
        }
        else if (!bLegacy && Name == "Level")
        {
            if (Tag != ETag::Compound || bHasSections || !ReadChunkTags(Reader, ExpectedChunk, Chunk, true)) { return false; }
            bHasSections = true;
        }
        else if (Name == "xPos" || Name == "zPos")
        {
            const bool bX = Name == "xPos";
            bool& bHasCoordinate = bX ? bHasX : bHasZ;
            int32 Coordinate;
            if (Tag != ETag::Int || bHasCoordinate || !Reader.ReadInt(Coordinate) ||
                Coordinate != (bX ? ExpectedChunk.X : ExpectedChunk.Y)) { return false; }
            bHasCoordinate = true;
        }
        else if (Name == "sections" || (bLegacy && Name == "Sections"))
        {
            ETag Element;
            int32 Count;
            if (Tag != ETag::List || bHasSections || !Reader.ReadList(Element, Count) ||
                (Count && Element != ETag::Compound) || Count > 256) { return false; }
            bHasSections = true;
            TBitArray<TInlineAllocator<8>> Seen(false, 256);
            for (int32 Index = 0; Index < Count; ++Index)
            {
                if (!ReadSection(Reader, Chunk, Seen, bLegacy)) { return false; }
            }
        }
        else if (bLegacy && Name == "Biomes" && Tag == ETag::IntArray)
        {
            if (!Reader.ReadArray(4, LegacyBiomes)) { return false; }
        }
        else if (!Reader.Skip(Tag)) { return false; }
    }
    return false;
}

void FChunkDecoder::ApplyLegacyBiomes(FBytes Data, FDecodedChunk& Chunk)
{
    // 1.16/1.17 stores a numeric 4 x 64 x 4 volume for Y=0..255.
    constexpr int32 LegacyBiomeSamples = 4 * 64 * 4;
    if (Data.Num() != LegacyBiomeSamples * 4) { return; }
    const auto Resolve = [this](int32 Id)
    {
        switch (Id)
        {
        case 2: return Materials.ResolveBiome("minecraft:desert");
        case 4: case 18: case 27: case 28: return Materials.ResolveBiome("minecraft:forest");
        case 5: case 19: case 32: case 33: return Materials.ResolveBiome("minecraft:taiga");
        case 6: case 134: return Materials.ResolveBiome("minecraft:swamp");
        case 10: case 50: return Materials.ResolveBiome("minecraft:frozen_ocean");
        case 11: return Materials.ResolveBiome("minecraft:frozen_river");
        case 12: case 13: case 30: case 31: return Materials.ResolveBiome("minecraft:snowy_plains");
        case 21: case 22: case 23: case 149: case 151: case 168: case 169:
            return Materials.ResolveBiome("minecraft:jungle");
        case 29: case 157: return Materials.ResolveBiome("minecraft:dark_forest");
        case 35: case 36: return Materials.ResolveBiome("minecraft:savanna");
        case 37: case 38: case 39: case 165: case 166: case 167: return Materials.ResolveBiome("minecraft:badlands");
        case 44: case 47: return Materials.ResolveBiome("minecraft:warm_ocean");
        case 45: case 48: return Materials.ResolveBiome("minecraft:lukewarm_ocean");
        case 46: case 49: return Materials.ResolveBiome("minecraft:cold_ocean");
        default: return Materials.DefaultBiome();
        }
    };
    for (int32 SectionY = 0; SectionY < 16; ++SectionY)
    {
        const int32 SectionIndex = SectionY - Chunk.MinSectionY;
        if (!Chunk.Sections.IsValidIndex(SectionIndex)) { continue; }
        FDecodedSection& Section = Chunk.Sections[SectionIndex];
        if (!Section.bHasBlocks || !Section.BiomePalette.IsEmpty()) { continue; }
        TArray<int32, TInlineAllocator<4>> Ids;
        for (int32 Index = 0; Index < 64; ++Index)
        {
            const int32 Id = int32(ReadBE32(Data.GetData() + (SectionY * 64 + Index) * 4));
            int32 PaletteIndex = Ids.Find(Id);
            if (PaletteIndex == INDEX_NONE)
            {
                PaletteIndex = Ids.Add(Id);
                Section.BiomePalette.Add(Resolve(Id));
            }
            Section.BiomeIndices[Index] = uint8(PaletteIndex);
        }
    }
}
}

#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMcBlockBiomeLayoutTest, "MinecraftUEViewer.Anvil.BlockBiomes",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMcBlockBiomeLayoutTest::RunTest(const FString&)
{
    using namespace MinecraftAnvil;
    // Two biomes alternating along X. Only the centers of odd-numbered cells are set.
    const uint8 Compact[8] = {0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa};
    uint8 PerBlock[SectionVoxels / 8]{};
    for (int32 Y = 2; Y < 16; Y += 4)
    {
        for (int32 Z = 2; Z < 16; Z += 4)
        {
            for (int32 X = 6; X < 16; X += 8)
            {
                const int32 Bit = Y * 256 + Z * 16 + X;
                PerBlock[(Bit / 64) * 8 + 7 - (Bit % 64) / 8] |= uint8(1 << (Bit % 8));
            }
        }
    }
    uint16 Old[64]{}, Current[64]{};
    TestTrue(TEXT("4x4x4 compact palette"), UnpackBiomes(Compact, 2, Old));
    TestTrue(TEXT("16x16x16 resolved palette"), UnpackBiomes(PerBlock, 2, Current));
    TestFalse(TEXT("Truncated per-block data"), UnpackBiomes(FBytes(PerBlock, sizeof(PerBlock) - 8), 2, Current));
    for (int32 Index = 0; Index < 64; ++Index)
    {
        TestEqual(TEXT("Compact biome index"), int32(Old[Index]), Index & 1);
        TestEqual(TEXT("Resolved biome at cell center"), int32(Current[Index]), Index & 1);
    }
    return !HasAnyErrors();
}
#endif
