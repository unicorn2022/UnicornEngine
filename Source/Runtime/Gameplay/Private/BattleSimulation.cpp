#include "BattleSimulation.h"

#include <algorithm>
#include <cctype>

namespace
{
    uint64 Fnv1aMix(uint64 H, const void* Data, size_t Bytes)
    {
        const uint8* P = static_cast<const uint8*>(Data);
        for (size_t i = 0; i < Bytes; ++i)
        {
            H ^= static_cast<uint64>(P[i]);
            H *= 1099511628211ull;
        }
        return H;
    }

    int32 CompareRps(ERpsChoice A, ERpsChoice B)
    {
        if (A == B) return 0;
        if ((A == ERpsChoice::Rock && B == ERpsChoice::Scissors) ||
            (A == ERpsChoice::Paper && B == ERpsChoice::Rock) ||
            (A == ERpsChoice::Scissors && B == ERpsChoice::Paper))
        {
            return 1;
        }
        return -1;
    }

    const char* RpsToStr(ERpsChoice C)
    {
        switch (C)
        {
        case ERpsChoice::Rock:     return "Rock";
        case ERpsChoice::Paper:    return "Paper";
        case ERpsChoice::Scissors: return "Scissors";
        default:                   return "None";
        }
    }

    bool ExtractJsonStringField(const FString& Obj, const char* Key, FString& Out)
    {
        const FString Pat = FString("\"") + Key + "\"";
        size_t P = Obj.find(Pat);
        if (P == FString::npos) return false;
        P = Obj.find(':', P + Pat.size());
        if (P == FString::npos) return false;
        P = Obj.find('"', P + 1);
        if (P == FString::npos) return false;
        const size_t E = Obj.find('"', P + 1);
        if (E == FString::npos) return false;
        Out = Obj.substr(P + 1, E - P - 1);
        return true;
    }

    bool ExtractJsonIntField(const FString& Obj, const char* Key, int32& Out)
    {
        const FString Pat = FString("\"") + Key + "\"";
        size_t P = Obj.find(Pat);
        if (P == FString::npos) return false;
        P = Obj.find(':', P + Pat.size());
        if (P == FString::npos) return false;
        ++P;
        while (P < Obj.size() && std::isspace(static_cast<unsigned char>(Obj[P]))) ++P;
        size_t E = P;
        if (E < Obj.size() && (Obj[E] == '-' || Obj[E] == '+')) ++E;
        while (E < Obj.size() && std::isdigit(static_cast<unsigned char>(Obj[E]))) ++E;
        if (E == P) return false;
        Out = std::atoi(Obj.substr(P, E - P).c_str());
        return true;
    }
}

FBattleSimulation::FBattleSimulation()
{
    LoadDefaultDefs();
}

void FBattleSimulation::LoadDefaultDefs()
{
    CharacterDefs = {
        { "vanguard",  "Vanguard",   20, 3, 4, false },
        { "profiler",  "Profiler",   18, 3, 3, false },
        { "shadow",    "Shadow",     17, 3, 4, false },
        { "black_king","Black King", 30, 4, 4, true  }
    };
    SkillDefs = {
        { "flame_burst",  "Flame Burst",  2, 7, 0,  0, false, false, false },
        { "sky_drop",     "Sky Drop",     2, 6, 0, -1, true,  false, false },
        { "mirror_guard", "Mirror Guard", 1, 0, 6,  0, false, false, false },
        { "ghost_veil",   "Ghost Veil",   1, 0, 2,  0, false, true,  false },
        { "profile_scan", "Profile Scan", 1, 1, 0,  0, false, false, true  },
        { "judgment_ten", "Judgment X",   3, 10,0,  0, true,  false, false }
    };
    BuffDefs = {
        { "stealth", 2, 1, 1, true },
        { "enraged", 99, 2, 0, false }
    };
}

