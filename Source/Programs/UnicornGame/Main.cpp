#include "CoreMinimal.h"
#include "Logging/LogMacros.h"
#include "Math/UnicornMath.h"
#include "HAL/TaskGraph.h"
#include "Localization/LocalizationManager.h"
#include "VulkanDynamicRHI.h"
#include "RenderingThread.h"
#include "ShaderCompiler.h"

#include <SDL.h>
#include <SDL_syswm.h>
#include <windows.h>

namespace
{
    struct FCubeVertex
    {
        float Pos[3];
        float Normal[3];
        float UV[2];
    };

    // Must match /RenderCore/Common/CommonTypes.ush (112 bytes <= 128B limit)
    struct FM1CubePushConstants
    {
        float MVP[16];
        float NormalRow0[3];
        uint32 AlbedoTexIndex = 0;
        float NormalRow1[3];
        uint32 SamplerIndex = 0;
        float NormalRow2[3];
        float Time = 0.0f;
    };
    static_assert(sizeof(FM1CubePushConstants) == 112, "Push constants layout mismatch!");

    void BuildCubeMesh(TArray<FCubeVertex>& OutVertices, TArray<uint32>& OutIndices)
    {
        // Unit cube scaled to 100 cm (1 m) in UE LH Z-Up space (+X Fwd, +Y Right, +Z Up)
        constexpr float H = 50.0f;
        const FCubeVertex Faces[24] = {
            // +X (Front)
            {{ H,-H,-H}, { 1, 0, 0}, {0,1}}, {{ H, H,-H}, { 1, 0, 0}, {1,1}},
            {{ H, H, H}, { 1, 0, 0}, {1,0}}, {{ H,-H, H}, { 1, 0, 0}, {0,0}},
            // -X (Back)
            {{-H, H,-H}, {-1, 0, 0}, {0,1}}, {{-H,-H,-H}, {-1, 0, 0}, {1,1}},
            {{-H,-H, H}, {-1, 0, 0}, {1,0}}, {{-H, H, H}, {-1, 0, 0}, {0,0}},
            // +Y (Right)
            {{ H, H,-H}, { 0, 1, 0}, {0,1}}, {{-H, H,-H}, { 0, 1, 0}, {1,1}},
            {{-H, H, H}, { 0, 1, 0}, {1,0}}, {{ H, H, H}, { 0, 1, 0}, {0,0}},
            // -Y (Left)
            {{-H,-H,-H}, { 0,-1, 0}, {0,1}}, {{ H,-H,-H}, { 0,-1, 0}, {1,1}},
            {{ H,-H, H}, { 0,-1, 0}, {1,0}}, {{-H,-H, H}, { 0,-1, 0}, {0,0}},
            // +Z (Top)
            {{ H,-H, H}, { 0, 0, 1}, {0,1}}, {{ H, H, H}, { 0, 0, 1}, {1,1}},
            {{-H, H, H}, { 0, 0, 1}, {1,0}}, {{-H,-H, H}, { 0, 0, 1}, {0,0}},
            // -Z (Bottom)
            {{-H,-H,-H}, { 0, 0,-1}, {0,1}}, {{-H, H,-H}, { 0, 0,-1}, {1,1}},
            {{ H, H,-H}, { 0, 0,-1}, {1,0}}, {{ H,-H,-H}, { 0, 0,-1}, {0,0}},
        };
        OutVertices.assign(std::begin(Faces), std::end(Faces));
        OutIndices.clear();
        for (uint32 f = 0; f < 6; ++f)
        {
            const uint32 Base = f * 4;
            OutIndices.push_back(Base + 0); OutIndices.push_back(Base + 1); OutIndices.push_back(Base + 2);
            OutIndices.push_back(Base + 0); OutIndices.push_back(Base + 2); OutIndices.push_back(Base + 3);
        }
    }

