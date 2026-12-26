#pragma once

#include "CoreMinimal.h"
#include "HAL/CriticalSection.h"
#include "MinecraftAnvil.h"

namespace MinecraftAnvil
{
enum class ETint : uint8 { None, Grass, Foliage, Water, Spruce, Birch, LilyPad };
enum class EMaterialDependencySource : uint8 { Anvil, ExternalLod };
enum class EMaterialAvailability : uint8 { Ready, Waiting, Unavailable };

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
    uint16 VisualIndex = FColumnVisualInfo::InvalidIndex;
    bool bVegetation = false;
    FLinearColor TextureTint = FLinearColor::White;
    bool operator==(const FBlockMaterial&) const = default;
};

struct FBiomeColors
{
    FLinearColor Grass;
    FLinearColor Foliage;
    FLinearColor Water;
    bool operator==(const FBiomeColors&) const = default;
};

struct FDynamicBlockEntry
{
    FBlockMaterial Material;
    uint16 DynamicVisualIndex = FColumnVisualInfo::InvalidIndex;
};

struct FDynamicMaterialQueries
{
    TArray<FString> Blocks;
    TArray<FString> Biomes;
    bool IsEmpty() const { return Blocks.IsEmpty() && Biomes.IsEmpty(); }
};

class MINECRAFTANVIL_API FDynamicMaterialRegistry : public TSharedFromThis<FDynamicMaterialRegistry, ESPMode::ThreadSafe>
{
public:
    // Each pyramid path has its own slot namespace. The live viewer supplies the active path.
    static TSharedRef<FDynamicMaterialRegistry, ESPMode::ThreadSafe> Open(const FString& PyramidDirectory);
    static void SetActive(TSharedPtr<FDynamicMaterialRegistry, ESPMode::ThreadSafe> Registry);
    static TSharedPtr<FDynamicMaterialRegistry, ESPMode::ThreadSafe> FindActive(const FString& PyramidDirectory);
    static FCanonicalBlockVisualProps GetActiveVisualProps(int32 Index);
    static FString NormalizeBlockKey(FAnsiStringView Name, bool bLit, bool bSnowy, bool bWaterlogged = false);

    struct FFingerprints
    {
        uint64 Scene = 0;
        uint64 Biomes = 0;
    };

    void BeginScene();
    uint64 GetSceneStamp() const { return GetFingerprints().Scene; }
    FFingerprints GetFingerprints() const;
    // Only complete, live reads have observed all dependencies. Disk caches still
    // require the global fingerprints until every column has been decoded.
    struct FAnvilMaterials
    {
        FFingerprints Fingerprints;
        uint64 SceneStart = 0, Revision = 0;
    };
    FAnvilMaterials GetAnvilMaterials(FIntPoint Region, uint64 Since = 0, TBitArray<>* Changed = nullptr) const;
    bool FindBlock(const FString& Key, FIntPoint Column, FBlockMaterial& Out,
        EMaterialDependencySource Source = EMaterialDependencySource::Anvil);
    bool FindBiome(const FString& Key, FIntPoint Column, FBiomeColors& Out, bool* bNeedsVerification = nullptr,
        EMaterialDependencySource Source = EMaterialDependencySource::Anvil);
    // Native pages wait for confirmation from this scene even when Anvil has a disk-cached value.
    EMaterialAvailability RequireExternalBlock(const FString& Key, ETint& OutTint);
    EMaterialAvailability RequireExternalBiome(const FString& Key);
    uint64 GetMaterialAvailabilityRevision() const;
    FDynamicMaterialQueries TakePendingQueries(int32 MaxBlocks, int32 MaxBiomes, int32 KeyByteBudget = 16374);
    void RetryQueries(const FDynamicMaterialQueries& Queries);
    struct FBlockUpdate { FString Key; TOptional<FBlockMaterial> Material; };
    struct FBiomeUpdate { FString Key; TOptional<FBiomeColors> Colors; };

    // Publish one validated reply under a single lock. Readers see matching data and fingerprints.
    void ApplyReply(TConstArrayView<FBlockUpdate> Blocks, TConstArrayView<FBiomeUpdate> Biomes);
    void ApplyBlock(const FString& Key, TOptional<FBlockMaterial> Material);
    void ApplyBiome(const FString& Key, TOptional<FBiomeColors> Colors);
    void SetTextureKeys(TSet<FString> Keys, TMap<FString, FLinearColor> UntintedTopColors = {});
    int32 FindVisualIndex(const FString& Key) const;
    TArray<FCanonicalBlockVisualProps> GetVisualProps() const;
    uint32 GetVisualRevision() const;
    TArray<FIntPoint> TakeAffectedColumns(EMaterialDependencySource Source = EMaterialDependencySource::Anvil);
    TArray<FIntPoint> TakeAffectedRegions(EMaterialDependencySource Source = EMaterialDependencySource::Anvil);

    bool LoadFromFile(const FString& Path);
    bool SaveToFile(const FString& Path) const;
    void TickPersistence(double Now);
    void FlushPersistence();

private:
    struct FDependencyLocations
    {
        TMap<FString, TSet<FIntPoint>> Columns;
        TMap<FString, TSet<FIntPoint>> OverflowRegions;
    };

    struct FQueries
    {
        TSet<FString> Pending, InFlight, Negative, Verified;
        FDependencyLocations Anvil, ExternalLod;
        EMaterialAvailability Require(const FString& Key);
        void Observe(const FString& Key, FIntPoint Column, EMaterialDependencySource Source);
        void RemoveLocations(const FString& Key);
    };

    struct FChangedLocations
    {
        TSet<FIntPoint> Columns;
        TSet<FIntPoint> Regions;
    };

    void MarkColumns(const FQueries& Queries, const FString& Key);
    // Caller holds the write lock. True means the reply needs a new fingerprint.
    bool ApplyBlockLocked(const FString& Key, TOptional<FBlockMaterial> Material);
    bool ApplyBiomeLocked(const FString& Key, TOptional<FBiomeColors> Colors);
    FFingerprints ComputeMaterialFingerprint() const; // Caller holds Lock.
    void UpdateSlot(const FString& Key, FDynamicBlockEntry& Entry);
    void MarkDirty();
    void StartWrite(bool bFlush, double Now);
    FCanonicalBlockVisualProps VisualPropsAt(int32 Slot) const;

    mutable FRWLock Lock;
    TMap<FString, FDynamicBlockEntry> ResolvedBlocks;
    TMap<FString, FBiomeColors> ResolvedBiomes;
    FQueries BlockQueries, BiomeQueries;
    TSet<FString> TextureKeys;
    TMap<FString, FLinearColor> TextureTopColors;
    TArray<FString> DynamicVisualSlots;
    TMap<FString, uint16> SlotIndices;
    FChangedLocations ChangedAnvil, ChangedExternalLod;
    struct FRegionChanges
    {
        uint64 Revision = 0, WholeRegion = 0;
        TMap<int32, uint64> Columns;
    };
    TMap<FIntPoint, FRegionChanges> AnvilChanges;
    uint64 AnvilRevision = 1, AnvilSceneStart = 1;
    FFingerprints Fingerprints;
    uint32 VisualRevision = 0;
    uint64 MaterialAvailabilityRevision = 0;
    FString FilePath;
    uint64 Revision = 0;
    uint64 SavedRevision = 0;
    double SaveAfter = 0;
    bool bWriteRunning = false;
    bool bFlushRequested = false;
};
}