bool FBattleSimulation::LoadCharacterDefsFromJson(const FString& JsonText)
{
    if (JsonText.find('{') == FString::npos) return false;
    TArray<FCharacterDef> Loaded;
    size_t Pos = 0;
    while ((Pos = JsonText.find('{', Pos)) != FString::npos)
    {
        const size_t End = JsonText.find('}', Pos + 1);
        if (End == FString::npos) break;
        const FString Obj = JsonText.substr(Pos, End - Pos + 1);
        FCharacterDef D;
        if (ExtractJsonStringField(Obj, "id", D.Id))
        {
            ExtractJsonStringField(Obj, "name", D.DisplayName);
            ExtractJsonIntField(Obj, "maxHP", D.MaxHP);
            ExtractJsonIntField(Obj, "maxSP", D.MaxSP);
            ExtractJsonIntField(Obj, "attack", D.BaseAttack);
            int32 BossFlag = 0;
            if (ExtractJsonIntField(Obj, "boss", BossFlag)) D.bIsBoss = (BossFlag != 0);
            Loaded.push_back(std::move(D));
        }
        Pos = End + 1;
    }
    if (!Loaded.empty()) CharacterDefs = std::move(Loaded);
    return !CharacterDefs.empty();
}

bool FBattleSimulation::LoadSkillDefsFromJson(const FString& JsonText)
{
    if (JsonText.find('{') == FString::npos) return false;
    TArray<FSkillDef> Loaded;
    size_t Pos = 0;
    while ((Pos = JsonText.find('{', Pos)) != FString::npos)
    {
        const size_t End = JsonText.find('}', Pos + 1);
        if (End == FString::npos) break;
        const FString Obj = JsonText.substr(Pos, End - Pos + 1);
        FSkillDef D;
        if (ExtractJsonStringField(Obj, "id", D.Id))
        {
            ExtractJsonStringField(Obj, "name", D.DisplayName);
            ExtractJsonIntField(Obj, "spCost", D.SPCost);
            ExtractJsonIntField(Obj, "damage", D.Damage);
            ExtractJsonIntField(Obj, "shield", D.ShieldGain);
            ExtractJsonIntField(Obj, "tierDelta", D.TierDelta);
            Loaded.push_back(std::move(D));
        }
        Pos = End + 1;
    }
    if (!Loaded.empty()) SkillDefs = std::move(Loaded);
    return !SkillDefs.empty();
}

bool FBattleSimulation::LoadBuffDefsFromJson(const FString& JsonText)
{
    if (JsonText.find('{') == FString::npos) return false;
    TArray<FBuffDef> Loaded;
    size_t Pos = 0;
    while ((Pos = JsonText.find('{', Pos)) != FString::npos)
    {
        const size_t End = JsonText.find('}', Pos + 1);
        if (End == FString::npos) break;
        const FString Obj = JsonText.substr(Pos, End - Pos + 1);
        FBuffDef D;
        if (ExtractJsonStringField(Obj, "id", D.Id))
        {
            ExtractJsonIntField(Obj, "duration", D.DurationRounds);
            ExtractJsonIntField(Obj, "atkBonus", D.AttackBonus);
            ExtractJsonIntField(Obj, "dmgRed", D.DamageReduction);
            Loaded.push_back(std::move(D));
        }
        Pos = End + 1;
    }
    if (!Loaded.empty()) BuffDefs = std::move(Loaded);
    return !BuffDefs.empty();
}

void FBattleSimulation::ResetMatch(uint64 Seed, bool /*bBossMode*/)
{
    MatchSeed = Seed;
    Rng.Reseed(Seed);
    Phase = EGamePhase::BlindRPS;
    Round = 1;
    WinnerTeamId = UINT32_MAX;
    LastRpsWinnerId = UINT32_MAX;
    Units.clear();
    PendingActions.clear();
    InputLog.clear();
    PresentationQueue.Clear();
}

bool FBattleSimulation::AddPlayer(uint32 PlayerId, uint32 TeamId, const FString& CharacterId, int32 StartTier)
{
    if (FindUnit(PlayerId) != nullptr) return false;
    FUnitState U;
    U.PlayerId = PlayerId;
    U.TeamId = TeamId;
    U.CharacterId = CharacterId;
    U.Tier = std::clamp(StartTier, 0, NumTiers - 1);
    for (const auto& Def : CharacterDefs)
    {
        if (Def.Id == CharacterId)
        {
            U.MaxHP = Def.MaxHP;
            U.HP = Def.MaxHP;
            U.MaxSP = Def.MaxSP;
            U.BaseAttack = Def.BaseAttack;
            break;
        }
    }
    Units.push_back(std::move(U));
    return true;
}

