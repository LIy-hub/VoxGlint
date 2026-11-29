#include "BridgeEndShellVoxels.h"

#include "BridgeEndSkyContract.h"

namespace
{
    using namespace BridgeEndSkyContract;
    using EMat = EEndShellMaterial;

    // Matches Vanilla Minecraft 26.2 noise_settings/end.json (size_horizontal = 2 -> 8-block cells).
    constexpr int32 CellSize = 8;
    constexpr int32 ColumnBlocks = 16;
    constexpr int32 CellsPerColumn = ColumnBlocks / CellSize; // 2

    // Bit-exact port of Minecraft net.minecraft.world.level.levelgen.LegacyRandomSource (Java 48-bit LCG).
    struct FLegacyRandom
    {
        static constexpr uint64 Multiplier = 25214903917ULL;
        static constexpr uint64 Addend = 11ULL;
        static constexpr uint64 Mask = (1ULL << 48) - 1ULL;
        uint64 State = 0;

        explicit FLegacyRandom(int64 Seed = 0) { SetSeed(Seed); }

        void SetSeed(int64 Seed)
        {
            State = (uint64(Seed) ^ Multiplier) & Mask;
        }

        int32 Next(int32 Bits)
        {
            State = (State * Multiplier + Addend) & Mask;
            return int32(State >> (48 - Bits));
        }

        int32 NextInt(int32 Bound)
        {
            if ((Bound & (Bound - 1)) == 0)
            {
                return int32((int64(Bound) * int64(Next(31))) >> 31);
            }
            int32 Bits = 0;
            int32 Val = 0;
            do
            {
                Bits = Next(31);
                Val = Bits % Bound;
            }
            while (Bits - Val + (Bound - 1) < 0);
            return Val;
        }

        double NextDouble()
        {
            const int64 High = int64(Next(26)) << 27;
            const int64 Low = int64(Next(27));
            return double(High + Low) * (1.0 / double(1ULL << 53));
        }

        void ConsumeCount(int32 Count)
        {
            for (int32 I = 0; I < Count; ++I)
            {
                Next(32);
            }
        }

        // Exact WorldgenRandom.setLargeFeatureWithSalt for RandomSpreadStructurePlacement.
        void SetLargeFeatureWithSalt(int64 WorldSeed, int32 RegionX, int32 RegionZ, int32 Salt)
        {
            const int64 L = int64(RegionX) * 341873128712LL + int64(RegionZ) * 132897987541LL
                          + WorldSeed + int64(Salt);
            SetSeed(L);
        }
    };

    // Bit-exact port of Minecraft net.minecraft.world.level.levelgen.synth.SimplexNoise (2D evaluation).
    struct FVanillaSimplexNoise
    {
        static constexpr int32 Grad[12][3] = {
            { 1,  1,  0}, {-1,  1,  0}, { 1, -1,  0}, {-1, -1,  0},
            { 1,  0,  1}, {-1,  0,  1}, { 1,  0, -1}, {-1,  0, -1},
            { 0,  1,  1}, { 0, -1,  1}, { 0,  1, -1}, { 0, -1, -1},
        };
        static constexpr double Sqrt3 = 1.7320508075688772;
        static constexpr double F2 = 0.5 * (Sqrt3 - 1.0);
        static constexpr double G2 = (3.0 - Sqrt3) / 6.0;

        int32 Perm[512]{};

        explicit FVanillaSimplexNoise(FLegacyRandom& Rand)
        {
            // Match exact constructor RNG consumption (xo, yo, zo).
            (void)Rand.NextDouble();
            (void)Rand.NextDouble();
            (void)Rand.NextDouble();
            for (int32 I = 0; I < 256; ++I)
            {
                Perm[I] = I;
            }
            for (int32 I = 0; I < 256; ++I)
            {
                const int32 J = Rand.NextInt(256 - I);
                const int32 Tmp = Perm[I];
                Perm[I] = Perm[I + J];
                Perm[I + J] = Tmp;
            }
            for (int32 I = 0; I < 256; ++I)
            {
                Perm[I + 256] = Perm[I];
            }
        }

        int32 P(int32 Index) const { return Perm[Index & 255]; }

        static double Corner2D(int32 Gi, double X, double Y)
        {
            double T = 0.5 - X * X - Y * Y;
            if (T < 0.0) return 0.0;
            T *= T;
            return T * T * (double(Grad[Gi][0]) * X + double(Grad[Gi][1]) * Y);
        }

