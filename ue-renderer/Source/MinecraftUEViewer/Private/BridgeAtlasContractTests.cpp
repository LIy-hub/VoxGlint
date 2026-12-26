#include "BridgeAtlasCache.h"
#include "BridgeAtlasSampling.h"
#include "BridgeClipmapTextures.h"
#include "BridgeShmProtocol.h"
#include "BridgeWire.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "HAL/FileManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Misc/SecureHash.h"

namespace
{
    void AppendU8(TArray<uint8>& Out, uint8 Value)
    {
        Out.Add(Value);
    }

    void AppendU16BE(TArray<uint8>& Out, uint16 Value)
    {
        Out.Add(uint8((Value >> 8) & 0xFF));
        Out.Add(uint8(Value & 0xFF));
    }

    void AppendU32BE(TArray<uint8>& Out, uint32 Value)
    {
        Out.Add(uint8((Value >> 24) & 0xFF));
        Out.Add(uint8((Value >> 16) & 0xFF));
        Out.Add(uint8((Value >> 8) & 0xFF));
        Out.Add(uint8(Value & 0xFF));
    }

    void AppendAscii(TArray<uint8>& Out, const char* Text)
    {
        const int32 Len = FCStringAnsi::Strlen(Text);
        for (int32 i = 0; i < Len; ++i)
        {
            Out.Add(uint8(Text[i]));
        }
    }

