#pragma once

#include "MinecraftAnvil.h"

namespace MinecraftAnvil
{
using FBytes = TConstArrayView<uint8>;

inline uint16 ReadBE16(const uint8* P)
{
    return (uint16(P[0]) << 8) | uint16(P[1]);
}

inline uint32 ReadBE32(const uint8* P)
{
    return (uint32(P[0]) << 24) | (uint32(P[1]) << 16) | (uint32(P[2]) << 8) | uint32(P[3]);
}

inline uint64 ReadBE64(const uint8* P)
{
    return (uint64(ReadBE32(P)) << 32) | ReadBE32(P + 4);
}

inline uint32 ReadLE32(const uint8* P)
{
    return (uint32(P[3]) << 24) | (uint32(P[2]) << 16) | (uint32(P[1]) << 8) | uint32(P[0]);
}

inline int32 FloorDiv(int32 Value, int32 Divisor)
{
    return Value / Divisor - (Value % Divisor < 0 ? 1 : 0);
}

enum class EFileState : uint8 { Missing, Open, Unreadable };

struct FFileStamp
{
    uint64 Size = 0;
    uint64 LastWrite = 0;
    uint64 ChangeTime = 0;
    uint64 FileId = 0;
    uint32 Volume = 0;
    EFileState State = EFileState::Missing;

    bool operator==(const FFileStamp&) const = default;
    void Serialize(FArchive& Ar);
};

// Instances are confined to the I/O worker.
class FSharedReadFile
{
public:
    FSharedReadFile() = default;
    ~FSharedReadFile();
    FSharedReadFile(const FSharedReadFile&) = delete;
    FSharedReadFile& operator=(const FSharedReadFile&) = delete;

    FFileStamp Open(const FString& Path);
    bool ReadAt(uint64 Offset, uint8* Data, uint32 Length) const;
    FFileStamp GetStamp() const;
    static bool Replace(const FString& From, const FString& To);

private:
    void* Handle = nullptr;
};

struct FExternalStamp
{
    FIntPoint Chunk = FIntPoint::ZeroValue;
    FFileStamp File;
};

struct FRegionStamp
{
    FFileStamp File;
    uint64 HeaderHash = 0;

    bool operator==(const FRegionStamp&) const = default;
    void Serialize(FArchive& Ar);
};

class FChunkInflater
{
public:
    FChunkInflater();
    ~FChunkInflater();
    FChunkInflater(const FChunkInflater&) = delete;
    FChunkInflater& operator=(const FChunkInflater&) = delete;

    bool Expand(uint8 Codec, FBytes Input, FBytes& Output);

private:
    struct FState;
    TUniquePtr<FState> State;
    TArray<uint8> Buffer;
    bool Inflate(int32 WindowBits, FBytes Input);
    bool InflateLz4(FBytes Input);
};

class FRegionFile
{
public:
    static constexpr int32 RegionWidth = 32;

    void Open(const FString& Directory, FIntPoint Region);
    void BufferFullFile();
    bool CompareBufferedColumns(FRegionFile& Next, TBitArray<>& Changed) const;
    static FIntPoint RegionOf(FIntPoint Chunk);
    static FString ExternalPath(const FString& Directory, FIntPoint Chunk);

    EChunkStatus ReadChunk(const FString& Directory, FIntPoint Chunk, TArray<uint8>& Compressed,
        FChunkInflater& Inflater, FBytes& Nbt, TArray<FExternalStamp>& External, int32* Decompressions = nullptr) const;
    bool HasChunk(FIntPoint Chunk) const;
    FColumnRegionHeader GetHeader() const;

    FRegionStamp Stamp;

private:
    FSharedReadFile File;
    uint8 Header[8192];
    TArray<uint8> BufferedFile;
};

FString ResolveRegionDirectory(const FString& SaveDirectory, const FString& Dimension);
TArray<FIntPoint> ReadRegionCoordinates(const FString& RegionDirectory);
}
