#include "ClipmapVoxyAtlas.h"

#include "RHICommandList.h"
#include "RHIStaticStates.h"
#include "TextureResource.h"

using namespace MinecraftVoxelClipmap;

namespace
{
constexpr int32 AtlasWidth = VoxyAtlasModelsPerRow * VoxyAtlasModelWidth;

class FClipmapVoxyAtlasResource final : public FTextureResource
{
public:
    explicit FClipmapVoxyAtlasResource(const UClipmapVoxyAtlas& Owner)
    {
        SetOwnerName(Owner.GetFName());
    }

    void InitRHI(FRHICommandListBase& Cmd) override
    {
        TextureRHI = MakeTexture(Cmd, VoxyAtlasModelHeight);
        SamplerStateRHI = TStaticSamplerState<SF_Point, AM_Clamp, AM_Clamp>::GetRHI();
        DeferredPassSamplerStateRHI = SamplerStateRHI;
        Cmd.UpdateTextureReference(TextureReferenceRHI, TextureRHI);
    }

    void ReleaseRHI() override
    {
        RHIClearTextureReference(TextureReferenceRHI);
        FTextureResource::ReleaseRHI();
    }

    uint32 GetSizeX() const override { return AtlasWidth; }
    uint32 GetSizeY() const override { return Height.Load(); }

    bool Upload(FRHICommandListImmediate& Cmd, TConstArrayView<FClipmapVoxyAtlasTile> Tiles, int32 TargetHeight)
    {
        if (!TextureRHI.IsValid()) return false;
        FTextureRHIRef Target = TextureRHI;
        if (TargetHeight > Height.Load())
        {
            Target = MakeTexture(Cmd, TargetHeight);
            if (!Target.IsValid()) return false;
            Cmd.Transition(FRHITransitionInfo(TextureRHI, ERHIAccess::SRVMask, ERHIAccess::CopySrc));
            Cmd.Transition(FRHITransitionInfo(Target, ERHIAccess::SRVMask, ERHIAccess::CopyDest));
            FRHICopyTextureInfo Copy;
            Copy.NumMips = VoxyAtlasMips;
            Cmd.CopyTexture(TextureRHI, Target, Copy);
            Cmd.Transition(FRHITransitionInfo(TextureRHI, ERHIAccess::CopySrc, ERHIAccess::SRVMask));
            Cmd.Transition(FRHITransitionInfo(Target, ERHIAccess::CopyDest, ERHIAccess::SRVMask));
        }

        // Merge contiguous tiles in an atlas row, including at each of the native mip levels.
        TArray<uint8> RowPixels;
        for (int32 First = 0; First < Tiles.Num();)
        {
            const int32 Slot = Tiles[First].Slot;
            const int32 Column = Slot % VoxyAtlasModelsPerRow;
            const int32 Row = Slot / VoxyAtlasModelsPerRow;
            int32 End = First + 1;
            while (End < Tiles.Num() && Tiles[End].Slot == Slot + End - First
                && Column + End - First < VoxyAtlasModelsPerRow)
            {
                ++End;
            }
            const int32 Count = End - First;
            int32 SourceOffset = 0;
            for (int32 Mip = 0; Mip < VoxyAtlasMips; ++Mip)
            {
                const int32 TileWidth = VoxyAtlasModelWidth >> Mip;
                const int32 TileHeight = VoxyAtlasModelHeight >> Mip;
                const int32 TilePitch = TileWidth * 4;
                const int32 RowPitch = TilePitch * Count;
                if (Count == 1)
                {
                    const FUpdateTextureRegion2D Region(Column * TileWidth, Row * TileHeight, 0, 0, TileWidth, TileHeight);
                    Cmd.UpdateTexture2D(Target, Mip, Region, TilePitch, Tiles[First].Rgba->GetData() + SourceOffset);
                }
                else
                {
                    RowPixels.SetNumUninitialized(RowPitch * TileHeight, EAllowShrinking::No);
                    for (int32 Index = 0; Index < Count; ++Index)
                    {
                        const uint8* Source = Tiles[First + Index].Rgba->GetData() + SourceOffset;
                        uint8* Dest = RowPixels.GetData() + TilePitch * Index;
                        for (int32 Y = 0; Y < TileHeight; ++Y)
                        {
                            FMemory::Memcpy(Dest + Y * RowPitch, Source + Y * TilePitch, TilePitch);
                        }
                    }
                    const FUpdateTextureRegion2D Region(Column * TileWidth, Row * TileHeight, 0, 0,
                        TileWidth * Count, TileHeight);
                    Cmd.UpdateTexture2D(Target, Mip, Region, RowPitch, RowPixels.GetData());
                }
                SourceOffset += TilePitch * TileHeight;
            }
            First = End;
        }
        if (TextureRHI != Target)
        {
            Cmd.UpdateTextureReference(TextureReferenceRHI, Target);
            TextureRHI = MoveTemp(Target);
            Height.Store(TargetHeight);
        }
        return true;
    }

private:
    static FTextureRHIRef MakeTexture(FRHICommandListBase& Cmd, int32 SizeY)
    {
        return Cmd.CreateTexture(FRHITextureCreateDesc::Create2D(TEXT("Clipmap.VoxyModelAtlas"), AtlasWidth, SizeY, PF_R8G8B8A8)
            .SetNumMips(VoxyAtlasMips)
            .SetFlags(TexCreate_ShaderResource)
            .SetInitialState(ERHIAccess::SRVMask));
    }

