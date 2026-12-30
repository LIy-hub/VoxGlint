#pragma once

// Pure ownership of temporary engine scalability override history. The host
// supplies synchronous callbacks at the original application phase.
namespace BridgeQualityPolicy
{
    template<int Count>
    class TScalabilityState
    {
    public:
        template<class Values, class Read, class IsTemporary, class Begin, class ApplyGroup, class End>
        void Apply(const Values& Chosen, int Unset, Read&& ReadGroup, IsTemporary&& TemporaryActive,
            Begin&& BeginTemporary, ApplyGroup&& WriteGroup, End&& EndTemporary)
        {
            bool bNewGroups = false;
            for (int Index = 0; Index < Count; ++Index) bNewGroups |= Chosen[Index] != Unset;
            if (bNewGroups && !bOverrides)
            {
                for (int Index = 0; Index < Count; ++Index) PreviousGroups[Index] = ReadGroup(Index);
                if (!TemporaryActive())
                {
                    BeginTemporary();
                    bOwnsTemporary = true;
                }
            }
            if (bNewGroups || (bOverrides && !bOwnsTemporary))
            {
                for (int Index = 0; Index < Count; ++Index)
                {
                    const int Target = Chosen[Index] == Unset ? PreviousGroups[Index] : Chosen[Index];
                    WriteGroup(Index, Target);
                }
            }
            if (!bNewGroups && bOwnsTemporary)
            {
                EndTemporary();
                bOwnsTemporary = false;
            }
            bOverrides = bNewGroups;
        }
    private:
        bool bOwnsTemporary = false;
        bool bOverrides = false;
        int PreviousGroups[Count]{};
    };
    // Preserve distinction between tagged game override and FSR's code
    // priority; the host owns actual console variable discovery and writes.
    class FRenderPercentageState
    {
    public:
        void RequestForce(bool bValue) { bForce = bValue; }
        template<class Equal, class Find, class Unset, class Set>
        void Apply(bool bFsrPreset, bool bFsrCustom, float Percentage, bool bUseCode,
            Equal&& NearlyEqual, Find&& FindVariable, Unset&& UnsetTagged, Set&& SetValue)
        {
            if (bFsrPreset)
            {
                if (Applied > 0.0f && !bByCode)
                {
                    if (auto* Variable = FindVariable()) UnsetTagged(Variable);
                }
                Applied = -1.0f;
                bByCode = false;
            }
            else if (!NearlyEqual(Percentage, Applied) || bUseCode != bByCode || (bFsrCustom && bForce))
            {
                if (auto* Variable = FindVariable())
                {
                    if (bUseCode)
                    {
                        if (Applied > 0.0f && !bByCode) UnsetTagged(Variable);
                        SetValue(Variable, Percentage, true);
                    }
                    else if (Percentage > 0.0f) SetValue(Variable, Percentage, false);
                    else UnsetTagged(Variable);
                }
                Applied = Percentage;
                bByCode = bUseCode;
            }
            bForce = false;
        }
    private:
        float Applied = -1.0f;
        bool bByCode = false;
        bool bForce = false;
    };
    // Preserve the previous requested fields even if a CVar is absent.
    // Preparation of dependent fields runs at the original loop position.
    template<class Values>
    class TAppliedFieldState
    {
    public:
        int Get(int Index) const { return Applied.Values[Index]; }
        template<class Prepare, class Write>
        void Apply(Values Chosen, int First, int End, int Skip,
            Prepare&& BeforeField, Write&& WriteField)
        {
            for (int Index = First; Index < End; ++Index)
            {
                BeforeField(Index, Chosen);
                if (Index == Skip || Chosen.Values[Index] == Applied.Values[Index]) continue;
                WriteField(Index, Chosen.Values[Index], Applied.Values[Index]);
            }
            Applied = Chosen;
        }
    private:
        Values Applied{};
    };
}
