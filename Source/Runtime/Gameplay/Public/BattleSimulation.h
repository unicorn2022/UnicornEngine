#pragma once

#include "GameplayTypes.h"
#include "DeterministicRng.h"

struct FReplayPlayerSpec
{
    uint32 PlayerId = 0;
    uint32 TeamId = 0;
    FString CharacterId;
    int32 StartTier = 0;
};

// Pure C++20 zero-GPU deterministic battle simulation (M31-1 / GAP-08).
class FBattleSimulation
{
public:
    static constexpr int32 NumTiers = 4;
    static constexpr uint32 MaxRounds = 60;

    FBattleSimulation();

    void LoadDefaultDefs();
    bool LoadCharacterDefsFromJson(const FString& JsonText);
    bool LoadSkillDefsFromJson(const FString& JsonText);
    bool LoadBuffDefsFromJson(const FString& JsonText);

    void ResetMatch(uint64 Seed, bool bBossMode = false);
    bool AddPlayer(uint32 PlayerId, uint32 TeamId, const FString& CharacterId, int32 StartTier = 0);

    bool SubmitBlindRps(uint32 PlayerId, ERpsChoice Choice);
    bool SubmitAction(const FActionCommand& Cmd);
    void AutoActMissingPlayers();

    // Advances state when all alive players have submitted blind RPS / actions.
    void ResolveIfReady();

    EGamePhase GetPhase() const { return Phase; }
    uint32 GetRound() const { return Round; }
    uint32 GetWinnerTeamId() const { return WinnerTeamId; }
    uint32 GetRpsWinnerPlayerId() const { return LastRpsWinnerId; }
    const TArray<FUnitState>& GetAllUnits() const { return Units; }
    const TArray<FInputLogEntry>& GetInputLog() const { return InputLog; }
    const TArray<FSkillDef>& GetSkillDefs() const { return SkillDefs; }

    FUnitState* FindUnit(uint32 PlayerId);
    const FUnitState* FindUnit(uint32 PlayerId) const;
    const FSkillDef* FindSkill(const FString& SkillId) const;

    // Anti-cheat viewer-filtered snapshot (strips rival blind RPS, stealth position, private intel)
    FViewerMatchSnapshot BuildViewSnapshotForPlayer(uint32 ViewerPlayerId) const;

    // Deterministic state checksum (Windows / Linux bit-identical)
    uint64 ComputeStateHash() const;

    FActionPresentationQueue& GetPresentationQueue() { return PresentationQueue; }

    // Exact replay verifier
    static uint64 ReplayAndHash(uint64 Seed, bool bBossMode, const TArray<FReplayPlayerSpec>& Players, const TArray<FInputLogEntry>& Log);

private:
    void CheckMatchOver();
    void ApplyDamage(FUnitState& Target, int32 RawDmg, bool bIgnoreDefense, uint32 SourceId);
    void TickBuffsEndOfRound();

    FDeterministicRng Rng;
    uint64 MatchSeed = 0;
    EGamePhase Phase = EGamePhase::Lobby;
    uint32 Round = 1;
    uint32 WinnerTeamId = UINT32_MAX;
    uint32 LastRpsWinnerId = UINT32_MAX;

    TArray<FCharacterDef> CharacterDefs;
    TArray<FSkillDef> SkillDefs;
    TArray<FBuffDef> BuffDefs;
    TArray<FUnitState> Units;
    TArray<FActionCommand> PendingActions;
    TArray<FInputLogEntry> InputLog;
    FActionPresentationQueue PresentationQueue;
};
