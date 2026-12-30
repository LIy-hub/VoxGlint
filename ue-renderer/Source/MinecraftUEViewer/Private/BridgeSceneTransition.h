#pragma once

#include <cstdint>
#include <limits>
#include "BridgeResetStages.h"

// Actor-local observation state. No UObject, shared-memory identity, wire change,
// render state, private string, allocation, or control-flow authority.
namespace BridgeSceneTransition
{
    enum class EDimension : std::uint8_t
    {
        Unknown, Overworld, Nether, End, Custom
    };
    enum class ERelation : std::uint8_t
    {
        Unknown, Same, Different
    };
    enum class ECause : std::uint8_t
    {
        World, Disconnect, CleanupWithoutClient
    };

    struct FDescriptor
    {
        std::uint32_t Serial = 0;
        std::int32_t MinY = 0;
        std::int32_t Height = 0;
        EDimension Dimension = EDimension::Unknown;
        bool bSaveKnown = false;
        // Distinguishes an explicit zero-height World from no World received.
        bool bWorldReceived = false;
    };

    struct FActorFields
    {
        std::uint32_t Serial = 0;
        std::int32_t MinY = 0;
        std::int32_t Height = 0;
        EDimension Dimension = EDimension::Unknown;
        bool bSaveKnown = false;
    };

    // Immutable after construction. OldLogical is the last completed transition;
    // OldActor is sampled from actual mutable Actor fields before mutation. They
    // intentionally differ on reconnect: Disconnect leaves OfflineDimension and
    // OfflineSaveDirectory in the Actor although no logical World is active.
    class FLedger;

    struct FRecord
    {
        const ECause Cause;
        const std::uint64_t Ordinal;
        const std::uint64_t Connection;
        const std::uint64_t OldGeneration;
        const std::uint64_t NewGeneration;
        const FDescriptor OldLogical;
        const FDescriptor NewLogical;
        const FActorFields OldActor;
        const std::int32_t WorldPayloadBytes; // 0 for cleanup, not a wire field.
        const ERelation DimensionRelation;
        const ERelation SaveRelation;
        const bool bClientPresent;
        const bool bIdentityKnown;

    private:
        friend class FLedger;
        // An immutable record is a receipt from one live ledger, not a serializable
        // transport or rendering token. This opaque emitter address is never logged.
        const FLedger* const Emitter;
        FRecord(ECause InCause, std::uint64_t InOrdinal, std::uint64_t InConnection,
            std::uint64_t InOldGeneration, std::uint64_t InNewGeneration, FDescriptor InOldLogical,
            FDescriptor InNewLogical, FActorFields InOldActor, std::int32_t InWorldPayloadBytes,
            ERelation InDimensionRelation, ERelation InSaveRelation, bool bInClientPresent,
            bool bInIdentityKnown, const FLedger* InEmitter) noexcept
            : Cause(InCause), Ordinal(InOrdinal), Connection(InConnection), OldGeneration(InOldGeneration),
              NewGeneration(InNewGeneration), OldLogical(InOldLogical), NewLogical(InNewLogical), OldActor(InOldActor),
              WorldPayloadBytes(InWorldPayloadBytes), DimensionRelation(InDimensionRelation), SaveRelation(InSaveRelation),
              bClientPresent(bInClientPresent), bIdentityKnown(bInIdentityKnown), Emitter(InEmitter) {}
    };

    class FLedger
    {
    public:
        FLedger() noexcept = default;
        FLedger(const FLedger&) = delete;
        FLedger& operator=(const FLedger&) = delete;
        // Called exactly at successful socket acceptance, before any handshake.
        void StartConnection() noexcept
        {
            if (bHasConnection) bValidHistory = false;
            Connection = Next(LastConnection);
            Generation = 0;
            Current = {};
            bHasConnection = true;
        }

