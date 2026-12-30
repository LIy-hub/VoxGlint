#pragma once
#include <cstdint>

// GT-published MC camera pose. No actor, component, socket, or scene ownership.
// Short const borrows are only valid within the current synchronous phase.
namespace BridgePresentation
{
    template<class Vector>
    class TCameraPose final
    {
    public:
        const Vector& Position() const { return Eye; }
        const Vector& Forward() const { return Direction; }
        std::int32_t Frames() const { return FrameCount; }
        void SetPosition(const Vector& Position) { Eye = Position; }
        void AddPosition(const Vector& Delta) { Eye += Delta; }
        void SetForward(const Vector& Forward) { Direction = Forward; }
        void SetPose(const Vector& Position, const Vector& Forward)
        {
            Eye = Position;
            Direction = Forward;
        }
        void RecordSample(bool bNewSample) { FrameCount += bNewSample; }
        void EnsureFirstFrame() { if (FrameCount == 0) ++FrameCount; }
        void ResetFrames() { FrameCount = 0; }
        void ResetPose() { Eye = Direction = Vector::ZeroVector; }

        // Shot path deliberately does NOT mutate the authoritative cached
        // sample, base pose/bob, local look, or player-view mode.
        template<class BeforePose, class Present>
        void ApplyShot(const Vector& Position, const Vector& Forward, BeforePose&& Before, Present&& PresentCamera)
        {
            Before();
            SetPose(Position, Forward);
            PresentCamera();
            EnsureFirstFrame();
        }
    private:
        Vector Eye = Vector::ZeroVector;
        Vector Direction = Vector::ZeroVector;
        std::int32_t FrameCount = 0;
    };

    // Synchronous pass-boundary owner calls, not a full scene transition.
    template<class Climate, class Exposure, class Water, class Aurora>
    void ResetShotEnvironment(float Clock, Climate& Weather, Exposure& Light, Water&& ResetWater, Aurora&& ResetAurora)
    {
        Weather.OverrideClock(Clock);
        Light.RequestSeed();
        ResetWater();
        ResetAurora();
    }
}
