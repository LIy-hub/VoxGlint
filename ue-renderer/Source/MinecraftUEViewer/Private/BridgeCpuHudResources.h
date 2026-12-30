#pragma once
#include "CoreMinimal.h"
#include "Engine/Texture2D.h"
#include "HAL/PlatformMemory.h"
#include "HAL/PlatformMisc.h"
#include "BridgeShmProtocol.h"
#include "BridgeWire.h"

// CPU HUD source mapping and upload-buffer pool. Texture GC root remains a
// reflected TObjectPtr in host; this owner never stores UObject references.
class FBridgeCpuHudResources
{
public:
    FBridgeCpuHudResources() = default;
    FBridgeCpuHudResources(const FBridgeCpuHudResources&) = delete;
    FBridgeCpuHudResources& operator=(const FBridgeCpuHudResources&) = delete;
    struct FUpload
    {
        TArray<uint8> Pixels;
        FUpdateTextureRegion2D Region;
    };
    bool MatchesMemory(const FGuid& Id) const { return !Memory || MemoryId==Id; }
    bool HasMemory() const { return Memory!=nullptr; }
    bool EnsureMapped(const FGuid& Id)
    {
        if (!Memory)
        {
            Memory=FPlatformMemory::MapNamedSharedMemoryRegion(BridgeShm::MappingName(Id),false,
                FPlatformMemory::ESharedMemoryAccess::Read,BridgeWire::UiSlots*BridgeWire::UiSlotBytes);
            MemoryId=Id;
        }
        return Memory && MemoryId==Id;
    }
    TSharedPtr<FUpload> AcquireUpload()
    {
        for (TSharedPtr<FUpload>& Buffer : Uploads)
        {
            if (!Buffer) Buffer=MakeShared<FUpload>();
            if (Buffer.IsUnique()) return Buffer;
        }
        return {};
    }
    void CopyPixels(FUpload& Upload,int32 Bytes,int32 Slot)
    {
        Upload.Pixels.SetNumUninitialized(Bytes,EAllowShrinking::No);
        // Producer cannot reuse until the host releases this slot after copy.
        FPlatformMisc::MemoryBarrier();
        const uint8* SharedPixels=static_cast<const uint8*>(Memory->GetAddress());
        FMemory::Memcpy(Upload.Pixels.GetData(),SharedPixels+Slot*BridgeWire::UiSlotBytes,Upload.Pixels.Num());
    }
    void ResetMapping()
    {
        if (Memory)
        {
            FPlatformMemory::UnmapNamedSharedMemoryRegion(Memory);
            Memory=nullptr;
        }
        MemoryId.Invalidate();
        // In-flight render commands retain their upload buffers. The previous
        // pool stayed across disconnect; do not drop it before callbacks finish.
    }
private:
    FPlatformMemory::FSharedMemoryRegion* Memory=nullptr;
    FGuid MemoryId;
    TSharedPtr<FUpload> Uploads[BridgeWire::UiSlots];
};