        FRecord BeginWorld(const FActorFields& OldActor, const FDescriptor& NewLogical,
            std::int32_t WorldPayloadBytes, ERelation DimensionRelation, ERelation SaveRelation,
            bool bClientPresent) noexcept
        {
            ResetStages.Begin();
            const std::uint64_t Ordinal = Next(LastOrdinal);
            if (LastOrdinal != 0 && LastCompletedOrdinal != LastOrdinal - 1) bValidHistory = false;
            // Record passage through a validated World, even on equal SceneSerial.
            const std::uint64_t NewGeneration = Next(LastGeneration);
            if (!bHasConnection || !bClientPresent || !NewLogical.bWorldReceived) bValidHistory = false;
            const bool bKnown = bValidHistory && bHasConnection && bClientPresent && Connection != 0 && Ordinal != 0 && NewGeneration != 0;
            // Do not infer continuity from retained Actor strings before the first
            // World of a connection or after an empty/no-such-world descriptor.
            if (!bKnown || !Current.bWorldReceived || Current.Height == 0 || NewLogical.Height == 0)
            {
                DimensionRelation = ERelation::Unknown;
                SaveRelation = ERelation::Unknown;
            }
            return {ECause::World, Ordinal, Connection, Generation, NewGeneration, Current,
                NewLogical, OldActor, WorldPayloadBytes, DimensionRelation, SaveRelation, bClientPresent, bKnown, this};
        }

        FRecord BeginCleanup(const FActorFields& OldActor, bool bClientPresent) noexcept
        {
            ResetStages.Begin();
            const std::uint64_t Ordinal = Next(LastOrdinal);
            if (Ordinal != 0 && LastCompletedOrdinal != Ordinal - 1) bValidHistory = false;
            const std::uint64_t NewGeneration = Next(LastGeneration);
            if (bClientPresent != bHasConnection) bValidHistory = false;
            const bool bKnown = bValidHistory && bClientPresent && bHasConnection && Connection != 0 && Ordinal != 0 && NewGeneration != 0;
            return {bClientPresent ? ECause::Disconnect : ECause::CleanupWithoutClient,
                Ordinal, Connection, Generation, NewGeneration, Current, {}, OldActor,
                0, ERelation::Unknown, ERelation::Unknown, bClientPresent, bKnown, this};
        }

        bool ObserveReset(const FRecord& Record, EResetStage Stage) noexcept
        {
            if (!IsCurrentRecord(Record) || !ResetStages.Observe(Stage))
            {
                bValidHistory=false;
                return false;
            }
            return true;
        }

        bool CompleteReset(const FRecord& Record) noexcept
        {
            // Preserve logical state update even for incomplete observation so
            // the old renderer does not depend on the instrumentation.
            const bool bResetComplete=ResetStages.IsComplete();
            if (!bResetComplete) bValidHistory=false;
            const bool bCompleted=Complete(Record);
            return bCompleted && bResetComplete && bValidHistory;
        }

        // Called after the old implementation completes. Rejecting a stale or
        // exhausted observation must never block, interrupt or alter rendering.
        bool Complete(const FRecord& Record) noexcept
        {
            if (!IsCurrentRecord(Record))
            {
                bValidHistory = false;
                return false;
            }
            LastCompletedOrdinal = Record.Ordinal;
            if (Record.Cause == ECause::World)
            {
                Current = Record.NewLogical;
                Generation = Record.NewGeneration;
            }
            else
            {
                Current = {};
                Generation = 0;
                Connection = 0;
                bHasConnection = false;
            }
            return true;
        }

        FDescriptor GetCurrent() const noexcept { return Current; }
        std::uint64_t GetConnection() const noexcept { return Connection; }
        std::uint64_t GetGeneration() const noexcept { return Generation; }

    private:
        bool IsCurrentRecord(const FRecord& Record) const noexcept
        {
            return Record.Emitter==this && Record.Ordinal!=0 && Record.Ordinal==LastOrdinal &&
                Record.Ordinal!=LastCompletedOrdinal && Record.Connection==Connection &&
                Record.OldGeneration==Generation && Record.NewGeneration!=0 &&
                Record.NewGeneration==LastGeneration;
        }
        FResetStages ResetStages;
        // Once exhausted, return an explicit unknown ID forever, rather than
        // wrap to an earlier live identity. The renderer's old behavior is not
        // affected: Complete reports false and the observer can be rejected.
        static std::uint64_t Next(std::uint64_t& Counter) noexcept
        {
            if (Counter == (std::numeric_limits<std::uint64_t>::max)()) return 0;
            return ++Counter;
        }
        FDescriptor Current{};
        std::uint64_t LastConnection = 0;
        std::uint64_t LastOrdinal = 0;
        std::uint64_t LastCompletedOrdinal = 0;
        std::uint64_t LastGeneration = 0;
        std::uint64_t Connection = 0;
        std::uint64_t Generation = 0;
        bool bHasConnection = false;
        bool bValidHistory = true;
    };
}
