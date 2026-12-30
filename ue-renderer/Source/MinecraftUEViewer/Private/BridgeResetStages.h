#pragma once
#include <cstdint>

// Per-transition diagnostic reset receipt, independent of Viewer and
// resource owners. It never blocks a real cleanup. Production lifecycle
// adapter records each completed request at its existing place.
namespace BridgeSceneTransition
{
    enum class EResetStage : std::uint8_t
    {
        ClearEntered, RasterBeforeEnvironment, EnvironmentEntered,
        MaterialHistoryInvalidated, EnvironmentExited, ClearExited
    };

    class FResetStages
    {
    public:
        void Begin() noexcept { Next=0; bValid=true; }
        bool Observe(EResetStage Stage) noexcept
        {
            if (!bValid || std::uint8_t(Stage)!=Next || Next>=Count)
            {
                bValid=false;return false;
            }
            ++Next;return true;
        }
        bool IsComplete() const noexcept { return bValid&&Next==Count; }
        bool IsValid() const noexcept { return bValid; }
    private:
        static constexpr std::uint8_t Count=6;
        std::uint8_t Next=0;
        bool bValid=false;
    };
}
