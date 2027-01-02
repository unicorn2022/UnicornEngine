#pragma once

#include "EditorPanelsInternal.h"
#include "SharedGpuTypes.h"

#include <cmath>
#include <cstdio>
#include <cstring>

namespace BufferInspector
{
    inline bool IsNonZeroBytes(const uint8* Ptr, size_t Len)
    {
        for (size_t i = 0; i < Len; ++i)
        {
            if (Ptr[i] != 0) return true;
        }
        return false;
    }

    inline uint64 EstimateStructStride(const FString& Name)
    {
        if (Name.find("CompactedDrawArgs") != FString::npos ||
            (Name.find("DrawArgs") != FString::npos && Name.find("GPUDriven_DrawArgs") == FString::npos))
            return sizeof(FGPUDrawIndexedIndirectCommand);
        if (Name.find("MeshTaskArgs") != FString::npos || Name.find("DispatchArgs") != FString::npos)
            return sizeof(FGPUDrawMeshTasksIndirectCommand);
        if (Name.find("VisBuffer64") != FString::npos)
            return sizeof(uint64);
        if (Name.find("Count") != FString::npos || Name.find("VisCounts") != FString::npos ||
            Name.find("MaskedCounts") != FString::npos || Name.find("CompactedIndices") != FString::npos ||
            Name.find("GPUDriven_DrawArgs") != FString::npos || Name.find("SWClusterList") != FString::npos ||
            Name.find("CullFlags") != FString::npos || Name.find("Prefix") != FString::npos ||
            Name.find("BlockSums") != FString::npos || Name.find("LightIndexList") != FString::npos)
            return sizeof(uint32);
        if (Name.find("InstanceBuffer") != FString::npos)
            return sizeof(FGPUSceneInstance);
        if (Name.find("EmissiveTriangles") != FString::npos)
            return sizeof(FGPUEmissiveTriangle);
        if (Name.find("InstanceOverrides") != FString::npos)
            return sizeof(FInstanceMaterialOverrideGPU);
        if (Name.find("CandidateNodeQueue") != FString::npos)
            return sizeof(FGPUCandidateNode);
        if (Name.find("CandidateClusters") != FString::npos ||
            Name.find("OccludedList") != FString::npos ||
            Name.find("VisibleClusters") != FString::npos)
            return sizeof(FGPUMeshletInstance);
        if (Name.find("BVHNodes") != FString::npos)
            return sizeof(FGPUBVHNode);
        if (Name.find("ClusterLODInfos") != FString::npos)
            return sizeof(FGPUClusterLODInfo);
        if (Name.find("Clustered_AABBs") != FString::npos)
            return sizeof(FClusterAABBGPU);
        if (Name.find("CameraMatrices") != FString::npos)
            return sizeof(FVisCullCameraGPU);
        if (Name.find("Clustered_LightGrid") != FString::npos)
            return sizeof(FClusterGridEntryGPU);
        if (Name.find("ShadowCull_Views") != FString::npos)
            return sizeof(FShadowCullViewGPU);
        if (Name.find("CompactedTriMeta") != FString::npos)
            return sizeof(FCompactedTriMetaGPU);
        if (Name.find("ReSTIRGI_") != FString::npos)
            return sizeof(FReSTIRReservoirGPU);
        if (Name.find("RPT_CurrSurf") != FString::npos || Name.find("RPT_PrevSurf") != FString::npos)
            return sizeof(FReSTIRPTPrimarySurfaceGPU);
        if (Name.find("RPT_") != FString::npos)
            return sizeof(FReSTIRPTReservoirGPU);
        return 16ull; // float4 / uint4 fallback
    }

