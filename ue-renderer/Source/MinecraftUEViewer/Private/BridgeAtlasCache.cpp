#include "BridgeAtlasCache.h"

#include "BridgeViewer.h"

#include "Async/Async.h"
#include "Containers/BitArray.h"
#include "Engine/Texture2D.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "Misc/SecureHash.h"

#if PLATFORM_WINDOWS
#include "Windows/WindowsHWrapper.h"
#elif PLATFORM_MAC
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace
{
    constexpr int32 AtlasKeyBytes = 32;
    constexpr int32 AtlasChecksumBytes = 20;
    constexpr int32 AtlasDiskHeaderBytes = 16 + AtlasKeyBytes + AtlasChecksumBytes;
    constexpr int32 AtlasReferenceBytes = 4 + AtlasKeyBytes + AtlasChecksumBytes;
    constexpr int32 AtlasReadChunkBytes = 4 * 1024 * 1024;
    constexpr int32 AtlasInstallBytesPerTick = 32 * 1024 * 1024;
    constexpr double AtlasInstallMaxSecondsPerTick = 0.008;
    constexpr uint32 AtlasDiskMagic = 0x4d434154;
    constexpr uint32 AtlasDiskFormat = 1;

#if PLATFORM_WINDOWS
    struct FAtlasReadHandle
    {
        HANDLE Handle = INVALID_HANDLE_VALUE;
        ~FAtlasReadHandle()
        {
            if (Handle != INVALID_HANDLE_VALUE)
            {
                ::CloseHandle(Handle);
            }
        }

        HANDLE Release()
        {
            HANDLE Released = Handle;
            Handle = INVALID_HANDLE_VALUE;
            return Released;
        }

        bool FinalPath(FString& Result, bool bDirectory) const
        {
            BY_HANDLE_FILE_INFORMATION Info{};
            if (Handle == INVALID_HANDLE_VALUE || !::GetFileInformationByHandle(Handle, &Info) ||
                (Info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
                ((Info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) != bDirectory)
            {
                return false;
            }
            TCHAR Path[32768];
            const DWORD Size = ::GetFinalPathNameByHandleW(Handle, Path, UE_ARRAY_COUNT(Path), FILE_NAME_NORMALIZED);
            if (Size == 0 || Size >= UE_ARRAY_COUNT(Path))
            {
                return false;
            }
            Result = FString(Size, Path);
            return true;
        }

        bool Read(uint8* Target, DWORD Count) const
        {
            DWORD TotalRead = 0;
            while (TotalRead < Count)
            {
                DWORD Bytes = 0;
                if (!::ReadFile(Handle, Target + TotalRead, Count - TotalRead, &Bytes, nullptr) || Bytes == 0)
                {
                    return false;
                }
                TotalRead += Bytes;
            }
            return true;
        }
    };
#elif PLATFORM_MAC
    struct FAtlasReadHandle
    {
        FILE* Handle = nullptr;
        ~FAtlasReadHandle() { if (Handle) ::fclose(Handle); }

        FILE* Release()
        {
            FILE* Released = Handle;
            Handle = nullptr;
            return Released;
        }

        bool Read(uint8* Target, int32 Count) const
        {
            return Handle && ::fread(Target, 1, size_t(Count), Handle) == size_t(Count);
        }
    };
#endif
}

FBridgeAtlasFile::~FBridgeAtlasFile()
{
#if PLATFORM_WINDOWS
    if (NativeHandle)
    {
        ::CloseHandle(static_cast<HANDLE>(NativeHandle));
        NativeHandle = nullptr;
    }
#elif PLATFORM_MAC
    if (NativeHandle) ::fclose(static_cast<FILE*>(NativeHandle));
#endif
}

bool FBridgeAtlasFile::ReadNext(uint8* Dest, int32 Count) const
{
    if (Count < 0)
    {
        return false;
    }
    if (Count == 0)
    {
        return true;
    }
#if PLATFORM_WINDOWS
    HANDLE Handle = static_cast<HANDLE>(NativeHandle);
    if (!Handle || !Dest)
    {
        return false;
    }
    DWORD Remaining = static_cast<DWORD>(Count);
    uint8* Cursor = Dest;
    while (Remaining > 0)
    {
        DWORD Bytes = 0;
        if (!::ReadFile(Handle, Cursor, Remaining, &Bytes, nullptr) || Bytes == 0)
        {
            return false;
        }
        Cursor += Bytes;
        Remaining -= Bytes;
    }
    return true;
#elif PLATFORM_MAC
    return NativeHandle && Dest && ::fread(Dest, 1, size_t(Count), static_cast<FILE*>(NativeHandle)) == size_t(Count);
#else
    return false;
#endif
}

TUniquePtr<FBridgeAtlasFile> BridgeAtlasCache::LoadAtlasFile(const FString& Root, const FString& Key,
    const TArray<uint8>& Reference, const FThreadSafeBool& Cancelled)
{
#if PLATFORM_WINDOWS || PLATFORM_MAC
    if (Reference.Num() != AtlasKeyBytes + AtlasChecksumBytes ||
        !Key.Equals(BytesToHex(Reference.GetData(), AtlasKeyBytes), ESearchCase::IgnoreCase))
        return nullptr;
    // The peer supplies a fixed-size binary key. The only directory comes from the local launcher.
    const FString Name = Key + TEXT(".mcat");
#if PLATFORM_WINDOWS
    const FString Filename = FPaths::Combine(Root, Name);
    const FAtlasReadHandle Directory{::CreateFileW(*Root, FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr)};
    FAtlasReadHandle File{::CreateFileW(*Filename, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr)};
    FString ActualRoot, ActualFile;
    if (!Directory.FinalPath(ActualRoot, true) || !File.FinalPath(ActualFile, false) ||
        !ActualFile.Equals(ActualRoot + TEXT("\\") + Name, ESearchCase::IgnoreCase))
    {
        return nullptr;
    }

    LARGE_INTEGER FileBytes{};
    if (!::GetFileSizeEx(File.Handle, &FileBytes)) return nullptr;
    const int64 SizeOnDisk = FileBytes.QuadPart;
#else
    // Resolve the leaf relative to a pinned directory, without following symbolic links.
    const int Directory = ::open(TCHAR_TO_UTF8(*Root), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (Directory < 0) return nullptr;
    const int Descriptor = ::openat(Directory, TCHAR_TO_UTF8(*Name), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    ::close(Directory);
    if (Descriptor < 0) return nullptr;
    struct stat Info{};
    FAtlasReadHandle File;
    if (::fstat(Descriptor, &Info) != 0 || !S_ISREG(Info.st_mode) || !(File.Handle = ::fdopen(Descriptor, "rb")))
    {
        ::close(Descriptor);
        return nullptr;
    }
    const int64 SizeOnDisk = Info.st_size;
#endif
    uint8 Header[AtlasDiskHeaderBytes];
    if (!File.Read(Header, sizeof(Header)) ||
        FMemory::Memcmp(Header + 16, Reference.GetData(), Reference.Num()) != 0)
    {
        return nullptr;
    }
    BridgeWire::FReader Reader{Header};
    if (Reader.U32() != AtlasDiskMagic || Reader.U32() != AtlasDiskFormat)
    {
        return nullptr;
    }
    const int32 Width = Reader.U16();
    const int32 Height = Reader.U16();
    const int32 Mips = Reader.U16();
    if (Reader.U16() != 0 || Width < 1 || Height < 1 || Width > BridgeWire::MaxAtlasEdge ||
        Height > BridgeWire::MaxAtlasEdge || Mips < 1 || Mips > BridgeWire::MaxAtlasMips ||
        (FMath::Min(Width, Height) >> (Mips - 1)) == 0)
    {
        return nullptr;
    }
    int64 ExpectedBytes = 0;
    for (int32 Mip = 0; Mip < Mips; ++Mip)
    {
        ExpectedBytes += int64(Width >> Mip) * (Height >> Mip) * 4ll;
    }
    ExpectedBytes *= int64(BridgeWire::ETerrainAtlas::Count);
    if (SizeOnDisk != AtlasDiskHeaderBytes + ExpectedBytes || Cancelled)
    {
        return nullptr;
    }

    TArray<uint8> ChunkBuffer;
    ChunkBuffer.SetNumUninitialized(AtlasReadChunkBytes);
    FSHA1 Checksum;
    for (int64 Remaining = ExpectedBytes; Remaining > 0;)
    {
        const int32 Count = int32(FMath::Min<int64>(AtlasReadChunkBytes, Remaining));
        if (Cancelled || !File.Read(ChunkBuffer.GetData(), Count))
        {
            return nullptr;
        }
        Checksum.Update(ChunkBuffer.GetData(), Count);
        Remaining -= Count;
    }
    Checksum.Final();
    uint8 Hash[AtlasChecksumBytes];
    Checksum.GetHash(Hash);
    if (FMemory::Memcmp(Hash, Header + 16 + AtlasKeyBytes, sizeof(Hash)) != 0)
    {
        return nullptr;
    }

#if PLATFORM_WINDOWS
    LARGE_INTEGER PixelStart{};
    PixelStart.QuadPart = AtlasDiskHeaderBytes;
    if (!::SetFilePointerEx(File.Handle, PixelStart, nullptr, FILE_BEGIN))
    {
        return nullptr;
    }
#else
    if (::fseeko(File.Handle, AtlasDiskHeaderBytes, SEEK_SET) != 0) return nullptr;
#endif

    auto Result = MakeUnique<FBridgeAtlasFile>();
    Result->Width = Width;
    Result->Height = Height;
    Result->Mips = Mips;
    Result->TotalBytes = ExpectedBytes;
    Result->NativeHandle = File.Release();
    return Result;
#else
    return nullptr;
#endif
}

bool BridgeWire::DecodeAtlasSpriteBounds(FReader Reader, int32 Size, uint32 Scene, FIntPoint& OutSize,
    int32& OutMips, TArray<FIntRect>& OutBounds)
{
    if (Size < AtlasSpriteBoundsHeaderBytes || Reader.U32() != Scene) return false;
    const int32 Width = Reader.U16();
    const int32 Height = Reader.U16();
    const int32 Mips = Reader.U16();
    const uint16 Reserved = Reader.U16();
    const uint32 Count = Reader.U32();
    if (Width < 1 || Width > MaxAtlasEdge || Height < 1 || Height > MaxAtlasEdge ||
        Mips < 1 || Mips > MaxAtlasMips || (FMath::Min(Width, Height) >> (Mips - 1)) == 0 ||
        Reserved != 0 || Count == 0 || Count > uint32(MaxAtlasSprites) ||
        Size != AtlasSpriteBoundsHeaderBytes + int32(Count) * AtlasSpriteBoundsEntryBytes)
    {
        return false;
    }

    // Sweep the half-open rectangles. Only the active columns need storage, even at 16K.
    struct FAtlasSweepEdge
    {
        uint16 Y, Left, Right;
        bool bEntering;
    };
    TArray<FIntRect> Bounds;
    TArray<FAtlasSweepEdge> Edges;
    Bounds.Reserve(int32(Count));
    Edges.Reserve(2 * int32(Count));
    for (uint32 Index = 0; Index < Count; ++Index)
    {
        const uint16 Left = Reader.U16();
        const uint16 Top = Reader.U16();
        const uint16 Right = Reader.U16();
        const uint16 Bottom = Reader.U16();
        if (Left >= Right || Top >= Bottom || Right > Width || Bottom > Height) return false;
        Bounds.Emplace(Left, Top, Right, Bottom);
        Edges.Add({Top, Left, Right, true});
        Edges.Add({Bottom, Left, Right, false});
    }
    Edges.Sort([](const FAtlasSweepEdge& A, const FAtlasSweepEdge& B)
    {
        // A sprite ending at y releases its columns before a neighbour starts there.
        return A.Y != B.Y ? A.Y < B.Y : A.bEntering < B.bEntering;
    });
    TBitArray<> Occupied(false, Width);
    for (const FAtlasSweepEdge& Edge : Edges)
    {
        if (Edge.bEntering && Occupied.FindFrom(true, int32(Edge.Left), int32(Edge.Right)) != INDEX_NONE)
        {
            return false;
        }
        Occupied.SetRange(Edge.Left, Edge.Right - Edge.Left, Edge.bEntering);
    }

    OutSize = FIntPoint(Width, Height);
    OutMips = Mips;
    OutBounds = MoveTemp(Bounds);
    return true;
}

bool ABridgeViewer::ApplyAtlasSpriteBounds(BridgeWire::FReader Reader, int32 Size)
{
    // World, optional bounds, then AtlasReference or the first AtlasRows share one ordered stream.
    if (Height == 0 || AtlasBoundsMips != 0 || !AtlasOfferIdentity.IsEmpty() || TerrainAtlases[0].Texture ||
        !BridgeWire::DecodeAtlasSpriteBounds(Reader, Size, SceneSerial, AtlasBoundsSize, AtlasBoundsMips, AtlasSpriteBounds))
    {
        return false;
    }
    UE_LOG(LogTemp, Display, TEXT("Received Minecraft atlas sprite bounds %dx%d, mips=%d sprites=%d scene=%u."),
        AtlasBoundsSize.X, AtlasBoundsSize.Y, AtlasBoundsMips, AtlasSpriteBounds.Num(), SceneSerial);
    return true;
}

void ABridgeViewer::SetAtlasReply(BridgeWire::EAtlasCacheStatus Status)
{
    AtlasReplyScene = SceneSerial;
    AtlasReplyStatus = Status;
    bInputDirty = true;
}

void ABridgeViewer::ReleaseReusableTerrainAtlases()
{
    ReusableAtlasIdentity.Reset();
    for (int32 Index = 0; Index < UE_ARRAY_COUNT(ReusableTerrainAtlases); ++Index)
    {
        if (UTexture2D* ReusableTex = ReusableTerrainAtlases[Index].Texture.Get();
            ReusableTex && ReusableTex != TerrainAtlases[Index].Texture.Get())
        {
            ReusableTex->ReleaseResource();
        }
        ReusableTerrainAtlases[Index] = {};
    }
}

void ABridgeViewer::ResetAtlasOffer()
{
    if (AtlasReadCancelled)
    {
        *AtlasReadCancelled = true;
    }
    PendingAtlasOffer.Reset();
    PreparedAtlasFile.Reset();
    AtlasOfferIdentity.Reset();
    AtlasCacheIndex = AtlasCacheMip = AtlasCacheRow = 0;
    AtlasCacheOffset = 0;
    bAtlasUseDisk = bAtlasStaging = false;
    SetAtlasReply(BridgeWire::EAtlasCacheStatus::None);
}

bool ABridgeViewer::ApplyAtlasReference(BridgeWire::FReader Reader, int32 Size)
{
    using namespace BridgeWire;
    if (Size != AtlasReferenceBytes || Height == 0 || Reader.U32() != SceneSerial ||
        !AtlasOfferIdentity.IsEmpty() || TerrainAtlases[0].Texture)
    {
        return false;
    }
    const FString Key = BytesToHex(Reader.Data, AtlasKeyBytes).ToLower();
    AtlasOfferIdentity = BytesToHex(Reader.Data, AtlasKeyBytes + AtlasChecksumBytes);
    if (AtlasOfferIdentity == ReusableAtlasIdentity)
    {
        SetAtlasReply(EAtlasCacheStatus::Ready);
        return true;
    }

    // A changed generation will allocate a new set; release the previous cache's ownership now.
    ReleaseReusableTerrainAtlases();

#if PLATFORM_WINDOWS || PLATFORM_MAC
    FString Root;
    if (!FParse::Value(FCommandLine::Get(), TEXT("BridgeAtlasCacheRoot="), Root))
    {
        Root = FPlatformMisc::GetEnvironmentVariable(TEXT("MCUE_ATLAS_CACHE_ROOT"));
    }
    if (!Root.IsEmpty() && !FPaths::IsRelative(Root) && FPaths::GetCleanFilename(Root) == TEXT("minecraftue-atlas-cache"))
    {
        TArray<uint8> Reference(Reader.Data, AtlasKeyBytes + AtlasChecksumBytes);
        if (AtlasRead.IsValid())
        {
            PendingAtlasOffer = FPendingAtlasOffer{SceneSerial, MoveTemp(Root), Key, MoveTemp(Reference)};
            SetAtlasReply(EAtlasCacheStatus::Preparing);
            return true;
        }
        AtlasReadCancelled = MakeShared<FThreadSafeBool, ESPMode::ThreadSafe>(false);
        AtlasRead = Async(EAsyncExecution::ThreadPool,
            [Root = MoveTemp(Root), Key, Reference = MoveTemp(Reference), Cancelled = AtlasReadCancelled]()
            {
                return BridgeAtlasCache::LoadAtlasFile(Root, Key, Reference, *Cancelled);
            });
        SetAtlasReply(EAtlasCacheStatus::Preparing);
        return true;
    }
#endif
    SetAtlasReply(EAtlasCacheStatus::Rejected);
    return true;
}

bool ABridgeViewer::PollAtlasCache()
{
    using namespace BridgeWire;
    if (AtlasRead.IsValid() && AtlasRead.IsReady())
    {
        TUniquePtr<FBridgeAtlasFile> Result = AtlasRead.Consume();
        AtlasRead = {};
        const bool bCancelled = AtlasReadCancelled ? bool(*AtlasReadCancelled) : true;
        AtlasReadCancelled.Reset();
        if (PendingAtlasOffer)
        {
            FPendingAtlasOffer Offer = MoveTemp(*PendingAtlasOffer);
            PendingAtlasOffer.Reset();
            if (Offer.Scene == SceneSerial && !AtlasOfferIdentity.IsEmpty() && !TerrainAtlases[0].Texture && !bAtlasUseDisk)
            {
                AtlasReadCancelled = MakeShared<FThreadSafeBool, ESPMode::ThreadSafe>(false);
                AtlasRead = Async(EAsyncExecution::ThreadPool,
                    [Root = MoveTemp(Offer.Root), Key = MoveTemp(Offer.Key),
                        Reference = MoveTemp(Offer.Reference), Cancelled = AtlasReadCancelled]()
                    {
                        return BridgeAtlasCache::LoadAtlasFile(Root, Key, Reference, *Cancelled);
                    });
                SetAtlasReply(EAtlasCacheStatus::Preparing);
                return true;
            }
        }
        if (!bCancelled)
        {
            PreparedAtlasFile = MoveTemp(Result);
            if (!PreparedAtlasFile)
            {
                UE_LOG(LogTemp, Display, TEXT("Minecraft terrain disk cache rejected scene=%u."), SceneSerial);
                SetAtlasReply(EAtlasCacheStatus::Rejected);
            }
        }
    }

    if (!PreparedAtlasFile)
    {
        return true;
    }
    const FBridgeAtlasFile& File = *PreparedAtlasFile;
    int32 Budget = AtlasInstallBytesPerTick;
    const double TickStart = FPlatformTime::Seconds();
    bool bDidWork = false;
    bAtlasStaging = true;
    while (Budget > 0 && AtlasCacheIndex < int32(ETerrainAtlas::Count))
    {
        if (bDidWork && (FPlatformTime::Seconds() - TickStart) >= AtlasInstallMaxSecondsPerTick)
        {
            break;
        }
        FBridgeTerrainAtlasUpload& Atlas = TerrainAtlases[AtlasCacheIndex];
        if (!Atlas.Texture)
        {
            StartTerrainTexture(Atlas, File.Width, File.Height, File.Mips, AtlasCacheIndex == 0);
        }
        const int32 Width = File.Width >> AtlasCacheMip;
        const int32 HeightPx = File.Height >> AtlasCacheMip;
        const int64 Pitch = int64(Width) * 4;
        const int32 Rows = FMath::Min(HeightPx - AtlasCacheRow, FMath::Max(1, int32(Budget / Pitch)));
        auto& Mips = Atlas.Texture->GetPlatformData()->Mips;
        if (AtlasCacheRow == 0)
        {
            Mips.Add(new FTexture2DMipMap(Width, HeightPx, 1));
        }
        auto& Pixels = Mips[AtlasCacheMip].BulkData;
        void* Dest = Pixels.Lock(LOCK_READ_WRITE);
        if (AtlasCacheRow == 0)
        {
            Dest = Pixels.Realloc(Pitch * HeightPx);
        }
        const int64 CopyBytes = int64(Rows) * Pitch;
        if (!Dest || !File.ReadNext(static_cast<uint8*>(Dest) + int64(AtlasCacheRow) * Pitch, int32(CopyBytes)))
        {
            Pixels.Unlock();
            PreparedAtlasFile.Reset();
            for (FBridgeTerrainAtlasUpload& Staged : TerrainAtlases)
            {
                Staged = {};
            }
            AtlasCacheIndex = AtlasCacheMip = AtlasCacheRow = 0;
            AtlasCacheOffset = 0;
            bAtlasStaging = false;
            UE_LOG(LogTemp, Warning, TEXT("Minecraft terrain disk cache read failed scene=%u; falling back to rows."), SceneSerial);
            SetAtlasReply(EAtlasCacheStatus::Rejected);
            return true;
        }
        Pixels.Unlock();
        bDidWork = true;
        Budget -= int32(CopyBytes);
        AtlasCacheOffset += CopyBytes;
        AtlasCacheRow += Rows;
        if (AtlasCacheRow == HeightPx)
        {
            AtlasCacheRow = 0;
            Atlas.NextMip = ++AtlasCacheMip;
            if (AtlasCacheMip == File.Mips)
            {
                AtlasCacheMip = 0;
                ++AtlasCacheIndex;
            }
        }
    }
    if (AtlasCacheIndex == int32(ETerrainAtlas::Count))
    {
        PreparedAtlasFile.Reset();
        SetAtlasReply(EAtlasCacheStatus::Ready);
    }
    return true;
}

bool ABridgeViewer::ApplyAtlasUse(BridgeWire::FReader Reader, int32 Size)
{
    using namespace BridgeWire;
    if (Size != 4 || Reader.U32() != SceneSerial || AtlasReplyScene != SceneSerial ||
        AtlasReplyStatus != EAtlasCacheStatus::Ready || bAtlasUseDisk)
    {
        return false;
    }
    bAtlasUseDisk = true;
    bool bReuse = AtlasOfferIdentity == ReusableAtlasIdentity;
    if (bReuse)
    {
        for (int32 Index = 0; Index < UE_ARRAY_COUNT(TerrainAtlases); ++Index)
        {
            TerrainAtlases[Index] = ReusableTerrainAtlases[Index];
        }
        if (!BuildTerrainMaterials()) return false;
    }
    else
    {
        bAtlasStaging = false;
        if (!FinishTerrainAtlases()) return false;
    }
    UE_LOG(LogTemp, Display, TEXT("Minecraft terrain atlas %s scene=%u (no TCP pixels)."),
        bReuse ? TEXT("GPU reuse") : TEXT("local cache"), SceneSerial);
    return true;
}
