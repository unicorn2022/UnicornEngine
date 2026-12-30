#pragma once

#include "CoreMinimal.h"
#include "Math/UnicornMath.h"

#include <unordered_map>

enum class EInputAction : uint8
{
    Confirm = 0,
    Cancel,
    SelectSkill1,
    SelectSkill2,
    SelectSkill3,
    FocusTier1,
    FocusTier2,
    FocusTier3,
    FocusTier4,
    OrbitDrag,
    ResetCamera,
    Count
};

enum class EInputTriggerKind : uint8
{
    Key = 0,
    MouseButton,
    GamepadButton
};

struct FInputBinding
{
    EInputTriggerKind Kind = EInputTriggerKind::Key;
    int32 Code = 0; // SDL_Keycode / SDL mouse button index / SDL gamepad button index
    bool operator==(const FInputBinding& Other) const = default;
};

struct FInputActionState
{
    bool bHeld = false;
    bool bPressedThisFrame = false;
    bool bReleasedThisFrame = false;
};

// Decouples hardware keyboard/mouse/gamepad codes from semantic game actions (M29-1 / GAP-01).
class FInputActionMap
{
public:
    FInputActionMap();

    void BindAction(EInputAction Action, const FInputBinding& Binding);
    void ClearBindings(EInputAction Action);
    void LoadDefaultBindings();

    // Feed raw platform events (no SDL header leak into consumers or headless unit tests).
    void InjectKeyState(int32 KeyCode, bool bDown);
    void InjectMouseButtonState(int32 Button, bool bDown);
    void InjectGamepadButtonState(int32 Button, bool bDown);
    void InjectMouseDelta(float Dx, float Dy, float WheelDelta);

    void BeginFrame();

    bool IsActionHeld(EInputAction Action) const;
    bool WasActionPressed(EInputAction Action) const;
    bool WasActionReleased(EInputAction Action) const;
    FVector2D ConsumeOrbitDelta();
    float ConsumeWheelDelta() { const float W = PendingWheel; PendingWheel = 0.0f; return W; }

    const TArray<FInputBinding>& GetBindings(EInputAction Action) const;

private:
    void SetBindingState(EInputTriggerKind Kind, int32 Code, bool bDown);

    TArray<FInputBinding> ActionBindings[static_cast<size_t>(EInputAction::Count)];
    FInputActionState ActionStates[static_cast<size_t>(EInputAction::Count)]{};
    std::unordered_map<uint64, bool> ActiveRawInputs;
    FVector2D PendingOrbitDelta{ 0.0f, 0.0f };
    float PendingWheel = 0.0f;
};