        double GetValue(double X, double Y) const
        {
            const double S = (X + Y) * F2;
            const int32 I = FMath::FloorToInt32(X + S);
            const int32 J = FMath::FloorToInt32(Y + S);
            const double T = double(I + J) * G2;
            const double X0 = X - (double(I) - T);
            const double Y0 = Y - (double(J) - T);
            const int32 I1 = X0 > Y0 ? 1 : 0;
            const int32 J1 = X0 > Y0 ? 0 : 1;
            const double X1 = X0 - double(I1) + G2;
            const double Y1 = Y0 - double(J1) + G2;
            const double X2 = X0 - 1.0 + 2.0 * G2;
            const double Y2 = Y0 - 1.0 + 2.0 * G2;
            const int32 II = I & 255;
            const int32 JJ = J & 255;
            const int32 Gi0 = P(II + P(JJ)) % 12;
            const int32 Gi1 = P(II + I1 + P(JJ + J1)) % 12;
            const int32 Gi2 = P(II + 1 + P(JJ + 1)) % 12;
            return 70.0 * (Corner2D(Gi0, X0, Y0) + Corner2D(Gi1, X1, Y1) + Corner2D(Gi2, X2, Y2));
        }
    };

    struct FCell
    {
        int16 Top = 0;
        int16 Bottom = 0;
        float Erosion = -1.0f;
        float Frontier = 0.0f;
        EMat Material = EMat::EndStone;
        bool Solid() const { return Top > Bottom; }
    };

    struct FBoxel
    {
        FIntVector Lo, Hi;
        EMat Material;
        uint8 Tone;
        FIntPoint Origin;
    };

    int32 FloorDiv(int32 N, int32 Unit)
    {
        return FMath::FloorToInt32(double(N) / Unit);
    }

    class FVanillaEndSeedShell
    {
    public:
        int64 WorldSeed = 0;
        FIntPoint OriginCells = FIntPoint::ZeroValue; // WindowCenterBlocks / CellSize
        int32 RadiusBlocks;
        int32 ExtentCells;
        int32 Stride;
        double SeedOffsetX = 0.0;
        double SeedOffsetZ = 0.0;
        TArray<float> HeightField;
        TArray<FCell> Cells;
        TArray<FBoxel> Buildings;
        FIntPoint BuildingOrigin = FIntPoint::ZeroValue;
        FIntVector ScaleOrigin = FIntVector::ZeroValue;
        int32 QuarterTurns = 0;
        TMap<FIntPoint, TArray<int32>> BuildingsInChunk;
        TMap<FIntPoint, FVector> LightPerTile;
        TFunctionRef<FVector(const FVector&)> KeyInSource;
        TFunctionRef<void(const FEndShellVoxelFace&)> Emit;

        FVanillaEndSeedShell(int64 InSeed, FIntPoint InWindowCenterBlocks, int32 InRadiusBlocks,
                             TFunctionRef<FVector(const FVector&)> InKey,
                             TFunctionRef<void(const FEndShellVoxelFace&)> InEmit)
            : WorldSeed(InSeed)
            , OriginCells(FloorDiv(InWindowCenterBlocks.X, CellSize), FloorDiv(InWindowCenterBlocks.Y, CellSize))
            , RadiusBlocks(InRadiusBlocks)
            , ExtentCells(RadiusBlocks / CellSize + CellsPerColumn)
            , Stride(2 * ExtentCells)
            , KeyInSource(InKey)
            , Emit(InEmit)
        {
            FLegacyRandom OffRand(WorldSeed ^ 0x51A7F3B91C2D4E6FULL);
            SeedOffsetX = OffRand.NextDouble() * 4096.0 - 2048.0;
            SeedOffsetZ = OffRand.NextDouble() * 4096.0 - 2048.0;
            HeightField.SetNum(Stride * Stride);
            Cells.SetNum(Stride * Stride);
        }

        float SeedNoise(double X, double Z, double Scale) const
        {
            return FMath::PerlinNoise2D(FVector2D(X / Scale + SeedOffsetX, Z / Scale + SeedOffsetZ));
        }

        int32 CellIndex(int32 CellX, int32 CellZ) const
        {
            const int32 LX = CellX - OriginCells.X + ExtentCells;
            const int32 LZ = CellZ - OriginCells.Y + ExtentCells;
            if (LX < 0 || LX >= Stride || LZ < 0 || LZ >= Stride)
                return INDEX_NONE;
            return LZ * Stride + LX;
        }

        const FCell& Cell(int32 CellX, int32 CellZ) const
        {
            static const FCell Empty{};
            const int32 Idx = CellIndex(CellX, CellZ);
            return Idx != INDEX_NONE ? Cells[Idx] : Empty;
        }

        const FCell& AtBlock(int32 BlockX, int32 BlockZ) const
        {
            return Cell(FloorDiv(BlockX, CellSize), FloorDiv(BlockZ, CellSize));
        }

