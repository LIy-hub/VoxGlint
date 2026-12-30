#include "ClipmapExternalLodData.h"
#include "Containers/StringConv.h"
#include <cstring>

DEFINE_LOG_CATEGORY_STATIC(LogExternalVoxyWire, Log, All);

namespace MinecraftVoxelClipmap
{
namespace
{
class FExternalReader
{
public:
    explicit FExternalReader(TConstArrayView<uint8> Bytes) : At(Bytes.GetData()), Left(Bytes.Num()) {}

    template <typename T> T Read()
    {
        T Value{};
        if (Left < sizeof(T)) { bValid = false; return Value; }
        FMemory::Memcpy(&Value, At, sizeof(T));
        At += sizeof(T);
        Left -= sizeof(T);
        return Value;
    }

    bool String(int32 Length, FString& Out)
    {
        if (Length < 1 || Length > 256 || Left < uint32(Length) || std::memchr(At, 0, Length)) return false;
        const FUTF8ToTCHAR Decoded(reinterpret_cast<const ANSICHAR*>(At), Length);
        const FTCHARToUTF8 Encoded(Decoded.Get(), Decoded.Length());
        if (Encoded.Length() != Length || FMemory::Memcmp(At, Encoded.Get(), Length)) return false;
        Out = FString(Decoded.Length(), Decoded.Get());
        At += Length;
        Left -= Length;
        return true;
    }

    bool AtEnd() const { return bValid && Left == 0; }
    uint32 Remaining() const { return Left; }

