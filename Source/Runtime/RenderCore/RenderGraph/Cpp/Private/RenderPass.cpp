#include "RenderPass.h"

FNullRenderPass::FNullRenderPass(FString InStageId, FText InDisplayName)
{
    Desc.TypeName = "NullRenderPass";
    Desc.StageId = std::move(InStageId);
    Desc.DisplayName = std::move(InDisplayName);
    Desc.Category = LOCTEXT("Cat_Disabled", "已关闭");
    Desc.BriefDescription = LOCTEXT("Null_Brief", "当前阶段处于空实现直通状态，不分配显存也不提交 GPU 指令；右键可随时切换为具体算法。");
    Desc.bIsNullImplementation = true;
}

FRenderStageRegistry& FRenderStageRegistry::Get()
{
    static FRenderStageRegistry Instance;
    return Instance;
}

void FRenderStageRegistry::RegisterStageSlot(const FRenderStageSlot& Slot)
{
    auto It = SlotIndexMap.find(Slot.StageId);
    if (It != SlotIndexMap.end())
    {
        OrderedSlots[It->second] = Slot;
        return;
    }
    const size_t Idx = OrderedSlots.size();
    OrderedSlots.push_back(Slot);
    SlotIndexMap[Slot.StageId] = Idx;
}

void FRenderStageRegistry::RegisterPassImplementation(const FString& StageId, const FString& PassTypeName)
{
    auto It = SlotIndexMap.find(StageId);
    if (It == SlotIndexMap.end())
    {
        FRenderStageSlot Slot;
        Slot.StageId = StageId;
        Slot.DisplayName = FText::FromString(StageId);
        Slot.DefaultPassTypeName = PassTypeName;
        Slot.AvailablePassTypeNames.push_back(PassTypeName);
        RegisterStageSlot(Slot);
        return;
    }

    auto& List = OrderedSlots[It->second].AvailablePassTypeNames;
    if (std::find(List.begin(), List.end(), PassTypeName) == List.end())
    {
        List.push_back(PassTypeName);
    }
}

const FRenderStageSlot* FRenderStageRegistry::FindStageSlot(const FString& StageId) const
{
    auto It = SlotIndexMap.find(StageId);
    return (It != SlotIndexMap.end()) ? &OrderedSlots[It->second] : nullptr;
}

void FRenderStageRegistry::Clear()
{
    OrderedSlots.clear();
    SlotIndexMap.clear();
}

void FRenderGraphAsset::ResetStages(TMap<FString, FStageConfigEntry> NewStages)
{
    std::lock_guard<std::mutex> Lock(StagesMutex);
    Stages = std::move(NewStages);
}

void FRenderGraphAsset::SetStageImpl(const FString& StageId, const FString& ImplTypeName)
{
    std::lock_guard<std::mutex> Lock(StagesMutex);
    Stages[StageId].ImplTypeName = ImplTypeName;
}

FString FRenderGraphAsset::GetStageImpl(const FString& StageId, const FString& Fallback) const
{
    std::lock_guard<std::mutex> Lock(StagesMutex);
    auto It = Stages.find(StageId);
    if (It != Stages.end() && !It->second.ImplTypeName.empty())
    {
        return It->second.ImplTypeName;
    }
    return Fallback;
}

bool FRenderGraphAsset::HasStage(const FString& StageId) const
{
    std::lock_guard<std::mutex> Lock(StagesMutex);
    return Stages.find(StageId) != Stages.end();
}

bool FRenderGraphAsset::GetStagePos(const FString& StageId, float& OutX, float& OutY) const
{
    std::lock_guard<std::mutex> Lock(StagesMutex);
    auto It = Stages.find(StageId);
    if (It == Stages.end()) return false;
    OutX = It->second.PosX;
    OutY = It->second.PosY;
    return true;
}

