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
    PipelineMode = ERenderPipelineMode::Rasterization;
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

        const size_t ImplKey = ObjStr.find("\"Impl\"");
        if (ImplKey != FString::npos)
        {
            const size_t Colon = ObjStr.find(':', ImplKey);
            const size_t IQ1 = ObjStr.find('"', Colon + 1);
            const size_t IQ2 = ObjStr.find('"', IQ1 + 1);
            if (IQ1 != FString::npos && IQ2 != FString::npos)
            {
                Entry.ImplTypeName = ObjStr.substr(IQ1 + 1, IQ2 - IQ1 - 1);
            }
        }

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

    UNICORN_LOG(LogRDG, Display, "已加载特效图配置: %s (%zu 个阶段槽位)", FilePath.c_str(), Stages.size());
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
    File << "{\n";
    File << "  \"GraphVersion\": " << GraphVersion << ",\n";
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
    File << "  }\n";
    File << "}\n";
    return true;
}