    TArray<uint8> GenerateCheckerboardTextureRGBA(uint32 Size)
    {
        TArray<uint8> Pixels(Size * Size * 4);
        for (uint32 y = 0; y < Size; ++y)
        {
            for (uint32 x = 0; x < Size; ++x)
            {
                const bool bEven = (((x / 32) + (y / 32)) % 2) == 0;
                const uint32 Idx = (y * Size + x) * 4;
                const float u = static_cast<float>(x) / static_cast<float>(Size);
                const float v = static_cast<float>(y) / static_cast<float>(Size);
                if (bEven)
                {
                    Pixels[Idx + 0] = static_cast<uint8>(70 + u * 165);
                    Pixels[Idx + 1] = static_cast<uint8>(120 + v * 120);
                    Pixels[Idx + 2] = 240;
                }
                else
                {
                    Pixels[Idx + 0] = 240;
                    Pixels[Idx + 1] = static_cast<uint8>(140 + u * 90);
                    Pixels[Idx + 2] = static_cast<uint8>(60 + v * 120);
                }
                Pixels[Idx + 3] = 255;
            }
        }
        return Pixels;
    }

    uint32 ParseSmokeFrames(int Argc, char** Argv)
    {
        for (int i = 1; i + 1 < Argc; ++i)
        {
            if (std::strcmp(Argv[i], "--smoke-frames") == 0)
            {
                return static_cast<uint32>(std::max(1, std::atoi(Argv[i + 1])));
            }
        }
        return 0;
    }
}