void FRenderGraphAsset::SetStagePos(const FString& StageId, float PosX, float PosY)
{
    std::lock_guard<std::mutex> Lock(StagesMutex);
    auto It = Stages.find(StageId);
    if (It != Stages.end())
    {
        It->second.PosX = PosX;
        It->second.PosY = PosY;
    }
}

void FRenderGraphAsset::EnsureStageEntry(const FString& StageId, const FString& ImplTypeName, float PosX, float PosY)
{
    std::lock_guard<std::mutex> Lock(StagesMutex);
    if (Stages.find(StageId) == Stages.end())
    {
        Stages[StageId] = { ImplTypeName, PosX, PosY };
    }
}

void FRenderGraphAsset::SetPipelineMode(ERenderPipelineMode InMode)
{
    std::lock_guard<std::mutex> Lock(StagesMutex);
    PipelineMode = InMode;
}

ERenderPipelineMode FRenderGraphAsset::GetPipelineMode() const
{
    std::lock_guard<std::mutex> Lock(StagesMutex);
    return PipelineMode;
}

TMap<FString, FStageConfigEntry> FRenderGraphAsset::SnapshotStages() const
{
    std::lock_guard<std::mutex> Lock(StagesMutex);
    return Stages;
}

TMap<FString, FString> FRenderGraphAsset::SnapshotStageImpls() const
{
    std::lock_guard<std::mutex> Lock(StagesMutex);
    TMap<FString, FString> Out;
    for (const auto& [StageId, Entry] : Stages)
    {
        Out[StageId] = Entry.ImplTypeName;
    }
    return Out;
}

void FRenderGraphAsset::SetEdges(TArray<FRenderGraphEdge> NewEdges)
{
    std::lock_guard<std::mutex> Lock(StagesMutex);
    Edges = std::move(NewEdges);
}

TArray<FRenderGraphEdge> FRenderGraphAsset::SnapshotEdges() const
{
    std::lock_guard<std::mutex> Lock(StagesMutex);
    return Edges;
}

bool FRenderGraphAsset::HasEdges() const
{
    std::lock_guard<std::mutex> Lock(StagesMutex);
    return !Edges.empty();
}

