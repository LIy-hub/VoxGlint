// Direct source parity with frozen BridgeQuality.cpp. Shared test-only math,
// FString and precedence flag adapters; not a native UE test.
#include "BridgeQualityPresetPolicy.h"
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <vector>
#include <string>

static bool HardwareValue = false;
static bool SoftwareValue = false;
static std::string Queries;
namespace BridgeQuality {
    bool HardwareRayTracingAvailable() {
        Queries += "H"; return HardwareValue;
    }
}
struct FDetailValues {};
bool SoftwareTracingAvailable(const FDetailValues&) {
    Queries += "S"; return SoftwareValue;
}

namespace Original {
    enum EPreset : int32
    {
        PresetPerformance = 0,
        PresetBalanced = 1,
        PresetHigh = 2,
        PresetUltra = 3,
        PresetCinematic = 4,
        PresetRasterHigh = 5,
        PresetCount = 6
    };
    constexpr const TCHAR* PresetNames[] = {
        TEXT("Performance"), TEXT("Balanced"), TEXT("High"), TEXT("Ultra"), TEXT("Cinematic"), TEXT("RasterHigh")
    };
    static_assert(UE_ARRAY_COUNT(PresetNames) == PresetCount);

    constexpr int32 VisualTierForPreset(int32 PresetIndex)
    {
        // Map standalone RasterHigh (5) onto High (2) visual/effect tier so weather, sky, cloud, and water
        // subsystems stay within 0..4 and never incur Cinematic (4) costs.
        if (PresetIndex == PresetRasterHigh)
        {
            return PresetHigh;
        }
        return PresetIndex < PresetPerformance ? PresetPerformance
            : (PresetIndex > PresetCinematic ? PresetCinematic : PresetIndex);
    }
    constexpr int32 Automatic = INDEX_NONE;
    constexpr int32 Invalid = -2;
    constexpr uint64 MiB = 1024ull * 1024ull;
    constexpr uint64 GiB = 1024ull * MiB;

    int32 Parse(const FString& Raw)
    {
        const FString Value = Raw.TrimStartAndEnd();
        if (Value.Equals(TEXT("Auto"), ESearchCase::IgnoreCase) ||
            Value.Equals(TEXT("Startup"), ESearchCase::IgnoreCase))
        {
            return Automatic;
        }
        // Through 0.29.x numeric 4 selected 2K_HighVisual_40Plus.
        if (Value == TEXT("4") || Value.Equals(TEXT("Baseline"), ESearchCase::IgnoreCase) ||
            Value.Equals(TEXT("2K_HighVisual_40Plus"), ESearchCase::IgnoreCase))
        {
            return PresetHigh;
        }
        if (Value.Equals(TEXT("Raster-High"), ESearchCase::IgnoreCase) ||
            Value.Equals(TEXT("Raster_High"), ESearchCase::IgnoreCase))
        {
            return PresetRasterHigh;
        }
        for (int32 Index = 0; Index < UE_ARRAY_COUNT(PresetNames); ++Index)
        {
            if (Value.Equals(PresetNames[Index], ESearchCase::IgnoreCase) || Value == FString::FromInt(Index))
            {
                return Index;
            }
        }
        return Invalid;
    }

    // Keep the file preference out of ApplyFields. Clearing it must restore the
    // independent console/default value, even in builds without CVar history.
    constexpr bool ResolveVoxelGi(int32 Preference, int32 ConsoleValue, EConsoleVariableFlags Flags)
    {
        return (Preference == INDEX_NONE || (Flags & ECVF_SetByMask) > ECVF_SetByGameOverride
            ? ConsoleValue : Preference) != 0;
    }

    int32 ChooseAutomaticPreset(uint64 DedicatedVideoMemory, uint64 LocalBudget, const FDetailValues& Details)
    {
        const auto AtMost = [](uint64 Bytes, uint64 Limit) { return Bytes > 0 && Bytes <= Limit; };
        if (AtMost(DedicatedVideoMemory, 4 * GiB) ||
            AtMost(LocalBudget, 3 * GiB))
        {
            return PresetPerformance;
        }
        if (!BridgeQuality::HardwareRayTracingAvailable())
        {
            return SoftwareTracingAvailable(Details) && FMath::Max(DedicatedVideoMemory, LocalBudget) >= 5 * GiB
                ? PresetBalanced : PresetPerformance;
        }
        if ((DedicatedVideoMemory == 0 && LocalBudget == 0) || AtMost(DedicatedVideoMemory, 6 * GiB) ||
            AtMost(LocalBudget, 5 * GiB))
        {
            return PresetBalanced;
        }
        return PresetHigh;
    }

