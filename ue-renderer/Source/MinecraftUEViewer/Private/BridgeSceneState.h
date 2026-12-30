#pragma once
#include <cstdint>

// Actual game-thread scene publication state. Wire serials retain their exact
// unsigned comparison semantics; the independent transition ledger is evidence,
// not a replacement protocol identity. Pending future environment is preserved
// across World transitions, and dropped at the original disconnect phase.
namespace BridgeSceneState
{
    template<class Environment, class Optional>
    class TSceneState
    {
    public:
        std::uint32_t Serial() const { return SceneSerial; }
        std::uint32_t Ready() const { return ReadyScene; }
        std::uint8_t FluidMaterials() const { return MaterialFlags; }
        void BeginWorld(std::uint32_t Serial, std::uint8_t FluidFlags = 0)
        {
            SceneSerial = Serial;
            MaterialFlags = FluidFlags;
            ReadyScene = 0;
        }
        void ResetIdentity() { SceneSerial = ReadyScene = 0; MaterialFlags = 0; }
        void MarkMeshesReceived() { bSceneMeshesReceived = true; }
        void ClearMeshes() { bSceneMeshesReceived = false; }
        template<class HasCamera, class PendingCount>
        bool PublishReady(HasCamera&& Camera, PendingCount&& Count)
        {
            if (ReadyScene != SceneSerial && bSceneMeshesReceived && Camera() && Count() == 0)
            {
                ReadyScene = SceneSerial;
                return true;
            }
            return false;
        }
        template<class Height, class Present>
        void ReceiveEnvironment(const Environment& Next, Height&& HasWorld, Present&& PresentNow)
        {
            if (Next.Scene == SceneSerial && HasWorld()) PresentNow(Next);
            else if (Next.Scene > SceneSerial && (!PendingEnvironment || Next.Scene >= PendingEnvironment->Scene))
                PendingEnvironment = Next;
        }
        template<class Height, class Present>
        void DrainEnvironment(Height&& HasWorld, Present&& PresentNow)
        {
            if (PendingEnvironment && PendingEnvironment->Scene <= SceneSerial)
            {
                if (PendingEnvironment->Scene == SceneSerial && HasWorld()) PresentNow(*PendingEnvironment);
                PendingEnvironment.Reset();
            }
        }
        void DropPendingEnvironment() { PendingEnvironment.Reset(); }
    private:
        std::uint8_t MaterialFlags = 0;
        std::uint32_t SceneSerial = 0;
        std::uint32_t ReadyScene = 0;
        bool bSceneMeshesReceived = false;
        Optional PendingEnvironment;
    };
}