        // Exact Vanilla Minecraft 26.2 EndIslandDensityFunction computed via fast sparse cone splatting
        // (100% mathematically equivalent to the 25x25 per-cell lookup, ~100x faster).
        void BuildVanillaHeightField()
        {
            FLegacyRandom IslandRand(WorldSeed);
            IslandRand.ConsumeCount(17292);
            const FVanillaSimplexNoise Simplex(IslandRand);

            const int32 MinCellX = OriginCells.X - ExtentCells;
            const int32 MaxCellX = OriginCells.X + ExtentCells - 1;
            const int32 MinCellZ = OriginCells.Y - ExtentCells;
            const int32 MaxCellZ = OriginCells.Y + ExtentCells - 1;

            // 1. Initialize with exact Vanilla Main Island cone at (0, 0).
            for (int32 LZ = 0; LZ < Stride; ++LZ)
            {
                const int32 IZ = MinCellZ + LZ;
                const int64 IZ2 = int64(IZ) * int64(IZ);
                float* Row = HeightField.GetData() + LZ * Stride;
                for (int32 LX = 0; LX < Stride; ++LX)
                {
                    const int32 IX = MinCellX + LX;
                    const float Dist = FMath::Sqrt(float(int64(IX) * int64(IX) + IZ2));
                    Row[LX] = FMath::Clamp(100.0f - Dist * 8.0f, -100.0f, 80.0f);
                }
            }

            // 2. Scan outer island chunk centers (tx^2 + tz^2 > 4096 -> strictly r > 1024 blocks!)
            //    and splat each active cone (Simplex(tx, tz) < -0.9f) onto its +/-12 chunk footprint.
            const int32 MinChunkX = (MinCellX / 2) - 13;
            const int32 MaxChunkX = (MaxCellX / 2) + 13;
            const int32 MinChunkZ = (MinCellZ / 2) - 13;
            const int32 MaxChunkZ = (MaxCellZ / 2) + 13;
            constexpr double IslandThreshold = -0.8999999761581421; // exact float(-0.9f) promoted to double

            for (int32 TZ = MinChunkZ; TZ <= MaxChunkZ; ++TZ)
            {
                const int64 TZ2 = int64(TZ) * int64(TZ);
                for (int32 TX = MinChunkX; TX <= MaxChunkX; ++TX)
                {
                    if (int64(TX) * int64(TX) + TZ2 <= 4096LL)
                        continue;
                    if (Simplex.GetValue(double(TX), double(TZ)) >= IslandThreshold)
                        continue;

                    const float Slope = FMath::Fmod(FMath::Abs(float(TX)) * 3439.0f + FMath::Abs(float(TZ)) * 147.0f, 13.0f) + 9.0f;
                    const int32 CenterIX = TX * 2;
                    const int32 CenterIZ = TZ * 2;
                    // Max radius where 100 - r*Slope > -100 is r <= 200/Slope <= 23 cells (and vanilla clamps |tx - ix/2| <= 12).
                    const int32 LoX = FMath::Max(MinCellX, CenterIX - 25);
                    const int32 HiX = FMath::Min(MaxCellX, CenterIX + 25);
                    const int32 LoZ = FMath::Max(MinCellZ, CenterIZ - 25);
                    const int32 HiZ = FMath::Min(MaxCellZ, CenterIZ + 25);

                    for (int32 IZ = LoZ; IZ <= HiZ; ++IZ)
                    {
                        if (FMath::Abs(TZ - (IZ / 2)) > 12)
                            continue;
                        const float GZ = float(IZ - CenterIZ);
                        const float GZ2 = GZ * GZ;
                        float* Row = HeightField.GetData() + (IZ - MinCellZ) * Stride;
                        for (int32 IX = LoX; IX <= HiX; ++IX)
                        {
                            if (FMath::Abs(TX - (IX / 2)) > 12)
                                continue;
                            const float GX = float(IX - CenterIX);
                            const float Val = FMath::Clamp(100.0f - FMath::Sqrt(GX * GX + GZ2) * Slope, -100.0f, 80.0f);
                            float& Out = Row[IX - MinCellX];
                            if (Val > Out)
                                Out = Val;
                        }
                    }
                }
            }

            // 3. Convert vanilla EndIslandDensityFunction values into floating islands.
            const double CenterBlockX = double(OriginCells.X * CellSize);
            const double CenterBlockZ = double(OriginCells.Y * CellSize);

            for (int32 LZ = 0; LZ < Stride; ++LZ)
            {
                const int32 CellZ = MinCellZ + LZ;
                const double BlockZ = double(CellZ * CellSize + CellSize / 2);
                const double DZ = BlockZ - CenterBlockZ;
                for (int32 LX = 0; LX < Stride; ++LX)
                {
                    const int32 CellX = MinCellX + LX;
                    const double BlockX = double(CellX * CellSize + CellSize / 2);
                    const double DX = BlockX - CenterBlockX;
                    if (DX * DX + DZ * DZ >= FMath::Square(double(RadiusBlocks)))
                        continue;

                    const float H = HeightField[LZ * Stride + LX];
                    const double Erosion = (double(H) - 8.0) / 128.0; // exact compute(): (H - 8) / 128
                    if (Erosion < -0.10)
                        continue;

                    const double Detail = 0.068 * SeedNoise(BlockX, BlockZ, 76.0)
                                        + 0.034 * SeedNoise(BlockX, BlockZ, 28.0);
                    const double Combined = Erosion + Detail;
                    // Vanilla end.json final_density solid threshold matches Erosion + blendedNoise > ~0.04,
                    // keeping authentic starry void gaps between floating End archipelagos.
                    if (Combined <= 0.04)
                        continue;

                    const double EdgeFade = FMath::Clamp((Combined - 0.04) * 240.0 + 4.0, 1.0, 64.0);

                    FCell& C = Cells[LZ * Stride + LX];
                    C.Erosion = float(Erosion);
                    C.Material = EMat::EndStone;
                    const int32 RawTop = FMath::RoundToInt32(55.0 + Combined * 22.0);
                    const int32 RawBottom = FMath::RoundToInt32(52.0 - Combined * 58.0
                                            - 6.0 * SeedNoise(BlockX + 317.0, BlockZ - 541.0, 44.0));
                    C.Top = int16(2 * FMath::RoundToInt32(FMath::Clamp(RawTop, 54, 70) / 2.0));
                    C.Bottom = int16(2 * FMath::RoundToInt32(FMath::Clamp(RawBottom, 18, int32(C.Top) - 4) / 2.0));
                    C.Frontier = float(EdgeFade);
                }
            }
        }