    TConstArrayView<uint8> Bytes(int32 Length)
    {
        if (Left < uint32(Length)) { bValid = false; return {}; }
        const TConstArrayView<uint8> Result(At, Length);
        At += Length;
        Left -= Length;
        return Result;
    }

private:
    const uint8* At;
    uint32 Left;
    bool bValid = true;
};

bool HasNamespace(const FString& Key)
{
    int32 Colon = INDEX_NONE;
    return Key.FindChar(TEXT(':'), Colon) && Colon > 0 && Colon + 1 < Key.Len();
}

bool ReadDictionary(FExternalReader& Reader, const FExternalLodDictionary& Dictionary, FExternalLodDecoded& Out)
{
    for (int32 Entry = 0; Entry < Out.Count; ++Entry)
    {
        const uint32 Id = Reader.Read<uint32>();
        const uint8 Type = Reader.Read<uint8>();
        const uint8 Reserved = Reader.Read<uint8>();
        const uint16 Length = Reader.Read<uint16>();
        FString Key;
        if (!Id || Type > 1 || Reserved || !Reader.String(Length, Key) || !HasNamespace(Key)) return false;
        const auto& Accepted = Type ? Dictionary.Biomes : Dictionary.Blocks;
        auto& Entries = Type ? Out.Entries.Biomes : Out.Entries.Blocks;
        const FString* Existing = Entries.Find(Id);
        if (!Existing) Existing = Accepted.Find(Id);
        if (Existing && *Existing != Key) return false;
        Entries.Add(Id, MoveTemp(Key));
    }
    return Reader.AtEnd();
}

bool IsValidVoxyModel(const FExternalLodVoxyModel& Model)
{
    if (!Model.Id || Model.Id > ExternalLodVoxyMaxModelId || (Model.FlagsA & ~15u) || (Model.Metadata >> 59)
        || Model.UsesBiomeLut() != bool((Model.Metadata >> 48) & 1u)
        || Model.IsTranslucent() != bool((Model.Metadata >> 49) & 1u)
        || (Model.UsesBiomeLut() && Model.StaticTint)) return false;
    // Voxy also marks a waterlogged model biome-dependent through its fluid, without a solid tint provider.
    for (uint8 Face = 0; Face < 6; ++Face)
    {
        const uint32 Data = Model.Faces[Face];
        if (!Model.FaceExists(Face))
        {
            if (Data != MAX_uint32) return false;
            continue;
        }
        if ((Model.FaceMetadata(Face) & ~15u) || (Data >> 26) || ((Data >> 24) & 3u) == 3u
            || (Data & 15u) > ((Data >> 4) & 15u) || ((Data >> 8) & 15u) > ((Data >> 12) & 15u)) return false;
    }
    return true;
}

bool ReadVoxyModels(FExternalReader& Reader, const FExternalLodVoxyModelCatalog& Catalog, FExternalLodDecoded& Out)
{
    constexpr uint32 EntryBytes = 44 + ExternalLodVoxyTextureBytes;
    if (Reader.Remaining() != uint32(Out.Count) * EntryBytes) return false;
    FExternalLodVoxyModelCatalog Entries;
    for (int32 Entry = 0; Entry < Out.Count; ++Entry)
    {
        FExternalLodVoxyModel Model;
        Model.Id = Reader.Read<uint32>();
        Model.FlagsA = Reader.Read<uint32>();
        Model.Metadata = Reader.Read<uint64>();
        Model.StaticTint = Reader.Read<uint32>();
        for (uint32& Face : Model.Faces) Face = Reader.Read<uint32>();
        if (!IsValidVoxyModel(Model))
        {
            UE_LOG(LogExternalVoxyWire, Display, TEXT("Rejected Voxy model %u flags=0x%x metadata=0x%016llx faces=%08x/%08x/%08x/%08x/%08x/%08x"),
                Model.Id, Model.FlagsA, Model.Metadata, Model.Faces[0], Model.Faces[1], Model.Faces[2],
                Model.Faces[3], Model.Faces[4], Model.Faces[5]);
            return false;
        }
        const auto Rgba = Reader.Bytes(ExternalLodVoxyTextureBytes);
        Model.TextureHash = FBlake3::HashBuffer(Rgba.GetData(), Rgba.Num());
        const auto* Existing = Entries.Models.Find(Model.Id);
        if (!Existing) Existing = Catalog.Models.Find(Model.Id);
        if (Existing)
        {
            const auto& Accepted = **Existing;
            if (!Accepted.HasSameContents(Model)
                || (Accepted.Rgba && FMemory::Memcmp(Accepted.Rgba->GetData(), Rgba.GetData(), Rgba.Num()))) return false;
            continue;
        }
        const int32 NextSlot = Catalog.SlotToModel.Num() + Entries.SlotToModel.Num();
        if (NextSlot > MAX_uint16) return false;
        Model.GpuSlot = uint16(NextSlot);
        auto Pixels = MakeShared<TArray<uint8>, ESPMode::ThreadSafe>();
        Pixels->Append(Rgba.GetData(), Rgba.Num());
        Model.Rgba = MoveTemp(Pixels);
        Entries.SlotToModel.Add(Model.Id);
        Entries.Models.Add(Model.Id, MakeShared<FExternalLodVoxyModel, ESPMode::ThreadSafe>(MoveTemp(Model)));
    }
    if (!Reader.AtEnd()) return false;
    Out.Entries.Voxy = MoveTemp(Entries);
    return true;
}

template <typename K>
bool AddImmutableVoxyEntry(TMap<K, uint32>& Entries, const TMap<K, uint32>& Catalog, K Key, uint32 Value)
{
    const uint32* Existing = Entries.Find(Key);
    if (!Existing) Existing = Catalog.Find(Key);
    if (Existing) return *Existing == Value;
    Entries.Add(Key, Value);
    return true;
}

bool ReadVoxyBindings(FExternalReader& Reader, const FExternalLodDictionary& Dictionary, FExternalLodDecoded& Out)
{
    if (Reader.Remaining() != uint32(Out.Count) * 8u) return false;
    TMap<uint32, uint32> Entries;
    for (int32 Entry = 0; Entry < Out.Count; ++Entry)
    {
        const uint32 Block = Reader.Read<uint32>(), Model = Reader.Read<uint32>();
        if (!Block || !Dictionary.Blocks.Contains(Block) || !Dictionary.Voxy.Models.Contains(Model)
            || !AddImmutableVoxyEntry(Entries, Dictionary.Voxy.Bindings, Block, Model)) return false;
    }
    if (!Reader.AtEnd()) return false;
    Out.Entries.Voxy.Bindings = MoveTemp(Entries);
    return true;
}

bool ReadVoxyTints(FExternalReader& Reader, const FExternalLodDictionary& Dictionary, FExternalLodDecoded& Out)
{
    if (Reader.Remaining() != uint32(Out.Count) * 12u) return false;
    TMap<uint64, uint32> Entries;
    for (int32 Entry = 0; Entry < Out.Count; ++Entry)
    {
        const uint32 Model = Reader.Read<uint32>(), Biome = Reader.Read<uint32>(), Argb = Reader.Read<uint32>();
        const auto* Descriptor = Dictionary.Voxy.Models.Find(Model);
        if (!Descriptor || !(*Descriptor)->UsesBiomeLut() || !Biome || !Dictionary.Biomes.Contains(Biome)
            || !AddImmutableVoxyEntry(Entries, Dictionary.Voxy.Tints, FExternalLodVoxyModelCatalog::TintKey(Model, Biome), Argb)) return false;
    }
    if (!Reader.AtEnd()) return false;
    Out.Entries.Voxy.Tints = MoveTemp(Entries);
    return true;
}

bool ValidatePage(const FExternalLodConfig& Config, const FExternalLodDecoded& In)
{
    const bool bVoxy = In.Source == EExternalLodSource::Voxy;
    if (In.Source == EExternalLodSource::Builtin || In.Detail > 23 || (bVoxy && In.Detail > 4)
        || (In.Flags & ~3u) || In.Count || (bVoxy ? In.Aux > 255 : In.Aux != 0)) return false;
    const int32 Edge = bVoxy ? 32 : 8;
    const int64 Span = int64(Edge) << In.Detail;
    if (In.Width != Edge || In.Depth != Edge || Span > 64 * 1024 * 1024) return false;
    constexpr int64 WorldLimit = 128 * 1024 * 1024;
    for (const int32 At : {In.Origin.X, In.Origin.Z})
    {
        if (At % Span || At < -WorldLimit || int64(At) + Span > WorldLimit) return false;
    }
    if (!bVoxy) return In.Origin.Y == Config.World.MinY && In.Height == Config.World.Height;
    const int32 WorldTop = Config.World.MinY + Config.World.Height;
    return In.Origin.Y % Span == 0 && In.Height == Span && In.Origin.Y < WorldTop
        && int64(In.Origin.Y) + In.Height > Config.World.MinY;
}

bool ReadPage(FExternalReader& Reader, const FExternalLodDictionary& Dictionary, const FExternalLodConfig& Config, FExternalLodPage& Page)
{
    const uint32 ColumnCount = Page.Width * Page.Depth;
    const uint8 AllowedFlags = Config.bFluidCorners ? 3 | ExternalLodCornerSolid : 3;
    const int32 VerticalAlignmentMask = Config.bVoxyModels ? Page.Step() - 1 : 0;
    if (Reader.Remaining() < 2 * ColumnCount) return false;
    Page.Columns.Reserve(ColumnCount);
    Page.Spans.Reserve((Reader.Remaining() - 2 * ColumnCount) / sizeof(FExternalLodSpan));
    TSet<FExternalLodMaterialKey> Materials;
    for (uint32 Column = 0; Column < ColumnCount; ++Column)
    {
        const uint16 Count = Reader.Read<uint16>();
        Page.Columns.Add({Page.Spans.Num(), Count});
        if (Count == ExternalLodMissingColumn)
        {
            ++Page.Missing;
            continue;
        }
        ++Page.Covered;
        Page.Empty += Count == 0;
        if (Reader.Remaining() < uint32(Count) * sizeof(FExternalLodSpan)) return false;
        uint16 PreviousEnd = 0;
        bool bWaterAboveBed = false;
        bool bSolidBelowWater = false;
        for (uint16 Index = 0; Index < Count; ++Index)
        {
            const FExternalLodSpan Span = Reader.Read<FExternalLodSpan>();
            if (Span.Begin < PreviousEnd || Span.End <= Span.Begin || Span.End > Page.Height || (Span.Flags & ~AllowedFlags)
                || ((Span.Begin | Span.End) & VerticalAlignmentMask)
                || (Span.Block && !Dictionary.Blocks.Contains(Span.Block)) || ((Span.IsSolid() || Span.IsCornerSolid()) && !Span.Block)
                || (Span.IsCornerSolid() && Span.IsWater())
                || (Span.Biome && !Dictionary.Biomes.Contains(Span.Biome))
                || (Span.IsWater() ? (Span.WaterTop == 0 || Span.WaterTop > ExternalLodWaterUnits) : Span.WaterTop != 0)) return false;
            PreviousEnd = Span.End;
            bWaterAboveBed |= Span.IsWater() && bSolidBelowWater;
            bSolidBelowWater |= Span.IsSolid();
            Page.Water += Span.IsWater();
            if (Span.IsSolid()) Materials.Add({Span.Block, Span.Biome});
            if (Span.IsWater()) Materials.Add({0, Span.Biome});
            Page.Spans.Add(Span);
        }
        Page.Waterbed += bWaterAboveBed;
    }
    if (!Reader.AtEnd()) return false;
    Page.MaterialKeys = Materials.Array();
    return true;
}

// The compact format is private to the worker. Offsets index the encoded byte
// stream, so a borrowed column can be visited without decoding its neighbors.
constexpr int32 DhColumnCount = 8 * 8;
constexpr int32 DhOffsetBytes = sizeof(uint16);
constexpr int32 DhAppearanceBytes = sizeof(FExternalLodAppearance);
struct FPackedDhColumns
{
    uint64 Known = 0, ExplicitBegin = 0;
    uint16 Materials = 0, Appearances = 0;
    uint8 AppearanceBits = 0, MaterialBits = 0, SpanBytes = 0, Reserved = 0;
};
static_assert(sizeof(FPackedDhColumns) == 24);
constexpr int32 DhMaterialOffset = sizeof(FPackedDhColumns) + (DhColumnCount + 1) * DhOffsetBytes;

template<typename T>
T LoadPackedDh(const uint8* Data, int32 Bytes = sizeof(T))
{
    T Value{};
    FMemory::Memcpy(&Value, Data, Bytes);
    return Value;
}

void WritePackedDh(uint8*& Out, uint32 Value, int32 Bytes)
{
    FMemory::Memcpy(Out, &Value, Bytes);
    Out += Bytes;
}
}

bool FExternalLodPage::CompactDistantHorizons()
{
    if (Width != 8 || Depth != 8) return false;
    if (!PackedColumns.IsEmpty()) return true;
    if (Columns.Num() != DhColumnCount || Spans.Num() > MAX_uint16) return false;

    FPackedDhColumns Header;
    TArray<FExternalLodAppearance, TInlineAllocator<64>> Materials;
    TArray<uint32, TInlineAllocator<128>> LightRefs;
    TArray<uint16, TInlineAllocator<768>> SpanRefs;
    SpanRefs.Reserve(Spans.Num());
    TMap<FExternalLodAppearance, int32> MaterialIndices;
    TMap<uint32, int32> AppearanceIndices;
    int32 MaxLength = 1, ExplicitSpans = 0;
    for (int32 ColumnIndex = 0; ColumnIndex < DhColumnCount; ++ColumnIndex)
    {
        const auto& Column = Columns[ColumnIndex];
        if (Column.Count == ExternalLodMissingColumn) continue;
        const uint64 Bit = 1ull << ColumnIndex;
        Header.Known |= Bit;
        if (Column.Count == 0) continue;

        bool bExplicitBegin = false;
        int32 PreviousEnd = 0, LastLength = 0;
        for (int32 Index = 0; Index < Column.Count; ++Index)
        {
            const FExternalLodSpan& Span = Spans[Column.First + Index];
            bExplicitBegin |= Span.Begin != PreviousEnd;
            PreviousEnd = Span.End;
            LastLength = Span.End - Span.Begin;
            if (Index + 1 < Column.Count) MaxLength = FMath::Max(MaxLength, LastLength);

            auto Base = Span.Appearance();
            Base.Light = 0;
            const int32 Material = MaterialIndices.FindOrAdd(Base, Materials.Num());
            if (Material == Materials.Num()) Materials.Add(Base);
            const uint32 LightRef = uint32(Material) | (uint32(Span.Light) << 16);
            const int32 Appearance = AppearanceIndices.FindOrAdd(LightRef, LightRefs.Num());
            if (Appearance == LightRefs.Num()) LightRefs.Add(LightRef);
            SpanRefs.Add(uint16(Appearance));
        }
        if (bExplicitBegin || PreviousEnd != Height)
        {
            Header.ExplicitBegin |= Bit;
            ExplicitSpans += Column.Count;
            MaxLength = FMath::Max(MaxLength, LastLength);
        }
    }
    if (SpanRefs.Num() != Spans.Num()) return false;
    Header.Materials = uint16(Materials.Num());
    Header.Appearances = uint16(LightRefs.Num());
    Header.AppearanceBits = uint8(FMath::CeilLogTwo(FMath::Max(1u, uint32(Header.Appearances))));
    Header.MaterialBits = Header.Materials <= 256 ? 8 : 16;
    Header.SpanBytes = uint8(FMath::Max(1u, FMath::DivideAndRoundUp(
        FMath::CeilLogTwo(uint32(MaxLength)) + uint32(Header.AppearanceBits), 8u)));
    const int32 SpanBytes = Spans.Num() * Header.SpanBytes + ExplicitSpans * DhOffsetBytes;
    // A legal very large page can exceed the offset domain. Its validated raw
    // spans remain the exact, fully accounted representation in that case.
    if (SpanBytes > MAX_uint16) return false;

    const int32 RefBytes = Header.MaterialBits / 4;
    const int32 MaterialBytes = Materials.Num() * DhAppearanceBytes;
    const int32 TotalBytes = DhMaterialOffset + MaterialBytes + LightRefs.Num() * RefBytes + SpanBytes;
    TArray<uint8> Bytes;
    Bytes.Reserve(TotalBytes);
    if (Bytes.GetAllocatedSize() >= Columns.GetAllocatedSize() + Spans.GetAllocatedSize()) return false;
    Bytes.SetNumUninitialized(TotalBytes);
    FMemory::Memcpy(Bytes.GetData(), &Header, sizeof(Header));
    uint8* OffsetOut = Bytes.GetData() + sizeof(Header);
    uint8* Out = Bytes.GetData() + DhMaterialOffset;
    if (MaterialBytes) FMemory::Memcpy(Out, Materials.GetData(), MaterialBytes);
    Out += MaterialBytes;
    for (uint32 LightRef : LightRefs)
        WritePackedDh(Out, (LightRef & 65535u) | ((LightRef >> 16) << Header.MaterialBits), RefBytes);

    const uint8* Start = Out;
    int32 RefAt = 0;
    for (int32 ColumnIndex = 0; ColumnIndex < DhColumnCount; ++ColumnIndex)
    {
        WritePackedDh(OffsetOut, uint32(Out - Start), sizeof(uint16));
        const auto& Column = Columns[ColumnIndex];
        if (Column.Count == ExternalLodMissingColumn) continue;
        const bool bExplicit = (Header.ExplicitBegin & (1ull << ColumnIndex)) != 0;
        for (int32 Index = 0; Index < Column.Count; ++Index)
        {
            const FExternalLodSpan& Span = Spans[Column.First + Index];
            if (bExplicit) WritePackedDh(Out, Span.Begin, sizeof(uint16));
            // A full, contiguous column ends at the known world ceiling.
            const uint32 Length = bExplicit || Index + 1 < Column.Count ? Span.End - Span.Begin - 1 : 0;
            WritePackedDh(Out, SpanRefs[RefAt++] | (Length << Header.AppearanceBits), Header.SpanBytes);
        }
    }
    WritePackedDh(OffsetOut, uint32(Out - Start), sizeof(uint16));
    check(Out == Bytes.GetData() + Bytes.Num() && OffsetOut == Bytes.GetData() + DhMaterialOffset && RefAt == Spans.Num());
    PackedColumns = MoveTemp(Bytes);
    Columns.Empty();
    Spans.Empty();
    return true;
}

namespace
{
// Bounded worker scratch. Assign indices in wire order so a repeated page
// compares byte-for-byte even after a rollback. Excess diversity or collisions
// simply retain the direct 64-bit representation for the whole page.
struct FVoxyAppearancePalette
{
    static constexpr uint32 SlotBits = 11;
    static constexpr uint32 SlotCount = 1u << SlotBits;
    static constexpr int32 MaxEntries = SlotCount / 2;
    static_assert(MaxEntries <= (1 << (24 - VoxyColumnPacking::EndpointBits)));
    uint16 Slots[SlotCount]{}; // One-based, zero marks a free slot.
    TArray<FExternalLodAppearance, TInlineAllocator<64>> Values;