    TAtomic<int32> Height{VoxyAtlasModelHeight};
};
}

void FClipmapVoxyAtlasReceipt::Pump()
{
    check(IsInGameThread());
    if (GetState() != EState::Pending || bPollQueued.Exchange(true)) return;
    ENQUEUE_RENDER_COMMAND(PollClipmapVoxyAtlas)(
        [Receipt = AsShared()](FRHICommandListImmediate&)
        {
            if (Receipt->Fence.IsValid() && Receipt->Fence->Poll())
            {
                Receipt->Fence.SafeRelease();
                Receipt->State.Store(EState::Ready);
            }
            Receipt->bPollQueued.Store(false);
        });
}

void UClipmapVoxyAtlas::Init()
{
    check(IsInGameThread() && Height == 0);
    Height = VoxyAtlasModelHeight;
    SRGB = false;
    NeverStream = true;
    UpdateResource();
}

FTextureResource* UClipmapVoxyAtlas::CreateResource()
{
    return Height ? new FClipmapVoxyAtlasResource(*this) : nullptr;
}

float UClipmapVoxyAtlas::GetSurfaceWidth() const
{
    return float(AtlasWidth);
}

int64 UClipmapVoxyAtlas::GetAllocatedBytes() const
{
    return int64(Height / VoxyAtlasModelHeight) * VoxyAtlasModelsPerRow * VoxyAtlasModelBytes;
}

TSharedPtr<FClipmapVoxyAtlasReceipt, ESPMode::ThreadSafe> UClipmapVoxyAtlas::Upload(TArray<FClipmapVoxyAtlasTile>&& Tiles)
{
    check(IsInGameThread());
    if (Tiles.IsEmpty() || !GetResource()) return {};
    Tiles.Sort([](const FClipmapVoxyAtlasTile& A, const FClipmapVoxyAtlasTile& B) { return A.Slot < B.Slot; });
    for (int32 Index = 0; Index < Tiles.Num(); ++Index)
    {
        if (!Tiles[Index].Rgba || Tiles[Index].Rgba->Num() != VoxyAtlasModelBytes
            || (Index && Tiles[Index - 1].Slot == Tiles[Index].Slot))
        {
            return {};
        }
    }
    const int32 RequiredRows = Tiles.Last().Slot / VoxyAtlasModelsPerRow + 1;
    const int32 TargetHeight = FMath::Max(Height, int32(FMath::RoundUpToPowerOfTwo(uint32(RequiredRows))) * VoxyAtlasModelHeight);
    if (uint32(FMath::Max(TargetHeight, AtlasWidth)) > GetMax2DTextureDimension()) return {};
    Height = TargetHeight;
    auto Receipt = MakeShared<FClipmapVoxyAtlasReceipt, ESPMode::ThreadSafe>();
    auto* Resource = static_cast<FClipmapVoxyAtlasResource*>(GetResource());
    ENQUEUE_RENDER_COMMAND(UploadClipmapVoxyAtlas)(
        [Resource, Tiles = MoveTemp(Tiles), TargetHeight, Receipt](FRHICommandListImmediate& Cmd)
        {
            if (!Resource->Upload(Cmd, Tiles, TargetHeight))
            {
                Receipt->State.Store(FClipmapVoxyAtlasReceipt::EState::Failed);
                return;
            }
            Receipt->Fence = RHICreateGPUFence(TEXT("Clipmap.VoxyModelAtlas"));
            Cmd.WriteGPUFence(Receipt->Fence);
        });
    return Receipt;
}