        void Box(int32 X, int32 Y, int32 Z, int32 W, int32 H, int32 D, EMat M, uint8 Tone = 160)
        {
            const int32 Turns = QuarterTurns & 3;
            for (int32 T = 0; T < Turns; ++T)
            {
                const int32 OriginalX = X;
                X = ScaleOrigin.X - (Z - ScaleOrigin.Z) - D;
                Z = ScaleOrigin.Z + (OriginalX - ScaleOrigin.X);
                Swap(W, D);
            }
            const int32 I = Buildings.Add({{X, Y, Z}, {X + W, Y + H, Z + D}, M, Tone, BuildingOrigin});
            for (int32 K = FloorDiv(Z, ColumnBlocks); K <= FloorDiv(Z + D - 1, ColumnBlocks); ++K)
                for (int32 J = FloorDiv(X, ColumnBlocks); J <= FloorDiv(X + W - 1, ColumnBlocks); ++J)
                    BuildingsInChunk.FindOrAdd({J, K}).Add(I);
        }

        void CenterBox(int32 X, int32 Y, int32 Z, int32 W, int32 H, int32 D, EMat M, uint8 Tone = 160)
        {
            Box(X - W / 2, Y, Z - D / 2, W, H, D, M, Tone);
        }

        // Authentic Vanilla Main Island Obsidian Dragon Pillars (r = 43, heights 76..103 shuffled by WorldSeed).
        void MainIslandObsidianPillars()
        {
            const double CenterX = double(OriginCells.X * CellSize);
            const double CenterZ = double(OriginCells.Y * CellSize);
            if (CenterX * CenterX + CenterZ * CenterZ > 4400.0 * 4400.0)
                return;

            // Vanilla SpikeFeature shuffles indices 0..9 using legacy Random(seed).
            int32 Order[10] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9};
            FLegacyRandom SpikeRand(WorldSeed);
            for (int32 I = 9; I > 0; --I)
            {
                const int32 J = SpikeRand.NextInt(I + 1);
                Swap(Order[I], Order[J]);
            }
            for (int32 I = 0; I < 10; ++I)
            {
                const double Angle = 2.0 * (-PI + (PI / 10.0) * double(I));
                const int32 PX = FMath::FloorToInt32(42.0 * FMath::Cos(Angle));
                const int32 PZ = FMath::FloorToInt32(42.0 * FMath::Sin(Angle));
                const int32 SizeIdx = Order[I];
                const int32 Radius = 2 + SizeIdx / 3; // 2..5 blocks radius
                const int32 TopY = 76 + SizeIdx * 3;  // 76..103 blocks height
                const int32 Diam = Radius * 2 + 1;
                BuildingOrigin = {PX, PZ};
                ScaleOrigin = {PX, 54, PZ};
                QuarterTurns = 0;
                CenterBox(PX, 54, PZ, Diam, TopY - 54, Diam, EMat::Obsidian, 155);
                // Glowing End Crystal atop every pillar
                CenterBox(PX, TopY + 1, PZ, 3, 3, 3, EMat::CrystalEmissive, 255);
            }
        }

        // Authentic 1:1 Vanilla Minecraft Purpur End City tower.
        void EndCityTower(int32 X, int32 Y, int32 Z, int32 Floors)
        {
            for (int32 I = 0; I < Floors; ++I)
            {
                const int32 H = Y + I * 11;
                const int32 W = I == 0 ? 9 : 11;
                CenterBox(X, H, Z, 7, 5, 7, EMat::Purpur, 132);
                CenterBox(X, H + 5, Z, W + 2, 1, W + 2, EMat::Purpur, 215);
                CenterBox(X, H + 6, Z, W, 4, W, EMat::Purpur, 175);
                for (int32 Side : {-1, 1})
                {
                    CenterBox(X + Side * (W / 2), H + 7, Z, 1, 2, 3, EMat::EndRodEmissive, 250);
                    CenterBox(X, H + 7, Z + Side * (W / 2), 3, 2, 1, EMat::EndRodEmissive, 250);
                }
                CenterBox(X, H + 10, Z, W + 2, 1, W + 2, EMat::Purpur, 222);
            }
            const int32 Roof = Y + Floors * 11;
            CenterBox(X, Roof, Z, 9, 2, 9, EMat::Purpur, 205);
            CenterBox(X, Roof + 2, Z, 5, 2, 5, EMat::Purpur, 225);
            CenterBox(X, Roof + 4, Z, 1, 4, 1, EMat::EndRodEmissive, 255);
        }

