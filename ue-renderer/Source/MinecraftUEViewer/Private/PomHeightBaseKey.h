#pragma once
#include "PomHeightReceiver.h"
#include <string_view>
namespace McPomHeight
{
// Existing verified AtlasOfferIdentity is hex(key32 + checksum20). Do not
// derive this from BEGIN or from a legacy TCP upload. Caller must have
// successfully completed ATLAS_USE for the current scene and current textures.
inline bool DecodeVerifiedCacheKey(std::string_view identity, Digest& key)
{
    if (identity.size() != 104) return false;
    const auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        return -1;
    };
    Digest parsed{};
    for (std::size_t i = 0; i < 52; ++i)
    {
        const auto hi = nibble(identity[i*2]), lo = nibble(identity[i*2+1]);
        if (hi < 0 || lo < 0) return false;
        if (i < parsed.size()) parsed[i] = std::uint8_t((hi << 4) | lo);
    }
    key = parsed;
    return true;
}
}
