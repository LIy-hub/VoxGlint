#pragma once

#include "CoreMinimal.h"
#include "BridgeDynamic.h"
#include "BridgeWire.h"
#include "Templates/Function.h"

// CPU-only scene state. The reflected asset owner separately keeps UE assets
// alive. All operations are GT synchronous; no GPU completion is inferred.
namespace BridgeDynamic
{
    class FSceneState final
    {
    public:
        const FSpace& ReadSpace(int32 Space) const { return Spaces[Space]; }
        // Synchronous scoped presentation borrow; rendering algorithms still
        // produce their existing per-space pose and draw state.
        FSpace& PresentSpace(int32 Space) { return Spaces[Space]; }

        bool CanAddMesh(int32 Space, uint32 Id, int32 Count, int32 InstanceLimit, int32 VertexLimit) const;
        void AddMesh(int32 Space, uint32 Id, FMesh Mesh, int32 Count);
        void ReplaceBatch(int32 Space, FBatch Batch, const TSet<uint32>& Referenced,
            TFunctionRef<void(const FBatch&, const FBatch*)> Notify);
        void ForEachSpace(TFunctionRef<void(const FSpace&)> Visit) const;
        bool AnySpaceUsesTexture(uint32 Id, TFunctionRef<bool(uint64, uint32)> UsesTexture) const;

        enum class ETextureRows : uint8 { Rejected, Progress, Complete };
        bool AbortTexture(uint32 Id);
        ETextureRows AppendTextureRows(uint32 Id, int32 Width, int32 Height, int32 First,
            int32 Rows, int64 RowBytes, const uint8* Pixels, int64 OldPixels, int64 MaxScenePixels);
        const FTextureUpload& CompletedTexture() const { return Upload; }
        TArray<uint8> MoveUploadPixels() { return MoveTemp(Upload.Pixels); }
        void FinishTexture() { Upload = {}; }
        void DiscardUploadIf(uint32 Id) { if (Upload.Id == Id) Upload = {}; }
        void RecordTextureReplacement(int64 PixelCount, int64 OldPixels) { TexturePixels += PixelCount - OldPixels; }
        void RecordTextureEviction(int64 Pixels) { TexturePixels -= Pixels; }
        int64 GetTexturePixels() const { return TexturePixels; }
        void Reset();

    private:
        FSpace Spaces[BridgeWire::DynamicSpaceCount];
        FTextureUpload Upload;
        int64 TexturePixels = 0;
    };
}
