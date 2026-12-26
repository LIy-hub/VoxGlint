#include "BridgeClipmapTextures.h"

#include "Engine/Texture2D.h"
#include "RHIGlobals.h"
#include "RHICommandList.h"
#include "Containers/ResourceArray.h"
#include "RenderingThread.h"
#include "TextureResource.h"
#include "UObject/Package.h"

namespace
{
    constexpr int32 PacketHeaderBytes = 4 + 4 + 2; // AtlasWidth, AtlasHeight, EntryCount
    constexpr int32 EntryFixedTailBytes = 4 * 8 + 2; // 4 * (x,y,w,h) + TintFaceMask + Flags
    constexpr int32 MaxKeyBytes = 256;
    constexpr int64 MaxArrayVramBytes = 4ll * 1024ll * 1024ll;
    constexpr int32 FullMipTexels32 = 32 * 32 + 16 * 16 + 8 * 8 + 4 * 4 + 2 * 2 + 1 * 1; // 1365
    constexpr uint16 InvalidSlice = 0xFFFFu;

    struct FLinearTexel
    {
        float R = 0.0f;
        float G = 0.0f;
        float B = 0.0f;
        float A = 0.0f;
    };

    struct FSliceKey
    {
        uint16 X = 0;
        uint16 Y = 0;
        uint16 W = 0;
        uint16 H = 0;
        uint8 bIsLeaves = 0;

        bool operator==(const FSliceKey& Other) const
        {
            return X == Other.X && Y == Other.Y && W == Other.W && H == Other.H && bIsLeaves == Other.bIsLeaves;
        }

        friend uint32 GetTypeHash(const FSliceKey& Key)
        {
            const uint32 A = (uint32(Key.X) << 16) | Key.Y;
            const uint32 B = (uint32(Key.W) << 16) | Key.H;
            return HashCombineFast(HashCombineFast(A, B), Key.bIsLeaves);
        }
    };

    const float* GetSrgbToLinearTable()
    {
        static const struct FSrgbTable
        {
            float Values[256];
            FSrgbTable()
            {
                for (int32 I = 0; I < 256; ++I)
                {
                    const float S = float(I) / 255.0f;
                    Values[I] = S <= 0.04045f ? (S / 12.92f) : FMath::Pow((S + 0.055f) / 1.055f, 2.4f);
                }
            }
        } Table;
        return Table.Values;
    }

    uint8 LinearToSrgbByte(float Linear)
    {
        const float Clamped = FMath::Clamp(Linear, 0.0f, 1.0f);
        const float S = Clamped <= 0.0031308f
            ? (12.92f * Clamped)
            : (1.055f * FMath::Pow(Clamped, 1.0f / 2.4f) - 0.055f);
        return uint8(FMath::Clamp(FMath::RoundToInt(S * 255.0f), 0, 255));
    }

    bool ReadAndValidateRect(BridgeWire::FReader& Reader, uint32 AtlasW, uint32 AtlasH,
        FBridgeClipmapTextureRegistry::FSpriteRect& OutRect)
    {
        OutRect.X = Reader.U16();
        OutRect.Y = Reader.U16();
        OutRect.W = Reader.U16();
        OutRect.H = Reader.U16();
        if (OutRect.W == 0 && OutRect.H == 0)
        {
            return OutRect.X == 0 && OutRect.Y == 0;
        }
        if (OutRect.W == 0 || OutRect.H == 0)
        {
            return false;
        }
        return uint32(OutRect.X) + uint32(OutRect.W) <= AtlasW
            && uint32(OutRect.Y) + uint32(OutRect.H) <= AtlasH;
    }
}

void FBridgeClipmapTextureRegistry::Reset()
{
    KeyStorage.Reset();
    Entries.Reset();
    ExpectedAtlasWidth = 0;
    ExpectedAtlasHeight = 0;
    ++Revision;
}

