#pragma once

#include "CoreMinimal.h"
#include "Math/UnicornMath.h"

enum class EGameScreenMode : uint8
{
    Hidden = 0,
    MainMenu,
    Lobby,
    CharacterSelect,
    InMatch,
    Result
};

struct FHudCharacterBar
{
    uint64 EntityId = 0;
    FString DisplayName;
    FVector WorldHeadPos{ 0.0f, 0.0f, 180.0f };
    int32 HP = 100;
    int32 MaxHP = 100;
    int32 SP = 0;
    int32 MaxSP = 3;
    int32 Tier = 0; // 0..3
    bool bIsAlly = true;
    bool bHidden = false;
    TArray<FString> StatusTags;
};

struct FHudSkillSlot
{
    FString SkillName;
    FString HotkeyLabel;
    int32 SPCost = 0;
    bool bEnabled = true;
    FString DisabledReason;
};

struct FHudTierActorPin
{
    FString Label;
    float NormalizedX = 0.5f; // [0, 1] horizontal slot within tier
    int32 Tier = 0;           // 0..3 (bottom..top)
    bool bIsAlly = true;
};

struct FGameHudState
{
    EGameScreenMode ScreenMode = EGameScreenMode::Hidden;
    FString Title = "FOUR TIERS";
    FString Subtitle = "UnicornEngine Tactical Arena";
    FString RoomCode;
    int32 ActiveRound = 1;
    int32 FocusedTier = 0;
    float BlindRpsCountdownSec = -1.0f; // >= 0 shows blind RPS countdown overlay
    FString MatchResultBanner;

    TArray<FHudCharacterBar> Characters;
    TArray<FHudSkillSlot> SkillSlots;
    TArray<FHudTierActorPin> MinimapPins;
    TArray<FString> BattleLog;

    // Outbound UI commands consumed by game loop
    int32 PendingSkillClick = -1;
    int32 PendingTierClick = -1;
    bool bPendingStartMatch = false;
    bool bPendingConfirmRps = false;
    bool bPendingReturnMenu = false;
};

// Backend-agnostic HUD renderer abstraction (ImGui default, RmlUi ready).
class IGameHudRenderer
{
public:
    virtual ~IGameHudRenderer() = default;
    virtual void Render(FGameHudState& State, const FMatrix& ViewProj, const FIntPoint& ViewportSize) = 0;
};