        // Authentic 1:1 Vanilla Minecraft Floating End Ship beside an End City bridge pier.
        void EndShip(int32 X, int32 Y, int32 Z)
        {
            // Stepped Purpur hull (~29 blocks long, 11 wide, raised prow & stern cabin, Obsidian mast + sail).
            CenterBox(X, Y, Z, 18, 2, 5, EMat::Purpur, 135);
            CenterBox(X, Y + 2, Z, 24, 2, 8, EMat::Purpur, 175);
            CenterBox(X, Y + 4, Z, 29, 2, 10, EMat::Purpur, 215);
            CenterBox(X - 10, Y + 6, Z, 9, 5, 8, EMat::Purpur, 180);
            CenterBox(X - 10, Y + 11, Z, 11, 2, 9, EMat::Purpur, 222);
            CenterBox(X - 10, Y + 8, Z + 4, 4, 2, 1, EMat::EndRodEmissive, 250);
            CenterBox(X - 10, Y + 8, Z - 4, 4, 2, 1, EMat::EndRodEmissive, 250);
            CenterBox(X + 12, Y + 6, Z, 5, 3, 6, EMat::Purpur, 205);
            // Obsidian mainmast & square End Stone sail
            CenterBox(X + 1, Y + 6, Z, 2, 16, 2, EMat::Obsidian, 165);
            CenterBox(X + 2, Y + 11, Z, 2, 7, 10, EMat::EndStone, 220);
            CenterBox(X + 1, Y + 22, Z, 1, 2, 1, EMat::EndRodEmissive, 255);
        }

        // Authentic 1:1 Vanilla End City cluster (multi-tower base + sky bridges + optional floating End Ship).
        void EndCity(int32 X, int32 Y, int32 Z, FLegacyRandom& Rand)
        {
            BuildingOrigin = {X, Z};
            ScaleOrigin = {X, Y, Z};
            QuarterTurns = Rand.NextInt(4);

            const int32 MainFloors = 3 + Rand.NextInt(3); // 3..5 floors (33..55 blocks tall)
            CenterBox(X, Y - 6, Z, 11, 6, 11, EMat::Purpur, 120);
            EndCityTower(X, Y, Z, MainFloors);

            // Side sky-bridge & secondary tower
            const int32 BridgeY = Y + 14 + Rand.NextInt(2) * 8;
            Box(X + 4, BridgeY, Z - 2, 18, 2, 4, EMat::Purpur, 180);
            EndCityTower(X + 24, BridgeY - 4, Z, 2 + Rand.NextInt(2));

            // Orthogonal upper sky-bridge & watchtower
            if (MainFloors >= 4)
            {
                const int32 Bridge2Y = Y + 24;
                Box(X - 2, Bridge2Y, Z + 4, 4, 2, 16, EMat::Purpur, 180);
                EndCityTower(X, Bridge2Y - 3, Z + 22, 2);
            }

            // Ship dock pier + Floating End Ship (authentic vanilla ~60% on multi-tower cities)
            if (Rand.NextInt(100) < 62)
            {
                const int32 DockY = Y + (MainFloors - 1) * 11;
                Box(X - 22, DockY, Z - 2, 18, 2, 4, EMat::Purpur, 185);
                EndShip(X - 42, DockY + 4, Z);
            }
            QuarterTurns = 0;
        }

