#include "AnvilDynamicMaterials.h"

#include "Async/Async.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformTime.h"
#include "Misc/Crc.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/Paths.h"
#include "Misc/ScopeRWLock.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"

namespace MinecraftAnvil
{
namespace
{
constexpr uint32 DynamicMaterialMagic = 0x54414D44; // DMAT
constexpr uint32 DynamicMaterialVersion = 2;
constexpr int32 MaxDiskBytes = 32 * 1024 * 1024;
constexpr int32 MaxDiskKeys = 65536;
constexpr int32 MaxKeyLength = 256;
constexpr int32 MaxColumnsPerKey = 512;
constexpr double SaveDelay = 0.35;

using FRegistryPtr = TSharedPtr<FDynamicMaterialRegistry, ESPMode::ThreadSafe>;
FRWLock ActiveLock;
TWeakPtr<FDynamicMaterialRegistry, ESPMode::ThreadSafe> ActiveRegistry;
// Only Open on the game thread mutates this table.
TMap<FString, TWeakPtr<FDynamicMaterialRegistry, ESPMode::ThreadSafe>> OpenRegistries;

FString FileForDirectory(const FString& Directory)
{
    return FPaths::ConvertRelativePathToFull(Directory) / TEXT("dynamic-materials.bin");
}

bool ValidKey(const FString& Key)
{
    if (Key.IsEmpty() || Key.Len() > MaxKeyLength) return false;
    for (TCHAR Ch : Key)
        if (Ch < 33 || Ch > 126) return false;
    return true;
}

bool SerializeKey(FArchive& Ar, FString& Key)
{
    uint16 Count = uint16(Key.Len());
    Ar << Count;
    if (Count == 0 || Count > MaxKeyLength) return false;
    ANSICHAR Bytes[MaxKeyLength];
    if (Ar.IsSaving())
        for (int32 I = 0; I < Count; ++I) Bytes[I] = ANSICHAR(Key[I]);
    Ar.Serialize(Bytes, Count);
    if (Ar.IsError()) return false;
    if (Ar.IsLoading()) Key = FString(Count, Bytes);
    return ValidKey(Key);
}

bool Finite(const FLinearColor& Color)
{
    return FMath::IsFinite(Color.R) && FMath::IsFinite(Color.G)
        && FMath::IsFinite(Color.B) && FMath::IsFinite(Color.A);
}

uint8 MaterialFlags(const FBlockMaterial& Material)
{
    return (Material.bIsWater ? 1 : 0) | (Material.bIsOpaque ? 2 : 0) | (Material.bIsAir ? 4 : 0)
        | (Material.bIsFineDetail ? 8 : 0) | (Material.bVegetation ? 16 : 0);
}

bool SerializeBlock(FArchive& Ar, FBlockMaterial& Material)
{
    uint8 Tint = uint8(Material.Tint);
    uint8 Flags = MaterialFlags(Material);
    Ar << Material.LinearRGBA << Material.Roughness << Material.Emissive << Tint << Flags;
    if (Ar.IsError() || Tint > uint8(ETint::LilyPad) || (Flags & ~31u) != 0
        || !FMath::IsFinite(Material.Roughness) || !FMath::IsFinite(Material.Emissive)
        || !Finite(Material.LinearRGBA)) return false;
    Material.Tint = ETint(Tint);
    Material.bIsWater = (Flags & 1) != 0;
    Material.bIsOpaque = (Flags & 2) != 0;
    Material.bIsAir = (Flags & 4) != 0;
    Material.bIsFineDetail = (Flags & 8) != 0;
    Material.bVegetation = (Flags & 16) != 0;
    return true;
}

bool SerializeTextures(FArchive& Ar, const TMap<FString, FDynamicBlockEntry>& Blocks,
    TSet<FString>& Keys, TMap<FString, FLinearColor>& TopColors)
{
    int32 Count = Keys.Num();
    Ar << Count;
    if (Ar.IsError() || Count < 0 || Count > Blocks.Num()) return false;
    if (Ar.IsSaving())
    {
        TArray<FString> Sorted = Keys.Array();
        Sorted.Sort();
        for (FString& Key : Sorted)
        {
            if (!SerializeKey(Ar, Key)) return false;
            auto* Color = TopColors.Find(Key);
            uint8 bHasColor = Color != nullptr;
            Ar << bHasColor;
            if (Color) Ar << *Color;
        }
    }
    else
    {
        for (int32 I = 0; I < Count; ++I)
        {
            FString Key;
            uint8 bHasColor = 0;
            if (!SerializeKey(Ar, Key) || !Blocks.Contains(Key) || Keys.Contains(Key)) return false;
            Ar << bHasColor;
            if (Ar.IsError() || bHasColor > 1) return false;
            if (bHasColor)
            {
                FLinearColor Color;
                Ar << Color;
                if (Ar.IsError() || !Finite(Color)) return false;
                TopColors.Add(Key, Color);
            }
            Keys.Add(MoveTemp(Key));
        }
    }
    return !Ar.IsError();
}

bool Solid(const FBlockMaterial& Mat)
{
    return Mat.bIsOpaque && !Mat.bIsWater && !Mat.bIsAir && !Mat.bIsFineDetail;
}

FLinearColor UntintedColor(const FLinearColor& Resolved, const FLinearColor& Sample)
{
    return {FMath::Max(Resolved.R, Sample.R), FMath::Max(Resolved.G, Sample.G),
        FMath::Max(Resolved.B, Sample.B), Resolved.A};
}

struct FMaterialHash
{
    uint64 Value = 14695981039346656037ull;

