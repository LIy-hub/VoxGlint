#include "AnvilNbt.h"
#include "AnvilSurface.h"

#include "HAL/FileManager.h"
#include "Misc/Paths.h"

namespace MinecraftAnvil
{
namespace
{
bool IsDimensionPart(const FString& Part)
{
    if (Part.IsEmpty() || Part == TEXT(".") || Part == TEXT("..")) { return false; }
    for (TCHAR Ch : Part)
    {
        if (!((Ch >= 'a' && Ch <= 'z') || (Ch >= '0' && Ch <= '9') || Ch == '_' || Ch == '-' || Ch == '.'))
        {
            return false;
        }
    }
    return true;
}

FString FindDimensionRegion(const FString& Directory, const FString& Dimension)
{
    FString Root = FPaths::ConvertRelativePathToFull(Directory);
    FPaths::NormalizeDirectoryName(Root);
    IFileManager& Files = IFileManager::Get();
    if (FPaths::GetCleanFilename(Root).Equals(TEXT("region"), ESearchCase::IgnoreCase) && Files.DirectoryExists(*Root))
    {
        return Root;
    }
    FString Namespace, Resource;
    if (!Dimension.Split(TEXT(":"), &Namespace, &Resource) || !IsDimensionPart(Namespace)) { return {}; }
    TArray<FString> Parts;
    Resource.ParseIntoArray(Parts, TEXT("/"), false);
    if (Parts.IsEmpty()) { return {}; }
    for (const FString& Part : Parts)
    {
        if (!IsDimensionPart(Part)) { return {}; }
    }
    const FString Modern = Root / TEXT("dimensions") / Namespace / Resource / TEXT("region");
    if (Files.DirectoryExists(*Modern)) { return Modern; }
    FString Legacy;
    if (Dimension == TEXT("minecraft:overworld")) { Legacy = Root / TEXT("region"); }
    else if (Dimension == TEXT("minecraft:the_nether")) { Legacy = Root / TEXT("DIM-1/region"); }
    else if (Dimension == TEXT("minecraft:the_end")) { Legacy = Root / TEXT("DIM1/region"); }
    if (!Legacy.IsEmpty() && Files.DirectoryExists(*Legacy)) { return Legacy; }
    // An explicit dimension directory has no level.dat of its own.
    const FString Direct = Root / TEXT("region");
    return !Files.FileExists(*(Root / TEXT("level.dat"))) && Files.DirectoryExists(*Direct) ? Direct : FString();
}

}

TArray<FIntPoint> ReadRegionCoordinates(const FString& RegionDirectory)
{
    TArray<FString> Names;
    IFileManager::Get().FindFiles(Names, *(RegionDirectory / TEXT("r.*.*.mca")), true, false);
    TArray<FIntPoint> Regions;
    for (const FString& Name : Names)
    {
        TArray<FString> Parts;
        Name.ParseIntoArray(Parts, TEXT("."), false);
        FIntPoint Region;
        constexpr int32 Limit = 32000000 / (ChunkWidth * FRegionFile::RegionWidth);
        if (Parts.Num() == 4 && LexTryParseString(Region.X, *Parts[1]) && LexTryParseString(Region.Y, *Parts[2])
            && FMath::Abs(int64(Region.X)) <= Limit && FMath::Abs(int64(Region.Y)) <= Limit
            && IFileManager::Get().FileSize(*(RegionDirectory / Name)) > 8192)
        {
            Regions.Add(Region);
        }
    }
    Regions.Sort([](FIntPoint A, FIntPoint B) { return A.Y == B.Y ? A.X < B.X : A.Y < B.Y; });
    return Regions;
}
FString ResolveRegionDirectory(const FString& SaveDirectory, const FString& Dimension)
{
    if (!SaveDirectory.IsEmpty())
    {
        const FString Direct = FindDimensionRegion(SaveDirectory, Dimension);
        if (!Direct.IsEmpty() || !FPaths::IsRelative(SaveDirectory) || SaveDirectory.Contains(TEXT("/"))
            || SaveDirectory.Contains(TEXT("\\"))) { return Direct; }
    }
    TArray<FString> Homes;
    const FString AppData = FPlatformMisc::GetEnvironmentVariable(TEXT("APPDATA"));
    if (!AppData.IsEmpty()) { Homes.Add(AppData / TEXT(".minecraft")); }
    const FString ConfiguredHome = FPlatformMisc::GetEnvironmentVariable(TEXT("MCUE_MINECRAFT_HOME"));
    if (!ConfiguredHome.IsEmpty()) { Homes.AddUnique(ConfiguredHome); }
    for (const FString& Home : Homes)
    {
        const FString Saves = Home / TEXT("saves");
        if (!SaveDirectory.IsEmpty())
        {
            const FString Directory = FindDimensionRegion(Saves / SaveDirectory, Dimension);
            if (!Directory.IsEmpty()) { return Directory; }
            continue;
        }
        TArray<FString> Names;
        IFileManager::Get().FindFiles(Names, *(Saves / TEXT("*")), false, true);
        Names.Sort();
        FString Best;
        int32 BestCount = 0;
        for (const FString& Name : Names)
        {
            const FString Directory = FindDimensionRegion(Saves / Name, Dimension);
            if (Directory.IsEmpty()) { continue; }
            const int32 Count = ReadRegionCoordinates(Directory).Num();
            if (Count > BestCount)
            {
                BestCount = Count;
                Best = Directory;
            }
        }
        if (!Best.IsEmpty()) { return Best; }
    }
    return {};
}

FString FindRegionDirectory(const FString& SaveDirectory, const FString& Dimension)
{
    return ResolveRegionDirectory(SaveDirectory, Dimension);
}

FSaveView FindSaveView(const FTileReaderRequest& Request, int32 RadiusChunks)
{
    FSaveView Result;
    Result.RegionDirectory = ResolveRegionDirectory(Request.SaveDirectory, Request.Dimension);
    if (Result.RegionDirectory.IsEmpty())
    {
        Result.Error = TEXT("No matching Minecraft save region directory was found.");
        return Result;
    }

    TMap<FIntPoint, int32> Density;
    FInt64Point Sum(0, 0);
    const TArray<FIntPoint> Regions = ReadRegionCoordinates(Result.RegionDirectory);
    constexpr int32 RegionWidth = FRegionFile::RegionWidth;
    for (FIntPoint Region : Regions)
    {
        FRegionFile File;
        File.Open(Result.RegionDirectory, Region);
        int32 Count = 0;
        for (int32 Z = 0; Z < RegionWidth; ++Z)
        {
            for (int32 X = 0; X < RegionWidth; ++X)
            {
                const FIntPoint Chunk = Region * RegionWidth + FIntPoint(X, Z);
                if (File.HasChunk(Chunk)) { Sum += FInt64Point(Chunk.X, Chunk.Y); ++Count; }
            }
        }
        if (Count) { Density.Add(Region, Count); Result.ExploredChunks += Count; }
    }
    if (!Result.ExploredChunks)
    {
        Result.Error = TEXT("The save has no readable populated region headers.");
        return Result;
    }
    const FIntPoint Average(int32(Sum.X / Result.ExploredChunks), int32(Sum.Y / Result.ExploredChunks));
    const int32 Search = FMath::Clamp(RadiusChunks / RegionWidth, 1, 4);
    TArray<FIntPoint> Ordered = Regions.FilterByPredicate([&](FIntPoint Region) { return Density.Contains(Region); });
    const auto Coverage = [&](FIntPoint Region)
    {
        int32 Score = Density.FindRef(Region) * 2;
        for (int32 Z = -Search; Z <= Search; ++Z)
        {
            for (int32 X = -Search; X <= Search; ++X) { Score += Density.FindRef(Region + FIntPoint(X, Z)); }
        }
        return Score;
    };
    TMap<FIntPoint, int32> Scores;
    for (FIntPoint Region : Ordered) { Scores.Add(Region, Coverage(Region)); }
    Ordered.StableSort([&](FIntPoint A, FIntPoint B)
    {
        if (Scores[A] != Scores[B]) { return Scores[A] > Scores[B]; }
        const FIntPoint AC = A * RegionWidth + FIntPoint(RegionWidth / 2) - Average;
        const FIntPoint BC = B * RegionWidth + FIntPoint(RegionWidth / 2) - Average;
        return int64(AC.X) * AC.X + int64(AC.Y) * AC.Y < int64(BC.X) * BC.X + int64(BC.Y) * BC.Y;
    });

    FMaterialTable Materials;
    FChunkDecoder Decoder(Materials);
    FChunkInflater Inflater;
    auto ChunkData = MakeUnique<FDecodedChunk>();
    TArray<uint8> Compressed;
    TArray<FExternalStamp> External;
    for (FIntPoint Region : Ordered)
    {
        FRegionFile File;
        File.Open(Result.RegionDirectory, Region);
        for (int32 R = 0; R <= RegionWidth / 2; ++R)
        {
            for (int32 Z = -R; Z <= R; ++Z)
            {
                for (int32 X = -R; X <= R; ++X)
                {
                    if (FMath::Max(FMath::Abs(X), FMath::Abs(Z)) != R) { continue; }
                    const FIntPoint Local = FIntPoint(RegionWidth / 2) + FIntPoint(X, Z);
                    if (Local.X >= RegionWidth || Local.Y >= RegionWidth) { continue; }
                    const FIntPoint Chunk = Region * RegionWidth + Local;
                    if (!File.HasChunk(Chunk)) { continue; }
                    FBytes Nbt;
                    External.Reset();
                    if (File.ReadChunk(Result.RegionDirectory, Chunk, Compressed, Inflater, Nbt, External) != EChunkStatus::Loaded
                        || !Decoder.Decode(Nbt, Chunk, *ChunkData)) { continue; }
                    FClipmapHeights Heights;
                    FindClipmapHeights(*ChunkData, Heights);
                    constexpr int32 Mid = ChunkWidth / 2;
                    for (int32 Y = Heights.TopY; Y >= 0; --Y)
                    {
                        if (ChunkData->Blocks[(Y * ChunkWidth + Mid) * ChunkWidth + Mid] & BlockPresent)
                        {
                            Result.CenterChunk = Chunk;
                            Result.Surface = FVector(Chunk.X * ChunkWidth + Mid + 0.5, MinY + Y + 1,
                                Chunk.Y * ChunkWidth + Mid + 0.5);
                            return Result;
                        }
                    }
                }
            }
        }
    }
    Result.Error = TEXT("No explored chunk with a readable terrain surface was found.");
    return Result;
}
}
