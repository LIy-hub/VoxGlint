#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "HAL/ThreadSafeBool.h"
#include "Templates/UniquePtr.h"

struct FBridgeAtlasFile
{
    int32 Width = 0;
    int32 Height = 0;
    int32 Mips = 0;
    int64 TotalBytes = 0;
    void* NativeHandle = nullptr;

    FBridgeAtlasFile() = default;
    ~FBridgeAtlasFile();
    FBridgeAtlasFile(const FBridgeAtlasFile&) = delete;
    FBridgeAtlasFile& operator=(const FBridgeAtlasFile&) = delete;

    bool ReadNext(uint8* Dest, int32 Count) const;
};

namespace BridgeAtlasCache
{
    TUniquePtr<FBridgeAtlasFile> LoadAtlasFile(const FString& Root, const FString& Key,
        const TArray<uint8>& Reference, const FThreadSafeBool& Cancelled);
}
