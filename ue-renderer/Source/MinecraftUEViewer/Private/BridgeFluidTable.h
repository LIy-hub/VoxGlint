#pragma once

#include <cstdint>
#include <string_view>
#include <vector>

// Shared-memory section extension. All pointers live only for the owning mesh lease.
namespace BridgeFluid
{
    using U8 = std::uint8_t;
    using U32 = std::uint32_t;
    constexpr U32 Marker = 0x80000000u;
    constexpr U32 MaxQuads = 262144;

    inline U32 Read16(const U8* P) { return (U32(P[0]) << 8) | P[1]; }
    inline U32 Read32(const U8* P) { return (Read16(P) << 16) | Read16(P + 2); }

    struct FProfile
    {
        U8 Family;
        U8 R, G, B;
        U8 Motion;
        bool Custom;
        std::uint16_t Settings;
        // Local response identity only. Never persist the directory index.
        U8 WavePreset = 0;
        // The adapter is the only place that maps a registry ID to a
        // response. Family and motion alone never opt another liquid in.
        static constexpr U8 ResolveWaves(std::string_view Id,U8 FamilyId,U8 MotionByte)
        {
            if (FamilyId!=2 || MotionByte==0) return 0;
            return Id=="create:honey" || Id=="create:flowing_honey" ? 1 : 0;
        }
    };

    struct FTable
    {
        const U8* Runs = nullptr;
        U32 Left = 0;
        U32 VoxelBytes = 0;
        bool Dense = false;
        U32 Base[6];
        std::vector<FProfile> Profiles;

        // Only for a marked frame. The game thread checks bounds before queuing,
        // the decoder repeats the same checks on its own slice and materializes the table.
        bool Parse(const U8* Tail, U32 Bytes, const U8* Counts, bool Build, bool AllowAppearance = true, U8 SceneMaterials = 6)
        {
            if (Bytes < 16) return false;
            const U8* Footer = Tail + Bytes - 16;
            U32 Entries = Read16(Footer + 2);
            const U32 Records = Read32(Footer + 4);
            Dense = (Records & Marker) != 0;
            Left = Records & ~Marker;
            const U32 Stride = Dense ? 2u : 12u;
            VoxelBytes = Read32(Footer + 8);
            const bool Appearance = Read16(Footer) == 2 && AllowAppearance;
            if ((!Appearance && Read16(Footer) != 1) || !Entries || Entries > Left || Left > MaxQuads ||
                VoxelBytes > Bytes - 16 || Read32(Footer + 12) != Bytes - VoxelBytes ||
                Stride * Left + 9 * Entries > Bytes - VoxelBytes - 16) return false;
            Runs = Footer - Stride * Left;
            const U8* P = Tail + VoxelBytes;
            if (Build) Profiles.reserve(Entries);
            for (U32 I = 0; I < Entries; ++I)
            {
                if (P == Runs) return false;
                U32 N = *P++;
                if (N < 3 || Runs - P < N + 5) return false;
                bool Sep = false;
                for (U32 K = 0; K < N; ++K)
                {
                    U8 C = *P++;
                    if (C == ':' && !Sep && K && K+1 < N) Sep = true;
                    else if (!((C >= 'a' && C <= 'z') || (C >= '0' && C <= '9') ||
                        C == '_' || C == '-' || C == '.' || (Sep && C == '/'))) return false;
                }
                const bool Custom = Appearance && (*P & 128);
                const U8 Family = U8(*P & 127);
                if (!Sep || Family > 3 || (!Custom && *P > 3) ||
                    (Custom && (Family < 2 || Runs - P < 7))) return false;
                const U32 Settings = Custom ? Read16(P + 5) : 0;
                if (Custom && (!(SceneMaterials & (Family == 2 ? 2 : 4)) || (Family == 3 && !(Settings & 2048)))) return false;
                if (Build)
                {
                    const std::string_view Id(reinterpret_cast<const char*>(P-N),N);
                    Profiles.push_back({Family,P[1],P[2],P[3],P[4],Custom,std::uint16_t(Settings),
                        FProfile::ResolveWaves(Id,Family,P[4])});
                }
                P += Custom ? 7 : 5;
            }
            if (P != Runs) return false;
            if (Dense)
            {
                if (Entries > 8191) return false;
                U32 Total = 0;
                for (U32 Layer = 0; Layer < 6; ++Layer)
                {
                    Base[Layer] = Total;
                    const U32 Vertices = Read32(Counts + Layer * 4);
                    if (Vertices % 4 || Vertices / 4 > Left - Total) return false;
                    Total += Vertices / 4;
                    for (; P < Runs + Total * 2; P += 2)
                    {
                        const U32 Code = Read16(P);
                        if (!Code) continue;
                        const U32 Native = Code & 7;
                        if (Layer == 2 || Layer == 3 || !(Code >> 3) || (Code >> 3) > Entries ||
                            (Native != 0 && Native != 1 && Native != 5)) return false;
                    }
                }
                return Total == Left;
            }
            U32 Prev = 0;
            for (; P < Footer; P += 12)
            {
                U32 Layer = P[0], Native = P[1], First = Read32(P+4), Count = Read32(P+8);
                if ((Layer != 0 && Layer != 1 && Layer != 4 && Layer != 5) ||
                    (Native != 0 && Native != 1 && Native != 5) || Read16(P+2) >= Entries ||
                    First >= MaxQuads || Count == 0 || Count > MaxQuads - First ||
                    First + Count > Read32(Counts + Layer*4)/4 || Layer*MaxQuads + First < Prev) return false;
                Prev = Layer*MaxQuads + First + Count;
            }
            return true;
        }

        const FProfile* Find(U32 Layer, U32 Quad, U8& Native)
        {
            if (Dense)
            {
                const U32 Code = Read16(Runs + 2 * (Base[Layer] + Quad));
                if (!Code) return nullptr;
                Native = U8(Code & 7);
                return &Profiles[(Code >> 3) - 1];
            }
            while (Left)
            {
                U32 First = Read32(Runs+4);
                if (Runs[0] > Layer || (Runs[0] == Layer && Quad < First)) return nullptr;
                if (Runs[0] == Layer && Quad - First < Read32(Runs+8))
                {
                    Native = Runs[1];
                    return &Profiles[Read16(Runs+2)];
                }
                --Left;
                Runs += 12;
            }
            return nullptr;
        }
    };
}
