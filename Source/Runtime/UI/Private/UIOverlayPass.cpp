#include "UIOverlayPass.h"
#include "DynamicRHI.h"
#include "Logging/LogMacros.h"

#include <SDL.h>
#include <imgui.h>
#include <imgui_impl_sdl2.h>
#include <imgui_impl_vulkan.h>
#include <volk.h>

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace
{
    struct FHudDrawSnapshot
    {
        ImDrawData DrawData;
        TArray<ImDrawList*> OwnedLists;
        TArray<ImDrawList*> RawPtrs;

        ~FHudDrawSnapshot()
        {
            DrawData.CmdLists.Data = nullptr;
            DrawData.CmdLists.Size = 0;
            DrawData.CmdLists.Capacity = 0;
            for (ImDrawList* DL : OwnedLists) IM_DELETE(DL);
        }
    };

    TSharedPtr<FHudDrawSnapshot> CloneImDrawData(const ImDrawData* Src)
    {
        if (!Src || !Src->Valid) return nullptr;
        auto Snap = std::make_shared<FHudDrawSnapshot>();
        Snap->DrawData = *Src;
        Snap->OwnedLists.reserve(static_cast<size_t>(Src->CmdListsCount));
        Snap->RawPtrs.reserve(static_cast<size_t>(Src->CmdListsCount));
        for (int i = 0; i < Src->CmdListsCount; ++i)
        {
            ImDrawList* Copy = Src->CmdLists[i]->CloneOutput();
            Snap->OwnedLists.push_back(Copy);
            Snap->RawPtrs.push_back(Copy);
        }
        Snap->DrawData.CmdLists.Data = Snap->RawPtrs.data();
        Snap->DrawData.CmdLists.Size = static_cast<int>(Snap->RawPtrs.size());
        Snap->DrawData.CmdLists.Capacity = static_cast<int>(Snap->RawPtrs.capacity());
        return Snap;
    }

    VkFormat ToVkHudFormat(EPixelFormat Fmt)
    {
        switch (Fmt)
        {
        case EPixelFormat::B8G8R8A8_SRGB:  return VK_FORMAT_B8G8R8A8_SRGB;
        case EPixelFormat::B8G8R8A8_UNORM: return VK_FORMAT_B8G8R8A8_UNORM;
        case EPixelFormat::R8G8B8A8_SRGB:  return VK_FORMAT_R8G8B8A8_SRGB;
        default:                           return VK_FORMAT_R8G8B8A8_UNORM;
        }
    }
}

FUIOverlayPass::~FUIOverlayPass()
{
    Shutdown();
}

void FUIOverlayPass::ApplyDarkGoldCyanTheme()
{
    ImGuiStyle& S = ImGui::GetStyle();
    S.WindowRounding = 6.0f;
    S.FrameRounding = 4.0f;
    S.GrabRounding = 4.0f;
    S.WindowBorderSize = 1.0f;

    auto* C = S.Colors;
    C[ImGuiCol_WindowBg]         = ImVec4(0.05f, 0.06f, 0.09f, 0.86f);
    C[ImGuiCol_Border]           = ImVec4(0.76f, 0.60f, 0.25f, 0.55f); // dark gold
    C[ImGuiCol_Text]             = ImVec4(0.93f, 0.95f, 0.98f, 1.00f);
    C[ImGuiCol_TitleBg]          = ImVec4(0.08f, 0.10f, 0.15f, 0.95f);
    C[ImGuiCol_TitleBgActive]    = ImVec4(0.12f, 0.16f, 0.22f, 0.98f);
    C[ImGuiCol_Button]           = ImVec4(0.10f, 0.24f, 0.34f, 0.90f); // cyan-blue
    C[ImGuiCol_ButtonHovered]    = ImVec4(0.16f, 0.42f, 0.56f, 0.95f);
    C[ImGuiCol_ButtonActive]     = ImVec4(0.76f, 0.58f, 0.22f, 0.95f); // gold highlight
    C[ImGuiCol_FrameBg]          = ImVec4(0.08f, 0.11f, 0.16f, 0.85f);
    C[ImGuiCol_Header]           = ImVec4(0.14f, 0.34f, 0.46f, 0.85f);
    C[ImGuiCol_HeaderHovered]    = ImVec4(0.20f, 0.46f, 0.60f, 0.95f);
}

