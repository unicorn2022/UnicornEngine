#include "InputActionMap.h"

namespace
{
    uint64 MakeRawKey(EInputTriggerKind Kind, int32 Code)
    {
        return (static_cast<uint64>(static_cast<uint8>(Kind)) << 32u) | static_cast<uint32>(Code);
    }

    // Standard SDL keycode constants kept decoupled from <SDL.h> for zero-dependency unit tests.
    constexpr int32 Key_Return = 13;
    constexpr int32 Key_Space  = 32;
    constexpr int32 Key_Escape = 27;
    constexpr int32 Key_1      = '1';
    constexpr int32 Key_2      = '2';
    constexpr int32 Key_3      = '3';
    constexpr int32 Key_4      = '4';
    constexpr int32 Key_Q      = 'q';
    constexpr int32 Key_W      = 'w';
    constexpr int32 Key_E      = 'e';
    constexpr int32 Key_R      = 'r';
    constexpr int32 Mouse_Left  = 1;
    constexpr int32 Mouse_Right = 3;
    constexpr int32 Pad_A       = 0;
    constexpr int32 Pad_B       = 1;
    constexpr int32 Pad_X       = 2;
    constexpr int32 Pad_Y       = 3;
    constexpr int32 Pad_Back    = 4;
}

FInputActionMap::FInputActionMap()
{
    LoadDefaultBindings();
}

void FInputActionMap::LoadDefaultBindings()
{
    for (auto& List : ActionBindings) List.clear();

    BindAction(EInputAction::Confirm,      { EInputTriggerKind::Key,           Key_Return });
    BindAction(EInputAction::Confirm,      { EInputTriggerKind::Key,           Key_Space });
    BindAction(EInputAction::Confirm,      { EInputTriggerKind::MouseButton,   Mouse_Left });
    BindAction(EInputAction::Confirm,      { EInputTriggerKind::GamepadButton, Pad_A });

    BindAction(EInputAction::Cancel,       { EInputTriggerKind::Key,           Key_Escape });
    BindAction(EInputAction::Cancel,       { EInputTriggerKind::GamepadButton, Pad_B });

    BindAction(EInputAction::SelectSkill1, { EInputTriggerKind::Key,           Key_Q });
    BindAction(EInputAction::SelectSkill1, { EInputTriggerKind::GamepadButton, Pad_X });
    BindAction(EInputAction::SelectSkill2, { EInputTriggerKind::Key,           Key_W });
    BindAction(EInputAction::SelectSkill2, { EInputTriggerKind::GamepadButton, Pad_Y });
    BindAction(EInputAction::SelectSkill3, { EInputTriggerKind::Key,           Key_E });

    BindAction(EInputAction::FocusTier1,   { EInputTriggerKind::Key,           Key_1 });
    BindAction(EInputAction::FocusTier2,   { EInputTriggerKind::Key,           Key_2 });
    BindAction(EInputAction::FocusTier3,   { EInputTriggerKind::Key,           Key_3 });
    BindAction(EInputAction::FocusTier4,   { EInputTriggerKind::Key,           Key_4 });

    BindAction(EInputAction::OrbitDrag,    { EInputTriggerKind::MouseButton,   Mouse_Right });
    BindAction(EInputAction::ResetCamera,  { EInputTriggerKind::Key,           Key_R });
    BindAction(EInputAction::ResetCamera,  { EInputTriggerKind::GamepadButton, Pad_Back });
}

void FInputActionMap::BindAction(EInputAction Action, const FInputBinding& Binding)
{
    const size_t Idx = static_cast<size_t>(Action);
    if (Idx >= static_cast<size_t>(EInputAction::Count)) return;
    auto& List = ActionBindings[Idx];
    for (const auto& Existing : List)
    {
        if (Existing == Binding) return;
    }
    List.push_back(Binding);
}

void FInputActionMap::ClearBindings(EInputAction Action)
{
    const size_t Idx = static_cast<size_t>(Action);
    if (Idx >= static_cast<size_t>(EInputAction::Count)) return;
    ActionBindings[Idx].clear();
}

void FInputActionMap::BeginFrame()
{
    for (auto& S : ActionStates)
    {
        S.bPressedThisFrame = false;
        S.bReleasedThisFrame = false;
    }
}

void FInputActionMap::SetBindingState(EInputTriggerKind Kind, int32 Code, bool bDown)
{
    ActiveRawInputs[MakeRawKey(Kind, Code)] = bDown;

    for (size_t i = 0; i < static_cast<size_t>(EInputAction::Count); ++i)
    {
        bool bMatches = false;
        for (const auto& B : ActionBindings[i])
        {
            if (B.Kind == Kind && B.Code == Code)
            {
                bMatches = true;
                break;
            }
        }
        if (!bMatches) continue;

        bool bAnyHeld = false;
        for (const auto& B : ActionBindings[i])
        {
            auto It = ActiveRawInputs.find(MakeRawKey(B.Kind, B.Code));
            if (It != ActiveRawInputs.end() && It->second)
            {
                bAnyHeld = true;
                break;
            }
        }

        auto& St = ActionStates[i];
        if (bAnyHeld && !St.bHeld) St.bPressedThisFrame = true;
        if (!bAnyHeld && St.bHeld) St.bReleasedThisFrame = true;
        St.bHeld = bAnyHeld;
    }
}

void FInputActionMap::InjectKeyState(int32 KeyCode, bool bDown)
{
    SetBindingState(EInputTriggerKind::Key, KeyCode, bDown);
}

void FInputActionMap::InjectMouseButtonState(int32 Button, bool bDown)
{
    SetBindingState(EInputTriggerKind::MouseButton, Button, bDown);
}

void FInputActionMap::InjectGamepadButtonState(int32 Button, bool bDown)
{
    SetBindingState(EInputTriggerKind::GamepadButton, Button, bDown);
}

void FInputActionMap::InjectMouseDelta(float Dx, float Dy, float WheelDelta)
{
    PendingOrbitDelta.X += Dx;
    PendingOrbitDelta.Y += Dy;
    PendingWheel += WheelDelta;
}

bool FInputActionMap::IsActionHeld(EInputAction Action) const
{
    const size_t Idx = static_cast<size_t>(Action);
    return (Idx < static_cast<size_t>(EInputAction::Count)) ? ActionStates[Idx].bHeld : false;
}

bool FInputActionMap::WasActionPressed(EInputAction Action) const
{
    const size_t Idx = static_cast<size_t>(Action);
    return (Idx < static_cast<size_t>(EInputAction::Count)) ? ActionStates[Idx].bPressedThisFrame : false;
}

bool FInputActionMap::WasActionReleased(EInputAction Action) const
{
    const size_t Idx = static_cast<size_t>(Action);
    return (Idx < static_cast<size_t>(EInputAction::Count)) ? ActionStates[Idx].bReleasedThisFrame : false;
}

FVector2D FInputActionMap::ConsumeOrbitDelta()
{
    const FVector2D Out = PendingOrbitDelta;
    PendingOrbitDelta = { 0.0f, 0.0f };
    return Out;
}

const TArray<FInputBinding>& FInputActionMap::GetBindings(EInputAction Action) const
{
    static const TArray<FInputBinding> Empty;
    const size_t Idx = static_cast<size_t>(Action);
    return (Idx < static_cast<size_t>(EInputAction::Count)) ? ActionBindings[Idx] : Empty;
}