FAnsiStringView FBridgeClipmapTextureRegistry::GetEntryKey(const FEntry& Entry) const
{
    if (Entry.KeyOffset < 0 || Entry.KeyLen <= 0 || Entry.KeyOffset + Entry.KeyLen > KeyStorage.Num())
    {
        return FAnsiStringView();
    }
    return FAnsiStringView(KeyStorage.GetData() + Entry.KeyOffset, Entry.KeyLen);
}

bool FBridgeClipmapTextureRegistry::ParsePacket(BridgeWire::FReader Reader, int32 Size)
{
    if (Size < PacketHeaderBytes || !Reader.Data)
    {
        return false;
    }

    const uint8* End = Reader.Data + Size;
    const uint32 AtlasW = Reader.U32();
    const uint32 AtlasH = Reader.U32();
    const uint16 EntryCount = Reader.U16();
    if (AtlasW == 0 || AtlasH == 0
        || AtlasW > uint32(BridgeWire::MaxAtlasEdge) || AtlasH > uint32(BridgeWire::MaxAtlasEdge))
    {
        return false;
    }

    TArray<ANSICHAR> ParsedKeys;
    TArray<FEntry> ParsedEntries;
    ParsedKeys.Reserve(int32(EntryCount) * 28);
    ParsedEntries.Reserve(EntryCount);

    for (int32 Index = 0; Index < int32(EntryCount); ++Index)
    {
        if (End - Reader.Data < 2)
        {
            return false;
        }
        const uint16 KeyLen = Reader.U16();
        if (KeyLen == 0 || KeyLen > MaxKeyBytes || End - Reader.Data < int32(KeyLen) + EntryFixedTailBytes)
        {
            return false;
        }

        const int32 KeyOffset = ParsedKeys.Num();
        for (int32 CharIdx = 0; CharIdx < int32(KeyLen); ++CharIdx)
        {
            const uint8 C = Reader.Data[CharIdx];
            if (C < 33 || C > 126)
            {
                return false;
            }
            ParsedKeys.Add(static_cast<ANSICHAR>(C));
        }
        Reader.Data += KeyLen;

        FEntry Entry;
        Entry.KeyOffset = KeyOffset;
        Entry.KeyLen = int32(KeyLen);
        if (!ReadAndValidateRect(Reader, AtlasW, AtlasH, Entry.Top)
            || !ReadAndValidateRect(Reader, AtlasW, AtlasH, Entry.Side)
            || !ReadAndValidateRect(Reader, AtlasW, AtlasH, Entry.Bottom)
            || !ReadAndValidateRect(Reader, AtlasW, AtlasH, Entry.Overlay))
        {
            return false;
        }

        const uint8 TintFaceMask = Reader.Byte();
        const uint8 Flags = Reader.Byte();
        if (TintFaceMask > 0x0Fu)
        {
            return false;
        }
        Entry.TintFaceMask = TintFaceMask;
        Entry.Flags = Flags;
        ParsedEntries.Add(Entry);
    }

    if (Reader.Data != End)
    {
        return false;
    }

    KeyStorage = MoveTemp(ParsedKeys);
    Entries = MoveTemp(ParsedEntries);
    ExpectedAtlasWidth = int32(AtlasW);
    ExpectedAtlasHeight = int32(AtlasH);
    ++Revision;

    UE_LOG(LogTemp, Display, TEXT("Parsed ClipmapBlockTextures packet: %d entries (atlas %dx%d, rev=%u)."),
        Entries.Num(), ExpectedAtlasWidth, ExpectedAtlasHeight, Revision);
    return true;
}

namespace
{
    int32 Ring0LayerLimit()
    {
        const uint32 MaxLayers = GetMaxTextureArrayLayers();
        return FMath::Clamp(MaxLayers ? int32(MaxLayers) : 2048, 1, 2048);
    }

