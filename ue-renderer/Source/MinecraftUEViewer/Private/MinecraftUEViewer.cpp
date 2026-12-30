#include "Modules/ModuleManager.h"
#include "BridgeSessionPerf.h"
#include "BridgeFrameGeneration.h"
#include "BridgeHdr.h"
#include "BridgeQuality.h"
#include "BridgeGlassSun.h"
#include "Misc/App.h"
#include "HAL/PlatformMisc.h"
#include "Misc/Paths.h"
#include "Misc/CoreDelegates.h"
#include "ShaderCore.h"

#if PLATFORM_WINDOWS
#include "BridgeWindowsInput.h"
#include "Windows/WindowsHWrapper.h"
#endif

class FMinecraftUEViewerModule final : public FDefaultGameModuleImpl
{
    FDelegateHandle EndFrameHandle;
    FDelegateHandle HdrExitHandle;

    void StartupModule() override
    {
        if (FApp::IsGame())
        {
            BridgeSessionPerf::Start();
            EndFrameHandle = FCoreDelegates::OnEndFrame.AddStatic(&BridgeQuality::SyncEndFrame);
            HdrExitHandle = FCoreDelegates::OnEnginePreExit.AddStatic(&BridgeHdr::RestoreUserSettings);
        }
#if WITH_EDITOR
        AddShaderSourceDirectoryMapping(TEXT("/MinecraftUEViewer"), FPaths::Combine(FPaths::ProjectDir(), TEXT("Shaders")));
#if MC_GLASS_RGB
        FBridgeGlassSun::InstallShaders();
#endif
#if PLATFORM_MAC
        const FString ProbeDir = FPlatformMisc::GetEnvironmentVariable(TEXT("MCUE_METAL_PROBE_DIR"));
        if (!ProbeDir.IsEmpty() && FPaths::FileExists(ProbeDir / TEXT("LumenScreenProbeImportanceSampling.usf")))
        {
            AddShaderSourceDirectoryMapping(TEXT("/Engine/Private/Lumen"), ProbeDir);
        }
#endif
#endif

#if PLATFORM_WINDOWS
        BridgeFrameGeneration::ConfigureStartup(BridgeQuality::StartupFrameGenerationBackend());
        FBridgeWindowsInput::PrepareStartup();
        const FString ParentPid = FPlatformMisc::GetEnvironmentVariable(TEXT("MCUE_PARENT_PID"));
        if (ParentPid.IsEmpty())
        {
            return;
        }
        uint32 Pid = 0;
        if (LexTryParseString(Pid, *ParentPid) && Pid != 0)
        {
            Parent = ::OpenProcess(SYNCHRONIZE, false, Pid);
        }
        if (!Parent || !::RegisterWaitForSingleObject(&ParentWatch, Parent, OnParentExited, nullptr, INFINITE, WT_EXECUTEONLYONCE))
        {
            FPlatformMisc::RequestExit(false, TEXT("MinecraftUEViewer.ParentWatchFailed"));
        }
#endif
    }

    void ShutdownModule() override
    {
        BridgeSessionPerf::Stop();
        FCoreDelegates::OnEndFrame.Remove(EndFrameHandle);
        FCoreDelegates::OnEnginePreExit.Remove(HdrExitHandle);
#if PLATFORM_WINDOWS
        FBridgeWindowsInput::ShutdownStartup();
        if (ParentWatch)
        {
            ::UnregisterWaitEx(ParentWatch, INVALID_HANDLE_VALUE);
        }
        if (Parent)
        {
            ::CloseHandle(Parent);
        }
#endif
    }

#if PLATFORM_WINDOWS
    static VOID CALLBACK OnParentExited(PVOID, BOOLEAN)
    {
        // The parent may exit while the game thread is blocked in the graphics driver.
        ::TerminateProcess(::GetCurrentProcess(), 0);
    }

    HANDLE Parent = nullptr;
    HANDLE ParentWatch = nullptr;
#endif
};

IMPLEMENT_PRIMARY_GAME_MODULE(FMinecraftUEViewerModule, MinecraftUEViewer, "MinecraftUEViewer");