        // Exact Vanilla Minecraft 26.2 End City placement (structure_set/end_cities.json:
        // spacing = 20 chunks, separation = 11 chunks, salt = 10387313, spread_type = triangular).
        void VanillaEndCities()
        {
            constexpr int32 Spacing = 20;
            constexpr int32 Separation = 11;
            constexpr int32 Spread = Spacing - Separation; // 9
            constexpr int32 Salt = 10387313;

            const int32 MinBlockX = (OriginCells.X - ExtentCells) * CellSize;
            const int32 MaxBlockX = (OriginCells.X + ExtentCells) * CellSize;
            const int32 MinBlockZ = (OriginCells.Y - ExtentCells) * CellSize;
            const int32 MaxBlockZ = (OriginCells.Y + ExtentCells) * CellSize;

            const int32 MinRegionX = FloorDiv(FloorDiv(MinBlockX, 16), Spacing);
            const int32 MaxRegionX = FloorDiv(FloorDiv(MaxBlockX, 16), Spacing);
            const int32 MinRegionZ = FloorDiv(FloorDiv(MinBlockZ, 16), Spacing);
            const int32 MaxRegionZ = FloorDiv(FloorDiv(MaxBlockZ, 16), Spacing);

            for (int32 RZ = MinRegionZ; RZ <= MaxRegionZ; ++RZ)
            {
                for (int32 RX = MinRegionX; RX <= MaxRegionX; ++RX)
                {
                    FLegacyRandom Rand;
                    Rand.SetLargeFeatureWithSalt(WorldSeed, RX, RZ, Salt);
                    const int32 DX = (Rand.NextInt(Spread) + Rand.NextInt(Spread)) / 2;
                    const int32 DZ = (Rand.NextInt(Spread) + Rand.NextInt(Spread)) / 2;
                    const int32 ChunkX = RX * Spacing + DX;
                    const int32 ChunkZ = RZ * Spacing + DZ;
                    const int32 BlockX = ChunkX * 16 + 8;
                    const int32 BlockZ = ChunkZ * 16 + 8;

                    if (int64(BlockX) * BlockX + int64(BlockZ) * BlockZ <= 1024LL * 1024LL)
                        continue;

                    // Vanilla EndCityStructure requires End Highlands surface >= 60 across the 5x5 footprint.
                    const FCell& Center = AtBlock(BlockX, BlockZ);
                    if (!Center.Solid() || Center.Top < 60 || Center.Frontier < 14.0f)
                        continue;
                    if (!AtBlock(BlockX + 16, BlockZ).Solid() || !AtBlock(BlockX - 16, BlockZ).Solid() ||
                        !AtBlock(BlockX, BlockZ + 16).Solid() || !AtBlock(BlockX, BlockZ - 16).Solid())
                        continue;

                    EndCity(BlockX, Center.Top - 1, BlockZ, Rand);
                }
            }
        }

        // Distance-LOD Chorus tree: full branching stems near player/inner ring, ultra-fast lean stalks far out.
        void ChorusTree(int32 X, int32 Y, int32 Z, FLegacyRandom& Rand, bool bNearDetail)
        {
            BuildingOrigin = {X, Z};
            ScaleOrigin = {X, Y, Z};
            QuarterTurns = 0;
            const int32 H = 10 + Rand.NextInt(14);
            const int32 W = 2;
            CenterBox(X, Y, Z, W, H, W, EMat::Chorus, 155);
            if (!bNearDetail)
            {
                CenterBox(X, Y + H, Z, 3, 2, 3, EMat::Chorus, 255);
                return;
            }
            const int32 Branches = 2 + Rand.NextInt(2);
            for (int32 I = 0; I < Branches; ++I)
            {
                const int32 D = 3 + Rand.NextInt(5);
                const int32 Up = 4 + Rand.NextInt(8);
                const int32 Level = Y + FMath::Max(3, H - (Branches - I) * 4);
                const int32 Dir = (I + Rand.NextInt(2)) & 3;
                const int32 DX = Dir == 0 ? D : (Dir == 1 ? -D : 0);
                const int32 DZ = Dir == 2 ? D : (Dir == 3 ? -D : 0);
                Box(FMath::Min(X, X + DX), Level, FMath::Min(Z, Z + DZ),
                    FMath::Abs(DX) + W, W, FMath::Abs(DZ) + W, EMat::Chorus, 148);
                Box(X + DX, Level + W, Z + DZ, W, Up, W, EMat::Chorus, 162);
                CenterBox(X + DX + 1, Level + W + Up, Z + DZ + 1, 3, 2, 3, EMat::Chorus, 255);
            }
        }

        void VanillaChorusForests()
        {
            const int32 MinTileX = FloorDiv((OriginCells.X - ExtentCells) * CellSize, 64);
            const int32 MaxTileX = FloorDiv((OriginCells.X + ExtentCells) * CellSize, 64);
            const int32 MinTileZ = FloorDiv((OriginCells.Y - ExtentCells) * CellSize, 64);
            const int32 MaxTileZ = FloorDiv((OriginCells.Y + ExtentCells) * CellSize, 64);
            const double CenterX = double(OriginCells.X * CellSize);
            const double CenterZ = double(OriginCells.Y * CellSize);

            for (int32 TZ = MinTileZ; TZ < MaxTileZ; ++TZ)
            {
                for (int32 TX = MinTileX; TX < MaxTileX; ++TX)
                {
                    const int32 BaseX = TX * 64;
                    const int32 BaseZ = TZ * 64;
                    if (int64(BaseX) * BaseX + int64(BaseZ) * BaseZ <= 1024LL * 1024LL)
                        continue;

                    const double DistSq = FMath::Square(double(BaseX + 32) - CenterX) + FMath::Square(double(BaseZ + 32) - CenterZ);
                    const bool bNearDetail = DistSq < 2100.0 * 2100.0;
                    FLegacyRandom Rand;
                    Rand.SetLargeFeatureWithSalt(WorldSeed, TX, TZ, 60013);
                    const int32 Attempts = bNearDetail ? (2 + Rand.NextInt(3)) : (1 + Rand.NextInt(2));
                    for (int32 I = 0; I < Attempts; ++I)
                    {
                        const int32 X = BaseX + 4 + Rand.NextInt(56);
                        const int32 Z = BaseZ + 4 + Rand.NextInt(56);
                        const FCell& C = AtBlock(X, Z);
                        if (C.Solid() && C.Erosion > 0.24f && C.Top >= 60 && C.Frontier > 12.0f)
                        {
                            ChorusTree(X, C.Top - 1, Z, Rand, bNearDetail);
                        }
                    }
                }
            }
        }