    // Called once, before the connection is opened. No resource replacement during streaming.
    UTexture2DArray* AllocateRing0Array(int32 Edge, int32 Layers)
    {
        auto* Texture = NewObject<UTexture2DArray>(GetTransientPackage(), NAME_None, RF_Transient);
        auto* Data = new FTexturePlatformData();
        Data->SizeX = Edge;
        Data->SizeY = Edge;
        Data->SetNumSlices(Layers);
        Data->PixelFormat = PF_B8G8R8A8;
        for (int32 Size = Edge; Size > 0; Size >>= 1)
        {
            const int64 Bytes = int64(Size) * Size * Layers * sizeof(FColor);
            auto* Mip = new FTexture2DMipMap(Size, Size, Layers);
            Mip->BulkData.Lock(LOCK_READ_WRITE);
            FMemory::Memzero(Mip->BulkData.Realloc(Bytes), Bytes);
            Mip->BulkData.Unlock();
            Data->Mips.Add(Mip);
        }
        Texture->SetPlatformData(Data);
        Texture->bNotOfflineProcessed = true;
        Texture->NeverStream = true;
        Texture->SRGB = true;
        Texture->AddressX = TA_Wrap;
        Texture->AddressY = TA_Wrap;
        Texture->AddressZ = TA_Clamp;
        Texture->Filter = TF_Trilinear;
        Texture->LODBias = 0;
        Texture->UpdateResource();
        return Texture;
    }
}

void FBridgeRing0TexturePool::Initialize()
{
    check(IsInGameThread());
    check(!Standard && !HighResolution && !SourceRects);
    const int32 Layers = Ring0LayerLimit();
    Standard.Reset(AllocateRing0Array(16, Layers));
    HighResolution.Reset(AllocateRing0Array(32, FMath::Min(Layers, int32(MaxArrayVramBytes / (FullMipTexels32 * 4)))));
    TArray<FLinearColor> Zero;
    Zero.SetNumZeroed(Layers);
    SourceRects.Reset(UTexture2D::CreateTransient(Layers, 1, PF_A32B32G32R32F, NAME_None,
        TConstArrayView64<uint8>(reinterpret_cast<const uint8*>(Zero.GetData()), Layers * sizeof(FLinearColor))));
    check(SourceRects);
    SourceRects->SRGB = false;
    SourceRects->NeverStream = true;
    SourceRects->Filter = TF_Nearest;
    SourceRects->UpdateResource();
}