FUnitState* FBattleSimulation::FindUnit(uint32 PlayerId)
{
    for (auto& U : Units) if (U.PlayerId == PlayerId) return &U;
    return nullptr;
}

const FUnitState* FBattleSimulation::FindUnit(uint32 PlayerId) const
{
    for (const auto& U : Units) if (U.PlayerId == PlayerId) return &U;
    return nullptr;
}

const FSkillDef* FBattleSimulation::FindSkill(const FString& SkillId) const
{
    for (const auto& S : SkillDefs) if (S.Id == SkillId) return &S;
    return nullptr;
}

bool FBattleSimulation::SubmitBlindRps(uint32 PlayerId, ERpsChoice Choice)
{
    if (Phase != EGamePhase::BlindRPS || Choice == ERpsChoice::None) return false;
    FUnitState* U = FindUnit(PlayerId);
    if (!U || !U->bAlive) return false;
    U->PendingRps = Choice;
    InputLog.push_back({ Round, static_cast<uint8>(Phase), PlayerId, static_cast<uint8>(Choice), 0, 0, "" });
    ResolveIfReady();
    return true;
}

bool FBattleSimulation::SubmitAction(const FActionCommand& Cmd)
{
    if (Phase != EGamePhase::SelectAction) return false;
    FUnitState* U = FindUnit(Cmd.PlayerId);
    if (!U || !U->bAlive) return false;
    for (const auto& Existing : PendingActions)
    {
        if (Existing.PlayerId == Cmd.PlayerId) return false;
    }
    PendingActions.push_back(Cmd);
    InputLog.push_back({ Round, static_cast<uint8>(Phase), Cmd.PlayerId, 0, static_cast<uint8>(Cmd.Type), Cmd.TargetPlayerId, Cmd.SkillId });
    ResolveIfReady();
    return true;
}

void FBattleSimulation::AutoActMissingPlayers()
{
    if (Phase == EGamePhase::BlindRPS)
    {
        for (const auto& U : Units)
        {
            if (U.bAlive && U.PendingRps == ERpsChoice::None)
            {
                const ERpsChoice Pick = static_cast<ERpsChoice>(1u + Rng.NextRange(3u));
                SubmitBlindRps(U.PlayerId, Pick);
                if (Phase != EGamePhase::BlindRPS) break;
            }
        }
    }
    else if (Phase == EGamePhase::SelectAction)
    {
        for (const auto& U : Units)
        {
            if (!U.bAlive) continue;
            bool bSubmitted = false;
            for (const auto& A : PendingActions) if (A.PlayerId == U.PlayerId) bSubmitted = true;
            if (bSubmitted) continue;
            uint32 Target = 0;
            for (const auto& E : Units)
            {
                if (E.bAlive && E.TeamId != U.TeamId) { Target = E.PlayerId; break; }
            }
            SubmitAction({ U.PlayerId, EActionType::Strike, Target, "", -1 });
            if (Phase != EGamePhase::SelectAction) break;
        }
    }
}

void FBattleSimulation::ApplyDamage(FUnitState& Target, int32 RawDmg, bool bIgnoreDefense, uint32 SourceId)
{
    int32 Dmg = std::max(0, RawDmg);
    if (!bIgnoreDefense && Target.bDefending) Dmg = (Dmg + 1) / 2;
    for (const auto& B : Target.Buffs) Dmg = std::max(0, Dmg - B.DamageReduction);
    if (Target.Shield > 0)
    {
        const int32 Absorbed = std::min(Target.Shield, Dmg);
        Target.Shield -= Absorbed;
        Dmg -= Absorbed;
    }
    Target.HP = std::max(0, Target.HP - Dmg);
    if (Target.HP == 0) Target.bAlive = false;
    PresentationQueue.Push({ EActionEventType::Damage, SourceId, Target.PlayerId, Dmg, Target.Tier, "Hit" });
}

