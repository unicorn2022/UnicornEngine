#pragma once

#include "CoreMinimal.h"
#include <deque>
#include <mutex>

enum class EGamePhase : uint8
{
    Lobby = 0,
    CharacterSelect,
    BlindRPS,
    ResolveRPS,
    SelectAction,
    ResolveActions,
    MatchOver
};

enum class ERpsChoice : uint8
{
    None = 0,
    Rock,
    Paper,
    Scissors
};

enum class EActionType : uint8
{
    Strike = 0,
    MoveUpTier,
    MoveDownTier,
    Skill,
    Defend,
    Pass
};

struct FCharacterDef
{
    FString Id;
    FString DisplayName;
    int32 MaxHP = 20;
    int32 MaxSP = 3;
    int32 BaseAttack = 3;
    bool bIsBoss = false;
};

struct FSkillDef
{
    FString Id;
    FString DisplayName;
    int32 SPCost = 1;
    int32 Damage = 5;
    int32 ShieldGain = 0;
    int32 TierDelta = 0;
    bool bIgnoresDefense = false;
    bool bGrantsStealth = false;
    bool bProfileHint = false; // Reveals opponent's blind RPS choice privately to caster
};

struct FBuffDef
{
    FString Id;
    int32 DurationRounds = 1;
    int32 AttackBonus = 0;
    int32 DamageReduction = 0;
    bool bStealth = false;
};

struct FActiveBuff
{
    FString BuffId;
    int32 RemainingRounds = 1;
    int32 AttackBonus = 0;
    int32 DamageReduction = 0;
    bool bStealth = false;
};

struct FUnitState
{
    uint32 PlayerId = 0;
    uint32 TeamId = 0;
    FString CharacterId;
    int32 HP = 20;
    int32 MaxHP = 20;
    int32 SP = 1;
    int32 MaxSP = 3;
    int32 Shield = 0;
    int32 Tier = 0; // 0..3
    int32 BaseAttack = 3;
    bool bAlive = true;
    bool bStealthed = false;
    bool bDefending = false;
    ERpsChoice PendingRps = ERpsChoice::None;
    FString PrivateProfileHint; // ONLY visible to owning player
    TArray<FActiveBuff> Buffs;
};

struct FActionCommand
{
    uint32 PlayerId = 0;
    EActionType Type = EActionType::Strike;
    uint32 TargetPlayerId = 0;
    FString SkillId;
    int32 TargetTier = -1;
};

enum class EActionEventType : uint8
{
    RpsResolved = 0,
    MoveTier,
    Damage,
    Heal,
    ApplyBarrier,
    ApplyBuff,
    SpawnDecal,
    PlayMontage,
    CameraCut,
    ProfileHintIssued,
    MatchEnded
};

struct FActionEvent
{
    EActionEventType Type = EActionEventType::Damage;
    uint32 SourcePlayerId = 0;
    uint32 TargetPlayerId = 0;
    int32 IntValue = 0;
    int32 Tier = 0;
    FString Tag;
};

struct FInputLogEntry
{
    uint32 Round = 0;
    uint8 Phase = 0;
    uint32 PlayerId = 0;
    uint8 RpsChoice = 0;
    uint8 ActionType = 0;
    uint32 TargetPlayerId = 0;
    FString SkillId;
};

// Anti-cheat viewer-filtered snapshot sent to a specific player (M31-2).
struct FViewerMatchSnapshot
{
    uint32 ViewerPlayerId = 0;
    uint32 Round = 1;
    EGamePhase Phase = EGamePhase::Lobby;
    uint32 WinnerTeamId = UINT32_MAX;
    uint64 StateHash = 0;
    TArray<FUnitState> VisibleUnits; // Rival hidden RPS / stealth position / private hints stripped!
};

// Thread-safe async queue decoupling deterministic logic from rendering/audio/VFX (GAP-08).
class FActionPresentationQueue
{
public:
    void Push(const FActionEvent& Ev)
    {
        std::lock_guard<std::mutex> Lock(Mutex);
        Queue.push_back(Ev);
    }

    void PushBatch(const TArray<FActionEvent>& Events)
    {
        std::lock_guard<std::mutex> Lock(Mutex);
        for (const auto& E : Events) Queue.push_back(E);
    }

    bool Pop(FActionEvent& OutEvent)
    {
        std::lock_guard<std::mutex> Lock(Mutex);
        if (Queue.empty()) return false;
        OutEvent = std::move(Queue.front());
        Queue.pop_front();
        return true;
    }

    void Clear()
    {
        std::lock_guard<std::mutex> Lock(Mutex);
        Queue.clear();
    }

    size_t Size() const
    {
        std::lock_guard<std::mutex> Lock(Mutex);
        return Queue.size();
    }

private:
    mutable std::mutex Mutex;
    std::deque<FActionEvent> Queue;
};
