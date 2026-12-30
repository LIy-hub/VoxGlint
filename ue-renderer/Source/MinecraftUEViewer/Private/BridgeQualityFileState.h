#pragma once

// File read/receipt scheduling: the caller performs actual file reads and
// writes at the original locations. No read or write is performed speculatively.
namespace BridgeQualityPolicy
{
    template<class Stamp>
    class TFilePollState
    {
    public:
        bool Begin(double Now)
        {
            if (Now < NextRead) return false;
            NextRead = Now + 0.10;
            return true;
        }

        bool Observe(double Now, bool bReadSettings, const Stamp& QualityStamp, const Stamp& DetailsStamp)
        {
            bReadSettings = bReadSettings || Now >= NextContentRead ||
                QualityStamp != LastQualityStamp || DetailsStamp != LastDetailsStamp;
            LastQualityStamp = QualityStamp;
            LastDetailsStamp = DetailsStamp;
            return bReadSettings;
        }

        void CompleteRead(double Now, bool bRetryRead)
        {
            NextContentRead = bRetryRead ? Now : Now + 1.0;
        }

    private:
        double NextRead = 0;
        double NextContentRead = 0;
        Stamp LastQualityStamp;
        Stamp LastDetailsStamp;
    };

    template<class Scene, class Text>
    class TEffectiveStatusState
    {
    public:
        bool Due(double Now) const { return bDirty && Now >= NextStatusWrite; }
        void MarkDirty() { bDirty = true; }
        void MarkImmediate() { bDirty = true; NextStatusWrite = 0; }
        void BeginReport() { bDirty = false; }
        void CompleteWrite(double Now, bool bSuccess)
        {
            bDirty = !bSuccess;
            NextStatusWrite = Now + 1.0;
        }
        void SetAtlas(Text Value) { AtlasReport = static_cast<Text&&>(Value); MarkDirty(); }
        void SetScene(const Scene& Value)
        {
            if (SceneStatus != Value)
            {
                SceneStatus = Value;
                MarkDirty();
            }
        }
        const Scene& GetScene() const { return SceneStatus; }
        const Text& GetAtlas() const { return AtlasReport; }
        template<class Write>
        void EnsurePhotoDirectory(Write&& Writer)
        {
            if (!bWrotePhotoDir) bWrotePhotoDir = Writer();
        }
    private:
        double NextStatusWrite = 0;
        bool bDirty = false;
        bool bWrotePhotoDir = false;
        Scene SceneStatus{};
        Text AtlasReport;
    };
}