void FBattleSimulation::TickBuffsEndOfRound()
{
    for (auto& U : Units)
    {
        U.bDefending = false;
        U.bStealthed = false;
        for (auto It = U.Buffs.begin(); It != U.Buffs.end();)
        {
            It->RemainingRounds -= 1;
            if (It->RemainingRounds <= 0) It = U.Buffs.erase(It);
            else { if (It->bStealth) U.bStealthed = true; ++It; }
        }
    }
}

void FBattleSimulation::CheckMatchOver()
{
    bool bTeam0Alive = false, bTeam1Alive = false;
    for (const auto& U : Units)
    {
        if (!U.bAlive) continue;
        if (U.TeamId == 0) bTeam0Alive = true;
        else bTeam1Alive = true;
    }
    if (!bTeam0Alive || !bTeam1Alive || Round > MaxRounds)
    {
        Phase = EGamePhase::MatchOver;
        if (bTeam0Alive && !bTeam1Alive) WinnerTeamId = 0;
        else if (bTeam1Alive && !bTeam0Alive) WinnerTeamId = 1;
        else WinnerTeamId = (bTeam0Alive == bTeam1Alive) ? 0u : 1u;
        PresentationQueue.Push({ EActionEventType::MatchEnded, 0, 0, static_cast<int32>(WinnerTeamId), 0, "End" });
    }
}

