#pragma once

#include "CoreMinimal.h"
#include "BridgeWire.h"

// GameThread-only local disk atlas installation cursor. All dimensions,
// resource ownership, allocation/read failure handling, and time/byte
// budgets remain with the existing caller; only a successful read advances.
class FBridgeAtlasInstallCursor final
{
public:
    int32 GetIndex() const { return Index; }
    int32 GetMip() const { return Mip; }
    int32 GetRow() const { return Row; }
    int64 GetOffset() const { return Offset; }

    void Reset()
    {
        Index = Mip = Row = 0;
        Offset = 0;
    }

    bool IsComplete() const
    {
        return Index == int32(BridgeWire::ETerrainAtlas::Count);
    }

    // Returns the just-completed mip's one-past index (including MipCount
    // for the final mip), or INDEX_NONE if this read finished only rows.
    // The caller uses this exact value for the texture's NextMip.
    int32 AdvanceRows(int32 Rows, int32 Height, int32 MipCount, int64 CopyBytes)
    {
        checkSlow(!IsComplete() && Mip >= 0 && Mip < MipCount);
        checkSlow(Height > 0 && Row >= 0 && Row < Height);
        checkSlow(Rows > 0 && Rows <= Height - Row && CopyBytes > 0);
        Offset += CopyBytes;
        Row += Rows;
        if (Row != Height)
        {
            return INDEX_NONE;
        }
        Row = 0;
        const int32 CompletedNextMip = ++Mip;
        if (Mip == MipCount)
        {
            Mip = 0;
            ++Index;
        }
        return CompletedNextMip;
    }

private:
    int32 Index = 0;
    int32 Mip = 0;
    int32 Row = 0;
    int64 Offset = 0;
};

// Own the coherent scene/status pair appended to the existing Input message.
// Its encoding and bInputDirty remain at the existing caller.
class FBridgeAtlasReply final
{
public:
    void Set(uint32 InScene, BridgeWire::EAtlasCacheStatus InStatus)
    {
        Scene = InScene;
        Status = InStatus;
    }

    uint32 GetScene() const { return Scene; }
    BridgeWire::EAtlasCacheStatus GetStatus() const { return Status; }

    bool IsReadyFor(uint32 InScene) const
    {
        return Scene == InScene && Status == BridgeWire::EAtlasCacheStatus::Ready;
    }

private:
    uint32 Scene = 0;
    BridgeWire::EAtlasCacheStatus Status = BridgeWire::EAtlasCacheStatus::None;
};