TArray<FRenderGraphEdge> FRenderGraphAsset::BuildDefaultEdges(ERenderPipelineMode Mode)
{
    if (Mode == ERenderPipelineMode::RayTracing)
    {
        return {
            { "SkeletalSkinning",       "SkinnedBuffers", "GPUSceneUpdate",         "SkinnedBuffers" },
            { "GPUSceneUpdate",         "TLAS",           "RayTracingCore",         "TLAS" },
            { "DynamicWind",            "WindSpringBuffer","RayTracingCore",        "WindSpringBuffer" },
            { "DeferredDecal",          "GBuffer_AlbedoMetallic", "RayTracingCore", "DecalParams" },
            { "RayTracingCore",         "PathTracingHDR", "RayTracingAccumulation", "PathTracingHDR" },
            { "RayTracingAccumulation", "AccumulatedHDR", "RayTracingDenoiser",     "InputHDR" },
            { "RayTracingDenoiser",     "DenoisedHDR",    "SkyAndCloud",            "SceneHDR" },
            { "SkyAndCloud",            "SkyAndCloudHDR", "Translucency",           "SceneHDR" },
            { "ParticleSimulation",     "ParticleBuffer", "ParticleAndBillboard",   "ParticleBuffer" },
            { "Translucency",           "TranslucentHDR", "ParticleAndBillboard",   "SceneHDR" },
            { "ParticleAndBillboard",   "ParticleHDR",    "AccumulationDoF",        "SceneHDR" },
            { "AccumulationDoF",        "DoFHDR",         "EyeAdaptation",          "SceneHDR" },
            { "AccumulationDoF",        "DoFHDR",         "SPDBloom",               "SceneHDR" },
            { "AccumulationDoF",        "DoFHDR",         "PostProcess",            "FinalHDR" },
            { "EyeAdaptation",          "ExposureStateBuffer", "PostProcess",       "ExposureStateBuffer" },
            { "SPDBloom",               "BloomHDR",       "PostProcess",            "BloomHDR" }
        };
    }

    return {
        { "SkeletalSkinning",     "SkinnedBuffers",          "GPUSceneUpdate",       "SkinnedBuffers" },
        { "GPUSceneUpdate",       "InstanceBuffer",          "Visibility",           "InstanceBuffer" },
        { "GPUSceneUpdate",       "InstanceBuffer",          "Shadow",               "InstanceBuffer" },
        { "DynamicWind",          "WindSpringBuffer",        "Visibility",           "WindSpringBuffer" },
        { "Visibility",           "GBuffer_AlbedoMetallic",  "DeferredDecal",        "GBuffer_AlbedoMetallic" },
        { "Visibility",           "GBuffer_NormalRoughness", "DeferredDecal",        "GBuffer_NormalRoughness" },
        { "Visibility",           "HiZPyramid",              "GlobalIllumination",   "HiZPyramid" },
        { "Visibility",           "GBuffer_NormalRoughness", "SpecularReflection",   "GBuffer_NormalRoughness" },
        { "Visibility",           "MotionVector",            "TemporalAA",           "MotionVector" },
        { "DeferredDecal",        "GBuffer_AlbedoMetallic",  "DeferredLighting",     "GBuffer_AlbedoMetallic" },
        { "DeferredDecal",        "GBuffer_AlbedoMetallic",  "GlobalIllumination",   "GBuffer_AlbedoMetallic" },
        { "Shadow",               "ShadowAtlas",             "DeferredLighting",     "ShadowAtlas" },
        { "Shadow",               "ShadowAtlas",             "GlobalIllumination",   "ShadowAtlas" },
        { "DeferredLighting",     "SceneColorHDR",           "GlobalIllumination",   "DirectHDR" },
        { "DeferredLighting",     "SceneColorHDR",           "LightingComposite",    "DirectHDR" },
        { "GlobalIllumination",   "RawGI",                   "GIDenoiser",           "RawGI" },
        { "GlobalIllumination",   "RawGI",                   "SpecularReflection",   "RawGI" },
        { "GlobalIllumination",   "DDGIIrradiance",          "LightingComposite",    "DDGIIrradiance" },
        { "GIDenoiser",           "SSGIIrradiance",          "LightingComposite",    "SSGIIrradiance" },
        { "SpecularReflection",   "SpecularReflectionHDR",   "LightingComposite",    "SpecularReflectionHDR" },
        { "LightingComposite",    "CompositeHDR",            "SkyAndCloud",          "SceneHDR" },
        { "SkyAndCloud",          "SkyAndCloudHDR",          "Translucency",         "SceneHDR" },
        { "ParticleSimulation",   "ParticleBuffer",          "ParticleAndBillboard", "ParticleBuffer" },
        { "Translucency",         "TranslucentHDR",          "ParticleAndBillboard", "SceneHDR" },
        { "ParticleAndBillboard", "ParticleHDR",             "TemporalAA",           "SceneHDR" },
        { "TemporalAA",           "TemporalAAHDR",           "AccumulationDoF",      "SceneHDR" },
        { "AccumulationDoF",      "DoFHDR",                  "EyeAdaptation",        "SceneHDR" },
        { "AccumulationDoF",      "DoFHDR",                  "SPDBloom",             "SceneHDR" },
        { "AccumulationDoF",      "DoFHDR",                  "PostProcess",          "FinalHDR" },
        { "EyeAdaptation",        "ExposureStateBuffer",     "PostProcess",          "ExposureStateBuffer" },
        { "SPDBloom",             "BloomHDR",                "PostProcess",          "BloomHDR" }
    };
}

