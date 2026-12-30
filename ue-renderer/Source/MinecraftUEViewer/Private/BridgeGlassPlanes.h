#pragma once

#include "CoreMinimal.h"

namespace McGlassPlanes
{
    // UE axes in blocks, relative to the same integer anchor as the sun proxies.
    struct FBoxTint
    {
        FVector3f Min, Max, Tint;
    };

    struct FLight
    {
        FVector3f Pos;
        float Radius;
    };

    // One planar colour mask per light. Rebuild the spatial index on glass edits
    // only. Moving the light changes the choice of plane, not its geometry.
    class FWindows
    {
        static constexpr int32 Tile = 16;
        static constexpr int32 Pitch = 66;
        static constexpr int32 Grid = 32;
        struct FCell
        {
            FIntPoint UV;
            FVector4f ColorRect;
        };
        struct FPatch
        {
            int32 Axis;
            float Depth;
            FVector2f Min, Max;
            float Area = 0.f;
            TArray<FCell, TInlineAllocator<2>> Cells;

            FPatch(int32 Normal, float Z, FVector2f Corner)
                : Axis(Normal), Depth(Z), Min(Corner), Max(Corner) {}
        };
        using FBucket = TArray<FPatch>;
        TMap<FIntVector, FBucket> Buckets;

        static FIntVector BucketAt(FVector3f P)
        {
            return FIntVector(FMath::FloorToInt(P.X / Tile), FMath::FloorToInt(P.Y / Tile), FMath::FloorToInt(P.Z / Tile));
        }

        // Four inward margins in 1/64 block units fit exactly in a float's
        // mantissa. 0 means no glass, 1 a full cell. Never expand over a slit.
        static int32 EncodeRect(FVector2f Lo, FVector2f Hi)
        {
            const int32 X0 = FMath::CeilToInt(Lo.X * 64.f), X1 = FMath::FloorToInt(Hi.X * 64.f);
            const int32 Y0 = FMath::CeilToInt(Lo.Y * 64.f), Y1 = FMath::FloorToInt(Hi.Y * 64.f);
            if (X1 <= X0 || Y1 <= Y0) return 0;
            return 1 + X0 + (Y0 << 6) + ((64 - X1) << 12) + ((64 - Y1) << 18);
        }

        static float Score(const FPatch& Patch, const FLight& Light, float ReachSquared)
        {
            const int32 A = Patch.Axis;
            const float D = FMath::Abs(Patch.Depth - Light.Pos[A]);
            if (D < 0.001f || D * D >= ReachSquared) return 0.f;
            const float U = Light.Pos[(A + 1) % 3], V = Light.Pos[(A + 2) % 3];
            const float DistanceSq = D * D + FMath::Square(U - FMath::Clamp(U, Patch.Min.X, Patch.Max.X))
                + FMath::Square(V - FMath::Clamp(V, Patch.Min.Y, Patch.Max.Y));
            if (DistanceSq >= ReachSquared) return 0.f;
            // Prefer large, face-on windows over the edge of a nearby row of cubes.
            return (ReachSquared - DistanceSq) * D * FMath::InvSqrt(DistanceSq) *
                Patch.Area / (DistanceSq + Patch.Area);
        }

        bool PackOne(const FLight& Light, FVector4f* Rows) const
        {
            const float Reach = FMath::Min(Light.Radius, float(Tile));
            if (Reach <= 0.f || Light.Pos.ContainsNaN()) return false;
            const FIntVector Center = BucketAt(Light.Pos);
            const FPatch* Best = nullptr;
            float BestScore = 0.f;
            const FBucket* Nearby[27];
            int32 Count = 0;
            for (int32 Z = -1; Z <= 1; ++Z)
            for (int32 Y = -1; Y <= 1; ++Y)
            for (int32 X = -1; X <= 1; ++X)
            {
                const FBucket* Bin = Buckets.Find(Center + FIntVector(X,Y,Z));
                if (!Bin) continue;
                Nearby[Count++] = Bin;
                for (const FPatch& Patch : *Bin)
                {
                    const float Value = Score(Patch, Light, Reach * Reach);
                    if (Value > BestScore)
                    {
                        Best = &Patch;
                        BestScore = Value;
                    }
                }
            }
            if (!Best) return false;
            const int32 A = Best->Axis;
            const FIntPoint Origin(FMath::RoundToInt(Light.Pos[(A+1)%3]) - Grid/2,
                FMath::RoundToInt(Light.Pos[(A+2)%3]) - Grid/2);
            bool bWritten = false;
            // Include neighbouring tiles at the same depth. Section seams do
            // not split a window, and empty texels stay transparent.
            for (int32 I = 0; I < Count; ++I)
            for (const FPatch& Patch : *Nearby[I])
            {
                if (Patch.Axis != A || Patch.Depth != Best->Depth) continue;
                for (const FCell& Cell : Patch.Cells)
                {
                    const FIntPoint UV = Cell.UV - Origin;
                    if (uint32(UV.X) >= Grid || uint32(UV.Y) >= Grid) continue;
                    const int32 Index = UV.Y * Grid + UV.X;
                    FVector4f& Pixel = Rows[Pitch * (1 + Index / 64) + Index % 64];
                    // A single texel can't represent two disjoint fragments.
                    // Keep one rather than bridge the gap between them.
                    if (Pixel.W == 0.f || Cell.ColorRect.W == 1.f) Pixel = Cell.ColorRect;
                    bWritten = true;
                }
            }
            if (bWritten)
            {
                Rows[0] = FVector4f(Light.Pos, float(A));
                Rows[1] = FVector4f(float(Origin.X), float(Origin.Y), Best->Depth, 0.f);
            }
            return bWritten;
        }