UTexture2DArray* FBridgeRing0TexturePool::Upload(int32 Edge, TArray<uint8>&& Pixels,
    TArray<FLinearColor>&& Rects)
{
    check(IsInGameThread());
    UTexture2DArray* Array = Edge == 32 ? HighResolution.Get() : Standard.Get();
    const int32 Count = Rects.Num();
    const int32 MipCount = int32(FMath::FloorLog2(uint32(Edge))) + 1;
    if (!Array || !SourceRects || Count <= 0 || Count > Array->GetArraySize()
        || Count > SourceRects->GetSizeX() || Edge != Array->GetSizeX()
        || Pixels.Num() != Count * ((4 * Edge * Edge - 1) / 3) * int32(sizeof(FColor)))
    {
        UE_LOG(LogTemp, Error, TEXT("Ring 0 pool cannot upload %dx%d x %d"), Edge, Edge, Count);
        return nullptr;
    }
    FTextureResource* ArrayResource = Array->GetResource();
    FTextureResource* RectResource = SourceRects->GetResource();
    if (!ArrayResource || !RectResource)
    {
        UE_LOG(LogTemp, Error, TEXT("Ring 0 texture pool has no render resources"));
        return nullptr;
    }

    // Resource init, upload, LUT publication and eventual release are ordered on the render thread.
    // Copy only populated layers. The initializer owns upload storage until the RHI has consumed it.
    ENQUEUE_RENDER_COMMAND(UploadClipmapRing0)(
        [ArrayResource, RectResource, Edge, Count, MipCount, Pixels = MoveTemp(Pixels), Rects = MoveTemp(Rects)]
        (FRHICommandListImmediate& RHICmdList)
        {
            FRHITexture* Target = ArrayResource->TextureRHI.GetReference();
            FRHITexture* RectTarget = RectResource->TextureRHI.GetReference();
            check(Target && RectTarget && Target->GetDesc().NumMips == MipCount);
            // One bulk layout query. Per-subresource initializers recalculate all preceding
            // D3D12 footprints for every slice and mip.
            FResourceBulkDataArrayView Bulk(Pixels);
            const auto Desc = FRHITextureCreateDesc::Create2DArray(TEXT("ClipmapRing0Upload"),
                Edge, Edge, Count, PF_B8G8R8A8).SetNumMips(MipCount)
                .SetFlags(TexCreate_ShaderResource | TexCreate_SRGB)
                .SetInitialState(ERHIAccess::CopySrc).SetInitActionBulkData(&Bulk);
            const FTextureRHIRef Upload = RHICmdList.CreateTexture(Desc);
            FRHICopyTextureInfo Copy;
            Copy.NumSlices = Count;
            Copy.NumMips = MipCount;
            RHICmdList.Transition(FRHITransitionInfo(Target, ERHIAccess::SRVMask, ERHIAccess::CopyDest));
            RHICmdList.CopyTexture(Upload, Target, Copy);
            RHICmdList.Transition(FRHITransitionInfo(Target, ERHIAccess::CopyDest, ERHIAccess::SRVMask));
            RHICmdList.UpdateTexture2D(RectTarget, 0, FUpdateTextureRegion2D(0, 0, 0, 0, Count, 1),
                Count * sizeof(FLinearColor), reinterpret_cast<const uint8*>(Rects.GetData()));
        });
    return Array;
}

bool FBridgeClipmapTextureRegistry::BuildAtlasArray(
    UTexture2D* VoxelAtlas,
    TFunctionRef<int32(FAnsiStringView)> ResolveVisualIndex,
    int32 MaxVisualCount,
    FBridgeRing0TexturePool& Pool,
    TStrongObjectPtr<UTexture2DArray>& OutArray,
    TArray<FClipmapRing0FaceLutEntry>& OutLut) const
{
    if (!VoxelAtlas)
    {
        return false;
    }
    const FTexturePlatformData* PlatformData = VoxelAtlas->GetPlatformData();
    if (!PlatformData || PlatformData->PixelFormat != PF_B8G8R8A8 || PlatformData->Mips.IsEmpty())
    {
        return false;
    }

    const FTexture2DMipMap& Mip0 = PlatformData->Mips[0];
    const int32 AtlasW = Mip0.SizeX;
    const int32 AtlasH = Mip0.SizeY;
    if (AtlasW <= 0 || AtlasH <= 0
        || AtlasW > BridgeWire::MaxAtlasEdge || AtlasH > BridgeWire::MaxAtlasEdge)
    {
        return false;
    }

    const int64 RequiredBytes = int64(AtlasW) * int64(AtlasH) * 4ll;
    if (RequiredBytes > MAX_int32 || Mip0.BulkData.GetBulkDataSize() < RequiredBytes)
    {
        return false;
    }

    const uint8* RawPixels = static_cast<const uint8*>(Mip0.BulkData.LockReadOnly());
    if (!RawPixels)
    {
        return false;
    }

    const bool bBuilt = BuildAtlasArray(
        TConstArrayView<uint8>(RawPixels, int32(RequiredBytes)),
        AtlasW,
        AtlasH,
        ResolveVisualIndex,
        MaxVisualCount,
        Pool,
        OutArray,
        OutLut);

    Mip0.BulkData.Unlock();
    return bBuilt;
}

