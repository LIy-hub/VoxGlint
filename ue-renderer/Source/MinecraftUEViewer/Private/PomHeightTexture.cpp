#include "PomHeightTexture.h"
#include "TextureResource.h"

bool FPomHeightTexture::Build(const McPomHeight::ReadyPlane& Plane)
{
    check(IsInGameThread());
    Reset();
    const auto& Base = Plane.Identity;
    if (Base.Width == 0 || Base.Height == 0 || Base.Mips == 0 || Base.Mips > 15) return false;
    std::size_t Required = 0;
    for (uint16 Mip = 0; Mip < Base.Mips; ++Mip)
    {
        const int32 W = Base.Width >> Mip, H = Base.Height >> Mip;
        if (!W || !H) return false;
        Required += std::size_t(W) * H;
    }
    if (Plane.Depth.size() != Required) return false;
    auto Cells = McPomHeight::BuildLookup(Plane);
    if (Cells.Cells.empty()) return false;
    static_assert(sizeof(McPomHeight::Rect) == 8);
    TStrongObjectPtr<UTexture2D> NextLookup(UTexture2D::CreateTransient(Cells.Width, Cells.Height,
        PF_A16B16G16R16, NAME_None, TConstArrayView64<uint8>(
        reinterpret_cast<const uint8*>(Cells.Cells.data()), Cells.Cells.size() * sizeof(McPomHeight::Rect))));
    if (!NextLookup.IsValid()) return false;
    NextLookup->SRGB = false;
    NextLookup->NeverStream = true;
    NextLookup->Filter = TF_Nearest;
    NextLookup->AddressX = NextLookup->AddressY = TA_Clamp;

    TStrongObjectPtr<UTexture2D> NextDepth(NewObject<UTexture2D>(GetTransientPackage(), NAME_None, RF_Transient));
    if (!NextDepth.IsValid()) return false;
    auto* Data = new FTexturePlatformData();
    Data->SizeX = Base.Width;
    Data->SizeY = Base.Height;
    Data->PixelFormat = PF_G8;
    Data->SetNumSlices(1);
    NextDepth->SetPlatformData(Data);
    NextDepth->bNotOfflineProcessed = true;
    NextDepth->NeverStream = true;
    NextDepth->SRGB = false;
    NextDepth->Filter = TF_Bilinear;
    NextDepth->AddressX = NextDepth->AddressY = TA_Clamp;
    std::size_t Offset = 0;
    for (uint16 Mip = 0; Mip < Base.Mips; ++Mip)
    {
        const int32 W = Base.Width >> Mip, H = Base.Height >> Mip;
        const int64 Bytes = int64(W) * H;
        Data->Mips.Add(new FTexture2DMipMap(W, H, 1));
        FTexture2DMipMap& Entry = Data->Mips.Last();
        Entry.BulkData.Lock(LOCK_READ_WRITE);
        void* Target = Entry.BulkData.Realloc(Bytes);
        FMemory::Memcpy(Target, Plane.Depth.data() + Offset, Bytes);
        Entry.BulkData.Unlock();
        Offset += Bytes;
    }
    NextDepth->UpdateResource();
    NextLookup->UpdateResource();
    Depth = MoveTemp(NextDepth);
    Lookup = MoveTemp(NextLookup);
    return true;
}

void FPomHeightTexture::Bind(UMaterialInstanceDynamic& Material, bool bExperimentalEnabled) const
{
    check(IsInGameThread());
    const bool bReady = bExperimentalEnabled && Depth.IsValid() && Lookup.IsValid();
    // Disable first; no texture samples are legal until both textures are bound.
    Material.SetScalarParameterValue(TEXT("TerrainPomEnabled"), 0.0f);
    if (bReady)
    {
        Material.SetTextureParameterValue(TEXT("TerrainDepthAtlas"), Depth.Get());
        Material.SetTextureParameterValue(TEXT("TerrainPomLookup"), Lookup.Get());
        Material.SetScalarParameterValue(TEXT("TerrainPomEnabled"), 1.0f);
    }
    else
    {
        Material.SetTextureParameterValue(TEXT("TerrainDepthAtlas"), nullptr);
        Material.SetTextureParameterValue(TEXT("TerrainPomLookup"), nullptr);
    }
}

void FPomHeightTexture::Reset()
{
    check(IsInGameThread());
    Depth.Reset();
    Lookup.Reset();
}
