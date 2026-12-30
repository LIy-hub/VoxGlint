#include "BridgeDynamicSceneState.h"

namespace BridgeDynamic
{
    bool FSceneState::CanAddMesh(int32 Space, uint32 Id, int32 Count, int32 InstanceLimit, int32 VertexLimit) const
    {
        const FSpace& State = ReadSpace(Space);
        return !State.Meshes.Contains(Id) && State.Meshes.Num() < 2 * InstanceLimit &&
            State.ResidentVertices + Count <= 2 * VertexLimit;
    }

    void FSceneState::AddMesh(int32 Space, uint32 Id, FMesh Mesh, int32 Count)
    {
        FSpace& State = PresentSpace(Space);
        State.Meshes.Add(Id, MoveTemp(Mesh));
        State.ResidentVertices += Count;
        ++State.MeshFrames;
    }

    void FSceneState::ReplaceBatch(int32 Space, FBatch Batch, const TSet<uint32>& Referenced,
        TFunctionRef<void(const FBatch&, const FBatch*)> Notify)
    {
        FSpace& State = PresentSpace(Space);
        // Only a complete, prevalidated snapshot retires older mesh data.
        for (auto It = State.Meshes.CreateIterator(); It; ++It)
        {
            if (!Referenced.Contains(It.Key()))
            {
                State.ResidentVertices -= It.Value().Vertices.Num();
                It.RemoveCurrent();
            }
        }
        Notify(Batch, State.Pending ? &*State.Pending : nullptr);
        State.Pending.Emplace(MoveTemp(Batch));
        ++State.BatchFrames;
    }

    void FSceneState::ForEachSpace(TFunctionRef<void(const FSpace&)> Visit) const
    {
        for (const FSpace& State : Spaces) Visit(State);
    }

    bool FSceneState::AnySpaceUsesTexture(uint32 Id, TFunctionRef<bool(uint64, uint32)> UsesTexture) const
    {
        for (const FSpace& State : Spaces)
        {
            for (const auto& Mesh : State.Meshes)
            {
                if (UsesTexture(Mesh.Value.MaterialKey, Id)) return true;
            }
        }
        return false;
    }

    bool FSceneState::AbortTexture(uint32 Id)
    {
        if (Upload.Id != 0 && Upload.Id != Id) return false;
        Upload = {};
        return true;
    }

    FSceneState::ETextureRows FSceneState::AppendTextureRows(uint32 Id, int32 Width, int32 Height, int32 First,
        int32 Rows, int64 RowBytes, const uint8* Pixels, int64 OldPixels, int64 MaxScenePixels)
    {
        // Wire dimensions/ranges/packet length have already been validated.
        const int64 PixelCount = int64(Width) * Height;
        if (First == 0)
        {
            if (Upload.Id != 0 || TexturePixels - OldPixels + PixelCount > MaxScenePixels)
            {
                return ETextureRows::Rejected;
            }
            Upload.Id = Id;
            Upload.Width = Width;
            Upload.Height = Height;
            Upload.NextRow = 0;
            Upload.Pixels.SetNumUninitialized(int32(PixelCount * 4));
        }
        if (Id != Upload.Id || Width != Upload.Width || Height != Upload.Height || First != Upload.NextRow)
        {
            return ETextureRows::Rejected;
        }
        FMemory::Memcpy(Upload.Pixels.GetData() + int64(First) * Width * 4, Pixels, RowBytes);
        Upload.NextRow += Rows;
        return Upload.NextRow == Height ? ETextureRows::Complete : ETextureRows::Progress;
    }

    void FSceneState::Reset()
    {
        TexturePixels = 0;
        Upload = {};
        for (FSpace& State : Spaces) State = {};
    }
}