void FBattleSimulation::ResolveIfReady()
{
    if (Phase == EGamePhase::BlindRPS)
    {
        TArray<FUnitState*> Alive;
        for (auto& U : Units) if (U.bAlive) Alive.push_back(&U);
        if (Alive.size() < 2) { CheckMatchOver(); return; }
        for (auto* U : Alive) if (U->PendingRps == ERpsChoice::None) return;

        // Deterministic RPS winner resolution
        const int32 Cmp = CompareRps(Alive[0]->PendingRps, Alive[1]->PendingRps);
        uint32 WinnerId = (Cmp > 0) ? Alive[0]->PlayerId : ((Cmp < 0) ? Alive[1]->PlayerId : Alive[Rng.NextRange(2u)]->PlayerId);
        LastRpsWinnerId = WinnerId;
        for (auto* U : Alive)
        {
            U->SP = std::min(U->MaxSP, U->SP + ((U->PlayerId == WinnerId) ? 2 : 1));
            U->PendingRps = ERpsChoice::None;
        }
        PresentationQueue.Push({ EActionEventType::RpsResolved, WinnerId, 0, Cmp, 0, "RPS" });
        Phase = EGamePhase::SelectAction;
        PendingActions.clear();
        return;
    }

    if (Phase == EGamePhase::SelectAction)
    {
        uint32 AliveCount = 0;
        for (const auto& U : Units) if (U.bAlive) ++AliveCount;
        if (PendingActions.size() < AliveCount) return;

        // Sort so RPS winner executes first, then deterministic PlayerId order
        std::stable_sort(PendingActions.begin(), PendingActions.end(), [&](const FActionCommand& A, const FActionCommand& B) {
            const bool AW = (A.PlayerId == LastRpsWinnerId);
            const bool BW = (B.PlayerId == LastRpsWinnerId);
            if (AW != BW) return AW;
            return A.PlayerId < B.PlayerId;
        });

        for (const auto& Cmd : PendingActions)
        {
            FUnitState* Src = FindUnit(Cmd.PlayerId);
            if (!Src || !Src->bAlive) continue;

            FUnitState* Dst = FindUnit(Cmd.TargetPlayerId);
            if (!Dst || !Dst->bAlive || Dst->TeamId == Src->TeamId)
            {
                Dst = nullptr;
                for (auto& Cand : Units)
                {
                    if (Cand.bAlive && Cand.TeamId != Src->TeamId) { Dst = &Cand; break; }
                }
            }

            switch (Cmd.Type)
            {
            case EActionType::MoveUpTier:
                Src->Tier = std::clamp(Src->Tier + 1, 0, NumTiers - 1);
                PresentationQueue.Push({ EActionEventType::MoveTier, Src->PlayerId, Src->PlayerId, 1, Src->Tier, "MoveUp" });
                break;
            case EActionType::MoveDownTier:
                Src->Tier = std::clamp(Src->Tier - 1, 0, NumTiers - 1);
                PresentationQueue.Push({ EActionEventType::MoveTier, Src->PlayerId, Src->PlayerId, -1, Src->Tier, "MoveDown" });
                break;
            case EActionType::Defend:
                Src->bDefending = true;
                Src->Shield = std::min(20, Src->Shield + 2);
                PresentationQueue.Push({ EActionEventType::ApplyBarrier, Src->PlayerId, Src->PlayerId, 2, Src->Tier, "Guard" });
                break;
            case EActionType::Skill:
            {
                const FSkillDef* Sk = FindSkill(Cmd.SkillId);
                if (Sk && Src->SP >= Sk->SPCost)
                {
                    Src->SP -= Sk->SPCost;
                    if (Sk->ShieldGain > 0)
                    {
                        Src->Shield = std::min(20, Src->Shield + Sk->ShieldGain);
                        PresentationQueue.Push({ EActionEventType::ApplyBarrier, Src->PlayerId, Src->PlayerId, Sk->ShieldGain, Src->Tier, Sk->Id });
                    }
                    if (Sk->bGrantsStealth)
                    {
                        Src->bStealthed = true;
                        Src->Buffs.push_back({ "stealth", 2, 1, 1, true });
                        PresentationQueue.Push({ EActionEventType::ApplyBuff, Src->PlayerId, Src->PlayerId, 2, Src->Tier, "stealth" });
                    }
                    if (Sk->bProfileHint && Dst)
                    {
                        Src->PrivateProfileHint = FString("RivalHint:") + RpsToStr(Dst->PendingRps);
                        PresentationQueue.Push({ EActionEventType::ProfileHintIssued, Src->PlayerId, Dst->PlayerId, 0, Src->Tier, Sk->Id });
                    }
                    if (Sk->Damage > 0 && Dst)
                    {
                        const int32 HeightBonus = std::max(0, Src->Tier - Dst->Tier);
                        PresentationQueue.Push({ EActionEventType::PlayMontage, Src->PlayerId, Dst->PlayerId, Sk->Damage, Src->Tier, Sk->Id });
                        if (Sk->SPCost >= 2)
                        {
                            PresentationQueue.Push({ EActionEventType::CameraCut, Src->PlayerId, Dst->PlayerId, Sk->SPCost, Src->Tier, Sk->Id });
                        }
                        ApplyDamage(*Dst, Sk->Damage + HeightBonus, Sk->bIgnoresDefense, Src->PlayerId);
                        if (Sk->TierDelta != 0)
                        {
                            Dst->Tier = std::clamp(Dst->Tier + Sk->TierDelta, 0, NumTiers - 1);
                            PresentationQueue.Push({ EActionEventType::SpawnDecal, Src->PlayerId, Dst->PlayerId, Sk->Damage, Dst->Tier, "ImpactCrater" });
                        }
                    }
                    break;
                }
                // Fallback to basic strike if skill unaffordable
                if (Dst)
                {
                    const int32 HeightBonus = std::max(0, Src->Tier - Dst->Tier);
                    ApplyDamage(*Dst, Src->BaseAttack + HeightBonus, false, Src->PlayerId);
                }
                break;
            }
            case EActionType::Strike:
            default:
                if (Dst)
                {
                    int32 AtkBonus = 0;
                    for (const auto& B : Src->Buffs) AtkBonus += B.AttackBonus;
                    const int32 HeightBonus = std::max(0, Src->Tier - Dst->Tier);
                    ApplyDamage(*Dst, Src->BaseAttack + AtkBonus + HeightBonus, false, Src->PlayerId);
                }
                break;
            }
        }

        PendingActions.clear();
        TickBuffsEndOfRound();
        ++Round;
        CheckMatchOver();
        if (Phase != EGamePhase::MatchOver)
        {
            Phase = EGamePhase::BlindRPS;
        }
    }
}