    public:
        void Build(TConstArrayView<FBoxTint> Boxes)
        {
            Buckets.Reset();
            // Bound pathological mod shapes in addition to the caller's proxy
            // limit. The normal case takes three cells per cube, one per pane.
            int32 Remaining = 65536;
            for (const FBoxTint& Box : Boxes)
            {
                const FVector3f Size = Box.Max - Box.Min;
                if (Size.ContainsNaN() || Size.GetMin() <= 0.f) continue;
                for (int32 A = 0; A < 3; ++A)
                {
                    // Cubes admit all axes, thin panes only their broad faces.
                    if (Size[A] > Size.GetMin() + 1.e-5f) continue;
                    const int32 U = (A + 1) % 3, V = (A + 2) % 3;
                    const float Depth = (Box.Min[A] + Box.Max[A]) * .5f;
                    if (FMath::Abs(Depth) > 96.f) continue;
                    const FVector2f Lo(FMath::Max(-96.f, Box.Min[U]), FMath::Max(-96.f, Box.Min[V]));
                    const FVector2f Hi(FMath::Min(96.f, Box.Max[U]), FMath::Min(96.f, Box.Max[V]));
                    if (Lo.X >= Hi.X || Lo.Y >= Hi.Y) continue;
                    for (int32 Y = FMath::FloorToInt(Lo.Y); Y < Hi.Y; ++Y)
                    for (int32 X = FMath::FloorToInt(Lo.X); X < Hi.X; ++X)
                    {
                        if (--Remaining < 0) return;
                        const FVector2f Start(FMath::Max(float(X), Lo.X), FMath::Max(float(Y), Lo.Y));
                        const FVector2f End(FMath::Min(float(X+1), Hi.X), FMath::Min(float(Y+1), Hi.Y));
                        const FVector2f Corner{float(X), float(Y)};
                        const int32 Rect = EncodeRect(Start - Corner, End - Corner);
                        if (!Rect) continue;
                        FVector3f Pos;
                        Pos[A] = Depth;
                        Pos[U] = float(X);
                        Pos[V] = float(Y);
                        FBucket& Bin = Buckets.FindOrAdd(BucketAt(Pos));
                        FPatch* Patch = Bin.FindByPredicate([A,Depth](const FPatch& P)
                        {
                            return P.Axis == A && P.Depth == Depth;
                        });
                        if (!Patch)
                        {
                            if (Bin.Num() >= 64) continue;
                            Patch = &Bin.Emplace_GetRef(A, Depth, Start);
                        }
                        Patch->Min.X = FMath::Min(Patch->Min.X, Start.X);
                        Patch->Min.Y = FMath::Min(Patch->Min.Y, Start.Y);
                        Patch->Max.X = FMath::Max(Patch->Max.X, End.X);
                        Patch->Max.Y = FMath::Max(Patch->Max.Y, End.Y);
                        Patch->Area += (End.X - Start.X) * (End.Y - Start.Y);
                        Patch->Cells.Add(FCell{FIntPoint(X,Y), FVector4f(Box.Tint, float(Rect))});
                    }
                }
            }
        }

        // Caller owns and clears all rows. Row 0 holds the sun header and
        // row 35 the independent motion marker. Two 17-row windows fit between.
        int32 Pack(TConstArrayView<FLight> Lights, TArray<FVector4f>& Meta) const
        {
            if (Buckets.IsEmpty() || Meta.Num() < Pitch * 36) return 0;
            int32 Slots = 0;
            for (int32 I = 0; I < FMath::Min(Lights.Num(), 32) && Slots < 2; ++I)
            {
                if (Slots && Lights[I].Pos.Equals(FVector3f(Meta[Pitch]), .0001f)) continue;
                if (PackOne(Lights[I], Meta.GetData() + Pitch * (1 + 17 * Slots))) ++Slots;
            }
            return Slots;
        }
    };
}
