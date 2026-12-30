#pragma once

#if !UE_BUILD_SHIPPING
#include "CoreMinimal.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "Misc/FileHelper.h"

// Development-only replay. Both input transforms and the capture gate use the
// frame ID that UE copies to FSceneViewFamily, never the wall or simulation clock.
namespace BridgeGlassMotion
{
    enum class EMode : uint8 { Off, Still, Lights, Camera };

    inline EMode Mode()
    {
        static const EMode Value = []
        {
            FString Name;
            if (!FParse::Value(FCommandLine::Get(), TEXT("BridgeGlassMotion="), Name)) return EMode::Off;
            if (Name == TEXT("still")) return EMode::Still;
            if (Name == TEXT("lights")) return EMode::Lights;
            if (Name == TEXT("camera")) return EMode::Camera;
            UE_LOG(LogTemp, Fatal, TEXT("Unknown -BridgeGlassMotion=%s, expected still, lights or camera"), *Name);
            return EMode::Off;
        }();
        // A single process can replay multiple scenarios. Read at most once
        // per GT frame so camera, lamps and capture all use the same mode.
        static const FString Script = []
        {
            FString Path;
            FParse::Value(FCommandLine::Get(), TEXT("BridgeGlassReplay="), Path);
            return Path;
        }();
        // Capture logging on the render thread only needs the launch flag.
        if (!IsInGameThread() || Script.IsEmpty()) return Value;
        static uint64 Frame = MAX_uint64;
        static FString Previous;
        static EMode Current = Value;
        if (Frame != GFrameCounter)
        {
            Frame = GFrameCounter;
            FString S;
            if (FFileHelper::LoadFileToString(S, *Script) && S != Previous)
            {
                Current = S.StartsWith(TEXT("lights ")) ? EMode::Lights :
                    S.StartsWith(TEXT("camera ")) ? EMode::Camera : EMode::Still;
                Previous = S;
                UE_LOG(LogTemp,Display,TEXT("GlassReplay frame=%llu mode=%s"),Frame,*S);
            }
        }
        return Current;
    }

    constexpr int32 Period = 24;

    inline int32 Phase()
    {
        return int32(GFrameCounter % Period);
    }

    // Triangle wave in Minecraft X, one eighth of a block every rendered
    // frame, including the two turnarounds. No stationary duplicate samples.
    inline double OffsetX()
    {
        return (6 - FMath::Abs((Phase() + 6) % Period - 12)) * 0.125;
    }
}
#endif