TArray<FString> FRenderGraphAsset::ComputeTopologicalStageOrder(
    const TArray<FString>& CandidateStages,
    bool* bOutHadCycle) const
{
    if (bOutHadCycle)
    {
        *bOutHadCycle = false;
    }

    TArray<FRenderGraphEdge> EdgeSnapshot;
    {
        std::lock_guard<std::mutex> Lock(StagesMutex);
        EdgeSnapshot = Edges;
    }

    const size_t N = CandidateStages.size();
    if (N <= 1 || EdgeSnapshot.empty())
    {
        return CandidateStages;
    }

    TMap<FString, size_t> IndexOf;
    IndexOf.reserve(N);
    for (size_t i = 0; i < N; ++i)
    {
        IndexOf[CandidateStages[i]] = i;
    }

    TArray<TArray<size_t>> Adj(N);
    TArray<uint32> InDegree(N, 0u);
    for (const auto& Edge : EdgeSnapshot)
    {
        auto ItFrom = IndexOf.find(Edge.FromStage);
        auto ItTo = IndexOf.find(Edge.ToStage);
        if (ItFrom == IndexOf.end() || ItTo == IndexOf.end() || ItFrom->second == ItTo->second)
        {
            continue;
        }
        auto& Neighbors = Adj[ItFrom->second];
        if (std::find(Neighbors.begin(), Neighbors.end(), ItTo->second) == Neighbors.end())
        {
            Neighbors.push_back(ItTo->second);
            ++InDegree[ItTo->second];
        }
    }

    // Deterministic Kahn topological sort preserving registration order on ties
    TArray<uint8> Visited(N, 0u);
    TArray<FString> Ordered;
    Ordered.reserve(N);

    while (Ordered.size() < N)
    {
        size_t Next = N;
        for (size_t i = 0; i < N; ++i)
        {
            if (!Visited[i] && InDegree[i] == 0u)
            {
                Next = i;
                break;
            }
        }
        if (Next == N)
        {
            // Cycle detected: report honestly and append remaining nodes in original order
            if (bOutHadCycle)
            {
                *bOutHadCycle = true;
            }
            UNICORN_LOG(LogRDG, Warning, "RenderGraph '%s' 检测到有向边环路，回退至剩余节点注册顺序", Name.c_str());
            for (size_t i = 0; i < N; ++i)
            {
                if (!Visited[i])
                {
                    Ordered.push_back(CandidateStages[i]);
                }
            }
            break;
        }

        Visited[Next] = 1u;
        Ordered.push_back(CandidateStages[Next]);
        for (size_t ToIdx : Adj[Next])
        {
            if (InDegree[ToIdx] > 0u)
            {
                --InDegree[ToIdx];
            }
        }
    }

    return Ordered;
}

static bool ExtractJsonStringField(const FString& Obj, const char* Key, FString& OutValue)
{
    const FString Pattern = FString("\"") + Key + "\"";
    const size_t KeyPos = Obj.find(Pattern);
    if (KeyPos == FString::npos) return false;
    const size_t Colon = Obj.find(':', KeyPos + Pattern.size());
    if (Colon == FString::npos) return false;
    const size_t Q1 = Obj.find('"', Colon + 1);
    if (Q1 == FString::npos) return false;
    const size_t Q2 = Obj.find('"', Q1 + 1);
    if (Q2 == FString::npos) return false;
    OutValue = Obj.substr(Q1 + 1, Q2 - Q1 - 1);
    return true;
}