    void Byte(uint8 Byte) { Value = (Value ^ Byte) * 1099511628211ull; }
    void Word(uint32 Word)
    {
        for (int32 Shift = 0; Shift < 32; Shift += 8) Byte(uint8(Word >> Shift));
    }
    void Float(float Number)
    {
        uint32 Bits = 0;
        if (Number != 0.0f) FMemory::Memcpy(&Bits, &Number, sizeof(Bits));
        Word(Bits);
    }
    void Color(const FLinearColor& Color)
    {
        Float(Color.R);
        Float(Color.G);
        Float(Color.B);
        Float(Color.A);
    }
    void Key(const FString& Key)
    {
        Word(Key.Len());
        for (TCHAR Ch : Key) Byte(uint8(Ch));
    }
};

int32 MaterialRegion(int32 Column)
{
    return Column / 32 - (Column % 32 < 0 ? 1 : 0);
}
}

TSharedRef<FDynamicMaterialRegistry, ESPMode::ThreadSafe> FDynamicMaterialRegistry::Open(const FString& PyramidDirectory)
{
    check(IsInGameThread());
    const FString Path = FileForDirectory(PyramidDirectory);
    for (auto It = OpenRegistries.CreateIterator(); It; ++It)
        if (!It.Value().IsValid()) It.RemoveCurrent();
    if (auto Existing = OpenRegistries.FindRef(Path).Pin()) return Existing.ToSharedRef();
    auto Registry = MakeShared<FDynamicMaterialRegistry, ESPMode::ThreadSafe>();
    Registry->FilePath = Path;
    if (IFileManager::Get().FileExists(*Path) && !Registry->LoadFromFile(Path))
        UE_LOG(LogTemp, Warning, TEXT("Clipmap dynamic material cache rejected: %s"), *Path);
    if (Registry->Fingerprints.Scene == 0) Registry->BeginScene();
    OpenRegistries.Add(Path, Registry);
    return Registry;
}

void FDynamicMaterialRegistry::SetActive(FRegistryPtr Registry)
{
    FWriteScopeLock Guard(ActiveLock);
    ActiveRegistry = Registry;
}

FRegistryPtr FDynamicMaterialRegistry::FindActive(const FString& PyramidDirectory)
{
    if (PyramidDirectory.IsEmpty()) return nullptr;
    FReadScopeLock Guard(ActiveLock);
    auto Registry = ActiveRegistry.Pin();
    return Registry && Registry->FilePath.Equals(FileForDirectory(PyramidDirectory), ESearchCase::IgnoreCase) ? Registry : nullptr;
}

FCanonicalBlockVisualProps FDynamicMaterialRegistry::GetActiveVisualProps(int32 Index)
{
    FRegistryPtr Registry;
    {
        FReadScopeLock Guard(ActiveLock);
        Registry = ActiveRegistry.Pin();
    }
    if (!Registry) return {};
    FReadScopeLock Guard(Registry->Lock);
    return Registry->VisualPropsAt(Index - GetCanonicalBlockVisualCount());
}

FString FDynamicMaterialRegistry::NormalizeBlockKey(FAnsiStringView Name, bool bLit, bool bSnowy, bool bWaterlogged)
{
    FString Key(Name.Len(), Name.GetData());
    if (!bLit && !bSnowy && !bWaterlogged) return Key;
    Key += TEXT("[");
    if (bLit) Key += TEXT("lit=true");
    if (bSnowy) Key += bLit ? TEXT(",snowy=true") : TEXT("snowy=true");
    if (bWaterlogged) Key += (bLit || bSnowy) ? TEXT(",waterlogged=true") : TEXT("waterlogged=true");
    Key += TEXT("]");
    return Key;
}

FDynamicMaterialRegistry::FFingerprints FDynamicMaterialRegistry::ComputeMaterialFingerprint() const
{
    FMaterialHash Hash;
    TArray<FString> Keys;
    ResolvedBiomes.GenerateKeyArray(Keys);
    Keys.Sort();
    Hash.Word(Keys.Num());
    for (const FString& Key : Keys)
    {
        const FBiomeColors& Biome = ResolvedBiomes.FindChecked(Key);
        Hash.Key(Key);
        Hash.Color(Biome.Grass);
        Hash.Color(Biome.Foliage);
        Hash.Color(Biome.Water);
    }
    const uint64 BiomeStamp = Hash.Value | 1;
    ResolvedBlocks.GenerateKeyArray(Keys);
    Keys.Sort();
    Hash.Word(Keys.Num());
    for (const FString& Key : Keys)
    {
        const FDynamicBlockEntry& Entry = ResolvedBlocks.FindChecked(Key);
        const FBlockMaterial& Material = Entry.Material;
        Hash.Key(Key);
        Hash.Color(Material.LinearRGBA);
        Hash.Float(Material.Roughness);
        Hash.Float(Material.Emissive);
        Hash.Byte(uint8(Material.Tint));
        Hash.Byte(MaterialFlags(Material));
        const bool bTextured = TextureKeys.Contains(Key);
        Hash.Byte(bTextured);
        if (bTextured)
        {
            Hash.Word(Entry.DynamicVisualIndex);
            const FLinearColor* TopColor = TextureTopColors.Find(Key);
            Hash.Byte(TopColor != nullptr);
            if (TopColor) Hash.Color(*TopColor);
        }
    }
    return {Hash.Value | 1, BiomeStamp};
}

FDynamicMaterialRegistry::FFingerprints FDynamicMaterialRegistry::GetFingerprints() const
{
    FReadScopeLock Guard(Lock);
    return Fingerprints;
}

FDynamicMaterialRegistry::FAnvilMaterials FDynamicMaterialRegistry::GetAnvilMaterials(
    FIntPoint Region, uint64 Since, TBitArray<>* Changed) const
{
    FReadScopeLock Guard(Lock);
    const FRegionChanges* Changes = AnvilChanges.Find(Region);
    if (Changed && Since && Changes && Changes->Revision > Since)
    {
        if (Changes->WholeRegion > Since) Changed->Init(true, RegionColumnCount);
        else for (const auto& Pair : Changes->Columns)
            if (Pair.Value > Since) (*Changed)[Pair.Key] = true;
    }
    return {Fingerprints, AnvilSceneStart, Changes ? Changes->Revision : AnvilSceneStart};
}

void FDynamicMaterialRegistry::BeginScene()
{
    FWriteScopeLock Guard(Lock);
    AnvilChanges.Reset();
    AnvilSceneStart = ++AnvilRevision;
    BlockQueries = {};
    BiomeQueries = {};
    ChangedAnvil = {};
    ChangedExternalLod = {};
    ++VisualRevision;
    ++MaterialAvailabilityRevision;
    Fingerprints = ComputeMaterialFingerprint();
}

EMaterialAvailability FDynamicMaterialRegistry::FQueries::Require(const FString& Key)
{
    if (Negative.Contains(Key)) return EMaterialAvailability::Unavailable;
    if (Verified.Contains(Key)) return EMaterialAvailability::Ready;
    if (!InFlight.Contains(Key)) Pending.Add(Key);
    return EMaterialAvailability::Waiting;
}

void FDynamicMaterialRegistry::FQueries::Observe(const FString& Key, FIntPoint Column, EMaterialDependencySource Source)
{
    if (Require(Key) == EMaterialAvailability::Unavailable) return;
    auto& Locations = Source == EMaterialDependencySource::ExternalLod ? ExternalLod : Anvil;
    auto& Columns = Locations.Columns.FindOrAdd(Key);
    if (Columns.Num() < MaxColumnsPerKey) Columns.Add(Column);
    else if (!Columns.Contains(Column))
        Locations.OverflowRegions.FindOrAdd(Key).Add(FIntPoint(MaterialRegion(Column.X), MaterialRegion(Column.Y)));
}

void FDynamicMaterialRegistry::FQueries::RemoveLocations(const FString& Key)
{
    for (auto* Locations : {&Anvil, &ExternalLod})
    {
        Locations->Columns.Remove(Key);
        Locations->OverflowRegions.Remove(Key);
    }
}

bool FDynamicMaterialRegistry::FindBlock(const FString& Key, FIntPoint Column, FBlockMaterial& Out, EMaterialDependencySource Source)
{
    if (!ValidKey(Key)) return false;
    FWriteScopeLock Guard(Lock);
    BlockQueries.Observe(Key, Column, Source);
    if (const auto* Entry = ResolvedBlocks.Find(Key))
    {
        Out = Entry->Material;
        if (Solid(Out) && TextureKeys.Contains(Key))
        {
            Out.VisualIndex = Entry->DynamicVisualIndex;
            if (Out.VisualIndex != FColumnVisualInfo::InvalidIndex && Out.Tint == ETint::None)
            {
                if (const auto* TopColor = TextureTopColors.Find(Key))
                {
                    // The wire color includes fixed tint. Recover a multiplier for the existing
                    // vertex tint channel using the exported atlas color as the untinted reference.
                    const FLinearColor Base = UntintedColor(Out.LinearRGBA, *TopColor);
                    Out.TextureTint = {Base.R > 0.0f ? Out.LinearRGBA.R / Base.R : 1.0f,
                        Base.G > 0.0f ? Out.LinearRGBA.G / Base.G : 1.0f,
                        Base.B > 0.0f ? Out.LinearRGBA.B / Base.B : 1.0f, 1.0f};
                }
            }
        }
        return true;
    }
    return false;
}

bool FDynamicMaterialRegistry::FindBiome(const FString& Key, FIntPoint Column, FBiomeColors& Out, bool* bNeedsVerification,
    EMaterialDependencySource Source)
{
    if (bNeedsVerification) *bNeedsVerification = false;
    if (!ValidKey(Key)) return false;
    FWriteScopeLock Guard(Lock);
    const auto* Colors = ResolvedBiomes.Find(Key);
    if (bNeedsVerification)
        *bNeedsVerification = !BiomeQueries.Verified.Contains(Key) && !BiomeQueries.Negative.Contains(Key);
    BiomeQueries.Observe(Key, Column, Source);
    if (Colors) Out = *Colors;
    return Colors != nullptr;
}

EMaterialAvailability FDynamicMaterialRegistry::RequireExternalBlock(const FString& Key, ETint& OutTint)
{
    if (!ValidKey(Key)) return EMaterialAvailability::Unavailable;
    FWriteScopeLock Guard(Lock);
    const EMaterialAvailability Availability = BlockQueries.Require(Key);
    if (Availability == EMaterialAvailability::Ready) OutTint = ResolvedBlocks.FindChecked(Key).Material.Tint;
    return Availability;
}

EMaterialAvailability FDynamicMaterialRegistry::RequireExternalBiome(const FString& Key)
{
    if (!ValidKey(Key)) return EMaterialAvailability::Unavailable;
    FWriteScopeLock Guard(Lock);
    return BiomeQueries.Require(Key);
}

uint64 FDynamicMaterialRegistry::GetMaterialAvailabilityRevision() const
{
    FReadScopeLock Guard(Lock);
    return MaterialAvailabilityRevision;
}

FDynamicMaterialQueries FDynamicMaterialRegistry::TakePendingQueries(int32 MaxBlocks, int32 MaxBiomes, int32 KeyByteBudget)
{
    FWriteScopeLock Guard(Lock);
    FDynamicMaterialQueries Result;
    int32 KeysRemaining = 128;
    const auto Take = [&KeyByteBudget, &KeysRemaining](FQueries& Queries, int32 Limit, TArray<FString>& Out)
    {
        for (auto It = Queries.Pending.CreateIterator(); It && Out.Num() < Limit && KeysRemaining > 0; ++It)
        {
            // Registry keys are ASCII, so Len() is also the encoded length.
            const int32 Bytes = It->Len() + 2;
            if (Bytes > KeyByteBudget) continue;
            KeyByteBudget -= Bytes;
            --KeysRemaining;
            Out.Add(*It);
            Queries.InFlight.Add(*It);
            It.RemoveCurrent();
        }
    };
    Take(BlockQueries, MaxBlocks, Result.Blocks);
    Take(BiomeQueries, MaxBiomes, Result.Biomes);
    return Result;
}

void FDynamicMaterialRegistry::RetryQueries(const FDynamicMaterialQueries& Queries)
{
    FWriteScopeLock Guard(Lock);
    const auto Retry = [](FQueries& State, const TArray<FString>& Keys)
    {
        for (const FString& Key : Keys)
            if (State.InFlight.Remove(Key) && !State.Verified.Contains(Key) && !State.Negative.Contains(Key))
                State.Pending.Add(Key);
    };
    Retry(BlockQueries, Queries.Blocks);
    Retry(BiomeQueries, Queries.Biomes);
}

void FDynamicMaterialRegistry::MarkColumns(const FQueries& Queries, const FString& Key)
{
    const auto Mark = [&Key](const FDependencyLocations& Dependencies, FChangedLocations& Changed)
    {
        if (const auto* Columns = Dependencies.Columns.Find(Key)) Changed.Columns.Append(*Columns);
        if (const auto* Regions = Dependencies.OverflowRegions.Find(Key)) Changed.Regions.Append(*Regions);
    };
    Mark(Queries.Anvil, ChangedAnvil);
    Mark(Queries.ExternalLod, ChangedExternalLod);

    // A background bake can outlive the notification consumed by the game thread.
    // Keep the latest edit per location so a second reader never consumes the first one's updates.
    const uint64 At = ++AnvilRevision;
    if (const auto* Columns = Queries.Anvil.Columns.Find(Key))
    {
        for (FIntPoint Column : *Columns)
        {
            FRegionChanges& Changes = AnvilChanges.FindOrAdd({MaterialRegion(Column.X), MaterialRegion(Column.Y)});
            Changes.Revision = At;
            Changes.Columns.Add(FColumnRegionHeader::Index(Column), At);
        }
    }
    if (const auto* Regions = Queries.Anvil.OverflowRegions.Find(Key))
    {
        for (FIntPoint Region : *Regions)
        {
            FRegionChanges& Changes = AnvilChanges.FindOrAdd(Region);
            Changes.Revision = Changes.WholeRegion = At;
            Changes.Columns.Reset();
        }
    }
}

void FDynamicMaterialRegistry::UpdateSlot(const FString& Key, FDynamicBlockEntry& Entry)
{
    if (const uint16* Existing = SlotIndices.Find(Key)) Entry.DynamicVisualIndex = *Existing;
    if (Entry.DynamicVisualIndex != FColumnVisualInfo::InvalidIndex || !Solid(Entry.Material) || !TextureKeys.Contains(Key)) return;
    const int32 Next = GetCanonicalBlockVisualCount() + DynamicVisualSlots.Num();
    if (Next >= MaxCanonicalBlockVisuals) return;
    Entry.DynamicVisualIndex = uint16(Next);
    DynamicVisualSlots.Add(Key);
    SlotIndices.Add(Key, Entry.DynamicVisualIndex);
    ++VisualRevision;
    MarkDirty();
    MarkColumns(BlockQueries, Key);
}

void FDynamicMaterialRegistry::ApplyReply(TConstArrayView<FBlockUpdate> Blocks, TConstArrayView<FBiomeUpdate> Biomes)
{
    FWriteScopeLock Guard(Lock);
    bool bChanged = false;
    // Never short-circuit. Even unchanged entries have query and dependency bookkeeping.
    for (const FBlockUpdate& Block : Blocks)
        bChanged |= ApplyBlockLocked(Block.Key, Block.Material);
    for (const FBiomeUpdate& Biome : Biomes)
        bChanged |= ApplyBiomeLocked(Biome.Key, Biome.Colors);
    if (bChanged) Fingerprints = ComputeMaterialFingerprint();
}

void FDynamicMaterialRegistry::ApplyBlock(const FString& Key, TOptional<FBlockMaterial> Material)
{
    FWriteScopeLock Guard(Lock);
    if (ApplyBlockLocked(Key, Material)) Fingerprints = ComputeMaterialFingerprint();
}

void FDynamicMaterialRegistry::ApplyBiome(const FString& Key, TOptional<FBiomeColors> Colors)
{
    FWriteScopeLock Guard(Lock);
    if (ApplyBiomeLocked(Key, Colors)) Fingerprints = ComputeMaterialFingerprint();
}

bool FDynamicMaterialRegistry::ApplyBlockLocked(const FString& Key, TOptional<FBlockMaterial> Material)
{
    if (!ValidKey(Key)) return false;
    BlockQueries.InFlight.Remove(Key);
    BlockQueries.Pending.Remove(Key);
    if (!Material)
    {
        if (!BlockQueries.Negative.Contains(Key)) ++MaterialAvailabilityRevision;
        BlockQueries.Negative.Add(Key);
        BlockQueries.Verified.Remove(Key);
        const bool bRemoved = ResolvedBlocks.Remove(Key) != 0;
        if (bRemoved)
        {
            MarkColumns(BlockQueries, Key);
            ++VisualRevision;
            MarkDirty();
        }
        BlockQueries.RemoveLocations(Key);
        return bRemoved;
    }
    auto* Entry = ResolvedBlocks.Find(Key);
    if (!BlockQueries.Verified.Contains(Key) || (Entry && Entry->Material.Tint != Material->Tint))
        ++MaterialAvailabilityRevision;
    BlockQueries.Negative.Remove(Key);
    BlockQueries.Verified.Add(Key);
    Material->VisualIndex = FColumnVisualInfo::InvalidIndex;
    const bool bChanged = !Entry || Entry->Material != *Material;
    if (bChanged)
    {
        Entry = &ResolvedBlocks.FindOrAdd(Key);
        Entry->Material = *Material;
        if (SlotIndices.Contains(Key)) ++VisualRevision;
        MarkColumns(BlockQueries, Key);
        MarkDirty();
    }
    const uint16 PreviousIndex = Entry->DynamicVisualIndex;
    UpdateSlot(Key, *Entry);
    return bChanged || PreviousIndex != Entry->DynamicVisualIndex;
}

bool FDynamicMaterialRegistry::ApplyBiomeLocked(const FString& Key, TOptional<FBiomeColors> Colors)
{
    if (!ValidKey(Key)) return false;
    BiomeQueries.InFlight.Remove(Key);
    BiomeQueries.Pending.Remove(Key);
    if (!Colors)
    {
        if (!BiomeQueries.Negative.Contains(Key)) ++MaterialAvailabilityRevision;
        BiomeQueries.Negative.Add(Key);
        BiomeQueries.Verified.Remove(Key);
        const bool bRemoved = ResolvedBiomes.Remove(Key) != 0;
        if (bRemoved)
        {
            MarkColumns(BiomeQueries, Key);
            MarkDirty();
        }
        BiomeQueries.RemoveLocations(Key);
        return bRemoved;
    }
    if (!BiomeQueries.Verified.Contains(Key)) ++MaterialAvailabilityRevision;
    BiomeQueries.Negative.Remove(Key);
    BiomeQueries.Verified.Add(Key);
    const auto* Existing = ResolvedBiomes.Find(Key);
    if (!Existing || *Existing != *Colors)
    {
        ResolvedBiomes.Add(Key, *Colors);
        MarkColumns(BiomeQueries, Key);
        MarkDirty();
        return true;
    }
    return false;
}

void FDynamicMaterialRegistry::SetTextureKeys(TSet<FString> Keys, TMap<FString, FLinearColor> UntintedTopColors)
{
    FWriteScopeLock Guard(Lock);
    const TSet<FString> Previous = MoveTemp(TextureKeys);
    const TMap<FString, FLinearColor> PreviousTopColors = MoveTemp(TextureTopColors);
    TextureKeys = MoveTemp(Keys);
    TextureTopColors = MoveTemp(UntintedTopColors);
    // Reuse stable slot numbers and make new allocations deterministic within an atlas update.
    TArray<FString> Sorted;
    ResolvedBlocks.GenerateKeyArray(Sorted);
    Sorted.Sort();
    for (const FString& Key : Sorted)
    {
        auto& Entry = ResolvedBlocks.FindChecked(Key);
        if (Entry.DynamicVisualIndex != FColumnVisualInfo::InvalidIndex && (Previous.Contains(Key) != TextureKeys.Contains(Key)
            || PreviousTopColors.FindRef(Key) != TextureTopColors.FindRef(Key)))
        {
            ++VisualRevision;
            MarkColumns(BlockQueries, Key);
        }
        UpdateSlot(Key, Entry);
    }
    const auto Updated = ComputeMaterialFingerprint();
    if (Updated.Scene != Fingerprints.Scene) MarkDirty();
    Fingerprints = Updated;
}

int32 FDynamicMaterialRegistry::FindVisualIndex(const FString& Key) const
{
    FReadScopeLock Guard(Lock);
    const auto* Entry = ResolvedBlocks.Find(Key);
    return Entry && Solid(Entry->Material) && TextureKeys.Contains(Key)
        && Entry->DynamicVisualIndex != FColumnVisualInfo::InvalidIndex ? int32(Entry->DynamicVisualIndex) : INDEX_NONE;
}

FCanonicalBlockVisualProps FDynamicMaterialRegistry::VisualPropsAt(int32 Slot) const
{
    if (!DynamicVisualSlots.IsValidIndex(Slot)) return {};
    const auto* Entry = ResolvedBlocks.Find(DynamicVisualSlots[Slot]);
    if (!Entry) return {};
    const auto& Mat = Entry->Material;
    const auto* Top = Mat.Tint == ETint::None ? TextureTopColors.Find(DynamicVisualSlots[Slot]) : nullptr;
    const FColor C = (Top ? UntintedColor(Mat.LinearRGBA, *Top) : Mat.LinearRGBA).ToFColor(false);
    return {uint32(C.R) | (uint32(C.G) << 8) | (uint32(C.B) << 16),
        uint8(FMath::RoundToInt(FMath::Clamp(Mat.Roughness, 0.0f, 1.0f) * 255.0f)),
        Mat.bVegetation, Mat.Emissive > 0};
}

TArray<FCanonicalBlockVisualProps> FDynamicMaterialRegistry::GetVisualProps() const
{
    FReadScopeLock Guard(Lock);
    TArray<FCanonicalBlockVisualProps> Result;
    for (int32 I = 0; I < DynamicVisualSlots.Num(); ++I) Result.Add(VisualPropsAt(I));
    return Result;
}

uint32 FDynamicMaterialRegistry::GetVisualRevision() const
{
    FReadScopeLock Guard(Lock);
    return VisualRevision;
}

TArray<FIntPoint> FDynamicMaterialRegistry::TakeAffectedColumns(EMaterialDependencySource Source)
{
    FWriteScopeLock Guard(Lock);
    auto& Changed = Source == EMaterialDependencySource::ExternalLod ? ChangedExternalLod : ChangedAnvil;
    TArray<FIntPoint> Result = Changed.Columns.Array();
    Changed.Columns.Reset();
    return Result;
}

TArray<FIntPoint> FDynamicMaterialRegistry::TakeAffectedRegions(EMaterialDependencySource Source)
{
    FWriteScopeLock Guard(Lock);
    auto& Changed = Source == EMaterialDependencySource::ExternalLod ? ChangedExternalLod : ChangedAnvil;
    TArray<FIntPoint> Result = Changed.Regions.Array();
    Changed.Regions.Reset();
    return Result;
}

bool FDynamicMaterialRegistry::LoadFromFile(const FString& Path)
{
    const int64 Size = IFileManager::Get().FileSize(*Path);
    if (Size < 24 || Size > MaxDiskBytes) return false;
    TArray<uint8> Bytes;
    if (!FFileHelper::LoadFileToArray(Bytes, *Path) || Bytes.Num() != Size) return false;
    FMemoryReader Reader(Bytes);
    uint32 DiskMagic = 0, DiskVersion = 0, CRC = 0;
    Reader << DiskMagic << DiskVersion << CRC;
    const int32 HeaderBytes = int32(Reader.Tell());
    if (DiskMagic != DynamicMaterialMagic || (DiskVersion != 1 && DiskVersion != DynamicMaterialVersion)
        || CRC != FCrc::MemCrc32(Bytes.GetData() + HeaderBytes, Bytes.Num() - HeaderBytes)) return false;

    TMap<FString, FDynamicBlockEntry> Blocks;
    TMap<FString, FBiomeColors> Biomes;
    TArray<FString> Slots;
    TMap<FString, uint16> Indices;
    TSet<FString> Textures;
    TMap<FString, FLinearColor> TopColors;
    int32 BlockCount = 0, BiomeCount = 0, SlotCount = 0;
    Reader << BlockCount << BiomeCount << SlotCount;
    const int32 VanillaCount = GetCanonicalBlockVisualCount();
    if (BlockCount < 0 || BlockCount > MaxDiskKeys || BiomeCount < 0 || BiomeCount > MaxDiskKeys
        || SlotCount < 0 || SlotCount > MaxCanonicalBlockVisuals - VanillaCount) return false;
    for (int32 I = 0; I < BlockCount; ++I)
    {
        FString Key;
        FDynamicBlockEntry Entry;
        if (!SerializeKey(Reader, Key) || Blocks.Contains(Key) || !SerializeBlock(Reader, Entry.Material)) return false;
        Blocks.Add(MoveTemp(Key), Entry);
    }
    for (int32 I = 0; I < BiomeCount; ++I)
    {
        FString Key;
        FBiomeColors Colors;
        if (!SerializeKey(Reader, Key) || Biomes.Contains(Key)) return false;
        Reader << Colors.Grass << Colors.Foliage << Colors.Water;
        if (Reader.IsError() || !Finite(Colors.Grass) || !Finite(Colors.Foliage) || !Finite(Colors.Water)) return false;
        Biomes.Add(MoveTemp(Key), Colors);
    }
    for (int32 I = 0; I < SlotCount; ++I)
    {
        FString Key;
        if (!SerializeKey(Reader, Key) || Indices.Contains(Key)) return false;
        const uint16 Index = uint16(VanillaCount + I);
        Indices.Add(Key, Index);
        if (auto* Entry = Blocks.Find(Key)) Entry->DynamicVisualIndex = Index;
        Slots.Add(MoveTemp(Key));
    }
    if (DiskVersion >= 2 && !SerializeTextures(Reader, Blocks, Textures, TopColors)) return false;
    if (Reader.IsError() || Reader.Tell() != Bytes.Num()) return false;

    FWriteScopeLock Guard(Lock);
    AnvilChanges.Reset();
    AnvilSceneStart = ++AnvilRevision;
    ResolvedBlocks = MoveTemp(Blocks);
    ResolvedBiomes = MoveTemp(Biomes);
    DynamicVisualSlots = MoveTemp(Slots);
    SlotIndices = MoveTemp(Indices);
    TextureKeys = MoveTemp(Textures);
    TextureTopColors = MoveTemp(TopColors);
    Fingerprints = ComputeMaterialFingerprint();
    ++VisualRevision;
    return true;
}

bool FDynamicMaterialRegistry::SaveToFile(const FString& Path) const
{
    TMap<FString, FDynamicBlockEntry> Blocks;
    TMap<FString, FBiomeColors> Biomes;
    TArray<FString> Slots;
    TSet<FString> Textures;
    TMap<FString, FLinearColor> TopColors;
    {
        FReadScopeLock Guard(Lock);
        Blocks = ResolvedBlocks;
        Biomes = ResolvedBiomes;
        Slots = DynamicVisualSlots;
        for (const auto& Pair : Blocks)
        {
            if (!TextureKeys.Contains(Pair.Key)) continue;
            Textures.Add(Pair.Key);
            if (const auto* Color = TextureTopColors.Find(Pair.Key)) TopColors.Add(Pair.Key, *Color);
        }
    }
    TArray<uint8> Bytes;
    FMemoryWriter Writer(Bytes);
    uint32 DiskMagic = DynamicMaterialMagic, DiskVersion = DynamicMaterialVersion, CRC = 0;
    Writer << DiskMagic << DiskVersion << CRC;
    const int32 HeaderBytes = int32(Writer.Tell());
    int32 BlockCount = Blocks.Num(), BiomeCount = Biomes.Num(), SlotCount = Slots.Num();
    if (BlockCount > MaxDiskKeys || BiomeCount > MaxDiskKeys) return false;
    Writer << BlockCount << BiomeCount << SlotCount;
    for (auto& Pair : Blocks)
        if (!SerializeKey(Writer, Pair.Key) || !SerializeBlock(Writer, Pair.Value.Material)) return false;
    for (auto& Pair : Biomes)
    {
        if (!SerializeKey(Writer, Pair.Key)) return false;
        Writer << Pair.Value.Grass << Pair.Value.Foliage << Pair.Value.Water;
    }
    for (FString& Key : Slots)
        if (!SerializeKey(Writer, Key)) return false;
    if (!SerializeTextures(Writer, Blocks, Textures, TopColors)) return false;
    if (Writer.IsError() || Bytes.Num() > MaxDiskBytes) return false;
    CRC = FCrc::MemCrc32(Bytes.GetData() + HeaderBytes, Bytes.Num() - HeaderBytes);
    Writer.Seek(HeaderBytes - sizeof(CRC));
    Writer << CRC;

    IFileManager::Get().MakeDirectory(*FPaths::GetPath(Path), true);
    const FString Temp = Path + TEXT(".") + FGuid::NewGuid().ToString(EGuidFormats::Digits) + TEXT(".tmp");
    const bool bSaved = FFileHelper::SaveArrayToFile(Bytes, *Temp) && ReplaceCacheFile(Temp, Path);
    if (!bSaved) IFileManager::Get().Delete(*Temp, false, true, true);
    return bSaved;
}

void FDynamicMaterialRegistry::MarkDirty()
{
    ++Revision;
    SaveAfter = FPlatformTime::Seconds() + SaveDelay;
}

void FDynamicMaterialRegistry::StartWrite(bool bFlush, double Now)
{
    {
        FWriteScopeLock Guard(Lock);
        if (FilePath.IsEmpty() || Revision == SavedRevision) return;
        bFlushRequested |= bFlush;
        if (bWriteRunning || (!bFlush && Now < SaveAfter)) return;
        bWriteRunning = true;
    }
    Async(EAsyncExecution::ThreadPool, [Self = AsShared()]
    {
        for (;;)
        {
            uint64 TargetRevision;
            {
                FReadScopeLock Guard(Self->Lock);
                TargetRevision = Self->Revision;
            }
            const bool bSaved = Self->SaveToFile(Self->FilePath);
            if (!bSaved)
                UE_LOG(LogTemp, Warning, TEXT("Could not persist clipmap dynamic materials: %s"), *Self->FilePath);
            FWriteScopeLock Guard(Self->Lock);
            if (bSaved) Self->SavedRevision = TargetRevision;
            else Self->SaveAfter = FPlatformTime::Seconds() + 2.0;
            if (bSaved && Self->bFlushRequested && Self->Revision != TargetRevision) continue;
            Self->bFlushRequested = Self->bWriteRunning = false;
            return;
        }
    });
}

void FDynamicMaterialRegistry::TickPersistence(double Now) { StartWrite(false, Now); }
void FDynamicMaterialRegistry::FlushPersistence() { StartWrite(true, 0); }
}
