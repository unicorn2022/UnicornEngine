#include "GPUSceneSyncPass.h"
#include "DynamicRHI.h"

FGPUSceneSyncPass::FGPUSceneSyncPass()
{
    Desc.TypeName = "GPUSceneSyncPass";
    Desc.StageId = "GPUSceneUpdate";
    Desc.DisplayName = LOCTEXT("Pass_GPUSceneSync", "GPU 场景与加速结构同步");
    Desc.Category = LOCTEXT("Cat_Visibility", "可见性");
    Desc.BriefDescription = LOCTEXT("Pass_GPUSceneSync_Brief",
        "统一执行 GPUScene 脏实例变换 Scatter、虚拟簇页流送、自发光三角形 CDF 增量重建与动态 BLAS/TLAS 异步轮转构建。");
    Desc.Inputs = {
        { "SkinnedBuffers", LOCTEXT("Pin_SkinnedBuf", "蒙皮顶点缓冲"), LOCTEXT("Pin_SkinnedBuf_D", "可选骨骼蒙皮输出"), EPassPinDirection::Input, EPassResourceKind::Buffer, EPixelFormat::Unknown, 1.0f, true }
    };
    Desc.Outputs = {
        { "InstanceBuffer",        LOCTEXT("Pin_InstBuf", "GPU 实例缓冲"),      LOCTEXT("Pin_InstBuf_D", "FGPUSceneInstance SSBO"), EPassPinDirection::Output, EPassResourceKind::Buffer },
        { "EmissiveTriangleTable", LOCTEXT("Pin_EmissiveTbl", "自发光 CDF 表"), LOCTEXT("Pin_EmissiveTbl_D", "动态自发光三角形重要性采样表"), EPassPinDirection::Output, EPassResourceKind::Buffer },
        { "TLAS",                  LOCTEXT("Pin_TLAS", "顶层加速结构 (TLAS)"),  LOCTEXT("Pin_TLAS_D", "硬件光追场景 TLAS"), EPassPinDirection::Output, EPassResourceKind::AccelerationStructure }
    };
}

FPassMemoryFootprint FGPUSceneSyncPass::GetMemoryFootprint(const FIntPoint& /*ViewportSize*/) const
{
    return {};
}

void FGPUSceneSyncPass::AddToRDG(
    FRDGBuilder& Builder,
    FDynamicRHI& RHI,
    FGPUScene& GPUScene,
    const FScene& Scene,
    TSpan<const FSkinnedRTInstanceInput> SkinnedInputs,
    uint64 FrameIndex)
{
    GPUScene.AddDynamicSyncToRDG(Builder, RHI, Scene, SkinnedInputs, FrameIndex);
}
