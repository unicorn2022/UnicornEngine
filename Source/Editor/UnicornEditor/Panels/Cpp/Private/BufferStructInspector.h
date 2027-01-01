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
        if (Name.find("DrawArgs") != FString::npos || Name.find("CompactedDrawArgs") != FString::npos)
            return sizeof(FGPUDrawIndexedIndirectCommand);
        if (Name.find("MeshTaskArgs") != FString::npos || Name.find("DispatchArgs") != FString::npos)
            return sizeof(FGPUDrawMeshTasksIndirectCommand);
        if (Name.find("DrawCount") != FString::npos || Name.find("VisCounts") != FString::npos ||
            Name.find("MaskedCounts") != FString::npos || Name.find("CompactedIndices") != FString::npos ||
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
        if (Name.find("CandidateClusters") != FString::npos)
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

        const bool bDrawArgs = (BufferName.find("DrawArgs") != FString::npos || BufferName.find("CompactedDrawArgs") != FString::npos);
        const bool bTaskArgs = (BufferName.find("MeshTaskArgs") != FString::npos || BufferName.find("DispatchArgs") != FString::npos);
        const bool bUInt     = (Stride == sizeof(uint32));
        const bool bInst     = (BufferName.find("InstanceBuffer") != FString::npos);
        const bool bCluster  = (BufferName.find("Clustered_AABBs") != FString::npos);
        const bool bCamCull  = (BufferName.find("CameraMatrices") != FString::npos && Data.Bytes.size() >= 496);

        const char* TableId = "##BufStructTbl";
        if (bDrawArgs && ImGui::BeginTable(TableId, 6, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit))
        {
            ImGui::TableSetupColumn("#");
            ImGui::TableSetupColumn("IndexCount");
            ImGui::TableSetupColumn("InstanceCount");
            ImGui::TableSetupColumn("FirstIndex");
            ImGui::TableSetupColumn("VertexOffset");
            ImGui::TableSetupColumn("FirstInstance");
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
        else if (bTaskArgs && ImGui::BeginTable(TableId, 4, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit))
        {
            ImGui::TableSetupColumn("#");
            ImGui::TableSetupColumn("GroupX");
            ImGui::TableSetupColumn("GroupY");
            ImGui::TableSetupColumn("GroupZ");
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
        else if (bUInt && ImGui::BeginTable(TableId, 2, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit))
        {
            ImGui::TableSetupColumn("#");
            ImGui::TableSetupColumn("Value (uint32)");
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
        else if (bInst && ImGui::BeginTable(TableId, 5, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit))
        {
            ImGui::TableSetupColumn("#");
            ImGui::TableSetupColumn("WorldPos (x,y,z)");
            ImGui::TableSetupColumn("Radius");
            ImGui::TableSetupColumn("MeshletOff/Cnt");
            ImGui::TableSetupColumn("BaseVert/Mat");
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
        else if (bCamCull && ImGui::BeginTable(TableId, 3, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit))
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
            Row("CameraPos", B);
            std::snprintf(B, sizeof(B), "P00=%.3f  P11=%.3f  NearZ=%.2f", Cam.CurrProjP00, Cam.CurrProjP11, Cam.CurrNearZ);
            Row("CurrProj / NearZ", B);
            std::snprintf(B, sizeof(B), "P00=%.3f  P11=%.3f  NearZ=%.2f", Cam.PrevProjP00, Cam.PrevProjP11, Cam.PrevNearZ);
            Row("PrevProj / NearZ", B);
            ImGui::EndTable();
        }
        else if (bCluster && ImGui::BeginTable(TableId, 3, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit))
        {
            ImGui::TableSetupColumn("#");
            ImGui::TableSetupColumn("MinPoint");
            ImGui::TableSetupColumn("MaxPoint");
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
        else if (ImGui::BeginTable(TableId, 3, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit))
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