bool FUIOverlayPass::Initialize(SDL_Window* Window, FDynamicRHI& RHI, EPixelFormat OutputFormat)
{
    if (bInitialized || !Window) return bInitialized;
    void *InstPtr = nullptr, *PdPtr = nullptr, *DevPtr = nullptr, *Gipa = nullptr, *Gdpa = nullptr;
    if (!RHI.GetNativeVulkanHandles(InstPtr, PdPtr, DevPtr, Gipa, Gdpa))
    {
        return false;
    }

    VkInstance Inst = static_cast<VkInstance>(InstPtr);
    VkPhysicalDevice Pd = static_cast<VkPhysicalDevice>(PdPtr);
    VkDevice Dev = static_cast<VkDevice>(DevPtr);
    Device = Dev;

    VkDescriptorPoolSize PoolSizes[] = {
        { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 16 }
    };
    VkDescriptorPoolCreateInfo PInfo{};
    PInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    PInfo.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
    PInfo.maxSets = 16;
    PInfo.poolSizeCount = 1;
    PInfo.pPoolSizes = PoolSizes;
    VkDescriptorPool Pool = VK_NULL_HANDLE;
    if (vkCreateDescriptorPool(Dev, &PInfo, nullptr, &Pool) != VK_SUCCESS)
    {
        return false;
    }
    DescriptorPool = Pool;

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ApplyDarkGoldCyanTheme();

    ImGui_ImplVulkan_LoadFunctions([](const char* FnName, void* User) -> PFN_vkVoidFunction {
        return vkGetInstanceProcAddr(static_cast<VkInstance>(User), FnName);
    }, Inst);

    if (!ImGui_ImplSDL2_InitForVulkan(Window))
    {
        Shutdown();
        return false;
    }

    ImGui_ImplVulkan_InitInfo Init{};
    Init.Instance = Inst;
    Init.PhysicalDevice = Pd;
    Init.Device = Dev;
    Init.QueueFamily = 0;
    Init.DescriptorPool = Pool;
    Init.MinImageCount = 2;
    Init.ImageCount = 2;
    Init.UseDynamicRendering = true;
    Init.PipelineRenderingCreateInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO_KHR;
    Init.PipelineRenderingCreateInfo.colorAttachmentCount = 1;
    VkFormat ColorFmt = ToVkHudFormat(OutputFormat);
    Init.PipelineRenderingCreateInfo.pColorAttachmentFormats = &ColorFmt;
    if (!ImGui_ImplVulkan_Init(&Init))
    {
        Shutdown();
        return false;
    }

    bInitialized = true;
    return true;
}

void FUIOverlayPass::Shutdown()
{
    if (bInitialized)
    {
        ImGui_ImplVulkan_Shutdown();
        ImGui_ImplSDL2_Shutdown();
        ImGui::DestroyContext();
        bInitialized = false;
    }
    if (DescriptorPool && Device)
    {
        vkDestroyDescriptorPool(static_cast<VkDevice>(Device), static_cast<VkDescriptorPool>(DescriptorPool), nullptr);
    }
    DescriptorPool = nullptr;
    Device = nullptr;
}

bool FUIOverlayPass::ProcessEvent(const SDL_Event& Ev)
{
    if (!bInitialized) return false;
    ImGui_ImplSDL2_ProcessEvent(&Ev);
    return ImGui::GetIO().WantCaptureMouse || ImGui::GetIO().WantCaptureKeyboard;
}

void FUIOverlayPass::BeginFrame()
{
    if (!bInitialized) return;
    ImGui_ImplVulkan_NewFrame();
    ImGui_ImplSDL2_NewFrame();
    ImGui::NewFrame();
}

bool FUIOverlayPass::ProjectWorldToScreen(
    const FVector& WorldPos,
    const FMatrix& ViewProj,
    const FIntPoint& ViewportSize,
    FVector2D& OutScreenPos)
{
    const float* M = ViewProj.Data();
    const float Cx = M[0] * WorldPos.X + M[4] * WorldPos.Y + M[8]  * WorldPos.Z + M[12];
    const float Cy = M[1] * WorldPos.X + M[5] * WorldPos.Y + M[9]  * WorldPos.Z + M[13];
    const float Cw = M[3] * WorldPos.X + M[7] * WorldPos.Y + M[11] * WorldPos.Z + M[15];
    if (Cw <= 1e-4f) return false;
    const float NdcX = Cx / Cw;
    const float NdcY = Cy / Cw;
    if (NdcX < -1.1f || NdcX > 1.1f || NdcY < -1.1f || NdcY > 1.1f) return false;
    OutScreenPos.X = (NdcX * 0.5f + 0.5f) * static_cast<float>(ViewportSize.X);
    OutScreenPos.Y = (0.5f - NdcY * 0.5f) * static_cast<float>(ViewportSize.Y);
    return true;
}