FViewerMatchSnapshot FBattleSimulation::BuildViewSnapshotForPlayer(uint32 ViewerPlayerId) const
{
    FViewerMatchSnapshot Snap;
    Snap.ViewerPlayerId = ViewerPlayerId;
    Snap.Round = Round;
    Snap.Phase = Phase;
    Snap.WinnerTeamId = WinnerTeamId;
    Snap.StateHash = ComputeStateHash();

    const FUnitState* Viewer = FindUnit(ViewerPlayerId);
    const uint32 ViewerTeam = Viewer ? Viewer->TeamId : UINT32_MAX;

    Snap.VisibleUnits.reserve(Units.size());
    for (const auto& U : Units)
    {
        FUnitState Copy = U;
        const bool bIsSelf = (U.PlayerId == ViewerPlayerId);
        const bool bIsEnemy = (U.TeamId != ViewerTeam);
        if (!bIsSelf)
        {
            // NEVER leak private intel or opponent's blind RPS choice
            Copy.PrivateProfileHint.clear();
            Copy.PendingRps = ERpsChoice::None;
        }
        if (bIsEnemy && U.bStealthed)
        {
            // Anti-cheat: hide stealthed enemy tier/position from rivals
            Copy.Tier = -1;
        }
        Snap.VisibleUnits.push_back(std::move(Copy));
    }
    return Snap;
}

uint64 FBattleSimulation::ComputeStateHash() const
{
    uint64 H = 14695981039346656037ull;
    H = Fnv1aMix(H, &MatchSeed, sizeof(MatchSeed));
    H = Fnv1aMix(H, &Phase, sizeof(Phase));
    H = Fnv1aMix(H, &Round, sizeof(Round));
    H = Fnv1aMix(H, &WinnerTeamId, sizeof(WinnerTeamId));
    H = Fnv1aMix(H, &LastRpsWinnerId, sizeof(LastRpsWinnerId));
    const uint64 RngH = Rng.GetStateHash();
    H = Fnv1aMix(H, &RngH, sizeof(RngH));
    for (const auto& U : Units)
    {
        H = Fnv1aMix(H, &U.PlayerId, sizeof(U.PlayerId));
        H = Fnv1aMix(H, &U.TeamId, sizeof(U.TeamId));
        H = Fnv1aMix(H, &U.HP, sizeof(U.HP));
        H = Fnv1aMix(H, &U.SP, sizeof(U.SP));
        H = Fnv1aMix(H, &U.Shield, sizeof(U.Shield));
        H = Fnv1aMix(H, &U.Tier, sizeof(U.Tier));
        H = Fnv1aMix(H, &U.bAlive, sizeof(U.bAlive));
        H = Fnv1aMix(H, &U.bStealthed, sizeof(U.bStealthed));
        H = Fnv1aMix(H, &U.PendingRps, sizeof(U.PendingRps));
    }
    return H;
}

uint64 FBattleSimulation::ReplayAndHash(
    uint64 Seed,
    bool bBossMode,
    const TArray<FReplayPlayerSpec>& Players,
    const TArray<FInputLogEntry>& Log)
{
    FBattleSimulation Sim;
    Sim.ResetMatch(Seed, bBossMode);
    for (const auto& P : Players)
    {
        Sim.AddPlayer(P.PlayerId, P.TeamId, P.CharacterId, P.StartTier);
    }
    for (const auto& Entry : Log)
    {
        if (Entry.Phase == static_cast<uint8>(EGamePhase::BlindRPS))
        {
            Sim.SubmitBlindRps(Entry.PlayerId, static_cast<ERpsChoice>(Entry.RpsChoice));
        }
        else if (Entry.Phase == static_cast<uint8>(EGamePhase::SelectAction))
        {
            Sim.SubmitAction({ Entry.PlayerId, static_cast<EActionType>(Entry.ActionType), Entry.TargetPlayerId, Entry.SkillId, -1 });
        }
    }
    return Sim.ComputeStateHash();
}