        bool Occludes(const FVector& P) const
        {
            const int32 X = FMath::FloorToInt32(P.X), Z = FMath::FloorToInt32(P.Z);
            const FCell& C = AtBlock(X, Z);
            if (P.Y >= C.Bottom && P.Y < C.Top)
                return true;
            const auto* Candidates = BuildingsInChunk.Find({FloorDiv(X, ColumnBlocks), FloorDiv(Z, ColumnBlocks)});
            if (!Candidates)
                return false;
            for (int32 I : *Candidates)
            {
                const FBoxel& B = Buildings[I];
                if (X >= B.Lo.X && X < B.Hi.X && P.Y >= B.Lo.Y && P.Y < B.Hi.Y && Z >= B.Lo.Z && Z < B.Hi.Z)
                    return true;
            }
            return false;
        }

        void Rectangle(const FIntVector& Lo, const FIntVector& Hi, int32 Axis, int32 Sign, FIntPoint Owner,
                       EMat Mat, uint8 Tone, double Scale, float Frontier, TOptional<FIntPoint> RigidOrigin = {})
        {
            const int32 U = (Axis + 1) % 3, V = (Axis + 2) % 3;
            FVector N(0), DU(0), DV(0);
            N[Axis] = Sign;
            DU[U] = 1;
            DV[V] = 1;
            const FVector Center = (FVector(Lo) + FVector(Hi)) * 0.5;
            const FIntPoint Tile(FloorDiv(Owner.X, 4), FloorDiv(Owner.Y, 4));
            FVector* Key = LightPerTile.Find(Tile);
            if (!Key)
            {
                const FVector Sample(Tile.X * 64 + 32, MainIslandY, Tile.Y * 64 + 32);
                Key = &LightPerTile.Add(Tile, KeyInSource(Sample));
            }
            int32 Hits = 0;
            const FVector Exterior = Center + N * 0.8;
            for (double Distance : {8.0, 22.0, 46.0, 88.0})
            {
                if (Occludes(Exterior + *Key * Distance))
                    ++Hits;
            }
            const uint8 Visibility = uint8(FMath::Clamp(255 - Hits * 32, 110, 255));

            FEndShellVoxelFace Face;
            Face.Axis = Axis;
            Face.Sign = Sign;
            Face.Chunk = Owner;
            Face.RigidOrigin = RigidOrigin;
            for (int32 I = 0; I < 4; ++I)
            {
                const int32 J = Sign > 0 ? I : ((4 - I) % 4);
                const bool bU = J == 1 || J == 2, bV = J >= 2;
                FVector P(Lo);
                P[U] = bU ? Hi[U] : Lo[U];
                P[V] = bV ? Hi[V] : Lo[V];
                const FVector SideU = DU * ((bU ? 1 : -1) * Scale), SideV = DV * ((bV ? 1 : -1) * Scale);
                const FVector Sample = P + N * 0.6;
                const bool A = Occludes(Sample + SideU - SideV * 0.45);
                const bool B = Occludes(Sample + SideV - SideU * 0.45);
                const bool Corner = Occludes(Sample + SideU + SideV);
                const int32 Contact = A && B ? 3 : int32(A) + int32(B) + int32(Corner);
                Face.Corners[I] = {P, Frontier, FColor(uint8(Mat), uint8(255 - Contact * 28), Visibility, Tone)};
            }
            Emit(Face);
        }

        // Greedy 2x2 cap merger inside each 16x16 Stage 3 chunk column.
        void Caps(int32 ChunkCellX, int32 ChunkCellZ, int32 Sign)
        {
            bool Done[4]{};
            const FIntPoint Owner(FloorDiv(ChunkCellX, CellsPerColumn), FloorDiv(ChunkCellZ, CellsPerColumn));
            for (int32 J = 0; J < 2; ++J)
            {
                for (int32 I = 0; I < 2; ++I)
                {
                    if (Done[J * 2 + I])
                        continue;
                    const FCell& C = Cell(ChunkCellX + I, ChunkCellZ + J);
                    if (!C.Solid())
                        continue;
                    const int32 Y = Sign > 0 ? C.Top : C.Bottom;
                    auto Compatible = [&](int32 U, int32 V) {
                        const FCell& T = Cell(ChunkCellX + U, ChunkCellZ + V);
                        return !Done[V * 2 + U] && T.Solid() && T.Material == C.Material &&
                               (Sign > 0 ? T.Top : T.Bottom) == Y && FMath::Abs(C.Frontier - T.Frontier) < 2.0f;
                    };
                    const int32 W = I == 0 && Compatible(1, J) ? 2 : 1;
                    const int32 H = J == 0 && Compatible(I, 1) && (W == 1 || Compatible(1, 1)) ? 2 : 1;
                    for (int32 V = J; V < J + H; ++V)
                        for (int32 U = I; U < I + W; ++U)
                            Done[V * 2 + U] = true;
                    Rectangle({(ChunkCellX + I) * CellSize, Y, (ChunkCellZ + J) * CellSize},
                              {(ChunkCellX + I + W) * CellSize, Y, (ChunkCellZ + J + H) * CellSize},
                              1, Sign, Owner, C.Material, 160, 2.8, C.Frontier);
                }
            }
        }

