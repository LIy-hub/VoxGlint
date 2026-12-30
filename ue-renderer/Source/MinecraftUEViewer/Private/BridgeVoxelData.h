#pragma once

#include "CoreMinimal.h"

namespace BridgeVoxel
{
    constexpr uint32 Magic = 0x56584731; // VXG1
    constexpr int32 Cells = 4096;
    constexpr int32 ShapeWords = 2048;
    constexpr int32 PageWords = Cells + ShapeWords;
    constexpr int32 MaxBytes = 8 + 6 * Cells + 4 * ShapeWords;
    constexpr int32 Edge = 8;
    constexpr int32 Height = 6;
    constexpr int32 PageCount = Edge * Edge * Height;
    constexpr uint32 Shape = 0x80000000;
    constexpr uint32 Occupied = 0x40000000;
    constexpr uint32 ShapeOffset = ShapeWords - 1u;
    constexpr uint32 ShapeLightShift = 11u;
    constexpr uint32 ShapeLight = 1u << (ShapeLightShift + 8u);
    static_assert(ShapeWords == (1 << ShapeLightShift));

    // Worker-side, before the mesh lease can be committed. No unchecked GPU offsets.
    bool Validate(TConstArrayView<uint8> Bytes);
    void Expand(TConstArrayView<uint8> ValidatedBytes, TArray<uint32>& Out);

    struct FPage
    {
        uint32 BasePlusOne = 0;
        uint32 Changed = 0;
    };
    static_assert(sizeof(FPage) == 8);

    struct FWindowUpdate
    {
        FIntVector Origin = FIntVector::ZeroValue;
        TArray<FPage> Pages;
        TMap<int32, TArray<uint32>> Uploads;
        int32 Resident = 0;
    };

    class FWindow
    {
    public:
        bool Contains(const FIntVector& Section) const { return Sections.Contains(Section); }
        int32 Num() const { return Sections.Num(); }
        // Lit partial shapes carry valid lighting, but do not prove a clear column.
        TOptional<uint8> SampleLight(const FVector& Eye, bool bIncludeShapes = true) const;
        // Minecraft coordinates. Right and Up span the view at unit forward distance.
        bool SeesDaylight(const FVector& Eye, const FVector& Forward, const FVector& Right, const FVector& Up) const;
        void Commit(const FIntVector& Section, TArray<uint8>&& Volume);
        void Remove(const FIntVector& Section);
        void Invalidate();
        void Reset();
        // Returns false on a stationary frame with no changed sections.
        bool Prepare(const FVector& Eye, uint32 Frame, FWindowUpdate& Update);

    private:
        struct FSection
        {
            TArray<uint8> Volume;
            uint64 Revision = 0;
        };
        struct FSlot
        {
            uint64 Revision = 0;
            uint32 Changed = 0;
            FIntVector Section = FIntVector::ZeroValue; // meaningful when Revision != 0
        };

        TMap<FIntVector, FSection> Sections;
        FSlot Slots[PageCount]{};
        FIntVector MinSection = FIntVector::ZeroValue;
        uint64 Serial = 0;
        bool bDirty = false;
        bool bValid = false;
    };
}