    inline const char* DescribeBufferPurpose(const FString& Name)
    {
        if (Name.find("CandidateNodeQueue") != FString::npos)
            return "FGPUCandidateNode (8B)：层级 BVH 剔除待遍历的候选节点队列（每个元素 = 实例ID + BVH节点索引）";
        if (Name.find("CandidateClusters") != FString::npos)
            return "FGPUMeshletInstance (8B)：通过 BVH 遍历后进入 LOD/视锥/锥面/Hi-Z 剔除的候选簇列表";
        if (Name.find("OccludedList") != FString::npos)
            return "FGPUMeshletInstance (8B)：Phase1 被上一帧 Hi-Z 遮挡，等待 Phase2 补画重测的簇列表";
        if (Name.find("VisibleClusters") != FString::npos)
            return "FGPUMeshletInstance (8B)：通过全部剔除后分配了全局唯一槽位的可见簇表（供软/硬光栅与 VisResolve 索引）";
        if (Name.find("GPUDriven_DrawArgs") != FString::npos)
            return "uint32 (4B)：分配到硬件光栅路径的可见簇槽位索引列表 (VisClusterIdx)";
        if (Name.find("SWClusterList") != FString::npos)
            return "uint32 (4B)：分配到计算软光栅路径的小簇/亚像素簇槽位索引列表 (VisClusterIdx)";
        if (Name.find("VisBuffer64") != FString::npos)
            return "uint64 (8B)：软光栅原子可见性缓冲（高 32 位 = Reverse-Z 深度 float 位，低 32 位 = 打包 VisID）";
        if (Name.find("BVHNodes") != FString::npos)
            return "FGPUBVHNode (64B)：Nanite 4 叉 Cluster DAG 包围体层次节点（根节点位于偏移 0）";
        if (Name.find("ClusterLODInfos") != FString::npos)
            return "FGPUClusterLODInfo (48B)：与全局簇表 1:1 对应的水密 LOD 误差裁剪与双包围球元数据";
        if (Name.find("CompactedTriMeta") != FString::npos)
            return "FCompactedTriMetaGPU (8B)：紧凑三角形元数据（打包 VisID 与材质索引）";
        if (Name.find("CompactedIndices") != FString::npos)
            return "uint32 (4B)：计算剔除紧凑后的顶点索引流";
        if (Name.find("CompactedDrawArgs") != FString::npos ||
            (Name.find("DrawArgs") != FString::npos && Name.find("GPUDriven_DrawArgs") == FString::npos))
            return "FGPUDrawIndexedIndirectCommand (20B)：Indexed 间接绘制命令参数";
        if (Name.find("MeshTaskArgs") != FString::npos || Name.find("DispatchArgs") != FString::npos)
            return "FGPUDrawMeshTasksIndirectCommand (12B)：Compute / MeshTask 间接派发工作组维度";
        if (Name.find("InstanceBuffer") != FString::npos)
            return "FGPUSceneInstance：场景实例的世界包围球、簇范围与材质基址";
        if (Name.find("InstanceOverrides") != FString::npos)
            return "FInstanceMaterialOverrideGPU：逐实例动态材质覆盖（受击闪白/叠色/溶解/不透明度）";
        if (Name.find("EmissiveTriangles") != FString::npos)
            return "FGPUEmissiveTriangle：自发光三角形重要性采样 CDF 表";
        if (Name.find("Clustered_AABBs") != FString::npos)
            return "FClusterAABBGPU：Clustered 光照网格的视空间 AABB 包围盒";
        if (Name.find("Clustered_LightGrid") != FString::npos)
            return "FClusterGridEntryGPU (8B)：每个光照簇在 LightIndexList 中的偏移与光源数量";
        if (Name.find("LightIndexList") != FString::npos)
            return "uint32 (4B)：Clustered 光照簇命中的光源索引扁平列表";
        if (Name.find("CameraMatrices") != FString::npos)
            return "FVisCullCameraGPU：GPU 剔除使用的当前帧/上一帧相机矩阵与视锥平面";
        if (Name.find("ReSTIRGI_") != FString::npos)
            return "FReSTIRReservoirGPU (64B)：ReSTIR GI 半分辨率蓄水池（采样点、辐射度、权重 W 与有效样本数 M）";
        if (Name.find("Count") != FString::npos)
            return "uint32 (4B)：GPU 原子计数缓冲（当前队列或列表的有效元素数量）";
        return "通用结构化缓冲：按前 16B 显示 float4 / uint4 原始值";
    }

    inline const char* DescribeUIntColumn(const FString& Name)
    {
        if (Name.find("Count") != FString::npos) return "原子计数 (Count)";
        if (Name.find("GPUDriven_DrawArgs") != FString::npos || Name.find("SWClusterList") != FString::npos)
            return "可见簇索引 (VisClusterIdx)";
        if (Name.find("CompactedIndices") != FString::npos) return "紧凑顶点索引 (VertexIndex)";
        if (Name.find("LightIndexList") != FString::npos) return "光源索引 (LightIndex)";
        if (Name.find("CullFlags") != FString::npos) return "可见标记 (VisibleFlag)";
        if (Name.find("Prefix") != FString::npos) return "前缀和偏移 (PrefixOffset)";
        if (Name.find("BlockSums") != FString::npos) return "分块求和 (BlockSum)";
        return "数值 (uint32)";
    }

