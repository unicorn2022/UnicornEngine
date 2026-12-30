#include "VulkanInternal.h"

FVulkanGraphicsPipelineState::~FVulkanGraphicsPipelineState()
{
    Desc.VertexShader.reset();
    Desc.TaskShader.reset();
    Desc.MeshShader.reset();
    Desc.PixelShader.reset();
    if (GDynamicRHI && Pipeline != VK_NULL_HANDLE)
    {
        auto* VkRHI = static_cast<FVulkanDynamicRHI*>(GDynamicRHI);
        VkDevice Dev = Device;
        VkPipeline P = Pipeline;
        VkRHI->EnqueueDeferredDeletion([Dev, P]() {
            if (Dev != VK_NULL_HANDLE && P != VK_NULL_HANDLE)
            {
                vkDestroyPipeline(Dev, P, nullptr);
            }
        });
    }
}

FVulkanComputePipelineState::~FVulkanComputePipelineState()
{
    ComputeShader.reset();
    if (GDynamicRHI && Pipeline != VK_NULL_HANDLE)
    {
        auto* VkRHI = static_cast<FVulkanDynamicRHI*>(GDynamicRHI);
        VkDevice Dev = Device;
        VkPipeline P = Pipeline;
        VkRHI->EnqueueDeferredDeletion([Dev, P]() {
            if (Dev != VK_NULL_HANDLE && P != VK_NULL_HANDLE)
            {
                vkDestroyPipeline(Dev, P, nullptr);
            }
        });
    }
}