void FUIOverlayPass::Render(FGameHudState& State, const FMatrix& ViewProj, const FIntPoint& ViewportSize)
{
    if (!bInitialized || State.ScreenMode == EGameScreenMode::Hidden) return;

    const float W = static_cast<float>(std::max(1, ViewportSize.X));
    const float H = static_cast<float>(std::max(1, ViewportSize.Y));

    if (State.ScreenMode == EGameScreenMode::MainMenu || State.ScreenMode == EGameScreenMode::Lobby)
    {
        ImGui::SetNextWindowPos(ImVec2(W * 0.5f, H * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
        ImGui::SetNextWindowSize(ImVec2(380.0f, 240.0f), ImGuiCond_Always);
        ImGui::Begin("##MainMenu", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize);
        ImGui::TextColored(ImVec4(0.92f, 0.74f, 0.30f, 1.0f), "%s", State.Title.c_str());
        ImGui::TextDisabled("%s", State.Subtitle.c_str());
        if (!State.RoomCode.empty())
        {
            ImGui::Separator();
            ImGui::Text("Room: %s", State.RoomCode.c_str());
        }
        ImGui::Spacing();
        if (ImGui::Button("Start Match", ImVec2(-1.0f, 40.0f))) State.bPendingStartMatch = true;
        ImGui::End();
        return;
    }

    if (State.ScreenMode == EGameScreenMode::Result)
    {
        ImGui::SetNextWindowPos(ImVec2(W * 0.5f, H * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
        ImGui::SetNextWindowSize(ImVec2(360.0f, 180.0f), ImGuiCond_Always);
        ImGui::Begin("##Result", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize);
        ImGui::TextColored(ImVec4(0.95f, 0.78f, 0.28f, 1.0f), "%s", State.MatchResultBanner.c_str());
        ImGui::Spacing();
        if (ImGui::Button("Return to Menu", ImVec2(-1.0f, 36.0f))) State.bPendingReturnMenu = true;
        ImGui::End();
        return;
    }

    // 1. 3D -> 2D world-projected character HP/SP/status bars
    ImDrawList* Draw = ImGui::GetBackgroundDrawList();
    for (const auto& Ch : State.Characters)
    {
        if (Ch.bHidden) continue;
        FVector2D Pos;
        if (!ProjectWorldToScreen(Ch.WorldHeadPos, ViewProj, ViewportSize, Pos)) continue;
        const float BarW = 92.0f;
        const float BarH = 8.0f;
        const ImVec2 TL(Pos.X - BarW * 0.5f, Pos.Y - 22.0f);
        const ImVec2 BR(Pos.X + BarW * 0.5f, Pos.Y - 22.0f + BarH);
        const float HpFrac = std::clamp(static_cast<float>(Ch.HP) / static_cast<float>(std::max(1, Ch.MaxHP)), 0.0f, 1.0f);
        const ImU32 FillCol = Ch.bIsAlly ? IM_COL32(60, 200, 220, 235) : IM_COL32(220, 80, 68, 235);
        Draw->AddRectFilled(TL, BR, IM_COL32(12, 16, 22, 210), 2.0f);
        Draw->AddRectFilled(TL, ImVec2(TL.x + BarW * HpFrac, BR.y), FillCol, 2.0f);
        Draw->AddRect(TL, BR, IM_COL32(195, 152, 65, 220), 2.0f);
        for (int s = 0; s < Ch.MaxSP; ++s)
        {
            const ImVec2 SC(TL.x + 6.0f + s * 11.0f, BR.y + 6.0f);
            Draw->AddCircleFilled(SC, 4.0f, (s < Ch.SP) ? IM_COL32(245, 200, 75, 255) : IM_COL32(45, 50, 62, 200));
        }
        Draw->AddText(ImVec2(TL.x, TL.y - 16.0f), IM_COL32(235, 240, 248, 255), Ch.DisplayName.c_str());
    }

    // 2. Right-side 4-tier vertical profile minimap
    ImGui::SetNextWindowPos(ImVec2(W - 148.0f, 16.0f), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(132.0f, 228.0f), ImGuiCond_Always);
    ImGui::Begin("##TierMinimap", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize);
    ImGui::TextColored(ImVec4(0.92f, 0.74f, 0.30f, 1.0f), "Tiers R%d", State.ActiveRound);
    for (int Tier = 3; Tier >= 0; --Tier)
    {
        char Label[32]{};
        std::snprintf(Label, sizeof(Label), "T%d", Tier + 1);
        const bool bActive = (State.FocusedTier == Tier);
        if (bActive) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.74f, 0.56f, 0.20f, 0.90f));
        if (ImGui::Button(Label, ImVec2(-1.0f, 40.0f)))
        {
            State.PendingTierClick = Tier;
        }
        if (bActive) ImGui::PopStyleColor();
        const ImVec2 RMin = ImGui::GetItemRectMin();
        const ImVec2 RMax = ImGui::GetItemRectMax();
        for (const auto& Pin : State.MinimapPins)
        {
            if (Pin.Tier != Tier) continue;
            const float Px = RMin.x + 28.0f + std::clamp(Pin.NormalizedX, 0.0f, 1.0f) * (RMax.x - RMin.x - 40.0f);
            const float Py = (RMin.y + RMax.y) * 0.5f;
            Draw->AddCircleFilled(ImVec2(Px, Py), 5.0f,
                Pin.bIsAlly ? IM_COL32(60, 215, 235, 255) : IM_COL32(235, 85, 70, 255));
        }
    }
    ImGui::End();

    // 3. Blind RPS countdown overlay
    if (State.BlindRpsCountdownSec >= 0.0f)
    {
        ImGui::SetNextWindowPos(ImVec2(W * 0.5f, 48.0f), ImGuiCond_Always, ImVec2(0.5f, 0.0f));
        ImGui::SetNextWindowSize(ImVec2(260.0f, 76.0f), ImGuiCond_Always);
        ImGui::Begin("##RpsTimer", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize);
        ImGui::TextColored(ImVec4(0.32f, 0.85f, 0.95f, 1.0f), "Blind RPS: %.1fs", State.BlindRpsCountdownSec);
        if (ImGui::Button("Confirm Choice", ImVec2(-1.0f, 28.0f))) State.bPendingConfirmRps = true;
        ImGui::End();
    }

    // 4. Bottom action bar with disabled-reason hover tooltip
    if (!State.SkillSlots.empty())
    {
        const float BarWidth = std::max(280.0f, static_cast<float>(State.SkillSlots.size()) * 144.0f + 24.0f);
        ImGui::SetNextWindowPos(ImVec2(W * 0.5f, H - 18.0f), ImGuiCond_Always, ImVec2(0.5f, 1.0f));
        ImGui::SetNextWindowSize(ImVec2(BarWidth, 68.0f), ImGuiCond_Always);
        ImGui::Begin("##ActionBar", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize);
        for (size_t i = 0; i < State.SkillSlots.size(); ++i)
        {
            const auto& Sk = State.SkillSlots[i];
            if (i > 0) ImGui::SameLine();
            ImGui::BeginDisabled(!Sk.bEnabled);
            char BtnText[96]{};
            std::snprintf(BtnText, sizeof(BtnText), "[%s] %s (%d)", Sk.HotkeyLabel.c_str(), Sk.SkillName.c_str(), Sk.SPCost);
            if (ImGui::Button(BtnText, ImVec2(132.0f, 44.0f)))
            {
                State.PendingSkillClick = static_cast<int32>(i);
            }
            ImGui::EndDisabled();
            if (!Sk.bEnabled && !Sk.DisabledReason.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            {
                ImGui::SetTooltip("%s", Sk.DisabledReason.c_str());
            }
        }
        ImGui::End();
    }

    // 5. Compact battle log (bottom-left)
    if (!State.BattleLog.empty())
    {
        ImGui::SetNextWindowPos(ImVec2(16.0f, H - 16.0f), ImGuiCond_Always, ImVec2(0.0f, 1.0f));
        ImGui::SetNextWindowSize(ImVec2(300.0f, 130.0f), ImGuiCond_Always);
        ImGui::Begin("##BattleLog", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize);
        const size_t Start = (State.BattleLog.size() > 6) ? (State.BattleLog.size() - 6) : 0;
        for (size_t i = Start; i < State.BattleLog.size(); ++i)
        {
            ImGui::TextWrapped("%s", State.BattleLog[i].c_str());
        }
        ImGui::End();
    }
}

void FUIOverlayPass::EndFrameAndEnqueue(FRDGBuilder& Builder, FRDGTextureHandle TargetHandle, const FIntPoint& ViewportSize)
{
    if (!bInitialized) return;
    ImGui::Render();
    auto DrawSnap = CloneImDrawData(ImGui::GetDrawData());
    if (!DrawSnap) return;

    Builder.AddPass("RuntimeUIOverlayPass", {}, { { TargetHandle, ERHIAccess::RTV } },
        [TargetHandle, ViewportSize, DrawSnap](FRDGPassExecuteContext& Ctx)
    {
        FRHIRenderingInfo Info;
        Info.RenderArea = ViewportSize;
        Info.ColorAttachments = {
            { Ctx.GetTexture(TargetHandle), ELoadOp::Load, EStoreOp::Store, FLinearColor(0, 0, 0, 1) }
        };
        Ctx.RHICmdList.BeginRendering(Info);
        Ctx.RHICmdList.ExecuteCustomNative([DrawSnap](void* NativeCmd) {
            ImGui_ImplVulkan_RenderDrawData(&DrawSnap->DrawData, static_cast<VkCommandBuffer>(NativeCmd));
        });
        Ctx.RHICmdList.EndRendering();
    });
}
