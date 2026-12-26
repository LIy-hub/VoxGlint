#include "AnvilRead.h"

#include "Compression/lz4.h"
#include "Hash/xxhash.h"
#include "Misc/Paths.h"
#include "Serialization/Archive.h"
#if PLATFORM_WINDOWS
#include "Windows/WindowsHWrapper.h"
#else
#include <sys/stat.h>
#include <unistd.h>
#include <cstdio>
#include <cerrno>
#endif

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

#if PLATFORM_WINDOWS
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
#endif
}

void FFileStamp::Serialize(FArchive& Ar)
{
    uint8 FileState = uint8(State);
    Ar << FileState << Size << LastWrite << ChangeTime << FileId << Volume;
    State = EFileState(FileState);
}

#if PLATFORM_WINDOWS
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

bool ReplaceCacheFile(const FString& Temporary, const FString& Final)
{
    const HANDLE File = CreateFileW(*WinPath(Temporary), DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (File == INVALID_HANDLE_VALUE) return false;
    const FString Path = WinPath(Final);
    const uint32 NameBytes = Path.Len() * sizeof(WCHAR);
    const uint32 BufferBytes = offsetof(FILE_RENAME_INFO, FileName) + NameBytes + sizeof(WCHAR);
    TArray<uint64, TInlineAllocator<64>> Storage;
    Storage.SetNumZeroed(FMath::DivideAndRoundUp(BufferBytes, uint32(sizeof(uint64))));
    auto& Rename = *reinterpret_cast<FILE_RENAME_INFO*>(Storage.GetData());
    Rename.Flags = FILE_RENAME_FLAG_REPLACE_IF_EXISTS | FILE_RENAME_FLAG_POSIX_SEMANTICS;
    Rename.FileNameLength = NameBytes;
    FMemory::Memcpy(Rename.FileName, *Path, NameBytes);
    // UE defines an older NTDDI that omits FileRenameInfoEx from minwinbase.h.
    constexpr auto RenameInfoEx = static_cast<FILE_INFO_BY_HANDLE_CLASS>(22);
    const bool bRenamed = SetFileInformationByHandle(File, RenameInfoEx, &Rename, BufferBytes) != 0;
    CloseHandle(File);
    return bRenamed || FSharedReadFile::Replace(Temporary, Final);
}

#else
FSharedReadFile::~FSharedReadFile()
{
    if (Handle) fclose(static_cast<FILE*>(Handle));
}

FFileStamp FSharedReadFile::Open(const FString& Path)
{
    check(!Handle);
    Handle = fopen(TCHAR_TO_UTF8(*Path), "rb");
    if (Handle) return GetStamp();
    FFileStamp Stamp;
    Stamp.State = errno == ENOENT || errno == ENOTDIR ? EFileState::Missing : EFileState::Unreadable;
    return Stamp;
}

FFileStamp FSharedReadFile::GetStamp() const
{
    FFileStamp Stamp;
    Stamp.State = EFileState::Unreadable;
    struct stat Info{};
    if (Handle && fstat(fileno(static_cast<FILE*>(Handle)), &Info) == 0)
    {
        Stamp.State = EFileState::Open;
        Stamp.Size = Info.st_size;
        Stamp.LastWrite = uint64(Info.st_mtimespec.tv_sec) * 1000000000ull + Info.st_mtimespec.tv_nsec;
        Stamp.ChangeTime = uint64(Info.st_ctimespec.tv_sec) * 1000000000ull + Info.st_ctimespec.tv_nsec;
        Stamp.FileId = Info.st_ino;
        Stamp.Volume = Info.st_dev;
    }
    return Stamp;
}

bool FSharedReadFile::ReadAt(uint64 Offset, uint8* Data, uint32 Length) const
{
    return Handle && pread(fileno(static_cast<FILE*>(Handle)), Data, Length, Offset) == Length;
}

bool FSharedReadFile::Replace(const FString& From, const FString& To)
{
    return rename(TCHAR_TO_UTF8(*From), TCHAR_TO_UTF8(*To)) == 0;
}

bool ReplaceCacheFile(const FString& Temporary, const FString& Final)
{
    return FSharedReadFile::Replace(Temporary, Final);
}
#endif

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
    BufferedFile.Reset();
    const FString Path = Directory / FString::Printf(TEXT("r.%d.%d.mca"), Region.X, Region.Y);
    Stamp.File = File.Open(Path);
    if (Stamp.File.State == EFileState::Open)
    {
        // Empty Anvil placeholders have no locations. Keep incomplete nonempty
        // headers distinct so they can be retried or reported as unreadable.
        if (Stamp.File.Size == 0)
        {
            Stamp.File.State = EFileState::Missing;
            return;
        }
        if (Stamp.File.Size < sizeof(Header) || !File.ReadAt(0, Header, sizeof(Header)) ||
            !(Stamp.File == File.GetStamp()))
        {
            Stamp.File.State = EFileState::Unreadable;
            return;
        }
        Stamp.HeaderHash = FXxHash64::HashBuffer(Header, sizeof(Header)).Hash;
    }
}