FRHIGraphicsPipelineStateRef FVulkanDynamicRHI::CreateGraphicsPipelineState(const FRHIGraphicsPipelineDesc& Desc)
{
    const bool bMeshPipeline = (Desc.MeshShader != nullptr);
    auto VS = std::static_pointer_cast<FVulkanShader>(Desc.VertexShader);
    auto TaskSh = std::static_pointer_cast<FVulkanShader>(Desc.TaskShader);
    auto MeshSh = std::static_pointer_cast<FVulkanShader>(Desc.MeshShader);
    auto PS = std::static_pointer_cast<FVulkanShader>(Desc.PixelShader);
    check((bMeshPipeline ? (MeshSh != nullptr) : (VS != nullptr)) && (PS != nullptr || Desc.ColorAttachmentFormats.empty()));

    VkPipelineShaderStageCreateInfo Stages[3]{};
    uint32 StageCount = 0;
    if (bMeshPipeline)
    {
        if (TaskSh)
        {
            Stages[StageCount].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            Stages[StageCount].stage = VK_SHADER_STAGE_TASK_BIT_EXT;
            Stages[StageCount].module = TaskSh->Module;
            Stages[StageCount].pName = TaskSh->EntryPoint.c_str();
            ++StageCount;
        }
        Stages[StageCount].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        Stages[StageCount].stage = VK_SHADER_STAGE_MESH_BIT_EXT;
        Stages[StageCount].module = MeshSh->Module;
        Stages[StageCount].pName = MeshSh->EntryPoint.c_str();
        ++StageCount;
    }
    else
    {
        Stages[StageCount].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        Stages[StageCount].stage = VK_SHADER_STAGE_VERTEX_BIT;
        Stages[StageCount].module = VS->Module;
        Stages[StageCount].pName = VS->EntryPoint.c_str();
        ++StageCount;
    }

    if (PS)
    {
        Stages[StageCount].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        Stages[StageCount].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        Stages[StageCount].module = PS->Module;
        Stages[StageCount].pName = PS->EntryPoint.c_str();
        ++StageCount;
    }

    VkVertexInputBindingDescription Binding{};
    Binding.binding = 0;
    Binding.stride = Desc.VertexLayout.Stride;
    Binding.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;

    TArray<VkVertexInputAttributeDescription> Attrs;
    Attrs.reserve(Desc.VertexLayout.Elements.size());
    for (const auto& El : Desc.VertexLayout.Elements)
    {
        VkVertexInputAttributeDescription A{};
        A.location = El.Location;
        A.binding = 0;
        A.offset = El.Offset;
        switch (El.Type)
        {
        case EVertexElementType::Float2: A.format = VK_FORMAT_R32G32_SFLOAT; break;
        case EVertexElementType::Float3: A.format = VK_FORMAT_R32G32B32_SFLOAT; break;
        case EVertexElementType::Float4: A.format = VK_FORMAT_R32G32B32A32_SFLOAT; break;
        }
        Attrs.push_back(A);
    }

    VkPipelineVertexInputStateCreateInfo VI{};
    VI.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    VI.vertexBindingDescriptionCount = Desc.VertexLayout.Stride > 0 ? 1u : 0u;
    VI.pVertexBindingDescriptions = Desc.VertexLayout.Stride > 0 ? &Binding : nullptr;
    VI.vertexAttributeDescriptionCount = static_cast<uint32>(Attrs.size());
    VI.pVertexAttributeDescriptions = Attrs.data();

    VkPipelineInputAssemblyStateCreateInfo IA{};
    IA.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    IA.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

    VkPipelineViewportStateCreateInfo VP{};
    VP.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    VP.viewportCount = 1;
    VP.scissorCount = 1;

    VkPipelineRasterizationStateCreateInfo RS{};
    RS.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    RS.polygonMode = VK_POLYGON_MODE_FILL;
    RS.lineWidth = 1.0f;
    RS.cullMode = Desc.CullMode == ECullMode::None ? VK_CULL_MODE_NONE :
                  (Desc.CullMode == ECullMode::Front ? VK_CULL_MODE_FRONT_BIT : VK_CULL_MODE_BACK_BIT);
    RS.frontFace = Desc.bFrontCounterClockwise ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE;

    VkPipelineMultisampleStateCreateInfo MS{};
    MS.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    MS.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    VkPipelineDepthStencilStateCreateInfo DS{};
    DS.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    DS.depthTestEnable = Desc.bDepthTestEnable ? VK_TRUE : VK_FALSE;
    DS.depthWriteEnable = Desc.bDepthWriteEnable ? VK_TRUE : VK_FALSE;
    DS.depthCompareOp = VulkanInternal::ToVkCompareOp(Desc.DepthCompareOp);

    TArray<VkPipelineColorBlendAttachmentState> BlendAtts(Desc.ColorAttachmentFormats.size());
    for (auto& B : BlendAtts)
    {
        B.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        if (Desc.bAdditiveBlend)
        {
            B.blendEnable = VK_TRUE;
            B.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
            B.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
            B.colorBlendOp = VK_BLEND_OP_ADD;
            B.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            B.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            B.alphaBlendOp = VK_BLEND_OP_ADD;
        }
        else if (Desc.bAlphaBlend)
        {
            B.blendEnable = VK_TRUE;
            B.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
            B.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            B.colorBlendOp = VK_BLEND_OP_ADD;
            B.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            B.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            B.alphaBlendOp = VK_BLEND_OP_ADD;
        }
    }

    VkPipelineColorBlendStateCreateInfo CB{};
    CB.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    CB.attachmentCount = static_cast<uint32>(BlendAtts.size());
    CB.pAttachments = BlendAtts.data();

    VkDynamicState DynStates[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo Dyn{};
    Dyn.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    Dyn.dynamicStateCount = 2;
    Dyn.pDynamicStates = DynStates;

    TArray<VkFormat> ColorFormats;
    for (EPixelFormat F : Desc.ColorAttachmentFormats)
    {
        ColorFormats.push_back(ToVkFormat(F));
    }

    VkPipelineRenderingCreateInfo RenderingInfo{};
    RenderingInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
    RenderingInfo.colorAttachmentCount = static_cast<uint32>(ColorFormats.size());
    RenderingInfo.pColorAttachmentFormats = ColorFormats.data();
    RenderingInfo.depthAttachmentFormat = (Desc.DepthAttachmentFormat != EPixelFormat::Unknown)
        ? ToVkFormat(Desc.DepthAttachmentFormat) : VK_FORMAT_UNDEFINED;

    VkGraphicsPipelineCreateInfo PipeInfo{};
    PipeInfo.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    PipeInfo.pNext = &RenderingInfo;
    PipeInfo.stageCount = StageCount;
    PipeInfo.pStages = Stages;
    PipeInfo.pVertexInputState = bMeshPipeline ? nullptr : &VI;
    PipeInfo.pInputAssemblyState = bMeshPipeline ? nullptr : &IA;
    PipeInfo.pViewportState = &VP;
    PipeInfo.pRasterizationState = &RS;
    PipeInfo.pMultisampleState = &MS;
    PipeInfo.pDepthStencilState = &DS;
    PipeInfo.pColorBlendState = &CB;
    PipeInfo.pDynamicState = &Dyn;
    PipeInfo.layout = SharedPipelineLayout;

    auto Out = std::make_shared<FVulkanGraphicsPipelineState>();
    Out->Device = Device;
    Out->Desc = Desc;
    if (vkCreateGraphicsPipelines(Device, PipelineCache, 1, &PipeInfo, nullptr, &Out->Pipeline) != VK_SUCCESS)
    {
        UNICORN_LOG(LogVulkanRHI, Error, "vkCreateGraphicsPipelines 失败: %s", Desc.DebugName.c_str());
        return nullptr;
    }
    SetObjectDebugName(reinterpret_cast<uint64>(Out->Pipeline), VK_OBJECT_TYPE_PIPELINE, Desc.DebugName);
    return Out;
}

FRHIComputePipelineStateRef FVulkanDynamicRHI::CreateComputePipelineState(const FRHIShaderRef& ComputeShader, FStringView DebugName)
{
    auto CS = std::static_pointer_cast<FVulkanShader>(ComputeShader);
    check(CS);

    VkPipelineShaderStageCreateInfo Stage{};
    Stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    Stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    Stage.module = CS->Module;
    Stage.pName = CS->EntryPoint.c_str();

    VkComputePipelineCreateInfo PipeInfo{};
    PipeInfo.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    PipeInfo.stage = Stage;
    PipeInfo.layout = SharedPipelineLayout;

    auto Out = std::make_shared<FVulkanComputePipelineState>();
    Out->Device = Device;
    Out->ComputeShader = ComputeShader;
    Out->DebugName = FString(DebugName);
    if (vkCreateComputePipelines(Device, PipelineCache, 1, &PipeInfo, nullptr, &Out->Pipeline) != VK_SUCCESS)
    {
        UNICORN_LOG(LogVulkanRHI, Error, "vkCreateComputePipelines 失败: %s", Out->DebugName.c_str());
        return nullptr;
    }
    SetObjectDebugName(reinterpret_cast<uint64>(Out->Pipeline), VK_OBJECT_TYPE_PIPELINE, Out->DebugName);
    return Out;
}