bool FRenderGraphAsset::LoadFromFile(const FString& FilePath)
{
    std::ifstream File(FilePath, std::ios::binary);
    if (!File.is_open())
    {
        UNICORN_LOG(LogRDG, Warning, "无法读取特效图配置: %s", FilePath.c_str());
        return false;
    }

    std::ostringstream Ss;
    Ss << File.rdbuf();
    const FString Text = Ss.str();

    // Lightweight parser matching our canonical Default.ugraph / PathTracing.ugraph schema
    std::lock_guard<std::mutex> Lock(StagesMutex);
    Stages.clear();
    Edges.clear();
    GraphVersion = 1;
    PipelineMode = ERenderPipelineMode::Rasterization;

    const size_t VersionKey = Text.find("\"GraphVersion\"");
    if (VersionKey != FString::npos)
    {
        const size_t Colon = Text.find(':', VersionKey);
        if (Colon != FString::npos)
        {
            GraphVersion = static_cast<uint32>(std::strtoul(Text.c_str() + Colon + 1, nullptr, 10));
        }
    }

    const size_t ModeKey = Text.find("\"PipelineMode\"");
    if (ModeKey != FString::npos)
    {
        const size_t Colon = Text.find(':', ModeKey);
        const size_t MQ1 = Text.find('"', Colon + 1);
        const size_t MQ2 = Text.find('"', MQ1 + 1);
        if (MQ1 != FString::npos && MQ2 != FString::npos)
        {
            const FString ModeStr = Text.substr(MQ1 + 1, MQ2 - MQ1 - 1);
            if (ModeStr == "RayTracing" || ModeStr == "PurePathTracing" || ModeStr == "PathTracing")
            {
                PipelineMode = ERenderPipelineMode::RayTracing;
            }
        }
    }
    const size_t StagesPos = Text.find("\"Stages\"");
    if (StagesPos == FString::npos)
    {
        return false;
    }

    size_t Pos = Text.find('{', StagesPos);
    if (Pos == FString::npos)
    {
        return false;
    }
    ++Pos;

    while (Pos < Text.size())
    {
        const size_t Q1 = Text.find('"', Pos);
        if (Q1 == FString::npos) break;
        const size_t Q2 = Text.find('"', Q1 + 1);
        if (Q2 == FString::npos) break;

        const FString StageId = Text.substr(Q1 + 1, Q2 - Q1 - 1);
        const size_t ObjStart = Text.find('{', Q2);
        const size_t ObjEnd = Text.find('}', ObjStart);
        if (ObjStart == FString::npos || ObjEnd == FString::npos) break;

        const FString ObjStr = Text.substr(ObjStart, ObjEnd - ObjStart + 1);
        FStageConfigEntry Entry;

        ExtractJsonStringField(ObjStr, "Impl", Entry.ImplTypeName);

        const size_t PosKey = ObjStr.find("\"Pos\"");
        if (PosKey != FString::npos)
        {
            const size_t LBracket = ObjStr.find('[', PosKey);
            const size_t Comma = ObjStr.find(',', LBracket);
            const size_t RBracket = ObjStr.find(']', Comma);
            if (LBracket != FString::npos && Comma != FString::npos && RBracket != FString::npos)
            {
                Entry.PosX = std::strtof(ObjStr.substr(LBracket + 1, Comma - LBracket - 1).c_str(), nullptr);
                Entry.PosY = std::strtof(ObjStr.substr(Comma + 1, RBracket - Comma - 1).c_str(), nullptr);
            }
        }

        Stages[StageId] = Entry;
        Pos = ObjEnd + 1;

        const size_t NextBrace = Text.find('}', Pos);
        const size_t NextQuote = Text.find('"', Pos);
        if (NextQuote == FString::npos || (NextBrace != FString::npos && NextBrace < NextQuote))
        {
            break;
        }
    }

    // Parse explicit directed edges array (GraphVersion >= 2)
    const size_t EdgesPos = Text.find("\"Edges\"");
    if (EdgesPos != FString::npos)
    {
        const size_t ArrStart = Text.find('[', EdgesPos);
        const size_t ArrEnd = (ArrStart != FString::npos) ? Text.find(']', ArrStart) : FString::npos;
        if (ArrStart != FString::npos && ArrEnd != FString::npos)
        {
            size_t EPos = ArrStart + 1;
            while (EPos < ArrEnd)
            {
                const size_t ObjStart = Text.find('{', EPos);
                if (ObjStart == FString::npos || ObjStart >= ArrEnd) break;
                const size_t ObjEnd = Text.find('}', ObjStart);
                if (ObjEnd == FString::npos || ObjEnd >= ArrEnd) break;
                const FString EdgeObj = Text.substr(ObjStart, ObjEnd - ObjStart + 1);
                FRenderGraphEdge Edge;
                const bool bHasAll =
                    ExtractJsonStringField(EdgeObj, "FromStage", Edge.FromStage) &&
                    ExtractJsonStringField(EdgeObj, "FromPin", Edge.FromPin) &&
                    ExtractJsonStringField(EdgeObj, "ToStage", Edge.ToStage) &&
                    ExtractJsonStringField(EdgeObj, "ToPin", Edge.ToPin);
                if (bHasAll && !Edge.FromStage.empty() && !Edge.ToStage.empty())
                {
                    auto NormalizeLegacyPinName = [](FString& PinName)
                    {
                        if (PinName == "GBufferA") PinName = "GBuffer_AlbedoMetallic";
                        else if (PinName == "GBufferB") PinName = "GBuffer_NormalRoughness";
                        else if (PinName == "GBufferC") PinName = "GBuffer_EmissiveAO";
                    };
                    NormalizeLegacyPinName(Edge.FromPin);
                    NormalizeLegacyPinName(Edge.ToPin);
                    Edges.push_back(std::move(Edge));
                }
                EPos = ObjEnd + 1;
            }
        }
    }

    // Auto-migrate legacy v1 .ugraph files without explicit Edges
    if (Edges.empty())
    {
        const uint32 OrigVersion = GraphVersion;
        Edges = BuildDefaultEdges(PipelineMode);
        GraphVersion = 2;
        UNICORN_LOG(LogRDG, Display,
            "特效图 %s 为旧版格式 (v%u)，已自动迁移至有向边拓扑 v2 (%zu 条边)",
            FilePath.c_str(), OrigVersion, Edges.size());
    }

    UNICORN_LOG(LogRDG, Display,
        "已加载特效图配置: %s (v%u, %zu 个阶段槽位, %zu 条有向边)",
        FilePath.c_str(), GraphVersion, Stages.size(), Edges.size());
    return !Stages.empty();
}