    void AppendRectBE(TArray<uint8>& Out, uint16 X, uint16 Y, uint16 W, uint16 H)
    {
        AppendU16BE(Out, X);
        AppendU16BE(Out, Y);
        AppendU16BE(Out, W);
        AppendU16BE(Out, H);
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeAtlasSamplingContract,
    "MinecraftUEViewer.Atlas.Sampling",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBridgeAtlasSamplingContract::RunTest(const FString&)
{
    using namespace BridgeAtlasSampling;
    constexpr int32 Edge = 16384;
    for (int32 X = 0; X < Edge; ++X)
    {
        const float Center = (X + 0.5f) / Edge;
        const float Lo = float(EncodeAtlasUV(float(X) / Edge, Center)) / 65535.0f;
        const float Hi = float(EncodeAtlasUV(float(X + 1) / Edge, Center)) / 65535.0f;
        if (!(Lo * Edge >= X && Lo < Hi && Hi * Edge < X + 1))
        {
            AddError(FString::Printf(TEXT("UNORM16 escaped texel %d on a 16K atlas"), X));
            return false;
        }
    }
    TArray<FSpriteBox> Cells;
    bool bCoarse = false;
    TArray<FIntRect> Sprites{{384,208,400,224}, {400,208,416,224}, {0,0,128,64}};
    FIntPoint Grid = BuildLookup({1024,512}, Sprites, Cells, bCoarse);
    TestTrue(TEXT("Aligned lookup"), Grid == FIntPoint(64,32) && !bCoarse);
    if (Grid != FIntPoint(64,32)) return false;
    TestTrue(TEXT("Adjacent end stone and fire have separate regions"),
        Cells[13 * 64 + 24].X1 == 400 && Cells[13 * 64 + 25].X0 == 400);
    TestTrue(TEXT("Large sprite keeps its internal texel boundaries filterable"),
        Cells[0].X1 == 128 && Cells[3 * 64 + 7].X0 == 0 && Cells[3 * 64 + 7].Y1 == 64);
    Sprites = {{0,0,13,16}, {13,0,Edge,16}};
    Grid = BuildLookup({Edge,16}, Sprites, Cells, bCoarse);
    TestTrue(TEXT("Mixed cells have no borrowed rectangle"),
        bCoarse && Grid == FIntPoint(2048,1) && Cells[0].X1 == 13 && Cells[1].X1 == 0 && Cells[2].X0 == 13);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeAtlasSpriteBoundsContract,
    "MinecraftUEViewer.Atlas.SpriteBounds",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBridgeAtlasSpriteBoundsContract::RunTest(const FString&)
{
    using namespace BridgeWire;
    TestEqual(TEXT("AtlasSpriteBounds message"), int32(EMessage::AtlasSpriteBounds), 58);
    TestEqual(TEXT("AtlasSpriteBounds capability"), BridgeShm::CapAtlasSpriteBounds, 1ull << 33);
    TestEqual(TEXT("Sprite count fits one transport frame"), MaxAtlasSprites, 131069);

    constexpr uint32 Scene = 0x81234567u;
    const auto Header = [](uint16 Width, uint16 Height, uint16 Mips, uint32 Count)
    {
        TArray<uint8> Bytes;
        AppendU32BE(Bytes, Scene);
        AppendU16BE(Bytes, Width);
        AppendU16BE(Bytes, Height);
        AppendU16BE(Bytes, Mips);
        AppendU16BE(Bytes, 0);
        AppendU32BE(Bytes, Count);
        return Bytes;
    };
    FIntPoint Size = FIntPoint::ZeroValue;
    int32 Mips = 0;
    TArray<FIntRect> Bounds;
    const auto Decode = [&](const TArray<uint8>& Bytes)
    {
        return DecodeAtlasSpriteBounds(FReader{Bytes.GetData()}, Bytes.Num(), Scene, Size, Mips, Bounds);
    };

    // Unsorted rectangles touch on X and Y. The last one includes the final atlas texel.
    auto Valid = Header(1024, 512, 5, 4);
    AppendRectBE(Valid, 400, 208, 416, 224);
    AppendRectBE(Valid, 384, 224, 416, 240);
    AppendRectBE(Valid, 384, 208, 400, 224);
    AppendRectBE(Valid, 992, 480, 1024, 512);
    TestTrue(TEXT("Accept adjacent half-open rectangles"), Decode(Valid));
    TestTrue(TEXT("Preserve export dimensions and mip count"), Size == FIntPoint(1024, 512) && Mips == 5);
    TestTrue(TEXT("Preserve packet order and exclusive upper limits"), Bounds.Num() == 4 &&
        Bounds[0] == FIntRect(400, 208, 416, 224) && Bounds[3] == FIntRect(992, 480, 1024, 512));
    const TArray<FIntRect> Previous = Bounds;
    TestFalse(TEXT("Reject a different scene"), DecodeAtlasSpriteBounds(FReader{Valid.GetData()},
        Valid.Num(), Scene + 1, Size, Mips, Bounds));
    for (int32 N = 0; N < Valid.Num(); ++N)
    {
        TestFalse(TEXT("Reject a truncated frame"), DecodeAtlasSpriteBounds(FReader{Valid.GetData()},
            N, Scene, Size, Mips, Bounds));
    }
    auto Invalid = Valid;
    Invalid.Add(0);
    TestFalse(TEXT("Reject trailing bytes"), Decode(Invalid));
    Invalid = Valid;
    Invalid[11] = 1;
    TestFalse(TEXT("Reject nonzero reserved word"), Decode(Invalid));
    TestFalse(TEXT("Reject empty layout"), Decode(Header(16, 16, 1, 0)));
    TestFalse(TEXT("Reject oversized count without overflowing"), Decode(Header(16, 16, 1, MAX_uint32)));
    Invalid = Header(16385, 8, 1, 1);
    AppendRectBE(Invalid, 0, 0, 8, 8);
    TestFalse(TEXT("Reject oversized dimensions"), Decode(Invalid));
    Invalid = Header(16, 8, 5, 1);
    AppendRectBE(Invalid, 0, 0, 8, 8);
    TestFalse(TEXT("Reject zero-sized final mip"), Decode(Invalid));

    const auto Pair = [&](uint16 X0, uint16 Y0, uint16 X1, uint16 Y1)
    {
        auto Bytes = Header(64, 64, 1, 2);
        AppendRectBE(Bytes, 16, 16, 48, 48);
        AppendRectBE(Bytes, X0, Y0, X1, Y1);
        return Decode(Bytes);
    };
    TestFalse(TEXT("Reject empty rectangle"), Pair(0, 0, 0, 1));
    TestFalse(TEXT("Reject reversed bounds"), Pair(0, 16, 1, 8));
    TestFalse(TEXT("Reject out-of-range rectangle"), Pair(48, 0, 65, 1));
    TestFalse(TEXT("Reject duplicate rectangle"), Pair(16, 16, 48, 48));
    TestFalse(TEXT("Reject nested rectangle"), Pair(31, 20, 33, 24));
    TestFalse(TEXT("Reject one-texel overlap"), Pair(47, 47, 64, 64));
    TestFalse(TEXT("Reject crossing rectangles"), Pair(0, 31, 64, 33));
    TestTrue(TEXT("Rejected packets do not change the last decoded layout"),
        Size == FIntPoint(1024, 512) && Mips == 5 && Bounds == Previous);

    auto Largest = Header(16384, 16384, 1, MaxAtlasSprites);
    for (int32 I = 0; I < MaxAtlasSprites; ++I)
    {
        const int32 X = I % 16384, Y = I / 16384;
        AppendRectBE(Largest, uint16(X), uint16(Y), uint16(X + 1), uint16(Y + 1));
    }
    TestTrue(TEXT("Accept the largest supported frame"), Largest.Num() + 1 <= MaxFrame &&
        Decode(Largest) && Bounds.Num() == MaxAtlasSprites);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBridgeExtendedResourcePackContract,
    "MinecraftUEViewer.Atlas.ExtendedResourcePackContract",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBridgeExtendedResourcePackContract::RunTest(const FString&)
{
    // 1. Extended wire & SHM capability constants.
    TestEqual(TEXT("MaxAtlasEdge"), BridgeWire::MaxAtlasEdge, 16384);
    TestEqual(TEXT("MaxAtlasMips"), BridgeWire::MaxAtlasMips, 15);
    TestEqual(TEXT("MaxDynamicTextures"), BridgeWire::MaxDynamicTextures, 2048);
    TestEqual(TEXT("MaxDynamicTexturePixels"), BridgeWire::MaxDynamicTexturePixels, 64ll * 1024ll * 1024ll);
    TestEqual(TEXT("MaxDynamicScenePixels"), BridgeWire::MaxDynamicScenePixels, 256ll * 1024ll * 1024ll);
    TestEqual(TEXT("CapExtendedAtlas"), BridgeShm::CapExtendedAtlas, 1ull << 22);

    // 2. Clipmap texture registry supports 16384x16384 atlases and rejects 16385+.
    {
        TArray<uint8> ValidPacket;
        AppendU32BE(ValidPacket, 16384u);
        AppendU32BE(ValidPacket, 16384u);
        AppendU16BE(ValidPacket, 1u);
        const char* StoneKey = "minecraft:stone";
        AppendU16BE(ValidPacket, uint16(FCStringAnsi::Strlen(StoneKey)));
        AppendAscii(ValidPacket, StoneKey);
        AppendRectBE(ValidPacket, 16368u, 16368u, 16u, 16u);
        AppendRectBE(ValidPacket, 0u, 0u, 0u, 0u);
        AppendRectBE(ValidPacket, 0u, 0u, 0u, 0u);
        AppendRectBE(ValidPacket, 0u, 0u, 0u, 0u);
        AppendU8(ValidPacket, 0u);
        AppendU8(ValidPacket, 0u);

        FBridgeClipmapTextureRegistry Registry;
        TestTrue(TEXT("Clipmap accepts 16384x16384 atlas packet"),
            Registry.ParsePacket(BridgeWire::FReader{ValidPacket.GetData()}, ValidPacket.Num()));
        TestEqual(TEXT("Clipmap AtlasWidth"), Registry.GetAtlasWidth(), 16384);
        TestEqual(TEXT("Clipmap AtlasHeight"), Registry.GetAtlasHeight(), 16384);
        TestEqual(TEXT("Clipmap EntryCount"), Registry.GetEntryCount(), 1);

        TArray<uint8> OversizedPacket;
        AppendU32BE(OversizedPacket, 16385u);
        AppendU32BE(OversizedPacket, 16u);
        AppendU16BE(OversizedPacket, 0u);
        TestFalse(TEXT("Clipmap rejects 16385-wide atlas packet"),
            Registry.ParsePacket(BridgeWire::FReader{OversizedPacket.GetData()}, OversizedPacket.Num()));
    }

    // 3. Streaming .mcat disk cache verification & bounds checks.
    {
        FString TempRoot = FPaths::ConvertRelativePathToFull(FPaths::Combine(
            FPaths::ProjectIntermediateDir(),
            TEXT("AtlasContractTest_") + FGuid::NewGuid().ToString(EGuidFormats::Digits)));
        FPaths::MakePlatformFilename(TempRoot);
        FString CacheRoot = FPaths::Combine(TempRoot, TEXT("minecraftue-atlas-cache"));
        FPaths::MakePlatformFilename(CacheRoot);
        ON_SCOPE_EXIT
        {
            IFileManager::Get().DeleteDirectory(*TempRoot, false, true);
        };
        TestTrue(TEXT("Create temp atlas cache directory"), IFileManager::Get().MakeDirectory(*CacheRoot, true));

        constexpr int32 Width = 16;
        constexpr int32 Height = 8;
        constexpr int32 Mips = 2;
        constexpr int32 KeyBytes = 32;
        constexpr int32 HashBytes = 20;
        const int64 SingleAtlasBytes = (int64(Width) * Height + int64(Width >> 1) * (Height >> 1)) * 4ll;
        const int64 TotalPixelBytes = SingleAtlasBytes * int64(BridgeWire::ETerrainAtlas::Count);

        TArray<uint8> Pixels;
        Pixels.SetNumUninitialized(int32(TotalPixelBytes));
        for (int32 i = 0; i < Pixels.Num(); ++i)
        {
            Pixels[i] = uint8((i * 131 + 17) & 0xFF);
        }

        TArray<uint8> Key;
        Key.SetNumUninitialized(KeyBytes);
        for (int32 i = 0; i < KeyBytes; ++i)
        {
            Key[i] = uint8(0xA0 + i);
        }

        uint8 Hash[HashBytes]{};
        FSHA1::HashBuffer(Pixels.GetData(), uint64(Pixels.Num()), Hash);

        TArray<uint8> Reference;
        Reference.Append(Key);
        Reference.Append(Hash, HashBytes);

        TArray<uint8> DiskFile;
        AppendU32BE(DiskFile, 0x4d434154u);
        AppendU32BE(DiskFile, 1u);
        AppendU16BE(DiskFile, uint16(Width));
        AppendU16BE(DiskFile, uint16(Height));
        AppendU16BE(DiskFile, uint16(Mips));
        AppendU16BE(DiskFile, 0u);
        DiskFile.Append(Key);
        DiskFile.Append(Hash, HashBytes);
        DiskFile.Append(Pixels);

        const FString KeyHex = FString::FromHexBlob(Key.GetData(), Key.Num()).ToLower();
        const FString CacheFilePath = FPaths::Combine(CacheRoot, KeyHex + TEXT(".mcat"));
        TestTrue(TEXT("Write synthetic .mcat file"), FFileHelper::SaveArrayToFile(DiskFile, *CacheFilePath));

        const FThreadSafeBool Cancelled(false);
        const FThreadSafeBool AlreadyCancelled(true);
        TestFalse(TEXT("Cancelled atlas read returns no pixels"),
            BridgeAtlasCache::LoadAtlasFile(CacheRoot, KeyHex, Reference, AlreadyCancelled).IsValid());
        TestFalse(TEXT("Only the reference key can identify the local atlas"),
            BridgeAtlasCache::LoadAtlasFile(CacheRoot, TEXT("different"), Reference, Cancelled).IsValid());
        TArray<uint8> TruncatedReference;
        TruncatedReference.Append(Key);
        TestFalse(TEXT("LoadAtlasFile rejects truncated 32-byte reference"),
            BridgeAtlasCache::LoadAtlasFile(CacheRoot, KeyHex, TruncatedReference, Cancelled).IsValid());

        TArray<uint8> OversizedReference(Reference);
        OversizedReference.Add(0);
        TestFalse(TEXT("LoadAtlasFile rejects oversized 53-byte reference"),
            BridgeAtlasCache::LoadAtlasFile(CacheRoot, KeyHex, OversizedReference, Cancelled).IsValid());

        {
            TUniquePtr<FBridgeAtlasFile> Loaded = BridgeAtlasCache::LoadAtlasFile(CacheRoot, KeyHex, Reference, Cancelled);
            if (!Loaded)
            {
                AddError(FString::Printf(TEXT("LoadAtlasFile returned null for CacheRoot='%s' File='%s' (DirExists=%d FileExists=%d FileSize=%lld)"),
                    *CacheRoot, *CacheFilePath,
                    IFileManager::Get().DirectoryExists(*CacheRoot) ? 1 : 0,
                    IFileManager::Get().FileExists(*CacheFilePath) ? 1 : 0,
                    IFileManager::Get().FileSize(*CacheFilePath)));
            }
            TestTrue(TEXT("LoadAtlasFile opens valid .mcat"), Loaded.IsValid());
            if (Loaded)
            {
                TestEqual(TEXT("Loaded Width"), Loaded->Width, Width);
                TestEqual(TEXT("Loaded Height"), Loaded->Height, Height);
                TestEqual(TEXT("Loaded Mips"), Loaded->Mips, Mips);
                TestEqual(TEXT("Loaded TotalBytes"), Loaded->TotalBytes, TotalPixelBytes);

                TArray<uint8> ReadBack;
                ReadBack.SetNumUninitialized(int32(TotalPixelBytes));
                int32 Offset = 0;
                bool bReadOk = true;
                while (Offset < ReadBack.Num())
                {
                    const int32 Chunk = FMath::Min(257, ReadBack.Num() - Offset);
                    if (!Loaded->ReadNext(ReadBack.GetData() + Offset, Chunk))
                    {
                        bReadOk = false;
                        break;
                    }
                    Offset += Chunk;
                }
                TestTrue(TEXT("ReadNext streams full pixel payload in unaligned chunks"), bReadOk);
                TestEqual(TEXT("Streamed pixel payload matches disk"),
                    FMemory::Memcmp(ReadBack.GetData(), Pixels.GetData(), Pixels.Num()), 0);
            }
        }

        // Tamper 1 pixel byte after closing the handle and verify SHA-1 rejection.
        DiskFile.Last() ^= 0x01u;
        TestTrue(TEXT("Overwrite tampered .mcat file"), FFileHelper::SaveArrayToFile(DiskFile, *CacheFilePath));
        TestFalse(TEXT("LoadAtlasFile rejects tampered .mcat payload"),
            BridgeAtlasCache::LoadAtlasFile(CacheRoot, KeyHex, Reference, Cancelled).IsValid());
    }

    return true;
}
#endif
