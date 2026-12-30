// Ordinal model for source-contract comparisons, not UE enum ABI.
#pragma once
#include <cstdint>
enum EConsoleVariableFlags : uint32_t {
    ECVF_SetByConstructor=0,
    ECVF_SetByProjectSetting=0x02000000,
    ECVF_SetByGameOverride=0x08000000,
    ECVF_SetByCommandline=0x0C000000,
    ECVF_SetByConsole=0x0E000000,
    ECVF_SetByMask=0xFF000000
};
