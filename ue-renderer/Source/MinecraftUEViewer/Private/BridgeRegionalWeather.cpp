#include "BridgeRegionalWeather.h"
#include "BridgeEnvironmentLog.h"
#include "HAL/IConsoleManager.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"

namespace BridgeRegionalWeather
{
    namespace
    {
        bool SelectCyclone(const FString& Value, EConsoleVariableFlags Priority)
        {
            static const TCHAR* Names[] = {TEXT("auto"), TEXT("off"), TEXT("depression"),
                TEXT("typhoon"), TEXT("mature"), TEXT("decay")};
            for (int32 I = 0; I < UE_ARRAY_COUNT(Names); ++I)
            {
                if (!Value.Equals(Names[I], ESearchCase::IgnoreCase)) continue;
                if (auto* Variable = IConsoleManager::Get().FindConsoleVariable(TEXT("mcue.Weather.Cyclone")))
                {
                    Variable->Set(I - 1, Priority);
                    return true;
                }
            }
            return false;
        }

        void StartupToggle(const TCHAR* Args, const TCHAR* Argument, const TCHAR* Variable)
        {
            FString Value;
            if (!FParse::Value(Args, Argument, Value) || (Value != TEXT("0") && Value != TEXT("1"))) return;
            if (auto* Setting = IConsoleManager::Get().FindConsoleVariable(Variable))
                Setting->Set(Value == TEXT("1") ? 1 : 0, ECVF_SetByCommandline);
        }

        void Report(const FControls& Selection)
        {
            UE_LOG(LogMinecraftBridgeEnvironment, Display,
                TEXT("RegionalWeather cloud=%s weather=%s seed=%d"),
                UTF8_TO_TCHAR(CloudNames[int(Selection.Cloud) + 1]),
                UTF8_TO_TCHAR(WeatherNames[int(Selection.Weather)]), Selection.Seed);
        }

        bool Apply(FControls& Selection, const char* Key, const FString& Value)
        {
            const FString Lower = Value.ToLower();
            if (SetControl(Selection, Key, TCHAR_TO_UTF8(*Lower))) return true;
            UE_LOG(LogMinecraftBridgeEnvironment, Warning,
                TEXT("RegionalWeather invalid %s '%s', keeping previous setting"), UTF8_TO_TCHAR(Key), *Value);
            return false;
        }

        FControls& Settings()
        {
            static FControls Selection = []
            {
                FControls Initial;
                FString Value;
                const TCHAR* Args = FCommandLine::Get();
                if (FParse::Value(Args, TEXT("VoxCloud="), Value)) Apply(Initial, "cloud", Value);
                if (FParse::Value(Args, TEXT("VoxWeather="), Value)) Apply(Initial, "weather", Value);
                if (FParse::Value(Args, TEXT("VoxCloudSeed="), Value)) Apply(Initial, "seed", Value);
                if (FParse::Value(Args, TEXT("VoxCyclone="), Value))
                    SelectCyclone(Value, ECVF_SetByCommandline);
                StartupToggle(Args, TEXT("VoxCloudScaleMode="), TEXT("mcue.Clouds.ScaleMode"));
                StartupToggle(Args, TEXT("VoxLocalClouds="), TEXT("mcue.Clouds.Local"));
                StartupToggle(Args, TEXT("VoxCloudValley="), TEXT("mcue.Clouds.Valley"));
                if (FParse::Value(Args, TEXT("VoxCloudAdaptive="), Value) &&
                    Value.Equals(TEXT("preview"), ESearchCase::IgnoreCase))
                {
                    if (auto* Setting = IConsoleManager::Get().FindConsoleVariable(TEXT("mcue.Clouds.Adaptive")))
                        Setting->Set(2, ECVF_SetByCommandline);
                }
                else StartupToggle(Args, TEXT("VoxCloudAdaptive="), TEXT("mcue.Clouds.Adaptive"));
                Report(Initial);
                return Initial;
            }();
            return Selection;
        }

        void Select(const TArray<FString>& Args)
        {
            auto& Selection = Settings();
            if (Args.IsEmpty()) { Report(Selection); return; }
            const FString Key = Args[0].ToLower();
            if (Args.Num() == 2 && Key == TEXT("cyclone") && SelectCyclone(Args[1], ECVF_SetByConsole)) return;
            if (Args.Num() != 2 || (Key != TEXT("cloud") && Key != TEXT("weather") && Key != TEXT("seed")))
            {
                UE_LOG(LogMinecraftBridgeEnvironment, Warning,
                    TEXT("Usage: mcue.Weather.Select [cloud|weather|seed|cyclone value]"));
                return;
            }
            if (Apply(Selection, TCHAR_TO_UTF8(*Key), Args[1])) Report(Selection);
        }

        FAutoConsoleCommand SelectCommand(
            TEXT("mcue.Weather.Select"),
            TEXT("cloud auto|humilis|congestus|sc|ac|ns|cb|ci|clear|legacy, weather live|clear|rain|storm, seed 0..65535, cyclone auto|off|depression|typhoon|mature|decay."),
            FConsoleCommandWithArgsDelegate::CreateStatic(&Select));
    }

    const FControls& ReadControls()
    {
        return Settings();
    }
}
