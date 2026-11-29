#include "AnvilRead.h"

#include "Compression/lz4.h"
#include "Hash/xxhash.h"
#include "Misc/Paths.h"
#include "Serialization/Archive.h"
#include "Windows/WindowsHWrapper.h"

THIRD_PARTY_INCLUDES_START
#define XXH_INLINE_ALL
#include <xxhash.h>
#undef XXH_INLINE_ALL
#include <zlib.h>
THIRD_PARTY_INCLUDES_END

namespace MinecraftAnvil
{
namespace
{
constexpr int32 SectorBytes = 4096;
constexpr int32 MaxChunkBytes = 16 * 1024 * 1024;

FString WinPath(FString Path)
{
    Path.ReplaceCharInline(TEXT('/'), TEXT('\\'));
    if (Path.StartsWith(TEXT("\\\\?\\")))
    {
        return Path;
    }
    if (Path.StartsWith(TEXT("\\\\")))
    {
        return FString(TEXT("\\\\?\\UNC\\")) + Path.Mid(2);
    }
    return FString(TEXT("\\\\?\\")) + Path;
}

uint64 CombineDwords(uint32 High, uint32 Low)
{
    return (uint64(High) << 32) | Low;
}
}

void FFileStamp::Serialize(FArchive& Ar)
{
    uint8 FileState = uint8(State);
    Ar << FileState << Size << LastWrite << ChangeTime << FileId << Volume;
    State = EFileState(FileState);
}

FSharedReadFile::~FSharedReadFile()
{
    if (Handle)
    {
        CloseHandle(Handle);
    }
}

FFileStamp FSharedReadFile::Open(const FString& Path)
{
    check(!Handle);
    HANDLE Opened = CreateFileW(*WinPath(Path), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_RANDOM_ACCESS, nullptr);
    if (Opened == INVALID_HANDLE_VALUE)
    {
        const DWORD Error = GetLastError();
        FFileStamp Stamp;
        Stamp.State = Error == ERROR_FILE_NOT_FOUND || Error == ERROR_PATH_NOT_FOUND
            ? EFileState::Missing : EFileState::Unreadable;
        return Stamp;
    }
    Handle = Opened;
    return GetStamp();
}

FFileStamp FSharedReadFile::GetStamp() const
{
    FFileStamp Stamp;
    Stamp.State = EFileState::Unreadable;
    BY_HANDLE_FILE_INFORMATION Data = {};
    if (Handle && GetFileInformationByHandle(Handle, &Data))
    {
        Stamp.State = EFileState::Open;
        Stamp.Size = CombineDwords(Data.nFileSizeHigh, Data.nFileSizeLow);
        Stamp.LastWrite = CombineDwords(Data.ftLastWriteTime.dwHighDateTime, Data.ftLastWriteTime.dwLowDateTime);
        Stamp.FileId = CombineDwords(Data.nFileIndexHigh, Data.nFileIndexLow);
        Stamp.Volume = Data.dwVolumeSerialNumber;
        FILE_BASIC_INFO Basic = {};
        if (GetFileInformationByHandleEx(Handle, FileBasicInfo, &Basic, sizeof(Basic)))
        {
            Stamp.ChangeTime = uint64(Basic.ChangeTime.QuadPart);
        }
    }
    return Stamp;
}

bool FSharedReadFile::ReadAt(uint64 Offset, uint8* Data, uint32 Length) const
{
    LARGE_INTEGER Position = {};
    Position.QuadPart = int64(Offset);
    DWORD Read = 0;
    return Handle && SetFilePointerEx(Handle, Position, nullptr, FILE_BEGIN) &&
        ReadFile(Handle, Data, Length, &Read, nullptr) && Read == Length;
}

bool FSharedReadFile::Replace(const FString& From, const FString& To)
{
    return MoveFileExW(*WinPath(From), *WinPath(To), MOVEFILE_REPLACE_EXISTING) != 0;
}

void FRegionStamp::Serialize(FArchive& Ar)
{
    File.Serialize(Ar);
    Ar << HeaderHash;
}

struct FChunkInflater::FState
{
    z_stream Stream = {};
    bool bInitialized = false;
};

FChunkInflater::FChunkInflater() : State(MakeUnique<FState>())
{
}

FChunkInflater::~FChunkInflater()
{
    if (State->bInitialized)
    {
        inflateEnd(&State->Stream);
    }
}

bool FChunkInflater::Inflate(int32 WindowBits, FBytes Input)
{
    z_stream& Stream = State->Stream;
    if (!State->bInitialized)
    {
        State->bInitialized = inflateInit2(&Stream, WindowBits) == Z_OK;
        if (!State->bInitialized)
        {
            return false;
        }
    }
    else if (inflateReset2(&Stream, WindowBits) != Z_OK)
    {
        return false;
    }

    Stream.next_in = const_cast<uint8*>(Input.GetData());
    Stream.avail_in = Input.Num();
    int32 Capacity = FMath::Clamp(Buffer.Max(), 256 * 1024, MaxChunkBytes);
    for (;;)
    {
        const int32 Written = int32(Stream.total_out);
        Buffer.SetNumUninitialized(Capacity, EAllowShrinking::No);
        Stream.next_out = Buffer.GetData() + Written;
        Stream.avail_out = Capacity - Written;
        const int Status = inflate(&Stream, Z_NO_FLUSH);
        if (Status == Z_STREAM_END)
        {
            Buffer.SetNumUninitialized(int32(Stream.total_out), EAllowShrinking::No);
            return Stream.avail_in == 0;
        }
        if (Status != Z_OK || Stream.avail_out != 0 || Capacity == MaxChunkBytes)
        {
            return false;
        }
        Capacity = FMath::Min(Capacity * 2, MaxChunkBytes);
    }
}

bool FChunkInflater::InflateLz4(FBytes Input)
{
    constexpr int32 HeaderBytes = 21;
    constexpr uint32 ChecksumSeed = 0x9747b28c;
    constexpr uint32 LegacyChecksumMask = 0x0fffffff;
    Buffer.Reset();
    while (Input.Num() >= HeaderBytes)
    {
        const uint8* Header = Input.GetData();
        if (FMemory::Memcmp(Header, "LZ4Block", 8) != 0)
        {
            return false;
        }
        const uint8 Method = Header[8] & 0xf0;
        const uint32 BlockLimit = 1u << (10 + (Header[8] & 0x0f));
        const uint32 Stored = ReadLE32(Header + 9);
        const uint32 Expanded = ReadLE32(Header + 13);
        const uint32 Checksum = ReadLE32(Header + 17);
        Input.RightChopInline(HeaderBytes);

        if (Method != 0x10 && Method != 0x20)
        {
            return false;
        }
        if (Stored == 0 || Expanded == 0)
        {
            return Stored == 0 && Expanded == 0 && Checksum == 0 && Input.IsEmpty();
        }
        if (Stored > uint32(Input.Num()) || Expanded > BlockLimit ||
            Expanded > uint32(MaxChunkBytes - Buffer.Num()) || (Method == 0x10 && Stored != Expanded))
        {
            return false;
        }

        const int32 Start = Buffer.AddUninitialized(int32(Expanded));
        uint8* Dest = Buffer.GetData() + Start;
        if (Method == 0x10)
        {
            FMemory::Memcpy(Dest, Input.GetData(), Stored);
        }
        else if (LZ4_decompress_safe(reinterpret_cast<const char*>(Input.GetData()), reinterpret_cast<char*>(Dest),
                     int32(Stored), int32(Expanded)) != int32(Expanded))
        {
            return false;
        }

        const uint32 Actual = XXH32(Dest, Expanded, ChecksumSeed);
        // Older lz4-java releases truncated their Checksum adapter to 28 bits.
        if (Checksum != Actual && Checksum != (Actual & LegacyChecksumMask))
        {
            return false;
        }
        Input.RightChopInline(int32(Stored));
    }
    return false;
}

bool FChunkInflater::Expand(uint8 Codec, FBytes Input, FBytes& Output)
{
    Output = {};
    switch (Codec)
    {
    case 1: if (!Inflate(15 + 16, Input)) { return false; } break;
    case 2: if (!Inflate(15, Input)) { return false; } break;
    case 3: Output = Input; return !Input.IsEmpty();
    case 4: if (!InflateLz4(Input)) { return false; } break;
    default: return false;
    }
    Output = Buffer;
    return !Output.IsEmpty();
}

void FRegionFile::Open(const FString& Directory, FIntPoint Region)
{
    const FString Path = Directory / FString::Printf(TEXT("r.%d.%d.mca"), Region.X, Region.Y);
    Stamp.File = File.Open(Path);
    if (Stamp.File.State == EFileState::Open)
    {
        if (Stamp.File.Size < sizeof(Header) || !File.ReadAt(0, Header, sizeof(Header)) ||
            !(Stamp.File == File.GetStamp()))
        {
            Stamp.File.State = EFileState::Unreadable;
            return;
        }
        Stamp.HeaderHash = FXxHash64::HashBuffer(Header, sizeof(Header)).Hash;
    }
}

FIntPoint FRegionFile::RegionOf(FIntPoint Chunk)
{
    return FIntPoint(FloorDiv(Chunk.X, RegionWidth), FloorDiv(Chunk.Y, RegionWidth));
}

bool FRegionFile::HasChunk(FIntPoint Chunk) const
{
    if (Stamp.File.State != EFileState::Open) { return false; }
    const int32 Index = (Chunk.X & (RegionWidth - 1)) + (Chunk.Y & (RegionWidth - 1)) * RegionWidth;
    const uint32 Location = ReadBE32(Header + Index * sizeof(uint32));
    const uint64 Offset = uint64(Location >> 8) * SectorBytes;
    return (Location & 0xff) != 0 && Offset >= sizeof(Header) && Offset + 5 <= Stamp.File.Size;
}

FString FRegionFile::ExternalPath(const FString& Directory, FIntPoint Chunk)
{
    return Directory / FString::Printf(TEXT("c.%d.%d.mcc"), Chunk.X, Chunk.Y);
}

EChunkStatus FRegionFile::ReadChunk(const FString& Directory, FIntPoint Chunk, TArray<uint8>& Compressed,
    FChunkInflater& Inflater, FBytes& Nbt, TArray<FExternalStamp>& External) const
{
    if (Stamp.File.State != EFileState::Open)
    {
        return Stamp.File.State == EFileState::Missing ? EChunkStatus::Missing : EChunkStatus::Skipped;
    }

    const int32 Index = (Chunk.X & (RegionWidth - 1)) + (Chunk.Y & (RegionWidth - 1)) * RegionWidth;
    const uint32 Location = ReadBE32(Header + Index * sizeof(uint32));
    if (Location == 0)
    {
        return EChunkStatus::Missing;
    }
    const uint64 Offset = uint64(Location >> 8) * SectorBytes;
    const uint32 Allocated = (Location & 0xff) * SectorBytes;
    uint8 Prefix[5];
    if (Offset < sizeof(Header) || Allocated == 0 || Offset + sizeof(Prefix) > Stamp.File.Size ||
        !File.ReadAt(Offset, Prefix, sizeof(Prefix)))
    {
        return EChunkStatus::Skipped;
    }

    const uint32 LengthWithCodec = ReadBE32(Prefix);
    if (LengthWithCodec < 1 || LengthWithCodec > Allocated - 4 || Offset + 4 + LengthWithCodec > Stamp.File.Size)
    {
        return EChunkStatus::Skipped;
    }

    const uint8 Codec = Prefix[4] & 0x7f;
    if (Prefix[4] & 0x80)
    {
        FSharedReadFile Sidecar;
        const FFileStamp SidecarStamp = Sidecar.Open(ExternalPath(Directory, Chunk));
        if (LengthWithCodec != 1 || SidecarStamp.State != EFileState::Open || SidecarStamp.Size == 0 ||
            SidecarStamp.Size > MaxChunkBytes)
        {
            return EChunkStatus::Skipped;
        }
        Compressed.SetNumUninitialized(int32(SidecarStamp.Size), EAllowShrinking::No);
        if (!Sidecar.ReadAt(0, Compressed.GetData(), Compressed.Num()) || !(SidecarStamp == Sidecar.GetStamp()))
        {
            return EChunkStatus::Skipped;
        }
        External.Add({Chunk, SidecarStamp});
    }
    else
    {
        Compressed.SetNumUninitialized(int32(LengthWithCodec - 1), EAllowShrinking::No);
        if (Compressed.IsEmpty() || !File.ReadAt(Offset + sizeof(Prefix), Compressed.GetData(), Compressed.Num()))
        {
            return EChunkStatus::Skipped;
        }
    }

    // Region metadata can change independently of the compressed stream while the writer is open.
    uint8 Entry[4];
    uint8 Timestamp[4];
    if (!File.ReadAt(Index * 4, Entry, sizeof(Entry)) || ReadBE32(Entry) != Location ||
        !File.ReadAt(SectorBytes + Index * 4, Timestamp, sizeof(Timestamp)) ||
        FMemory::Memcmp(Timestamp, Header + SectorBytes + Index * 4, sizeof(Timestamp)) != 0)
    {
        return EChunkStatus::Skipped;
    }
    return Inflater.Expand(Codec, Compressed, Nbt) ? EChunkStatus::Loaded : EChunkStatus::Skipped;
}
}