void FRegionFile::BufferFullFile()
{
    constexpr uint64 MaxBufferedRegionBytes = 64ull * 1024 * 1024;
    if (!BufferedFile.IsEmpty() || Stamp.File.State != EFileState::Open
        || Stamp.File.Size < sizeof(Header) || Stamp.File.Size > MaxBufferedRegionBytes)
    {
        return;
    }
    TArray<uint8> Data;
    Data.SetNumUninitialized(int32(Stamp.File.Size));
    if (!File.ReadAt(0, Data.GetData(), uint32(Data.Num()))
        || !(Stamp.File == File.GetStamp())
        || FMemory::Memcmp(Data.GetData(), Header, sizeof(Header)) != 0)
    {
        return;
    }
    BufferedFile = MoveTemp(Data);
}

bool FRegionFile::CompareBufferedColumns(FRegionFile& Next, TBitArray<>& Changed) const
{
    if (BufferedFile.IsEmpty() || Next.Stamp.File.State != EFileState::Open) return false;
    // Compare against the exact snapshot used for the next decode. Re-reading
    // live sectors individually would race a second save between the two passes.
    Next.BufferFullFile();
    if (Next.BufferedFile.IsEmpty()) return false;
    Changed.Init(false, RegionColumnCount);
    for (int32 Index = 0; Index < RegionColumnCount; ++Index)
    {
        const uint32 Location = ReadBE32(Header + Index * 4);
        if (Location != ReadBE32(Next.Header + Index * 4))
        {
            Changed[Index] = true;
            continue;
        }
        if (!Location) continue;
        // MCA timestamps are only second-resolution. A same-slot rewrite
        // can have an identical header. Compare the actual inline record.
        const uint64 Offset = uint64(Location >> 8) * SectorBytes;
        const uint32 Bytes = (Location & 255u) * SectorBytes;
        if (Offset < sizeof(Header) || !Bytes || Offset + Bytes > uint64(BufferedFile.Num())
            || Offset + Bytes > uint64(Next.BufferedFile.Num()) || (BufferedFile[Offset + 4] & 0x80))
        {
            Changed[Index] = true; // Includes external .mcc records.
            continue;
        }
        Changed[Index] = FMemory::Memcmp(BufferedFile.GetData() + Offset, Next.BufferedFile.GetData() + Offset, Bytes) != 0;
    }
    return Next.File.GetStamp() == Next.Stamp.File;
}

FIntPoint FRegionFile::RegionOf(FIntPoint Chunk)
{
    return FIntPoint(FloorDiv(Chunk.X, RegionWidth), FloorDiv(Chunk.Y, RegionWidth));
}

