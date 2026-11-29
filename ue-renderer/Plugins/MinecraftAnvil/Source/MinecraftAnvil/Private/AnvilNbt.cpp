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
    bool ReadPaletted(ETag EntryType, int32 MaxEntries, FBytes& PackedData, FReadEntry ReadEntry)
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
                    Element != EntryType || Count < 1 || Count > MaxEntries)
                {
                    return false;
                }
                bHasPalette = true;
                for (int32 Index = 0; Index < Count; ++Index)
                {
                    if (!ReadEntry()) { return false; }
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
            BlockPalette.Add(Materials.ResolveBlock(BlockName, Properties));
            return true;
        }
        if (Name == "Name")
        {
            if (Tag != ETag::String || !BlockName.IsEmpty() || !Reader.ReadString(BlockName) ||
                BlockName.IsEmpty() || BlockName.Len() > 512) { return false; }
        }
        else if (Name == "Properties")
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
    BiomePalette.Reset();
    FBytes BlockData;
    FBytes BiomeData;
    FBytes SkyLight;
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
        else if (Name == "SkyLight")
        {
            if (Tag == ETag::ByteArray)
            {
                if (!Reader.ReadArray(1, SkyLight)) { return false; }
                if (SkyLight.Num() != SectionVoxels / 2) { SkyLight = {}; }
            }
            else if (!Reader.Skip(Tag)) { return false; }
        }
        else if (Name == "block_states")
        {
            if (Tag != ETag::Compound || !BlockPalette.IsEmpty() ||
                !Reader.ReadPaletted(ETag::Compound, SectionVoxels, BlockData, [this, &Reader] { return ReadBlock(Reader); }))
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
                !Reader.ReadPaletted(ETag::String, 64, BiomeData, [this, &Reader]
                {
                    FAnsiStringView BiomeName;
                    if (!Reader.ReadString(BiomeName) || BiomeName.IsEmpty() || BiomeName.Len() > 512) { return false; }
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
    const int32 SectionIndex = SectionY - MinY / ChunkWidth;
    if (SectionIndex < 0 || SectionIndex >= SectionsPerChunk) { return true; }

    FDecodedSection& Section = Chunk.Sections[SectionIndex];
    Section.bHasSkyLight = !SkyLight.IsEmpty();
    if (Section.bHasSkyLight)
    {
        FMemory::Memcpy(Section.Light, SkyLight.GetData(), SkyLight.Num());
    }
    if (!BiomePalette.IsEmpty())
    {
        if (!Unpack(BiomeData, BiomePalette.Num(), 1, 64, [&Section](int32 Index, int32 Value)
            {
                Section.BiomeIndices[Index] = uint8(Value);
            }))
        {
            Section.BiomePalette.Reset();
        }
        else
        {
            Section.BiomePalette = BiomePalette;
        }
    }
    // Old worlds provide useful boundary light sections outside the 0..255 block range.
    constexpr int32 ExpandedHeightDataVersion = 2825;
    const bool bLegacyBlockHeight = bLegacy && Chunk.DataVersion < ExpandedHeightDataVersion;
    if (BlockPalette.IsEmpty() || (bLegacyBlockHeight && (SectionY < 0 || SectionY >= 16))) { return true; }

    if (BlockPalette.Num() == 1 && BlockPalette[0].bIsAir && BlockData.IsEmpty()) { return true; }
    uint16* SectionBlocks = Chunk.Blocks + SectionIndex * SectionVoxels;
    if (!Unpack(BlockData, BlockPalette.Num(), 4, SectionVoxels, [this, &Section, SectionBlocks](int32 Index, int32 Value)
        {
            const FBlockMaterial& Material = BlockPalette[Value];
            const bool bOccludes = Material.bIsOpaque && !Material.bIsWater;
            SectionBlocks[Index] = Material.bIsAir ? 0 : uint16(Value | BlockPresent | (bOccludes ? BlockOccludes : 0));
            Section.bHasBlocks |= !Material.bIsAir;
        })) { return false; }
    Section.BlockPalette = BlockPalette;
    return true;
}

bool FChunkDecoder::Decode(FBytes Nbt, FIntPoint ExpectedChunk, FDecodedChunk& Chunk)
{
    FReader Reader(Nbt);
    ETag Tag;
    FAnsiStringView Name;
    if (!Reader.Next(Tag, Name) || Tag != ETag::Compound) { return false; }

    FMemory::Memzero(Chunk.Blocks, sizeof(Chunk.Blocks));
    Chunk.DataVersion = 0;
    for (FDecodedSection& Section : Chunk.Sections)
    {
        Section.bHasBlocks = false;
        Section.bHasSkyLight = false;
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
            return bHasSections;
        }
        if (!bLegacy && Name == "DataVersion")
        {
            if (Tag != ETag::Int || !Reader.ReadInt(Chunk.DataVersion)) { return false; }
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
        FDecodedSection& Section = Chunk.Sections[SectionY - MinY / ChunkWidth];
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