bool FRenderGraphAsset::SaveToFile(const FString& FilePath) const
{
    std::ofstream File(FilePath, std::ios::binary);
    if (!File.is_open())
    {
        return false;
    }

    std::lock_guard<std::mutex> Lock(StagesMutex);
    const uint32 OutVersion = std::max(GraphVersion, 2u);
    File << "{\n";
    File << "  \"GraphVersion\": " << OutVersion << ",\n";
    File << "  \"Name\": \"" << Name << "\",\n";
    File << "  \"PipelineMode\": \"" << (PipelineMode == ERenderPipelineMode::RayTracing ? "RayTracing" : "Rasterization") << "\",\n";
    File << "  \"Stages\": {\n";
    size_t Idx = 0;
    for (const auto& [StageId, Entry] : Stages)
    {
        File << "    \"" << StageId << "\": { \"Impl\": \"" << Entry.ImplTypeName
             << "\", \"Pos\": [" << Entry.PosX << ", " << Entry.PosY << "] }";
        if (++Idx < Stages.size()) File << ",";
        File << "\n";
    }
    File << "  },\n";
    File << "  \"Edges\": [\n";
    for (size_t i = 0; i < Edges.size(); ++i)
    {
        const auto& E = Edges[i];
        File << "    { \"FromStage\": \"" << E.FromStage
             << "\", \"FromPin\": \"" << E.FromPin
             << "\", \"ToStage\": \"" << E.ToStage
             << "\", \"ToPin\": \"" << E.ToPin << "\" }";
        if (i + 1 < Edges.size()) File << ",";
        File << "\n";
    }
    File << "  ]\n";
    File << "}\n";
    return true;
}
