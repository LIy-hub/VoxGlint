#pragma once

#include "CoreMinimal.h"

namespace BridgeHdr
{
    struct FSettings
    {
        int32 Mode = 0;
        int32 PeakNits = 0;
        int32 PaperWhiteNits = 203;
        int32 UiNits = 203;
        int32 CalibrationRequest = 0;
    };

    struct FCalibration
    {
        bool bShow = false;
        float PeakNits = 0;
        float PaperWhiteNits = 0;
        float UiNits = 0;
    };

    // Called before frame generation negotiates its modes on the game thread.
    bool Update(const FSettings& Settings, double Now);
    FString Status();
    FCalibration GetCalibration();
    void RestoreUserSettings();
}
