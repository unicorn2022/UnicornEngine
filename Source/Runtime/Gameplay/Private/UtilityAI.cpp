#include "UtilityAI.h"

void FUtilityAI::Reset(uint64 Seed)
{
    Rng.Reseed(Seed);
    for (auto& C : RivalRpsCounts) C = 0;
}

void FUtilityAI::ObserveRivalRps(ERpsChoice Choice)
{
    const uint8 Idx = static_cast<uint8>(Choice);
    if (Idx >= 1 && Idx <= 3) ++RivalRpsCounts[Idx];
}

ERpsChoice FUtilityAI::ChooseRps()
{
    // Light frequency-adaptive counter (65% counter most frequent rival pick, 35% mixed)
    const uint32 Total = RivalRpsCounts[1] + RivalRpsCounts[2] + RivalRpsCounts[3];
    if (Total >= 3 && Rng.NextRange(100u) < 65u)
    {
        uint32 Best = 1;
        if (RivalRpsCounts[2] > RivalRpsCounts[Best]) Best = 2;
        if (RivalRpsCounts[3] > RivalRpsCounts[Best]) Best = 3;
        // Counter: Rock->Paper, Paper->Scissors, Scissors->Rock
        if (Best == 1) return ERpsChoice::Paper;
        if (Best == 2) return ERpsChoice::Scissors;
        return ERpsChoice::Rock;
    }
    return static_cast<ERpsChoice>(1u + Rng.NextRange(3u));
}

uint32 FUtilityAI::GetBossPhase(const FUnitState& BossUnit) const
{
    if (BossUnit.HP > 20) return 1u;
    if (BossUnit.HP > 10) return 2u;
    return 3u;
}

FActionCommand FUtilityAI::ChooseAction(const FBattleSimulation& Sim, uint32 BotPlayerId)
{
    FActionCommand Cmd;
    Cmd.PlayerId = BotPlayerId;
    const FUnitState* Self = Sim.FindUnit(BotPlayerId);
    if (!Self) return Cmd;

    const FUnitState* Target = nullptr;
    for (const auto& U : Sim.GetAllUnits())
    {
        if (U.bAlive && U.TeamId != Self->TeamId) { Target = &U; break; }
    }
    if (!Target) return Cmd;
    Cmd.TargetPlayerId = Target->PlayerId;

    // 3-phase Black King Boss escalation
    if (Self->CharacterId == "black_king")
    {
        const uint32 BossPhase = GetBossPhase(*Self);
        if (BossPhase == 3u && Self->SP >= 3)
        {
            Cmd.Type = EActionType::Skill;
            Cmd.SkillId = "judgment_ten";
            return Cmd;
        }
        if (BossPhase >= 2u && Self->SP >= 2)
        {
            Cmd.Type = EActionType::Skill;
            Cmd.SkillId = "sky_drop";
            return Cmd;
        }
        if (BossPhase == 1u && Self->Tier < Target->Tier && Self->Tier < 3)
        {
            Cmd.Type = EActionType::MoveUpTier;
            return Cmd;
        }
    }

    // Standard Utility AI scoring
    if (Self->HP <= Self->MaxHP / 3 && Self->Shield < 2 && Self->SP >= 1)
    {
        Cmd.Type = EActionType::Skill;
        Cmd.SkillId = "mirror_guard";
    }
    else if (Self->SP >= 2)
    {
        Cmd.Type = EActionType::Skill;
        Cmd.SkillId = (Rng.NextRange(2u) == 0) ? "flame_burst" : "sky_drop";
    }
    else if (Self->Tier < Target->Tier && Rng.NextRange(100u) < 40u)
    {
        Cmd.Type = EActionType::MoveUpTier;
    }
    else
    {
        Cmd.Type = EActionType::Strike;
    }
    return Cmd;
}