    bool Intern(const FExternalLodAppearance& Value, uint16& Ref)
    {
        uint32 Slot = (GetTypeHash(Value) * 2654435769u) >> (32 - SlotBits);
        for (uint32 Probe = 0; Probe < 16; ++Probe)
        {
            const uint16 Id = Slots[Slot];
            if (!Id)
            {
                if (Values.Num() == MaxEntries) return false;
                Ref = uint16(Values.Add(Value));
                Slots[Slot] = Ref + 1;
                return true;
            }
            if (Values[Id - 1] == Value)
            {
                Ref = Id - 1;
                return true;
            }
            Slot = (Slot + Probe + 1) & (SlotCount - 1);
        }
        return false;
    }
};
}

bool FExternalLodPage::CompactVoxy()
{
    using namespace VoxyColumnPacking;
    if (Width != Edge || Depth != Edge || Key.Detail > 4 || Height != (Edge << Key.Detail)) return false;
    if (!PackedColumns.IsEmpty()) return true;
    if (Columns.Num() != ColumnCount || Spans.Num() > ColumnCount * Edge) return false;

    FVoxyAppearancePalette Palette;
    TArray<uint16> Refs;
    Refs.SetNumUninitialized(Spans.Num());
    bool bIndexed = Spans.Num() > 2;
    const uint32 AlignmentMask = uint32(Step() - 1);
    uint8 Directory[SpanOffset]{};
    uint8* Offset = Directory + KnownBytes;
    int32 First = 0;
    for (int32 Index = 0; Index < ColumnCount; ++Index, Offset += sizeof(uint16))
    {
        const auto& Column = Columns[Index];
        if (Column.First != First) return false;
        const uint16 FirstSpan = uint16(First);
        FMemory::Memcpy(Offset, &FirstSpan, sizeof(FirstSpan));
        if (Column.Count == ExternalLodMissingColumn) continue;
        if (Column.Count > Edge || First + Column.Count > Spans.Num()) return false;
        Directory[Index >> 3] |= uint8(1u << (Index & 7));

        int32 PreviousEnd = 0;
        for (int32 At = 0; At < Column.Count; ++At, ++First)
        {
            const FExternalLodSpan& Span = Spans[First];
            const bool bWater = Span.IsWater();
            if (Span.Begin < PreviousEnd || Span.End <= Span.Begin || Span.End > Height
                || ((Span.Begin | Span.End) & AlignmentMask) || Span.Block > MaxBlock || Span.Biome > MaxBiome || Span.Flags > 7
                || (bWater ? Span.WaterTop == 0 || Span.WaterTop > ExternalLodWaterUnits : Span.WaterTop != 0)) return false;

            if (bIndexed) bIndexed = Palette.Intern(Span.Appearance(), Refs[First]);
            PreviousEnd = Span.End;
        }
    }
    if (First != Spans.Num()) return false;
    const uint16 End = uint16(First);
    FMemory::Memcpy(Offset, &End, sizeof(End));

    // Ten low bits are Begin and End-1 in sample units. The rest index
    // the full appearance, including light, corner flags and exact Q12 water.
    const int32 RefBytes = Palette.Values.Num() <= (1 << (16 - EndpointBits)) ? 2 : 3;
    const int32 PaletteBytes = Palette.Values.Num() * int32(sizeof(FExternalLodAppearance));
    const int32 IndexedBytes = SpanOffset + Spans.Num() * RefBytes + PaletteBytes;
    const int32 DirectBytes = SpanOffset + Spans.Num() * int32(sizeof(uint64));
    if (bIndexed && FMemory::QuantizeSize(IndexedBytes) >= SIZE_T(DirectBytes)) bIndexed = false;
    if (!bIndexed) Refs.Empty();
    Directory[StrideOffset] = bIndexed ? uint8(RefBytes) : uint8(sizeof(uint64));
    TArray<uint8> Bytes;
    const int32 TotalBytes = bIndexed ? IndexedBytes : DirectBytes;
    Bytes.Reserve(TotalBytes);
    if (Bytes.GetAllocatedSize() >= Columns.GetAllocatedSize() + Spans.GetAllocatedSize()) return false;
    Bytes.SetNumUninitialized(TotalBytes);
    FMemory::Memcpy(Bytes.GetData(), Directory, sizeof(Directory));
    uint8* Out = Bytes.GetData() + SpanOffset;
    if (bIndexed)
    {
        for (int32 At = 0; At < Spans.Num(); ++At)
        {
            const auto& Span = Spans[At];
            const uint32 Word = uint32(Span.Begin >> Key.Detail) | (uint32((Span.End >> Key.Detail) - 1) << 5)
                | (uint32(Refs[At]) << EndpointBits);
            const uint16 Low = uint16(Word);
            FMemory::Memcpy(Out, &Low, sizeof(Low));
            if (RefBytes == 3) Out[2] = uint8(Word >> 16);
            Out += RefBytes;
        }
        FMemory::Memcpy(Out, Palette.Values.GetData(), PaletteBytes);
    }
    else
    {
        for (const auto& Span : Spans)
        {
            // The water bit distinguishes zero from a height of one.
            const uint64 Word = uint64(Span.Begin >> Key.Detail) | (uint64((Span.End >> Key.Detail) - 1) << 5)
                | (uint64(Span.Light) << 10) | (uint64(Span.Flags) << 18) | (uint64(Span.IsWater() ? Span.WaterTop - 1 : 0) << 21)
                | (uint64(Span.Block) << 33) | (uint64(Span.Biome) << 53);
            FMemory::Memcpy(Out, &Word, sizeof(Word));
            Out += sizeof(Word);
        }
    }
    PackedColumns = MoveTemp(Bytes);
    Columns.Empty();
    Spans.Empty();
    return true;
}

FExternalLodColumnReader FExternalLodPage::ReadPackedDhColumn(int32 Index) const
{
    check(Index >= 0 && Index < DhColumnCount);
    FExternalLodColumnReader Reader;
    const uint8* Data = PackedColumns.GetData();
    const auto Header = LoadPackedDh<FPackedDhColumns>(Data);
    const uint64 Bit = 1ull << Index;
    if (!(Header.Known & Bit)) return Reader;
    const auto* Offsets = Data + sizeof(Header) + Index * sizeof(uint16);
    const uint16 First = LoadPackedDh<uint16>(Offsets);
    const uint16 Last = LoadPackedDh<uint16>(Offsets + sizeof(uint16));
    Reader.bExplicitBegin = (Header.ExplicitBegin & Bit) != 0;
    const int32 Stride = Header.SpanBytes + (Reader.bExplicitBegin ? DhOffsetBytes : 0);
    Reader.Remaining = uint16((Last - First) / Stride);
    Reader.Materials = Data + DhMaterialOffset;
    Reader.LightRefs = Reader.Materials + Header.Materials * sizeof(FExternalLodAppearance);
    Reader.Packed = Reader.LightRefs + Header.Appearances * (Header.MaterialBits / 4) + First;
    Reader.Height = Height;
    Reader.SpanBytes = Header.SpanBytes;
    Reader.MaterialBits = Header.MaterialBits;
    Reader.AppearanceBits = Header.AppearanceBits;
    return Reader;
}

FExternalLodSpan FExternalLodColumnReader::NextPacked()
{
    uint16 Begin = PreviousEnd;
    if (bExplicitBegin)
    {
        Begin = LoadPackedDh<uint16>(Packed);
        Packed += sizeof(uint16);
    }
    const uint32 Word = LoadPackedDh<uint32>(Packed, SpanBytes);
    Packed += SpanBytes;
    const uint32 Appearance = Word & ((1u << AppearanceBits) - 1u);
    const int32 RefBytes = MaterialBits / 4;
    const uint32 Ref = LoadPackedDh<uint32>(LightRefs + Appearance * RefBytes, RefBytes);
    const uint32 Material = Ref & ((1u << MaterialBits) - 1u);
    const auto Base = LoadPackedDh<FExternalLodAppearance>(Materials + Material * sizeof(FExternalLodAppearance));
    PreviousEnd = !bExplicitBegin && Remaining == 0 ? Height : uint16(Begin + (Word >> AppearanceBits) + 1);
    return {Begin, PreviousEnd, Base.Block, Base.Biome, uint8(Ref >> MaterialBits), Base.Flags, Base.WaterTop};
}

bool FExternalLodPage::IsKnownColumn(int32 Index) const
{
    if (PackedColumns.IsEmpty()) return Columns[Index].Count != ExternalLodMissingColumn;
    if (Width == VoxyColumnPacking::Edge) return VoxyColumnPacking::IsKnown(PackedColumns.GetData(), Index);
    return (LoadPackedDh<uint64>(PackedColumns.GetData()) & (1ull << Index)) != 0;
}

bool FExternalLodPage::HasSameContents(const FExternalLodPage& Other) const
{
    if (Width != Other.Width || Depth != Other.Depth || Height != Other.Height) return false;
    // For Voxy, DB/DIRTY describes the read and Children is a discovery
    // hint. Neither changes a mesh or coverage. Only admitted columns own
    // space, even when a parent reports that a child exists in storage.
    if (Width != VoxyColumnPacking::Edge && (Flags != Other.Flags || Children != Other.Children)) return false;
    if (PackedColumns.IsEmpty() && Other.PackedColumns.IsEmpty()) return Columns == Other.Columns && Spans == Other.Spans;
    if (!PackedColumns.IsEmpty() && !Other.PackedColumns.IsEmpty()) return PackedColumns == Other.PackedColumns;
    for (int32 Index = 0; Index < NumColumns(); ++Index)
    {
        auto A = ReadColumn(Index);
        auto B = Other.ReadColumn(Index);
        if (A.GetCount() != B.GetCount()) return false;
        while (A.HasSpans()) if (A.Next() != B.Next()) return false;
    }
    return true;
}

bool FExternalLodVoxyModel::HasSameContents(const FExternalLodVoxyModel& Other) const
{
    return Id == Other.Id && FlagsA == Other.FlagsA && Metadata == Other.Metadata && StaticTint == Other.StaticTint
        && !FMemory::Memcmp(Faces, Other.Faces, sizeof(Faces)) && TextureHash == Other.TextureHash;
}

bool ReadExternalLodHeader(TConstArrayView<uint8> Slot, FExternalLodDecoded& Out, uint32& UsedBytes)
{
    if (Slot.Num() < ExternalLodRecordHeaderBytes) return false;
    FExternalReader Reader(Slot.Left(ExternalLodRecordHeaderBytes));
    UsedBytes = Reader.Read<uint32>();
    Out.Kind = EExternalLodRecord(Reader.Read<uint8>());
    Out.Source = EExternalLodSource(Reader.Read<uint8>());
    Out.Detail = Reader.Read<uint8>();
    Out.Flags = Reader.Read<uint8>();
    Out.World = Reader.Read<uint32>();
    Out.Epoch = Reader.Read<uint32>();
    Out.Revision = Reader.Read<uint64>();
    Out.Origin.X = Reader.Read<int32>();
    Out.Origin.Y = Reader.Read<int32>();
    Out.Origin.Z = Reader.Read<int32>();
    Out.Width = Reader.Read<uint16>();
    Out.Depth = Reader.Read<uint16>();
    Out.Height = Reader.Read<uint16>();
    Out.Count = Reader.Read<uint16>();
    Out.Aux = Reader.Read<uint32>();
    return UsedBytes >= ExternalLodRecordHeaderBytes && UsedBytes <= uint32(Slot.Num()) && UsedBytes <= ExternalLodSlotBytes
        && Out.Kind >= EExternalLodRecord::Configure && Out.Kind <= EExternalLodRecord::VoxyModelTint
        && Out.Source <= EExternalLodSource::DistantHorizons && Out.World && Out.Epoch;
}

bool DecodeExternalLodRecord(TConstArrayView<uint8> Bytes, const FExternalLodConfig& Config,
    const FExternalLodDictionary& Dictionary, FExternalLodDecoded& Out)
{
    uint32 Used = 0;
    if (!ReadExternalLodHeader(Bytes, Out, Used)) return false;
    FExternalReader Reader(Bytes.Slice(ExternalLodRecordHeaderBytes, Used - ExternalLodRecordHeaderBytes));
    switch (Out.Kind)
    {
    case EExternalLodRecord::Configure:
    {
        const uint16 Length = Reader.Read<uint16>();
        const uint16 Reserved = Reader.Read<uint16>();
        uint8 AllowedFlags = Out.Source == EExternalLodSource::Builtin ? 0 : ExternalLodConfigureFluidCorners;
        if (Out.Source == EExternalLodSource::Voxy) AllowedFlags |= ExternalLodConfigureVoxyModels;
        return !Reserved && !Out.Detail && !(Out.Flags & ~AllowedFlags) && !Out.Revision && !Out.Origin.X && !Out.Origin.Z
            && !Out.Width && !Out.Depth && !Out.Count && Out.Aux <= 65535 && Out.Height > 0
            && Out.Origin.Y == Config.World.MinY && Out.Height == Config.World.Height
            && Reader.String(Length, Out.Dimension) && Reader.AtEnd() && Out.Dimension == Config.World.Dimension;
    }
    case EExternalLodRecord::Dictionary:
        return Out.Source != EExternalLodSource::Builtin && Out.Revision && !Out.Detail && !Out.Flags
            && Out.Origin == FIntVector::ZeroValue && !Out.Width && !Out.Depth && !Out.Height && !Out.Aux && Out.Count
            && ReadDictionary(Reader, Dictionary, Out);
    case EExternalLodRecord::Remove:
        return Out.Revision && ValidatePage(Config, Out) && Reader.AtEnd();
    case EExternalLodRecord::Upsert:
        if (!Out.Revision || !ValidatePage(Config, Out)) return false;
        Out.Page.Key = {Out.Origin, Out.Detail};
        Out.Page.Revision = Out.Revision;
        Out.Page.Width = Out.Width;
        Out.Page.Depth = Out.Depth;
        Out.Page.Height = Out.Height;
        Out.Page.Flags = Out.Flags;
        Out.Page.Children = uint8(Out.Aux);
        return ReadPage(Reader, Dictionary, Config, Out.Page);
    case EExternalLodRecord::VoxyModel:
    case EExternalLodRecord::VoxyModelBinding:
    case EExternalLodRecord::VoxyModelTint:
        if (!Config.bVoxyModels || Config.Source != EExternalLodSource::Voxy || Out.Source != EExternalLodSource::Voxy
            || !Out.Revision || Out.Detail || Out.Flags || Out.Origin != FIntVector::ZeroValue
            || Out.Width || Out.Depth || Out.Height || Out.Aux || !Out.Count) return false;
        if (Out.Kind == EExternalLodRecord::VoxyModel) return ReadVoxyModels(Reader, Dictionary.Voxy, Out);
        if (Out.Kind == EExternalLodRecord::VoxyModelBinding) return ReadVoxyBindings(Reader, Dictionary, Out);
        return ReadVoxyTints(Reader, Dictionary, Out);
    }
    return false;
}
}