FColumnRegionHeader FRegionFile::GetHeader() const
{
    FColumnRegionHeader Output;
    if (Stamp.File.State == EFileState::Open)
    {
        Output.Status = EChunkStatus::Loaded;
        FMemory::Memcpy(Output.Bytes, Header, sizeof(Header));
    }
    else if (Stamp.File.State == EFileState::Unreadable)
    {
        Output.Status = EChunkStatus::Skipped;
    }
    return Output;
}

bool FColumnRegionHeader::HasColumn(int32 Index) const
{
    check(Index >= 0 && Index < RegionColumnCount);
    return Status == EChunkStatus::Loaded && ReadBE32(Bytes + Index * 4) != 0;
}

bool FColumnRegionHeader::SameColumn(const FColumnRegionHeader& Other, int32 Index) const
{
    check(Index >= 0 && Index < RegionColumnCount);
    return FMemory::Memcmp(Bytes + Index * 4, Other.Bytes + Index * 4, 4) == 0
        && FMemory::Memcmp(Bytes + SectorBytes + Index * 4, Other.Bytes + SectorBytes + Index * 4, 4) == 0;
}

bool FColumnRegionHeader::operator==(const FColumnRegionHeader& Other) const
{
    return Status == Other.Status && FMemory::Memcmp(Bytes, Other.Bytes, sizeof(Bytes)) == 0;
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
    FChunkInflater& Inflater, FBytes& Nbt, TArray<FExternalStamp>& External, int32* Decompressions) const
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
    const bool bBuffered = !BufferedFile.IsEmpty() && uint64(BufferedFile.Num()) == Stamp.File.Size;
    uint8 Prefix[5];
    if (Offset < sizeof(Header) || Allocated == 0 || Offset + sizeof(Prefix) > Stamp.File.Size)
    {
        return EChunkStatus::Skipped;
    }
    if (bBuffered)
    {
        FMemory::Memcpy(Prefix, BufferedFile.GetData() + Offset, sizeof(Prefix));
    }
    else if (!File.ReadAt(Offset, Prefix, sizeof(Prefix)))
    {
        return EChunkStatus::Skipped;
    }

    const uint32 LengthWithCodec = ReadBE32(Prefix);
    if (LengthWithCodec < 1 || LengthWithCodec > Allocated - 4 || Offset + 4 + LengthWithCodec > Stamp.File.Size)
    {
        return EChunkStatus::Skipped;
    }

    const uint8 Codec = Prefix[4] & 0x7f;
    FBytes Payload;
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
        Payload = Compressed;
    }
    else if (bBuffered)
    {
        if (LengthWithCodec <= 1) return EChunkStatus::Skipped;
        Payload = FBytes(BufferedFile.GetData() + Offset + sizeof(Prefix), int32(LengthWithCodec - 1));
    }
    else
    {
        Compressed.SetNumUninitialized(int32(LengthWithCodec - 1), EAllowShrinking::No);
        if (Compressed.IsEmpty() || !File.ReadAt(Offset + sizeof(Prefix), Compressed.GetData(), Compressed.Num()))
        {
            return EChunkStatus::Skipped;
        }
        Payload = Compressed;
    }

    // Region metadata can change independently of the compressed stream while the writer is open.
    if (!bBuffered)
    {
        uint8 Entry[4];
        uint8 Timestamp[4];
        if (!File.ReadAt(Index * 4, Entry, sizeof(Entry)) || ReadBE32(Entry) != Location ||
            !File.ReadAt(SectorBytes + Index * 4, Timestamp, sizeof(Timestamp)) ||
            FMemory::Memcmp(Timestamp, Header + SectorBytes + Index * 4, sizeof(Timestamp)) != 0)
        {
            return EChunkStatus::Skipped;
        }
    }
    if (Decompressions && Codec != 3) ++*Decompressions;
    return Inflater.Expand(Codec, Payload, Nbt) ? EChunkStatus::Loaded : EChunkStatus::Skipped;
}
}