int main(int Argc, char** Argv)
{
    SetCurrentThreadName("GameThread");
    const uint32 GTIdHash = static_cast<uint32>(std::hash<std::thread::id>{}(std::this_thread::get_id()));
    const uint32 SmokeFrames = ParseSmokeFrames(Argc, Argv);

    UNICORN_LOG(LogTemp, Display, "UnicornEngine Game Mode 启动 (GameThread IdHash=%u, SmokeFrames=%u)", GTIdHash, SmokeFrames);

    // 1. Core services
    FLocalizationManager::Get().LoadDefaultEngineLanguages();
    FTaskGraph::Get().Initialize();

    // 2. SDL2 Window
    if (SDL_Init(SDL_INIT_VIDEO) != 0)
    {
        UNICORN_LOG(LogTemp, Error, "SDL_Init 失败: %s", SDL_GetError());
        return 1;
    }

    constexpr uint32 InitialW = 1280;
    constexpr uint32 InitialH = 720;
    Uint32 WindowFlags = SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE;
    if (SmokeFrames > 0)
    {
        WindowFlags |= SDL_WINDOW_HIDDEN;
    }

    SDL_Window* Window = SDL_CreateWindow(
        "UnicornEngine Game (M1)",
        SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
        static_cast<int>(InitialW), static_cast<int>(InitialH),
        WindowFlags);
    if (!Window)
    {
        UNICORN_LOG(LogTemp, Error, "SDL_CreateWindow 失败: %s", SDL_GetError());
        SDL_Quit();
        return 1;
    }

    // Apply embedded UnicornEngine icon (resource ID 101) to window title bar & taskbar
    {
        SDL_SysWMinfo WmInfo{};
        SDL_VERSION(&WmInfo.version);
        if (SDL_GetWindowWMInfo(Window, &WmInfo) && WmInfo.subsystem == SDL_SYSWM_WINDOWS)
        {
            HWND Hwnd = WmInfo.info.win.window;
            HINSTANCE HInst = GetModuleHandleW(nullptr);
            HICON BigIcon = static_cast<HICON>(LoadImageW(HInst, MAKEINTRESOURCEW(101), IMAGE_ICON, 256, 256, LR_DEFAULTCOLOR));
            HICON SmallIcon = static_cast<HICON>(LoadImageW(HInst, MAKEINTRESOURCEW(101), IMAGE_ICON, 32, 32, LR_DEFAULTCOLOR));
            if (BigIcon)   SendMessageW(Hwnd, WM_SETICON, ICON_BIG,   reinterpret_cast<LPARAM>(BigIcon));
            if (SmallIcon) SendMessageW(Hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(SmallIcon));
        }
    }

    // 3. Vulkan 1.3 RHI + RHIThread
    FVulkanDynamicRHI VulkanRHI;
    if (!VulkanRHI.Initialize(Window, InitialW, InitialH, /*bEnableRHIThread=*/true))
    {
        UNICORN_LOG(LogTemp, Error, "VulkanRHI 初始化失败");
        SDL_DestroyWindow(Window);
        SDL_Quit();
        return 2;
    }

    // 4. Shader compiler manager (HLSL/DXC primary + Slang dual backend)
    FShaderCompilerManager::Get().InitializeDefaultMappings();

    FShaderCompileRequest VSReq{};
    VSReq.VirtualPath = "/RenderCore/Common/M1TestCube.usf";
    VSReq.EntryPoint = "MainVS";
    VSReq.Frequency = EShaderFrequency::Vertex;
    const auto VSOut = FShaderCompilerManager::Get().CompileShader(VSReq);

    FShaderCompileRequest PSReq{};
    PSReq.VirtualPath = "/RenderCore/Common/M1TestCube.usf";
    PSReq.EntryPoint = "MainPS";
    PSReq.Frequency = EShaderFrequency::Pixel;
    const auto PSOut = FShaderCompilerManager::Get().CompileShader(PSReq);

    if (!VSOut.bSuccess || !PSOut.bSuccess)
    {
        UNICORN_LOG(LogTemp, Error, "M1TestCube Shader 编译失败");
        VulkanRHI.Shutdown();
        SDL_DestroyWindow(Window);
        SDL_Quit();
        return 3;
    }

    // 5. Create GPU resources (Cube VB/IB, Bindless Texture & Sampler, Graphics PSO)
    TArray<FCubeVertex> Verts;
    TArray<uint32> Indices;
    BuildCubeMesh(Verts, Indices);

    FRHIBufferRef VB = VulkanRHI.CreateBuffer(
        { Verts.size() * sizeof(FCubeVertex), sizeof(FCubeVertex), EBufferUsageFlags::VertexBuffer, "M1CubeVB" },
        Verts.data());
    FRHIBufferRef IB = VulkanRHI.CreateBuffer(
        { Indices.size() * sizeof(uint32), sizeof(uint32), EBufferUsageFlags::IndexBuffer, "M1CubeIB" },
        Indices.data());

    constexpr uint32 TexSize = 256;
    const TArray<uint8> Checker = GenerateCheckerboardTextureRGBA(TexSize);
    FRHITextureRef AlbedoTex = VulkanRHI.CreateTexture2D(
        { TexSize, TexSize, 1, 1, EPixelFormat::R8G8B8A8_SRGB, ETextureUsageFlags::Sampled, "M1CheckerAlbedo" },
        Checker.data(), Checker.size());
    FRHISamplerRef LinearSampler = VulkanRHI.CreateSampler({ ESamplerFilter::Linear, ESamplerAddressMode::Repeat, 4.0f });

    FRHIShaderRef VS = VulkanRHI.CreateShader(EShaderFrequency::Vertex, VSOut.SpirvBytes, "MainVS", "M1TestCube_VS");
    FRHIShaderRef PS = VulkanRHI.CreateShader(EShaderFrequency::Pixel, PSOut.SpirvBytes, "MainPS", "M1TestCube_PS");

    FRHIGraphicsPipelineDesc PipeDesc{};
    PipeDesc.VertexShader = VS;
    PipeDesc.PixelShader = PS;
    PipeDesc.VertexLayout.Stride = sizeof(FCubeVertex);
    PipeDesc.VertexLayout.Elements = {
        { 0, offsetof(FCubeVertex, Pos),    EVertexElementType::Float3 },
        { 1, offsetof(FCubeVertex, Normal), EVertexElementType::Float3 },
        { 2, offsetof(FCubeVertex, UV),     EVertexElementType::Float2 }
    };
    PipeDesc.ColorAttachmentFormats = { VulkanRHI.GetViewport()->GetCurrentBackBuffer()->GetDesc().Format };
    PipeDesc.DepthAttachmentFormat = EPixelFormat::D32_SFLOAT;
    PipeDesc.CullMode = ECullMode::None; // Keep double-sided visible during M1 winding verification
    PipeDesc.bDepthTestEnable = true;
    PipeDesc.bDepthWriteEnable = true;
    PipeDesc.DepthCompareOp = ECompareOp::GreaterOrEqual; // Reversed-Z
    PipeDesc.DebugName = "M1TestCubePSO";
    FRHIGraphicsPipelineStateRef CubePSO = VulkanRHI.CreateGraphicsPipelineState(PipeDesc);
    check(CubePSO != nullptr);

    // 6. Start Render Thread (3-thread pipeline: GT -> RT -> RHIThread)
    FRenderThread::Get().Start();
    FFrameEndSync FrameEndSync;

    bool bRunning = true;
    uint64 FrameIndex = 0;
    const auto StartTime = std::chrono::steady_clock::now();

    while (bRunning)
    {
        SDL_Event Ev;
        while (SDL_PollEvent(&Ev))
        {
            if (Ev.type == SDL_QUIT)
            {
                bRunning = false;
            }
            else if (Ev.type == SDL_KEYDOWN && Ev.key.keysym.sym == SDLK_ESCAPE)
            {
                bRunning = false;
            }
            else if (Ev.type == SDL_WINDOWEVENT && Ev.window.event == SDL_WINDOWEVENT_SIZE_CHANGED)
            {
                const uint32 NewW = static_cast<uint32>(std::max(1, Ev.window.data1));
                const uint32 NewH = static_cast<uint32>(std::max(1, Ev.window.data2));
                FRenderThread::Get().Flush();
                VulkanRHI.GetViewport()->Resize(NewW, NewH);
            }
        }

        if (!bRunning)
        {
            break;
        }

        // Skip rendering while window is minimized to prevent stall/swapchain errors
        if ((SDL_GetWindowFlags(Window) & SDL_WINDOW_MINIMIZED) != 0)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            continue;
        }

        const auto Now = std::chrono::steady_clock::now();
        const float TimeSec = std::chrono::duration<float>(Now - StartTime).count();

        // Compute UE LH Z-Up MVP on Game Thread
        const FIntPoint Size = VulkanRHI.GetViewport()->GetSize();
        const float Aspect = static_cast<float>(Size.X) / static_cast<float>(std::max(1, Size.Y));
        const FMatrix View = FMatrix::LookAtLH(FVector(-260.0f, 0.0f, 110.0f), FVector::ZeroVector(), FVector::UpVector());
        const FMatrix Proj = FMatrix::PerspectiveReversedZ(DegreesToRadians(55.0f), Aspect, 10.0f);
        const FMatrix Model = FMatrix::Rotation(FRotator(TimeSec * 25.0f, TimeSec * 45.0f, 0.0f).ToQuat());
        const FMatrix MVP = Proj * View * Model;

        FM1CubePushConstants PC{};
        std::memcpy(PC.MVP, MVP.Data(), sizeof(PC.MVP));
        // Rows of upper-left 3x3 of column-major Model matrix
        PC.NormalRow0[0] = Model.M[0][0]; PC.NormalRow0[1] = Model.M[1][0]; PC.NormalRow0[2] = Model.M[2][0];
        PC.NormalRow1[0] = Model.M[0][1]; PC.NormalRow1[1] = Model.M[1][1]; PC.NormalRow1[2] = Model.M[2][1];
        PC.NormalRow2[0] = Model.M[0][2]; PC.NormalRow2[1] = Model.M[1][2]; PC.NormalRow2[2] = Model.M[2][2];
        PC.AlbedoTexIndex = AlbedoTex->GetBindlessIndex();
        PC.SamplerIndex = LinearSampler->GetBindlessIndex();
        PC.Time = TimeSec;

        const uint64 ThisFrame = FrameIndex++;
        const uint32 IndexCount = static_cast<uint32>(Indices.size());

        // Dispatch frame rendering to Render Thread -> RHI Thread
        ENQUEUE_RENDER_COMMAND(RenderM1Frame)([&VulkanRHI, CubePSO, VB, IB, PC, ThisFrame, IndexCount](FRHICommandListImmediate& RHICmdList)
        {
            auto Viewport = VulkanRHI.GetViewport();
            const FIntPoint VPSize = Viewport->GetSize();
            auto BackBuffer = Viewport->GetCurrentBackBuffer();
            auto DepthBuffer = Viewport->GetDepthTexture();

            RHICmdList.BeginFrame(ThisFrame);
            RHICmdList.TransitionTexture(BackBuffer, ERHIAccess::Unknown, ERHIAccess::RTV);
            RHICmdList.TransitionTexture(DepthBuffer, ERHIAccess::Unknown, ERHIAccess::DSVWrite);

            FRHIRenderingInfo Info{};
            Info.RenderArea = VPSize;
            Info.ColorAttachments.push_back({ BackBuffer, ELoadOp::Clear, EStoreOp::Store, FLinearColor(0.06f, 0.08f, 0.12f, 1.0f) });
            Info.DepthAttachment = { DepthBuffer, ELoadOp::Clear, EStoreOp::DontCare, 0.0f }; // Reversed-Z far=0

            RHICmdList.BeginRendering(Info);
            RHICmdList.SetViewport(0.0f, 0.0f, static_cast<float>(VPSize.X), static_cast<float>(VPSize.Y));
            RHICmdList.SetScissor(0, 0, static_cast<uint32>(VPSize.X), static_cast<uint32>(VPSize.Y));
            RHICmdList.SetGraphicsPipeline(CubePSO);
            RHICmdList.SetPushConstants(&PC, sizeof(PC));
            RHICmdList.BindVertexBuffer(VB, 0);
            RHICmdList.BindIndexBuffer(IB, 0, true);
            RHICmdList.DrawIndexed(IndexCount);
            RHICmdList.EndRendering();

            RHICmdList.TransitionTexture(BackBuffer, ERHIAccess::RTV, ERHIAccess::Present);
            VulkanRHI.SubmitCommandPacket(RHICmdList.ExtractPacket(), /*bPresent=*/true);
        });

        FrameEndSync.Sync();

        if (SmokeFrames > 0 && FrameIndex >= SmokeFrames)
        {
            bRunning = false;
        }
    }

    // 7. Clean shutdown
    const auto ShutdownStart = std::chrono::steady_clock::now();
    FRenderThread::Get().Stop();
    VulkanRHI.FlushRHIThread();
    VulkanRHI.WaitIdle();
    const float ShutdownMs = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - ShutdownStart).count();

    const uint32 RTIdHash = FRenderThread::Get().GetThreadIdHash();
    const uint32 RHIIdHash = VulkanRHI.GetRHIThreadIdHash();
    const uint64 Completed = VulkanRHI.GetCompletedFramesCount();
    const uint64 ValErrors = VulkanRHI.GetValidationErrorCount();

    UNICORN_LOG(LogTemp, Display,
        "三线程汇总 | GT=%u RT=%u RHI=%u | 独立三线程=%s | 已完成帧=%llu | 退出耗时=%.2f ms | ValidationErrors=%llu",
        GTIdHash, RTIdHash, RHIIdHash,
        (GTIdHash != RTIdHash && RTIdHash != RHIIdHash && GTIdHash != RHIIdHash) ? "YES" : "NO",
        static_cast<unsigned long long>(Completed),
        ShutdownMs,
        static_cast<unsigned long long>(ValErrors));

    CubePSO.reset();
    PipeDesc = {};
    VS.reset();
    PS.reset();
    LinearSampler.reset();
    AlbedoTex.reset();
    IB.reset();
    VB.reset();

    VulkanRHI.Shutdown();
    FTaskGraph::Get().Shutdown();
    SDL_DestroyWindow(Window);
    SDL_Quit();

    return (ValErrors == 0) ? 0 : 4;
}
