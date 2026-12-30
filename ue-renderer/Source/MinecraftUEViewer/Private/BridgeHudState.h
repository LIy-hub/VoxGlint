#pragma once
#include <cstdint>
#include <limits>

// Pure HUD lease and presentation state. No Viewer, UObject, RHI, SHM handle
// or callbacks retained here. The host schedules resource work at old phases.
namespace BridgePresentation
{
    struct FHudSize { std::int32_t X=0,Y=0; };
    struct FHudNotice
    {
        std::int32_t Slot=-1;
        FHudSize Size{};
        std::uint32_t Generation=0;
        bool bOpaque=false;
    };
    struct FHudTiming { std::uint64_t Key=0,Detail=0,Counter=0; };
    class FCpuHudState
    {
    public:
        bool CanAccept(std::int32_t Slot, std::int32_t SlotCount) const noexcept
        {
            return Slot>=0 && Slot<SlotCount && Slot<8 && Slot!=Pending.Slot && !(Released & (1u<<Slot));
        }
        FHudNotice GetPending() const noexcept { return Pending; }
        bool HasPending() const noexcept { return Pending.Slot!=-1; }
        FHudTiming GetPendingTiming() const noexcept { return PendingTiming; }
        FHudTiming GetUploadedTiming() const noexcept { return UploadedTiming; }
        std::uint8_t GetReleased() const noexcept { return Released; }
        void ClearReleased() noexcept { Released=0; }
        void RestoreUnsentRelease(std::uint8_t Mask) noexcept { Released|=Mask; }
        bool IsOpaque() const noexcept { return bOpaque; }
        void SetOpaque(bool Value) noexcept { bOpaque=Value; }
        std::uint32_t GetTextureGeneration() const noexcept { return TextureGeneration; }
        std::int32_t GetFrames() const noexcept { return Frames; }
        double GetReadbackMs() const noexcept { return ReadbackMs; }
        double GetUploadMs() const noexcept { return UploadMs; }
        void ReleaseNotice(std::int32_t Slot) noexcept
        {
            if (Slot>=0 && Slot<8) Released|=std::uint8_t(1u<<Slot);
        }
        // Superseding or upload-copy completion releases exactly the current
        // pending slot. Its descriptor remains available for upload commit.
        void ReleasePending() noexcept { ReleaseNotice(Pending.Slot);Pending.Slot=-1; }
        void SetNotice(FHudNotice Notice, std::uint32_t ReadbackMicros) noexcept
        {
            Pending=Notice; ReadbackMs=ReadbackMicros/1000.0; PendingTiming.Counter=0;
        }
        void SetPendingTiming(FHudTiming Timing) noexcept { PendingTiming=Timing; }
        void ClearPendingTiming() noexcept { PendingTiming.Counter=0; }
        void ClearUploadedTiming() noexcept { UploadedTiming.Counter=0; }
        void CommitTextureGeneration() noexcept { TextureGeneration=Pending.Generation; }
        void RecordUploadMs(double Milliseconds) noexcept { UploadMs=Milliseconds; }
        void PromoteTiming() noexcept { UploadedTiming=PendingTiming;PendingTiming.Counter=0; }
        void CountUpload() noexcept { ++Frames; }
        void ResetSlots() noexcept { Released=0;Pending.Slot=-1; }
        void ResetGenerations() noexcept { Pending.Generation=TextureGeneration=0; }
        void ResetCounters() noexcept { PendingTiming.Counter=UploadedTiming.Counter=0; }
        void ResetMeasurements() noexcept { LastTraceFrames=0;ReadbackMs=UploadMs=0; }
        void ResetFrames() noexcept { Frames=0; }
        double SampleTraceFps(double Previous,double Now) noexcept
        {
            const double Fps=Previous==0?0:(Frames-LastTraceFrames)/(Now-Previous);
            LastTraceFrames=Frames;return Fps;
        }
    private:
        FHudNotice Pending{};
        FHudTiming PendingTiming{},UploadedTiming{};
        std::uint8_t Released=0;
        bool bOpaque=false;
        std::uint32_t TextureGeneration=0;
        std::int32_t Frames=0,LastTraceFrames=0;
        double ReadbackMs=0,UploadMs=0;
    };

    class FGpuHudPresentation
    {
    public:
        struct FSelection { std::int32_t Slot=-1; std::uint64_t Sequence=0; };
        FSelection GetDisplayed() const noexcept { return Displayed; }
        std::uint64_t GetLastDrawn() const noexcept { return LastDrawn; }
        std::uint64_t GetComposited() const noexcept { return Composited; }
        static void Consider(FSelection& Candidate,std::int32_t Slot,std::uint64_t Sequence) noexcept
        {
            if (Sequence>Candidate.Sequence) Candidate={Slot,Sequence};
        }
        void CommitSelection(FSelection Candidate) noexcept { Displayed=Candidate; }
        bool RecordDraw() noexcept
        {
            if (LastDrawn==Displayed.Sequence) return false;
            LastDrawn=Displayed.Sequence; ++Composited; return true;
        }
    private:
        FSelection Displayed{};
        std::uint64_t LastDrawn=0,Composited=0;
    };

    // One GPU slot owns retirement/producer-release ledger. Actual fence and
    // mailbox operations remain in the existing D3D pool owner.
    class FGpuHudSlotState
    {
    public:
        std::uint64_t GetRetiring() const noexcept { return Retiring; }
        std::uint64_t GetReleased() const noexcept { return Released; }
        bool ReleaseCompleted(std::uint64_t Completed) noexcept
        {
            if (Completed==(std::numeric_limits<std::uint64_t>::max)()) return false;
            if (Retiring>Released && Completed>=2*Retiring) { Released=Retiring;return true; }
            return false;
        }
        bool IsReady(std::uint64_t Sequence,std::uint64_t Completed) const noexcept
        {
            return Completed!=(std::numeric_limits<std::uint64_t>::max)() && Sequence>Retiring &&
                Sequence<=(std::numeric_limits<std::uint64_t>::max)()/2 && Completed>=2*Sequence-1;
        }
        std::uint64_t Retire(std::uint64_t Sequence) noexcept { Retiring=Sequence;return 2*Retiring; }
    private:
        std::uint64_t Retiring=0,Released=0;
    };
}
