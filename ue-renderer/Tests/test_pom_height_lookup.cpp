#include "../Source/MinecraftUEViewer/Private/PomHeightLookup.h"
#include <cassert>
#include "../Source/MinecraftUEViewer/Private/PomHeightBaseKey.h"
int main()
{
    McPomHeight::Digest key{};
    const char* identity = "000102030405060708090A0B0C0D0E0F101112131415161718191A1B1C1D1E1F"
                           "0000000000000000000000000000000000000000";
    assert(McPomHeight::DecodeVerifiedCacheKey(identity, key));
    for (unsigned i = 0; i < 32; ++i) assert(key[i] == i);
    assert(!McPomHeight::DecodeVerifiedCacheKey("00010203", key));
    McPomHeight::ReadyPlane plane;
    plane.Identity.Width = plane.Identity.Height = 16;
    plane.Sprites = {{{0,0,8,8},{2,2,6,6}}, {{8,8,16,16},{10,10,14,14}}};
    auto out = McPomHeight::BuildLookup(plane);
    assert(out.Width == 8 && out.Height == 8);
    assert(out.Cells[0].MaxX == 0);
    assert(out.Cells[1+8].MinX == 2 && out.Cells[1+8].MaxX == 6);
    assert(out.Cells[5+5*8].MinX == 10 && out.Cells[5+5*8].MaxY == 14);
    plane.Identity.Width = plane.Identity.Height = 16384;
    plane.Sprites = {{{0,0,32,32},{1,1,31,31}}};
    out = McPomHeight::BuildLookup(plane);
    assert(out.Width == 2048 && out.Height == 2048);
    assert(out.Cells[0].MaxX == 0); // mixed cell entirely disabled
    assert(out.Cells[1+2048].MinX == 1 && out.Cells[1+2048].MaxX == 31);
    assert(out.Cells[3+3*2048].MaxX == 0); // crosses edge
    plane.Sprites[0].Content.MaxX = 20000;
    assert(McPomHeight::BuildLookup(plane).Cells.empty());
}
