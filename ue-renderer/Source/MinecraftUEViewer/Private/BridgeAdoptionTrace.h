#pragma once

#include "CoreMinimal.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"

// Opt in separately from regular tracing. Only report component lifetime edges
// on the game thread, not every animation sample or a claim of display completion.
namespace BridgeAdoptionTrace
{
    inline void Record(uint32 Scene, const TCHAR* Kind, uint32 Id, const TCHAR* Action)
    {
        static const bool bEnabled = FParse::Param(FCommandLine::Get(), TEXT("BridgeTraceAdoption"));
        if (bEnabled)
        {
            UE_LOG(LogTemp, Display, TEXT("VoxGlint adoption scene=%u kind=%s id=%u action=%s frame=%llu"),
                Scene, Kind, Id, Action, static_cast<unsigned long long>(GFrameCounter));
        }
    }
}
