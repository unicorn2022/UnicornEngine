#pragma once

#include "BattleSimulation.h"

// Utility AI sparring bot + adaptive RPS counter + 3-phase Black King Boss scheduler (M31-1).
class FUtilityAI
{
public:
    void Reset(uint64 Seed = 42ull);
    void ObserveRivalRps(ERpsChoice Choice);

    ERpsChoice ChooseRps();
    FActionCommand ChooseAction(const FBattleSimulation& Sim, uint32 BotPlayerId);
    uint32 GetBossPhase(const FUnitState& BossUnit) const; // 1 (30..21), 2 (20..11), 3 (10..1)

private:
    FDeterministicRng Rng;
    uint32 RivalRpsCounts[4]{ 0, 0, 0, 0 };
};