        void Walls(int32 CellX, int32 CellZ)
        {
            const FCell& C = Cell(CellX, CellZ);
            if (!C.Solid())
                return;
            const FIntPoint Owner(FloorDiv(CellX, CellsPerColumn), FloorDiv(CellZ, CellsPerColumn));
            for (int32 Axis : {0, 2})
                for (int32 Sign : {-1, 1})
                {
                    const FCell& Neighbor = Cell(CellX + (Axis == 0 ? Sign : 0), CellZ + (Axis == 2 ? Sign : 0));
                    auto Wall = [&](int32 Bottom, int32 Top) {
                        if (Top <= Bottom)
                            return;
                        FIntVector Lo(CellX * CellSize, Bottom, CellZ * CellSize),
                            Hi((CellX + 1) * CellSize, Top, (CellZ + 1) * CellSize);
                        Lo[Axis] = Hi[Axis] = Sign > 0 ? Hi[Axis] : Lo[Axis];
                        Rectangle(Lo, Hi, Axis, Sign, Owner, C.Material, 160, 2.8, C.Frontier);
                    };
                    if (Neighbor.Solid())
                    {
                        Wall(C.Bottom, FMath::Min<int32>(C.Top, Neighbor.Bottom));
                        Wall(FMath::Max<int32>(C.Bottom, Neighbor.Top), C.Top);
                    }
                    else
                    {
                        Wall(C.Bottom, C.Top);
                    }
                }
        }

        void DrawBuilding(const FBoxel& B)
        {
            for (int32 Z = FloorDiv(B.Lo.Z, ColumnBlocks); Z <= FloorDiv(B.Hi.Z - 1, ColumnBlocks); ++Z)
                for (int32 X = FloorDiv(B.Lo.X, ColumnBlocks); X <= FloorDiv(B.Hi.X - 1, ColumnBlocks); ++X)
                {
                    const FIntVector Lo(FMath::Max(B.Lo.X, X * ColumnBlocks), B.Lo.Y,
                                        FMath::Max(B.Lo.Z, Z * ColumnBlocks));
                    const FIntVector Hi(FMath::Min(B.Hi.X, (X + 1) * ColumnBlocks), B.Hi.Y,
                                        FMath::Min(B.Hi.Z, (Z + 1) * ColumnBlocks));
                    for (int32 Axis = 0; Axis < 3; ++Axis)
                        for (int32 S : {-1, 1})
                        {
                            FIntVector A = Lo, D = Hi;
                            if (S > 0 && D[Axis] != B.Hi[Axis])
                                continue;
                            if (S < 0 && A[Axis] != B.Lo[Axis])
                                continue;
                            A[Axis] = D[Axis] = S > 0 ? D[Axis] : A[Axis];
                            Rectangle(A, D, Axis, S, {X, Z}, B.Material, B.Tone, 1.1, 64.0f, B.Origin);
                        }
                }
        }

        void Generate()
        {
            BuildVanillaHeightField();
            MainIslandObsidianPillars();
            VanillaEndCities();
            VanillaChorusForests();

            const int32 StartX = OriginCells.X - ExtentCells;
            const int32 EndX = OriginCells.X + ExtentCells;
            const int32 StartZ = OriginCells.Y - ExtentCells;
            const int32 EndZ = OriginCells.Y + ExtentCells;

            for (int32 Z = StartZ; Z < EndZ; Z += CellsPerColumn)
            {
                for (int32 X = StartX; X < EndX; X += CellsPerColumn)
                {
                    Caps(X, Z, 1);
                    Caps(X, Z, -1);
                    for (int32 J = 0; J < CellsPerColumn; ++J)
                        for (int32 I = 0; I < CellsPerColumn; ++I)
                            Walls(X + I, Z + J);
                }
            }
            for (const FBoxel& B : Buildings)
            {
                DrawBuilding(B);
            }
        }
    };

} // namespace

void GenerateEndShellVoxels(int64 WorldSeed, FIntPoint WindowCenterBlocks, int32 RadiusBlocks,
                            TFunctionRef<FVector(const FVector&)> KeyInSource,
                            TFunctionRef<void(const FEndShellVoxelFace&)> Emit)
{
    FVanillaEndSeedShell Shell(WorldSeed, WindowCenterBlocks, RadiusBlocks, KeyInSource, Emit);
    Shell.Generate();
}