    struct FResolvedPreset
    {
        int32 Id = Invalid;
        int32 VisualTier = Invalid;

        bool operator==(const FResolvedPreset&) const = default;
    };

    // Keep the selection for reporting and tracing defaults. Only an explicit Mac
    // Performance request takes Cinematic visuals. Auto still has a low-memory tier.
    constexpr FResolvedPreset ResolvePreset(int32 Requested, int32 AutomaticPreset, bool bMac)
    {
        const int32 Id = Requested == Automatic ? AutomaticPreset : Requested;
        return {Id, bMac && Requested == PresetPerformance ? PresetCinematic : Id};
    }


}

int main() {
    namespace B=BridgeQualityPreset;
    size_t checks=0;
    auto equal=[&](auto a,auto b,const char* name){
        ++checks;
        if(a!=b) { std::fprintf(stderr,"Mismatch %s\n",name); std::abort(); }
    };
    for(int i=-10;i<20;i++) {
        equal(Original::VisualTierForPreset(i),B::VisualTierForPreset(i),"visual tier");
        for(int j=-10;j<20;j++) {
            for(bool mac:{false,true}){
                auto old=Original::ResolvePreset(i,j,mac);
                auto now=B::ResolvePreset(i,j,mac);
                equal(old.Id,now.Id,"resolved ID");
                equal(old.VisualTier,now.VisualTier,"visual selection");
            }
        }
    }
    for(auto text: {"Auto"," AUTO	","Startup","startup","Performance","0","1","Balanced",
                    "2","4","High","baseline","2K_HighVisual_40Plus","3","Ultra","Cinematic",
                    "5","RasterHigh","Raster-High","Raster_High","raster-high"," 5 ","","  ",
                    "00","01","6","-1","-2","4.0","4x","Invalid","CINEMATIC "}) {
        equal(Original::Parse(FString(text)),B::Parse(FString(text)),"parse");
    }
    equal(B::Parse(FString("4")),int32(B::PresetHigh),"legacy numeric 4");
    equal(B::Parse(FString("Cinematic")),int32(B::PresetCinematic),"named Cinematic");
    equal(B::VisualTierForPreset(B::PresetRasterHigh),int32(B::PresetHigh),"RasterHigh cost");
    std::vector<uint64> bytes{0,1,std::numeric_limits<uint64>::max()};
    for(uint64 i=2;i<=8;i++) for(int d:{-1,0,1}) bytes.push_back(i*B::GiB+d);
    for(uint64 dedicated:bytes) for(uint64 budget:bytes) {
        for(bool hw:{false,true}) for(bool sw:{false,true}) {
            HardwareValue=hw; SoftwareValue=sw;
            Queries.clear();
            const auto old=Original::ChooseAutomaticPreset(dedicated,budget,{});
            const auto oldQueries=Queries;
            Queries.clear();
            const auto now=B::ChooseAutomaticPreset(dedicated,budget,
                []{return BridgeQuality::HardwareRayTracingAvailable();},
                []{return SoftwareTracingAvailable({});});
            equal(old,now,"auto choice");
            equal(oldQueries, Queries,"lazy capability query sequence");
        }
    }
    for(int p=-2;p<=3;p++) for(int console=-2;console<=2;console++)
        for(uint32_t priority=0;priority<=255;priority++)
            for(uint32_t other:{0u,0x1ffu,0x00ffffffu}) {
                auto flags=static_cast<EConsoleVariableFlags>((priority<<24)|other);
                equal(Original::ResolveVoxelGi(p,console,flags),B::ResolveVoxelGi(p,console,flags),"precedence");
            }
    std::printf("%zu original/candidate policy and query sequence checks passed (test adapters)\n",checks);
}