    inline void DrawStructuredBufferView(
        const FString& BufferName,
        const FBufferSnapshotData& Data,
        int& InOutStartIdx,
        int& InOutMaxCount)
    {
        if (Data.Bytes.empty())
        {
            ImGui::TextDisabled("  (等待 GPU Buffer 回读...)");
            return;
        }

        const uint64 Stride = EstimateStructStride(BufferName);
        const uint64 CapturedElems = Data.Bytes.size() / std::max<uint64>(1, Stride);
        const uint64 TotalElems = Data.TotalBufferBytes / std::max<uint64>(1, Stride);
        const uint64 BaseElemIdx = Data.ByteOffset / std::max<uint64>(1, Stride);

        ImGui::TextColored(ImVec4(0.55f, 0.85f, 0.95f, 1.0f), "含义: %s", DescribeBufferPurpose(BufferName));

        ImGui::SetNextItemWidth(76.0f);
        ImGui::InputInt("起始项", &InOutStartIdx);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(76.0f);
        ImGui::InputInt("显示数", &InOutMaxCount);
        InOutStartIdx = std::max(0, InOutStartIdx);
        InOutMaxCount = std::clamp(InOutMaxCount, 1, 256);

        ImGui::TextDisabled("总项数: %llu  |  已捕获: %llu 项 (步长 %llu B, 偏移 #%llu)",
            static_cast<unsigned long long>(TotalElems),
            static_cast<unsigned long long>(CapturedElems),
            static_cast<unsigned long long>(Stride),
            static_cast<unsigned long long>(BaseElemIdx));

        // Filter indices inside captured slice
        TArray<uint64> Shown;
        Shown.reserve(static_cast<size_t>(InOutMaxCount));
        uint64 ValidCount = 0;
        for (uint64 i = 0; i < CapturedElems; ++i)
        {
            const uint8* Ptr = Data.Bytes.data() + i * Stride;
            const bool bValid = IsNonZeroBytes(Ptr, static_cast<size_t>(Stride));
            if (bValid) ++ValidCount;
            const uint64 GlobalIdx = BaseElemIdx + i;
            if (GlobalIdx < static_cast<uint64>(InOutStartIdx)) continue;
            if (!bValid) continue;
            if (static_cast<int>(Shown.size()) < InOutMaxCount)
            {
                Shown.push_back(i);
            }
        }

        if (Shown.empty())
        {
            ImGui::TextDisabled("  (当前范围内无有效项，有效项总数: %llu)", static_cast<unsigned long long>(ValidCount));
            return;
        }

        const bool bCandNode  = (BufferName.find("CandidateNodeQueue") != FString::npos);
        const bool bMLInst    = (BufferName.find("CandidateClusters") != FString::npos ||
                                 BufferName.find("OccludedList") != FString::npos ||
                                 BufferName.find("VisibleClusters") != FString::npos);
        const bool bBVH       = (BufferName.find("BVHNodes") != FString::npos);
        const bool bLODInfo   = (BufferName.find("ClusterLODInfos") != FString::npos);
        const bool bCompMeta  = (BufferName.find("CompactedTriMeta") != FString::npos);
        const bool bVis64     = (BufferName.find("VisBuffer64") != FString::npos);
        const bool bLightGrid = (BufferName.find("Clustered_LightGrid") != FString::npos);
        const bool bReSTIRGI  = (BufferName.find("ReSTIRGI_") != FString::npos);
        const bool bEmissive  = (BufferName.find("EmissiveTriangles") != FString::npos);
        const bool bOverride  = (BufferName.find("InstanceOverrides") != FString::npos);
        const bool bDrawArgs  = (BufferName.find("CompactedDrawArgs") != FString::npos ||
                                 (BufferName.find("DrawArgs") != FString::npos && BufferName.find("GPUDriven_DrawArgs") == FString::npos));
        const bool bTaskArgs  = (BufferName.find("MeshTaskArgs") != FString::npos || BufferName.find("DispatchArgs") != FString::npos);
        const bool bUInt      = (Stride == sizeof(uint32));
        const bool bInst      = (BufferName.find("InstanceBuffer") != FString::npos);
        const bool bCluster   = (BufferName.find("Clustered_AABBs") != FString::npos);
        const bool bCamCull   = (BufferName.find("CameraMatrices") != FString::npos && Data.Bytes.size() >= sizeof(FVisCullCameraGPU));

        const char* TableId = "##BufStructTbl";
        constexpr ImGuiTableFlags TblFlags = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit;

        if (bCandNode && ImGui::BeginTable(TableId, 3, TblFlags))
        {
            ImGui::TableSetupColumn("#");
            ImGui::TableSetupColumn("实例ID (InstanceID)");
            ImGui::TableSetupColumn("BVH节点索引 (NodeIndex)");
            ImGui::TableHeadersRow();
            for (uint64 i : Shown)
            {
                FGPUCandidateNode N{};
                std::memcpy(&N, Data.Bytes.data() + i * Stride, sizeof(N));
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0); ImGui::Text("%llu", static_cast<unsigned long long>(BaseElemIdx + i));
                ImGui::TableSetColumnIndex(1); ImGui::Text("%u", N.InstanceID);
                ImGui::TableSetColumnIndex(2); ImGui::Text("%u", N.NodeIndex);
            }
            ImGui::EndTable();
        }
        else if (bMLInst && ImGui::BeginTable(TableId, 3, TblFlags))
        {
            ImGui::TableSetupColumn("#");
            ImGui::TableSetupColumn("实例ID (InstanceID)");
            ImGui::TableSetupColumn("全局簇ID (GlobalMeshletID)");
            ImGui::TableHeadersRow();
            for (uint64 i : Shown)
            {
                FGPUMeshletInstance M{};
                std::memcpy(&M, Data.Bytes.data() + i * Stride, sizeof(M));
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0); ImGui::Text("%llu", static_cast<unsigned long long>(BaseElemIdx + i));
                ImGui::TableSetColumnIndex(1); ImGui::Text("%u", M.InstanceID);
                ImGui::TableSetColumnIndex(2); ImGui::Text("%u", M.GlobalMeshletID);
            }
            ImGui::EndTable();
        }
        else if (bBVH && ImGui::BeginTable(TableId, 6, TblFlags))
        {
            ImGui::TableSetupColumn("#");
            ImGui::TableSetupColumn("类型 / 子数");
            ImGui::TableSetupColumn("子偏移");
            ImGui::TableSetupColumn("层级");
            ImGui::TableSetupColumn("包围球 (中心, 半径)");
            ImGui::TableSetupColumn("误差 [Min, MaxParent]");
            ImGui::TableHeadersRow();
            for (uint64 i : Shown)
            {
                FGPUBVHNode N{};
                std::memcpy(&N, Data.Bytes.data() + i * Stride, sizeof(N));
                const bool bLeaf = (N.ChildCount & 0x80000000u) != 0u;
                const uint32 Cnt = N.ChildCount & 0x7FFFFFFFu;
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0); ImGui::Text("%llu", static_cast<unsigned long long>(BaseElemIdx + i));
                ImGui::TableSetColumnIndex(1); ImGui::Text("%s (%u)", bLeaf ? "叶子簇" : "内部节点", Cnt);
                ImGui::TableSetColumnIndex(2); ImGui::Text("%u", N.ChildOffset);
                ImGui::TableSetColumnIndex(3); ImGui::Text("%u", N.Level);
                ImGui::TableSetColumnIndex(4); ImGui::Text("(%.1f, %.1f, %.1f) r=%.1f",
                    N.BoundsCenter[0], N.BoundsCenter[1], N.BoundsCenter[2], N.BoundsRadius);
                if (N.MaxParentLODError >= 1e20f)
                {
                    ImGui::TableSetColumnIndex(5); ImGui::Text("[%.4f, 根/INF]", N.MinLODError);
                }
                else
                {
                    ImGui::TableSetColumnIndex(5); ImGui::Text("[%.4f, %.4f]", N.MinLODError, N.MaxParentLODError);
                }
            }
            ImGui::EndTable();
        }
        else if (bLODInfo && ImGui::BeginTable(TableId, 6, TblFlags))
        {
            ImGui::TableSetupColumn("#");
            ImGui::TableSetupColumn("LOD层级");
            ImGui::TableSetupColumn("组ID");
            ImGui::TableSetupColumn("自身误差");
            ImGui::TableSetupColumn("父级误差");
            ImGui::TableSetupColumn("LOD球心 / 半径");
            ImGui::TableHeadersRow();
            for (uint64 i : Shown)
            {
                FGPUClusterLODInfo Info{};
                std::memcpy(&Info, Data.Bytes.data() + i * Stride, sizeof(Info));
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0); ImGui::Text("%llu", static_cast<unsigned long long>(BaseElemIdx + i));
                ImGui::TableSetColumnIndex(1); ImGui::Text("%u", Info.LODLevel);
                ImGui::TableSetColumnIndex(2); ImGui::Text("%u", Info.GroupID);
                ImGui::TableSetColumnIndex(3); ImGui::Text("%.4f", Info.LODError);
                if (Info.ParentLODError >= 1e20f)
                {
                    ImGui::TableSetColumnIndex(4); ImGui::TextUnformatted("根 (INF)");
                }
                else
                {
                    ImGui::TableSetColumnIndex(4); ImGui::Text("%.4f", Info.ParentLODError);
                }
                ImGui::TableSetColumnIndex(5); ImGui::Text("(%.1f, %.1f, %.1f) r=%.1f",
                    Info.SelfLODBoundsCenter[0], Info.SelfLODBoundsCenter[1], Info.SelfLODBoundsCenter[2], Info.SelfLODBoundsRadius);
            }
            ImGui::EndTable();
        }
        else if (bCompMeta && ImGui::BeginTable(TableId, 4, TblFlags))
        {
            ImGui::TableSetupColumn("#");
            ImGui::TableSetupColumn("可见簇ID");
            ImGui::TableSetupColumn("局部三角ID");
            ImGui::TableSetupColumn("材质索引");
            ImGui::TableHeadersRow();
            for (uint64 i : Shown)
            {
                FCompactedTriMetaGPU M{};
                std::memcpy(&M, Data.Bytes.data() + i * Stride, sizeof(M));
                const uint32 VisClusterID = (M.PackedVisID > 0u) ? ((M.PackedVisID >> 7u) - 1u) : 0u;
                const uint32 LocalPrimID  = M.PackedVisID & 0x7Fu;
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0); ImGui::Text("%llu", static_cast<unsigned long long>(BaseElemIdx + i));
                ImGui::TableSetColumnIndex(1); ImGui::Text("%u", VisClusterID);
                ImGui::TableSetColumnIndex(2); ImGui::Text("%u", LocalPrimID);
                ImGui::TableSetColumnIndex(3); ImGui::Text("%u", M.MaterialIndex);
            }
            ImGui::EndTable();
        }
        else if (bVis64 && ImGui::BeginTable(TableId, 4, TblFlags))
        {
            ImGui::TableSetupColumn("#");
            ImGui::TableSetupColumn("Reverse-Z 深度");
            ImGui::TableSetupColumn("可见簇ID");
            ImGui::TableSetupColumn("局部三角ID");
            ImGui::TableHeadersRow();
            for (uint64 i : Shown)
            {
                uint64 Entry = 0ull;
                std::memcpy(&Entry, Data.Bytes.data() + i * Stride, sizeof(Entry));
                const uint32 DepthBits = static_cast<uint32>(Entry >> 32);
                const uint32 VisID = static_cast<uint32>(Entry & 0xFFFFFFFFull);
                float Z = 0.0f;
                std::memcpy(&Z, &DepthBits, sizeof(Z));
                const uint32 VisClusterID = (VisID > 0u) ? ((VisID >> 7u) - 1u) : 0u;
                const uint32 LocalPrimID  = VisID & 0x7Fu;
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0); ImGui::Text("%llu", static_cast<unsigned long long>(BaseElemIdx + i));
                ImGui::TableSetColumnIndex(1); ImGui::Text("%.6f", Z);
                ImGui::TableSetColumnIndex(2); ImGui::Text("%u", VisClusterID);
                ImGui::TableSetColumnIndex(3); ImGui::Text("%u", LocalPrimID);
            }
            ImGui::EndTable();
        }
        else if (bLightGrid && ImGui::BeginTable(TableId, 3, TblFlags))
        {
            ImGui::TableSetupColumn("#");
            ImGui::TableSetupColumn("光源偏移 (Offset)");
            ImGui::TableSetupColumn("光源数量 (Count)");
            ImGui::TableHeadersRow();
            for (uint64 i : Shown)
            {
                FClusterGridEntryGPU E{};
                std::memcpy(&E, Data.Bytes.data() + i * Stride, sizeof(E));
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0); ImGui::Text("%llu", static_cast<unsigned long long>(BaseElemIdx + i));
                ImGui::TableSetColumnIndex(1); ImGui::Text("%u", E.Offset);
                ImGui::TableSetColumnIndex(2); ImGui::Text("%u", E.Count);
            }
            ImGui::EndTable();
        }
        else if (bReSTIRGI && ImGui::BeginTable(TableId, 6, TblFlags))
        {
            ImGui::TableSetupColumn("#");
            ImGui::TableSetupColumn("采样位置 (SamplePos)");
            ImGui::TableSetupColumn("辐射度 (RGB)");
            ImGui::TableSetupColumn("权重 W");
            ImGui::TableSetupColumn("样本数 M");
            ImGui::TableSetupColumn("有效");
            ImGui::TableHeadersRow();
            for (uint64 i : Shown)
            {
                FReSTIRReservoirGPU R{};
                std::memcpy(&R, Data.Bytes.data() + i * Stride, sizeof(R));
                float Pos[3]{}, Rad[3]{}, W = 0.0f;
                std::memcpy(Pos, R.A, sizeof(Pos));
                std::memcpy(Rad, R.C, sizeof(Rad));
                std::memcpy(&W, &R.C[3], sizeof(W));
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0); ImGui::Text("%llu", static_cast<unsigned long long>(BaseElemIdx + i));
                ImGui::TableSetColumnIndex(1); ImGui::Text("%.1f, %.1f, %.1f", Pos[0], Pos[1], Pos[2]);
                ImGui::TableSetColumnIndex(2); ImGui::Text("%.3f, %.3f, %.3f", Rad[0], Rad[1], Rad[2]);
                ImGui::TableSetColumnIndex(3); ImGui::Text("%.4f", W);
                ImGui::TableSetColumnIndex(4); ImGui::Text("%u", R.B[3]);
                ImGui::TableSetColumnIndex(5); ImGui::TextUnformatted(R.D[3] ? "是" : "否");
            }
            ImGui::EndTable();
        }
        else if (bEmissive && ImGui::BeginTable(TableId, 5, TblFlags))
        {
            ImGui::TableSetupColumn("#");
            ImGui::TableSetupColumn("自发光 (RGB)");
            ImGui::TableSetupColumn("面积");
            ImGui::TableSetupColumn("功率");
            ImGui::TableSetupColumn("累积CDF");
            ImGui::TableHeadersRow();
            for (uint64 i : Shown)
            {
                FGPUEmissiveTriangle T{};
                std::memcpy(&T, Data.Bytes.data() + i * Stride, sizeof(T));
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0); ImGui::Text("%llu", static_cast<unsigned long long>(BaseElemIdx + i));
                ImGui::TableSetColumnIndex(1); ImGui::Text("%.2f, %.2f, %.2f", T.Emissive.x, T.Emissive.y, T.Emissive.z);
                ImGui::TableSetColumnIndex(2); ImGui::Text("%.2f", T.Area);
                ImGui::TableSetColumnIndex(3); ImGui::Text("%.2f", T.Power);
                ImGui::TableSetColumnIndex(4); ImGui::Text("%.4f", T.CumulativeCDF);
            }
            ImGui::EndTable();
        }
        else if (bOverride && ImGui::BeginTable(TableId, 3, TblFlags))
        {
            ImGui::TableSetupColumn("#");
            ImGui::TableSetupColumn("叠色 (RGB)");
            ImGui::TableSetupColumn("溶解 / 不透明度");
            ImGui::TableHeadersRow();
            for (uint64 i : Shown)
            {
                FInstanceMaterialOverrideGPU O{};
                std::memcpy(&O, Data.Bytes.data() + i * Stride, sizeof(O));
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0); ImGui::Text("%llu", static_cast<unsigned long long>(BaseElemIdx + i));
                ImGui::TableSetColumnIndex(1); ImGui::Text("%.2f, %.2f, %.2f",
                    O.HitFlashColorAndStrength[0], O.HitFlashColorAndStrength[1], O.HitFlashColorAndStrength[2]);
                ImGui::TableSetColumnIndex(2); ImGui::Text("%.2f / %.2f", O.EffectParams[0], O.EffectParams[1]);
            }
            ImGui::EndTable();
        }
        else if (bDrawArgs && ImGui::BeginTable(TableId, 6, TblFlags))
        {
            ImGui::TableSetupColumn("#");
            ImGui::TableSetupColumn("索引数 (IndexCount)");
            ImGui::TableSetupColumn("实例数 (InstanceCount)");
            ImGui::TableSetupColumn("起始索引 (FirstIndex)");
            ImGui::TableSetupColumn("顶点偏移 (VertexOffset)");
            ImGui::TableSetupColumn("起始实例 (FirstInstance)");
            ImGui::TableHeadersRow();
            for (uint64 i : Shown)
            {
                FGPUDrawIndexedIndirectCommand C{};
                std::memcpy(&C, Data.Bytes.data() + i * Stride, sizeof(C));
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0); ImGui::Text("%llu", static_cast<unsigned long long>(BaseElemIdx + i));
                ImGui::TableSetColumnIndex(1); ImGui::Text("%u", C.IndexCount);
                ImGui::TableSetColumnIndex(2); ImGui::Text("%u", C.InstanceCount);
                ImGui::TableSetColumnIndex(3); ImGui::Text("%u", C.FirstIndex);
                ImGui::TableSetColumnIndex(4); ImGui::Text("%d", C.VertexOffset);
                ImGui::TableSetColumnIndex(5); ImGui::Text("%u", C.FirstInstance);
            }
            ImGui::EndTable();
        }
        else if (bTaskArgs && ImGui::BeginTable(TableId, 4, TblFlags))
        {
            ImGui::TableSetupColumn("#");
            ImGui::TableSetupColumn("工作组X (GroupX)");
            ImGui::TableSetupColumn("工作组Y (GroupY)");
            ImGui::TableSetupColumn("工作组Z (GroupZ)");
            ImGui::TableHeadersRow();
            for (uint64 i : Shown)
            {
                FGPUDrawMeshTasksIndirectCommand C{};
                std::memcpy(&C, Data.Bytes.data() + i * Stride, sizeof(C));
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0); ImGui::Text("%llu", static_cast<unsigned long long>(BaseElemIdx + i));
                ImGui::TableSetColumnIndex(1); ImGui::Text("%u", C.GroupCountX);
                ImGui::TableSetColumnIndex(2); ImGui::Text("%u", C.GroupCountY);
                ImGui::TableSetColumnIndex(3); ImGui::Text("%u", C.GroupCountZ);
            }
            ImGui::EndTable();
        }
        else if (bUInt && ImGui::BeginTable(TableId, 2, TblFlags))
        {
            ImGui::TableSetupColumn("#");
            ImGui::TableSetupColumn(DescribeUIntColumn(BufferName));
            ImGui::TableHeadersRow();
            for (uint64 i : Shown)
            {
                uint32 V = 0;
                std::memcpy(&V, Data.Bytes.data() + i * Stride, sizeof(V));
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0); ImGui::Text("%llu", static_cast<unsigned long long>(BaseElemIdx + i));
                ImGui::TableSetColumnIndex(1); ImGui::Text("%u (0x%08X)", V, V);
            }
            ImGui::EndTable();
        }
        else if (bInst && ImGui::BeginTable(TableId, 5, TblFlags))
        {
            ImGui::TableSetupColumn("#");
            ImGui::TableSetupColumn("世界位置 (x,y,z)");
            ImGui::TableSetupColumn("包围球半径");
            ImGui::TableSetupColumn("簇偏移 / 数量");
            ImGui::TableSetupColumn("顶点基址 / 材质基址");
            ImGui::TableHeadersRow();
            for (uint64 i : Shown)
            {
                FGPUSceneInstance Inst{};
                std::memcpy(&Inst, Data.Bytes.data() + i * Stride, sizeof(Inst));
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0); ImGui::Text("%llu", static_cast<unsigned long long>(BaseElemIdx + i));
                ImGui::TableSetColumnIndex(1); ImGui::Text("%.1f, %.1f, %.1f", Inst.WorldBoundsSphere[0], Inst.WorldBoundsSphere[1], Inst.WorldBoundsSphere[2]);
                ImGui::TableSetColumnIndex(2); ImGui::Text("%.1f", Inst.WorldBoundsSphere[3]);
                ImGui::TableSetColumnIndex(3); ImGui::Text("%u / %u", Inst.MeshletOffset, Inst.MeshletCount);
                ImGui::TableSetColumnIndex(4); ImGui::Text("%u / %u", Inst.BaseVertex, Inst.MaterialBase);
            }
            ImGui::EndTable();
        }
        else if (bCamCull && ImGui::BeginTable(TableId, 3, TblFlags))
        {
            ImGui::TableSetupColumn("#");
            ImGui::TableSetupColumn("字段");
            ImGui::TableSetupColumn("值");
            ImGui::TableHeadersRow();
            FVisCullCameraGPU Cam{};
            std::memcpy(&Cam, Data.Bytes.data(), std::min(sizeof(Cam), Data.Bytes.size()));
            auto Row = [](const char* F, const char* V)
            {
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0); ImGui::TextUnformatted("0");
                ImGui::TableSetColumnIndex(1); ImGui::TextUnformatted(F);
                ImGui::TableSetColumnIndex(2); ImGui::TextUnformatted(V);
            };
            char B[128]{};
            std::snprintf(B, sizeof(B), "%.2f, %.2f, %.2f", Cam.CameraPos.x, Cam.CameraPos.y, Cam.CameraPos.z);
            Row("相机位置 (CameraPos)", B);
            std::snprintf(B, sizeof(B), "P00=%.3f  P11=%.3f  NearZ=%.2f", Cam.CurrProjP00, Cam.CurrProjP11, Cam.CurrNearZ);
            Row("当前帧投影 / 近裁剪面", B);
            std::snprintf(B, sizeof(B), "P00=%.3f  P11=%.3f  NearZ=%.2f", Cam.PrevProjP00, Cam.PrevProjP11, Cam.PrevNearZ);
            Row("上一帧投影 / 近裁剪面", B);
            ImGui::EndTable();
        }
        else if (bCluster && ImGui::BeginTable(TableId, 3, TblFlags))
        {
            ImGui::TableSetupColumn("#");
            ImGui::TableSetupColumn("最小角点 (MinPoint)");
            ImGui::TableSetupColumn("最大角点 (MaxPoint)");
            ImGui::TableHeadersRow();
            for (uint64 i : Shown)
            {
                FClusterAABBGPU A{};
                std::memcpy(&A, Data.Bytes.data() + i * Stride, sizeof(A));
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0); ImGui::Text("%llu", static_cast<unsigned long long>(BaseElemIdx + i));
                ImGui::TableSetColumnIndex(1); ImGui::Text("%.2f, %.2f, %.2f", A.MinAndPad.x, A.MinAndPad.y, A.MinAndPad.z);
                ImGui::TableSetColumnIndex(2); ImGui::Text("%.2f, %.2f, %.2f", A.MaxAndPad.x, A.MaxAndPad.y, A.MaxAndPad.z);
            }
            ImGui::EndTable();
        }
        else if (ImGui::BeginTable(TableId, 3, TblFlags))
        {
            ImGui::TableSetupColumn("#");
            ImGui::TableSetupColumn("float4 (前 16B)");
            ImGui::TableSetupColumn("uint4 (前 16B)");
            ImGui::TableHeadersRow();
            for (uint64 i : Shown)
            {
                float F[4]{};
                uint32 U[4]{};
                const size_t CopySz = std::min<size_t>(16, static_cast<size_t>(Stride));
                std::memcpy(F, Data.Bytes.data() + i * Stride, CopySz);
                std::memcpy(U, Data.Bytes.data() + i * Stride, CopySz);
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0); ImGui::Text("%llu", static_cast<unsigned long long>(BaseElemIdx + i));
                ImGui::TableSetColumnIndex(1); ImGui::Text("%.3f, %.3f, %.3f, %.3f", F[0], F[1], F[2], F[3]);
                ImGui::TableSetColumnIndex(2); ImGui::Text("%u, %u, %u, %u", U[0], U[1], U[2], U[3]);
            }
            ImGui::EndTable();
        }
    }
}