bool FBridgeClipmapTextureRegistry::BuildAtlasArray(
    TConstArrayView<uint8> BgraPixels,
    int32 AtlasW,
    int32 AtlasH,
    TFunctionRef<int32(FAnsiStringView)> ResolveVisualIndex,
    int32 MaxVisualCount,
    FBridgeRing0TexturePool& Pool,
    TStrongObjectPtr<UTexture2DArray>& OutArray,
    TArray<FClipmapRing0FaceLutEntry>& OutLut) const
{
    if (Entries.IsEmpty() || MaxVisualCount <= 0
        || AtlasW <= 0 || AtlasH <= 0
        || AtlasW > BridgeWire::MaxAtlasEdge || AtlasH > BridgeWire::MaxAtlasEdge)
    {
        return false;
    }

    const int64 RequiredBytes = int64(AtlasW) * int64(AtlasH) * 4ll;
    if (int64(BgraPixels.Num()) < RequiredBytes)
    {
        return false;
    }

    if (ExpectedAtlasWidth > 0 && ExpectedAtlasHeight > 0
        && (AtlasW != ExpectedAtlasWidth || AtlasH != ExpectedAtlasHeight))
    {
        UE_LOG(LogTemp, Warning,
            TEXT("ClipmapBlockTextures atlas size mismatch: packet=%dx%d vs source=%dx%d; deferring array build."),
            ExpectedAtlasWidth, ExpectedAtlasHeight, AtlasW, AtlasH);
        return false;
    }

    OutLut.SetNum(MaxVisualCount);
    for (FClipmapRing0FaceLutEntry& Entry : OutLut)
    {
        Entry = FClipmapRing0FaceLutEntry{};
    }

    const int32 MaxSlices = Ring0LayerLimit();

    TMap<FSliceKey, uint16> SliceLookup;
    TArray<FSliceKey> UniqueSlices;
    SliceLookup.Reserve(512);
    UniqueSlices.Reserve(512);

    const auto RegisterSlice = [&](const FSpriteRect& Rect, bool bIsLeaves) -> uint16
    {
        if (!Rect.IsValid()
            || int32(Rect.X) + int32(Rect.W) > AtlasW
            || int32(Rect.Y) + int32(Rect.H) > AtlasH)
        {
            return InvalidSlice;
        }
        const FSliceKey Key{Rect.X, Rect.Y, Rect.W, Rect.H, uint8(bIsLeaves ? 1 : 0)};
        if (const uint16* Existing = SliceLookup.Find(Key))
        {
            return *Existing;
        }
        if (UniqueSlices.Num() >= MaxSlices)
        {
            return InvalidSlice;
        }
        const uint16 SliceIndex = uint16(UniqueSlices.Num());
        UniqueSlices.Add(Key);
        SliceLookup.Add(Key, SliceIndex);
        return SliceIndex;
    };

    for (const FEntry& Entry : Entries)
    {
        const FAnsiStringView Key = GetEntryKey(Entry);
        if (Key.IsEmpty())
        {
            continue;
        }
        const int32 VisualIndex = ResolveVisualIndex(Key);
        if (VisualIndex < 0 || VisualIndex >= MaxVisualCount)
        {
            continue;
        }

        const bool bIsLeaves = (Entry.Flags & FlagIsLeaves) != 0;
        const bool bHasSideOverlay = (Entry.Flags & FlagHasSideOverlay) != 0;

        FClipmapRing0FaceLutEntry& Lut = OutLut[VisualIndex];
        Lut.TopSlice = RegisterSlice(Entry.Top, bIsLeaves);
        Lut.SideSlice = RegisterSlice(Entry.Side, bIsLeaves);
        Lut.BottomSlice = RegisterSlice(Entry.Bottom, bIsLeaves);
        // Side overlay (e.g. grass_block_side_overlay) must retain its alpha mask; never leaf-fill it.
        Lut.OverlaySlice = bHasSideOverlay ? RegisterSlice(Entry.Overlay, false) : InvalidSlice;

        uint32 TintMask = uint32(Entry.TintFaceMask & 0x0Fu);
        if (Lut.OverlaySlice == InvalidSlice)
        {
            TintMask &= ~LutTintOverlay;
        }
        Lut.TintAndFlags = TintMask
            | (bIsLeaves ? LutFlagIsLeaves : 0u)
            | (Lut.OverlaySlice != InvalidSlice ? LutFlagHasOverlay : 0u);
        Lut.FallbackLinearRGB8 = 0;
    }

    const int32 NumSlices = UniqueSlices.Num();
    if (NumSlices <= 0)
    {
        OutArray.Reset();
        return false;
    }

    int32 HighResSliceCount = 0;
    for (const FSliceKey& Slice : UniqueSlices)
    {
        if (Slice.W > 16 || Slice.H > 16)
        {
            ++HighResSliceCount;
        }
    }

    const bool bPrefer32 = (HighResSliceCount * 4 >= NumSlices)
        && (int64(NumSlices) * int64(FullMipTexels32) * 4ll <= MaxArrayVramBytes);
    const int32 SliceSize = bPrefer32 ? 32 : 16;
    const int32 MipCount = FMath::FloorLog2(uint32(SliceSize)) + 1;

    // D3D12 copy order is slice-major, with the full mip chain contiguous for each layer.
    int32 MipOffsets[6];
    check(MipCount <= UE_ARRAY_COUNT(MipOffsets));
    int32 SliceBytes = 0;
    for (int32 Level = 0; Level < MipCount; ++Level)
    {
        MipOffsets[Level] = SliceBytes;
        const int32 Extent = SliceSize >> Level;
        SliceBytes += Extent * Extent * sizeof(FColor);
    }
    const int32 TotalVramBytes = NumSlices * SliceBytes;
    TArray<uint8> Pixels;
    Pixels.SetNumUninitialized(TotalVramBytes);

    const float* SrgbToLinear = GetSrgbToLinearTable();
    const uint8* AtlasData = BgraPixels.GetData();
    TArray<FLinearTexel> CurrentMip;
    TArray<FLinearTexel> NextMip;
    CurrentMip.Reserve(SliceSize * SliceSize);
    NextMip.Reserve((SliceSize / 2) * (SliceSize / 2));

    for (int32 SliceIndex = 0; SliceIndex < NumSlices; ++SliceIndex)
    {
        const FSliceKey& Slice = UniqueSlices[SliceIndex];
        const int32 SrcX = int32(Slice.X);
        const int32 SrcY = int32(Slice.Y);
        const int32 SrcW = int32(Slice.W);
        const int32 SrcH = int32(Slice.H);
        const bool bIsLeaves = Slice.bIsLeaves != 0;

        CurrentMip.SetNumUninitialized(SliceSize * SliceSize, EAllowShrinking::No);
        uint8* Mip0SliceDst = Pixels.GetData() + SliceIndex * SliceBytes;

        if (SrcW == SliceSize && SrcH == SliceSize)
        {
            for (int32 Y = 0; Y < SliceSize; ++Y)
            {
                const uint8* SrcRow = AtlasData + (int64(SrcY + Y) * AtlasW + SrcX) * 4ll;
                uint8* DstRow = Mip0SliceDst + int64(Y) * SliceSize * 4ll;
                FMemory::Memcpy(DstRow, SrcRow, SliceSize * 4);
                for (int32 X = 0; X < SliceSize; ++X)
                {
                    const uint8* Px = SrcRow + X * 4;
                    FLinearTexel& Lin = CurrentMip[Y * SliceSize + X];
                    Lin.B = SrgbToLinear[Px[0]];
                    Lin.G = SrgbToLinear[Px[1]];
                    Lin.R = SrgbToLinear[Px[2]];
                    Lin.A = float(Px[3]) * (1.0f / 255.0f);
                }
            }
        }
        else
        {
            for (int32 Dy = 0; Dy < SliceSize; ++Dy)
            {
                const int32 Y0 = (Dy * SrcH) / SliceSize;
                const int32 Y1 = FMath::Min(SrcH, FMath::Max(Y0 + 1, ((Dy + 1) * SrcH + SliceSize - 1) / SliceSize));
                for (int32 Dx = 0; Dx < SliceSize; ++Dx)
                {
                    const int32 X0 = (Dx * SrcW) / SliceSize;
                    const int32 X1 = FMath::Min(SrcW, FMath::Max(X0 + 1, ((Dx + 1) * SrcW + SliceSize - 1) / SliceSize));

                    float SumWR = 0.0f, SumWG = 0.0f, SumWB = 0.0f;
                    float SumR = 0.0f, SumG = 0.0f, SumB = 0.0f;
                    float SumA = 0.0f;
                    int32 Count = 0;

                    for (int32 Sy = Y0; Sy < Y1; ++Sy)
                    {
                        const uint8* SrcRow = AtlasData + (int64(SrcY + Sy) * AtlasW + SrcX) * 4ll;
                        for (int32 Sx = X0; Sx < X1; ++Sx)
                        {
                            const uint8* Px = SrcRow + Sx * 4;
                            const float B = SrgbToLinear[Px[0]];
                            const float G = SrgbToLinear[Px[1]];
                            const float R = SrgbToLinear[Px[2]];
                            const float A = float(Px[3]) * (1.0f / 255.0f);
                            SumWR += R * A;
                            SumWG += G * A;
                            SumWB += B * A;
                            SumR += R;
                            SumG += G;
                            SumB += B;
                            SumA += A;
                            ++Count;
                        }
                    }

                    FLinearTexel Out;
                    const float InvCount = Count > 0 ? (1.0f / float(Count)) : 0.0f;
                    Out.A = SumA * InvCount;
                    if (SumA > 1e-5f)
                    {
                        const float InvSumA = 1.0f / SumA;
                        Out.R = SumWR * InvSumA;
                        Out.G = SumWG * InvSumA;
                        Out.B = SumWB * InvSumA;
                    }
                    else
                    {
                        Out.R = SumR * InvCount;
                        Out.G = SumG * InvCount;
                        Out.B = SumB * InvCount;
                    }

                    CurrentMip[Dy * SliceSize + Dx] = Out;
                    uint8* DstPx = Mip0SliceDst + (Dy * SliceSize + Dx) * 4;
                    DstPx[0] = LinearToSrgbByte(Out.B);
                    DstPx[1] = LinearToSrgbByte(Out.G);
                    DstPx[2] = LinearToSrgbByte(Out.R);
                    DstPx[3] = uint8(FMath::Clamp(FMath::RoundToInt(Out.A * 255.0f), 0, 255));
                }
            }
        }

        if (bIsLeaves)
        {
            double SumR = 0.0;
            double SumG = 0.0;
            double SumB = 0.0;
            int32 OpaqueCount = 0;
            constexpr float AlphaCutoff = 127.5f / 255.0f;
            for (const FLinearTexel& Texel : CurrentMip)
            {
                if (Texel.A >= AlphaCutoff)
                {
                    SumR += Texel.R;
                    SumG += Texel.G;
                    SumB += Texel.B;
                    ++OpaqueCount;
                }
            }
            const float FillR = OpaqueCount > 0 ? float((SumR / double(OpaqueCount)) * 0.50) : 0.0f;
            const float FillG = OpaqueCount > 0 ? float((SumG / double(OpaqueCount)) * 0.50) : 0.0f;
            const float FillB = OpaqueCount > 0 ? float((SumB / double(OpaqueCount)) * 0.50) : 0.0f;
            const uint8 FillB8 = LinearToSrgbByte(FillB);
            const uint8 FillG8 = LinearToSrgbByte(FillG);
            const uint8 FillR8 = LinearToSrgbByte(FillR);

            for (int32 PixelIdx = 0; PixelIdx < CurrentMip.Num(); ++PixelIdx)
            {
                FLinearTexel& Texel = CurrentMip[PixelIdx];
                uint8* DstPx = Mip0SliceDst + PixelIdx * 4;
                if (Texel.A < AlphaCutoff)
                {
                    Texel.R = FillR;
                    Texel.G = FillG;
                    Texel.B = FillB;
                    Texel.A = 1.0f;
                    DstPx[0] = FillB8;
                    DstPx[1] = FillG8;
                    DstPx[2] = FillR8;
                    DstPx[3] = 255;
                }
                else
                {
                    Texel.A = 1.0f;
                    DstPx[3] = 255;
                }
            }
        }

        // Generate complete linear-space 2x2 box-filtered mipchain for this slice.
        for (int32 MipIndex = 1; MipIndex < MipCount; ++MipIndex)
        {
            const int32 PrevSize = SliceSize >> (MipIndex - 1);
            const int32 MipSize = SliceSize >> MipIndex;
            NextMip.SetNumUninitialized(MipSize * MipSize, EAllowShrinking::No);
            uint8* MipDst = Mip0SliceDst + MipOffsets[MipIndex];

            for (int32 Y = 0; Y < MipSize; ++Y)
            {
                const int32 Sy = Y * 2;
                for (int32 X = 0; X < MipSize; ++X)
                {
                    const int32 Sx = X * 2;
                    const FLinearTexel& P00 = CurrentMip[Sy * PrevSize + Sx];
                    const FLinearTexel& P10 = CurrentMip[Sy * PrevSize + Sx + 1];
                    const FLinearTexel& P01 = CurrentMip[(Sy + 1) * PrevSize + Sx];
                    const FLinearTexel& P11 = CurrentMip[(Sy + 1) * PrevSize + Sx + 1];

                    const float SumA = P00.A + P10.A + P01.A + P11.A;
                    FLinearTexel Out;
                    Out.A = 0.25f * SumA;
                    if (SumA > 1e-5f)
                    {
                        const float InvSumA = 1.0f / SumA;
                        Out.R = (P00.R * P00.A + P10.R * P10.A + P01.R * P01.A + P11.R * P11.A) * InvSumA;
                        Out.G = (P00.G * P00.A + P10.G * P10.A + P01.G * P01.A + P11.G * P11.A) * InvSumA;
                        Out.B = (P00.B * P00.A + P10.B * P10.A + P01.B * P01.A + P11.B * P11.A) * InvSumA;
                    }
                    else
                    {
                        Out.R = 0.25f * (P00.R + P10.R + P01.R + P11.R);
                        Out.G = 0.25f * (P00.G + P10.G + P01.G + P11.G);
                        Out.B = 0.25f * (P00.B + P10.B + P01.B + P11.B);
                    }

                    NextMip[Y * MipSize + X] = Out;
                    uint8* DstPx = MipDst + (Y * MipSize + X) * 4;
                    DstPx[0] = LinearToSrgbByte(Out.B);
                    DstPx[1] = LinearToSrgbByte(Out.G);
                    DstPx[2] = LinearToSrgbByte(Out.R);
                    DstPx[3] = uint8(FMath::Clamp(FMath::RoundToInt(Out.A * 255.0f), 0, 255));
                }
            }
            Swap(CurrentMip, NextMip);
        }
    }

    TArray<FLinearColor> Rects;
    Rects.Reserve(NumSlices);
    for (const FSliceKey& Slice : UniqueSlices)
        Rects.Emplace(float(Slice.X), float(Slice.Y), float(Slice.W), float(Slice.H));
    OutArray.Reset(Pool.Upload(SliceSize, MoveTemp(Pixels), MoveTemp(Rects)));
    if (!OutArray) return false;

    return true;
}
