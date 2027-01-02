#include "CoreMinimal.h"
#include "Logging/LogMacros.h"
#include "Misc/Paths.h"
#include "AssetImporter.h"
#include "AssetArchive.h"
#include "MeshProcessor.h"
#include <fstream>
#include <filesystem>
#include <cmath>

namespace
{
    FString Base64Encode(const TArray<uint8>& Bytes)
    {
        static constexpr char Tbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        FString Out;
        Out.reserve(((Bytes.size() + 2) / 3) * 4);
        for (size_t i = 0; i < Bytes.size(); i += 3)
        {
            const uint32 A = Bytes[i];
            const uint32 B = (i + 1 < Bytes.size()) ? Bytes[i + 1] : 0;
            const uint32 C = (i + 2 < Bytes.size()) ? Bytes[i + 2] : 0;
            const uint32 N = (A << 16) | (B << 8) | C;
            Out.push_back(Tbl[(N >> 18) & 63]);
            Out.push_back(Tbl[(N >> 12) & 63]);
            Out.push_back((i + 1 < Bytes.size()) ? Tbl[(N >> 6) & 63] : '=');
            Out.push_back((i + 2 < Bytes.size()) ? Tbl[N & 63] : '=');
        }
        return Out;
    }

    FString WriteMinimalSkinnedGltf(const FString& Path)
    {
        TArray<uint8> Bin;
        auto AppendBytes = [&](const void* Data, size_t Len) -> size_t {
            while (Bin.size() % 4 != 0) Bin.push_back(0);
            const size_t Off = Bin.size();
            const auto* Ptr = static_cast<const uint8*>(Data);
            Bin.insert(Bin.end(), Ptr, Ptr + Len);
            return Off;
        };

        const float Pos[9] = { 0.0f, 0.0f, 0.0f,  1.0f, 0.0f, 0.0f,  0.0f, 1.0f, 0.0f };
        const uint16 Idx[3] = { 0, 1, 2 };
        const uint16 Joints[12] = { 0,0,0,0,  0,0,0,0,  1,0,0,0 };
        const float Weights[12] = { 1,0,0,0,  1,0,0,0,  1,0,0,0 };
        const float InvBind[32] = {
            1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1,
            1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1
        };
        const float Times[2] = { 0.0f, 1.0f };
        const float Ang = 0.785398f; // 45 deg
        const float Rots[8] = {
            0.0f, 0.0f, 0.0f, 1.0f,
            0.0f, 0.0f, std::sin(Ang * 0.5f), std::cos(Ang * 0.5f)
        };
        const float AngX = 1.570796f; // 90 deg
        const float Rots2[8] = {
            0.0f, 0.0f, 0.0f, 1.0f,
            std::sin(AngX * 0.5f), 0.0f, 0.0f, std::cos(AngX * 0.5f)
        };

        const size_t OffPos = AppendBytes(Pos, sizeof(Pos));
        const size_t OffIdx = AppendBytes(Idx, sizeof(Idx));
        const size_t OffJnt = AppendBytes(Joints, sizeof(Joints));
        const size_t OffWgt = AppendBytes(Weights, sizeof(Weights));
        const size_t OffIBM = AppendBytes(InvBind, sizeof(InvBind));
        const size_t OffTim = AppendBytes(Times, sizeof(Times));
        const size_t OffRot = AppendBytes(Rots, sizeof(Rots));
        const size_t OffRot2 = AppendBytes(Rots2, sizeof(Rots2));
        const FString B64 = Base64Encode(Bin);

        std::filesystem::create_directories(std::filesystem::path(Path).parent_path());
        std::ofstream Out(Path, std::ios::binary | std::ios::trunc);
        Out << "{\n"
            << "  \"asset\": { \"version\": \"2.0\" },\n"
            << "  \"scene\": 0,\n"
            << "  \"scenes\": [{ \"nodes\": [0, 2] }],\n"
            << "  \"nodes\": [\n"
            << "    { \"name\": \"RootBone\", \"children\": [1] },\n"
            << "    { \"name\": \"TipBone\", \"translation\": [0, 0.5, 0] },\n"
            << "    { \"name\": \"SkinnedTri\", \"mesh\": 0, \"skin\": 0 }\n"
            << "  ],\n"
            << "  \"skins\": [{ \"joints\": [0, 1], \"inverseBindMatrices\": 4 }],\n"
            << "  \"meshes\": [{ \"primitives\": [{ \"attributes\": { \"POSITION\": 0, \"JOINTS_0\": 2, \"WEIGHTS_0\": 3 }, \"indices\": 1 }] }],\n"
            << "  \"animations\": [\n"
            << "    { \"name\": \"WaveTest\", \"samplers\": [{ \"input\": 5, \"interpolation\": \"LINEAR\", \"output\": 6 }], \"channels\": [{ \"sampler\": 0, \"target\": { \"node\": 1, \"path\": \"rotation\" } }] },\n"
            << "    { \"name\": \"TiltTest\", \"samplers\": [{ \"input\": 5, \"interpolation\": \"LINEAR\", \"output\": 7 }], \"channels\": [{ \"sampler\": 0, \"target\": { \"node\": 1, \"path\": \"rotation\" } }] }\n"
            << "  ],\n"
            << "  \"buffers\": [{ \"byteLength\": " << Bin.size() << ", \"uri\": \"data:application/octet-stream;base64," << B64 << "\" }],\n"
            << "  \"bufferViews\": [\n"
            << "    { \"buffer\": 0, \"byteOffset\": " << OffPos << ", \"byteLength\": " << sizeof(Pos) << " },\n"
            << "    { \"buffer\": 0, \"byteOffset\": " << OffIdx << ", \"byteLength\": " << sizeof(Idx) << " },\n"
            << "    { \"buffer\": 0, \"byteOffset\": " << OffJnt << ", \"byteLength\": " << sizeof(Joints) << " },\n"
            << "    { \"buffer\": 0, \"byteOffset\": " << OffWgt << ", \"byteLength\": " << sizeof(Weights) << " },\n"
            << "    { \"buffer\": 0, \"byteOffset\": " << OffIBM << ", \"byteLength\": " << sizeof(InvBind) << " },\n"
            << "    { \"buffer\": 0, \"byteOffset\": " << OffTim << ", \"byteLength\": " << sizeof(Times) << " },\n"
            << "    { \"buffer\": 0, \"byteOffset\": " << OffRot << ", \"byteLength\": " << sizeof(Rots) << " },\n"
            << "    { \"buffer\": 0, \"byteOffset\": " << OffRot2 << ", \"byteLength\": " << sizeof(Rots2) << " }\n"
            << "  ],\n"
            << "  \"accessors\": [\n"
            << "    { \"bufferView\": 0, \"componentType\": 5126, \"count\": 3, \"type\": \"VEC3\", \"min\": [0,0,0], \"max\": [1,1,0] },\n"
            << "    { \"bufferView\": 1, \"componentType\": 5123, \"count\": 3, \"type\": \"SCALAR\" },\n"
            << "    { \"bufferView\": 2, \"componentType\": 5123, \"count\": 3, \"type\": \"VEC4\" },\n"
            << "    { \"bufferView\": 3, \"componentType\": 5126, \"count\": 3, \"type\": \"VEC4\" },\n"
            << "    { \"bufferView\": 4, \"componentType\": 5126, \"count\": 2, \"type\": \"MAT4\" },\n"
            << "    { \"bufferView\": 5, \"componentType\": 5126, \"count\": 2, \"type\": \"SCALAR\", \"min\": [0], \"max\": [1] },\n"
            << "    { \"bufferView\": 6, \"componentType\": 5126, \"count\": 2, \"type\": \"VEC4\" },\n"
            << "    { \"bufferView\": 7, \"componentType\": 5126, \"count\": 2, \"type\": \"VEC4\" }\n"
            << "  ]\n"
            << "}\n";
        return Path;
    }

    FString WriteMinimalTransmissiveGltf(const FString& GltfPath, const FString& TexPath)
    {
        static constexpr uint8 WhitePng1x1[68] = {
            0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00, 0x00, 0x0D,
            0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
            0x08, 0x06, 0x00, 0x00, 0x00, 0x1F, 0x15, 0xC4, 0x89, 0x00, 0x00, 0x00,
            0x0B, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9C, 0x63, 0xF8, 0x0F, 0x04, 0x00,
            0x09, 0xFB, 0x03, 0xFD, 0xFB, 0x5E, 0x6B, 0x2B, 0x00, 0x00, 0x00, 0x00,
            0x49, 0x45, 0x4E, 0x44, 0xAE, 0x42, 0x60, 0x82
        };
        std::filesystem::create_directories(std::filesystem::path(TexPath).parent_path());
        std::filesystem::create_directories(std::filesystem::path(GltfPath).parent_path());
        {
            std::ofstream TexOut(TexPath, std::ios::binary | std::ios::trunc);
            TexOut.write(reinterpret_cast<const char*>(WhitePng1x1), sizeof(WhitePng1x1));
        }

        TArray<uint8> Bin;
        auto AppendBytes = [&](const void* Data, size_t Len) -> size_t {
            while (Bin.size() % 4 != 0) Bin.push_back(0);
            const size_t Off = Bin.size();
            const auto* Ptr = static_cast<const uint8*>(Data);
            Bin.insert(Bin.end(), Ptr, Ptr + Len);
            return Off;
        };

        const float Pos[9] = { 0.0f, 0.0f, 0.0f,  1.0f, 0.0f, 0.0f,  0.0f, 1.0f, 0.0f };
        const float Uvs[6] = { 0.0f, 0.0f,  1.0f, 0.0f,  0.0f, 1.0f };
        const uint16 Idx[3] = { 0, 1, 2 };

        const size_t OffPos = AppendBytes(Pos, sizeof(Pos));
        const size_t OffUv  = AppendBytes(Uvs, sizeof(Uvs));
        const size_t OffIdx = AppendBytes(Idx, sizeof(Idx));
        const FString B64 = Base64Encode(Bin);
        const FString TexFilename = std::filesystem::path(TexPath).filename().string();

        std::ofstream Out(GltfPath, std::ios::binary | std::ios::trunc);
        Out << "{\n"
            << "  \"asset\": { \"version\": \"2.0\" },\n"
            << "  \"extensionsUsed\": [\"KHR_materials_transmission\", \"KHR_materials_volume\"],\n"
            << "  \"scene\": 0,\n"
            << "  \"scenes\": [{ \"nodes\": [0] }],\n"
            << "  \"nodes\": [{ \"name\": \"TransmissiveTri\", \"mesh\": 0 }],\n"
            << "  \"textures\": [{ \"source\": 0 }],\n"
            << "  \"images\": [{ \"uri\": \"" << TexFilename << "\" }],\n"
            << "  \"materials\": [{\n"
            << "    \"name\": \"TestGlassVolume\",\n"
            << "    \"pbrMetallicRoughness\": { \"baseColorFactor\": [1.0, 1.0, 1.0, 1.0], \"metallicFactor\": 0.0, \"roughnessFactor\": 0.05 },\n"
            << "    \"extensions\": {\n"
            << "      \"KHR_materials_transmission\": { \"transmissionFactor\": 1.0 },\n"
            << "      \"KHR_materials_volume\": {\n"
            << "        \"thicknessFactor\": 1.5,\n"
            << "        \"thicknessTexture\": { \"index\": 0 },\n"
            << "        \"attenuationDistance\": 0.5,\n"
            << "        \"attenuationColor\": [0.2, 0.8, 0.4]\n"
            << "      }\n"
            << "    }\n"
            << "  }],\n"
            << "  \"meshes\": [{ \"primitives\": [{ \"attributes\": { \"POSITION\": 0, \"TEXCOORD_0\": 1 }, \"indices\": 2, \"material\": 0 }] }],\n"
            << "  \"buffers\": [{ \"byteLength\": " << Bin.size() << ", \"uri\": \"data:application/octet-stream;base64," << B64 << "\" }],\n"
            << "  \"bufferViews\": [\n"
            << "    { \"buffer\": 0, \"byteOffset\": " << OffPos << ", \"byteLength\": " << sizeof(Pos) << " },\n"
            << "    { \"buffer\": 0, \"byteOffset\": " << OffUv  << ", \"byteLength\": " << sizeof(Uvs) << " },\n"
            << "    { \"buffer\": 0, \"byteOffset\": " << OffIdx << ", \"byteLength\": " << sizeof(Idx) << " }\n"
            << "  ],\n"
            << "  \"accessors\": [\n"
            << "    { \"bufferView\": 0, \"componentType\": 5126, \"count\": 3, \"type\": \"VEC3\", \"min\": [0,0,0], \"max\": [1,1,0] },\n"
            << "    { \"bufferView\": 1, \"componentType\": 5126, \"count\": 3, \"type\": \"VEC2\" },\n"
            << "    { \"bufferView\": 2, \"componentType\": 5123, \"count\": 3, \"type\": \"SCALAR\" }\n"
            << "  ]\n"
            << "}\n";
        return GltfPath;
    }
}

int main()
{
    SetCurrentThreadName("AssetTestThread");
    UNICORN_LOG(LogAssetCore, Display, "开始运行 AssetTests 单元测试...");

    const FString SampleObj = FPaths::ContentDir() + "/Samples/SampleScene.obj";
    const FString OtherObj = FPaths::ContentDir() + "/Samples/OtherDir/SampleScene.obj";
    const FString ModelCachePath = FAssetArchive::GetModelCachePath(SampleObj);
    const FString OtherCachePath = FAssetArchive::GetModelCachePath(OtherObj);

    // 1. Per-model cache path isolation
    check(ModelCachePath != OtherCachePath);
    UNICORN_LOG(LogAssetCore, Display, "[PASS] 分模型缓存路径隔离测试 (%s)", ModelCachePath.c_str());

    // 2. Import via Assimp + LH Z-Up (1cm) normalization + per-section Meshlet clusters
    FAssimpImporter Importer;
    check(Importer.CanImport(SampleObj));
    check(Importer.CanImport("Character.fbx"));
    check(Importer.CanImport("Scene.gltf"));

    FAssetImportOptions Opts;
    Opts.bConvertToUECoords = true;
    Opts.UniformScale = 100.0f; // meters -> cm
    Opts.bGenerateLODs = true;
    Opts.bBuildMeshlets = true;

    TSharedPtr<UStaticMesh> Mesh = Importer.ImportStaticMesh(SampleObj, Opts);
    check(Mesh != nullptr && Mesh->IsValid());
    check(!Mesh->RenderData.Materials.empty());

    const auto& LOD0 = Mesh->RenderData.LODs[0];
    check(!LOD0.Meshlets.empty());
    check(!LOD0.MeshletDrawIndices.empty());
    uint32 TotalTriCount = 0;
    for (const auto& ML : LOD0.Meshlets)
    {
        check(ML.VertexCount <= FMeshProcessor::MaxMeshletVertices);
        check(ML.TriangleCount <= FMeshProcessor::MaxMeshletTriangles);
        check(ML.BoundsRadius > 0.0f);
        check(ML.FirstDrawIndex + ML.TriangleCount * 3u <= LOD0.MeshletDrawIndices.size());
        TotalTriCount += ML.TriangleCount;
    }
    check(TotalTriCount * 3u == LOD0.MeshletDrawIndices.size());
    // Floor is 6m x 6m -> 600cm x 600cm in UE units
    check(Mesh->RenderData.LocalBounds.bIsValid);
    const float ExtentX = Mesh->RenderData.LocalBounds.Max.X - Mesh->RenderData.LocalBounds.Min.X;
    checkf(ExtentX > 500.0f && ExtentX < 700.0f, "Expected ~600cm span, got %f", ExtentX);
    UNICORN_LOG(LogAssetCore, Display,
        "[PASS] Assimp 导入 + 左手 Z-Up (1cm) + 分材质 Meshlet 展开测试 (SpanX=%.1f cm, Meshlets=%zu, 展开索引=%zu)",
        ExtentX, LOD0.Meshlets.size(), LOD0.MeshletDrawIndices.size());

    // 3. Cook & reload binary .uasset v2 cache with source/options hash verification
    const uint64 SrcHash = FAssetArchive::ComputeSourceModelHash(SampleObj);
    const uint64 OptHash = FAssetArchive::ComputeImportOptionsHash(Opts);
    check(SrcHash != 0 && OptHash != 0);
    check(FAssetArchive::SaveStaticMesh(*Mesh, ModelCachePath, SrcHash, OptHash));

    TSharedPtr<UStaticMesh> Reloaded = FAssetArchive::LoadStaticMesh(ModelCachePath, SrcHash, OptHash);
    check(Reloaded != nullptr && Reloaded->IsValid());
    check(Reloaded->Name == Mesh->Name);
    check(Reloaded->RenderData.LODs[0].Vertices.size() == LOD0.Vertices.size());
    check(Reloaded->RenderData.LODs[0].Indices.size() == LOD0.Indices.size());
    check(Reloaded->RenderData.LODs[0].Meshlets.size() == LOD0.Meshlets.size());
    check(Reloaded->RenderData.LODs[0].MeshletDrawIndices.size() == LOD0.MeshletDrawIndices.size());
    check(Reloaded->RenderData.Materials.size() == Mesh->RenderData.Materials.size());

    // 4. Automatic invalidation on source content hash or import options mismatch
    check(FAssetArchive::LoadStaticMesh(ModelCachePath, SrcHash ^ 0x1234ull, OptHash) == nullptr);
    FAssetImportOptions ChangedOpts = Opts;
    ChangedOpts.UniformScale = 1.0f;
    check(FAssetArchive::LoadStaticMesh(ModelCachePath, SrcHash, FAssetArchive::ComputeImportOptionsHash(ChangedOpts)) == nullptr);

    // 5. LoadOrCookStaticMesh cache hit
    TSharedPtr<UStaticMesh> Hit = FAssetArchive::LoadOrCookStaticMesh(SampleObj, Opts);
    check(Hit != nullptr && Hit->RenderData.LODs[0].Meshlets.size() == LOD0.Meshlets.size());
    UNICORN_LOG(LogAssetCore, Display, "[PASS] .uasset v2 分模型缓存往返、哈希失效与 LoadOrCook 测试");

    // 6. Test synthetic KHR_materials_transmission + KHR_materials_volume + .uasset v8 roundtrip
    {
        const FString TmpTransGltf = FPaths::CacheDir() + "/Assets/TestTransmissive.gltf";
        const FString TmpThickPng  = FPaths::CacheDir() + "/Assets/TestThickness.png";
        WriteMinimalTransmissiveGltf(TmpTransGltf, TmpThickPng);

        TSharedPtr<UStaticMesh> TransMesh = Importer.ImportStaticMesh(TmpTransGltf, Opts);
        check(TransMesh != nullptr && TransMesh->IsValid());
        bool bFoundTransmissive = false;
        for (const auto& M : TransMesh->RenderData.Materials)
        {
            if (M.TransmissionFactor > 0.9f && M.ThicknessFactor > 1.0f && M.IsTranslucent())
            {
                bFoundTransmissive = true;
                check(M.AttenuationDistance > 0.0f);
                check(!M.ThicknessTexturePath.empty());
                break;
            }
        }
        check(bFoundTransmissive);

        const FString TransCache = FPaths::CacheDir() + "/Assets/TestTransmissive.uasset";
        check(FAssetArchive::SaveStaticMesh(*TransMesh, TransCache, 111, 222));
        auto TransReloaded = FAssetArchive::LoadStaticMesh(TransCache, 111, 222);
        check(TransReloaded != nullptr);
        bool bReloadedOk = false;
        for (const auto& M : TransReloaded->RenderData.Materials)
        {
            if (M.TransmissionFactor > 0.9f && M.ThicknessFactor > 1.0f && M.IsTranslucent())
            {
                bReloadedOk = true;
                break;
            }
        }
        check(bReloadedOk);
        std::filesystem::remove(TransCache);
        std::filesystem::remove(TmpTransGltf);
        std::filesystem::remove(TmpThickPng);
        UNICORN_LOG(LogAssetCore, Display, "[PASS] KHR_materials_transmission/volume 透射体积材质解析与 .uasset v8 往返测试");
    }

    // 7. Test Assimp glTF skeleton + keyframe animation import + EvaluatePose + .uasset v8 roundtrip
    {
        const FString TmpGltf = FPaths::CacheDir() + "/Assets/TestSkinnedTri.gltf";
        WriteMinimalSkinnedGltf(TmpGltf);
        TSharedPtr<UStaticMesh> SkMesh = Importer.ImportStaticMesh(TmpGltf, Opts);
        check(SkMesh != nullptr && SkMesh->IsValid());
        check(SkMesh->HasSkeleton());
        const auto& Skel = SkMesh->RenderData.Skeleton;
        check(Skel.GetBoneCount() == 2);
        check(Skel.GetClipCount() >= 1);
        check(Skel.VertexInfluences.size() == SkMesh->RenderData.LODs[0].Vertices.size());

        TArray<FMatrix> Pose0, PoseHalf;
        Skel.EvaluatePose(0, 0.0f, Pose0);
        Skel.EvaluatePose(0, 0.5f, PoseHalf);
        check(Pose0.size() == 2 && PoseHalf.size() == 2);
        float Diff = 0.0f;
        for (int r = 0; r < 4; ++r)
            for (int c = 0; c < 4; ++c)
                Diff += std::abs(Pose0[1].M[r][c] - PoseHalf[1].M[r][c]);
        check(Diff > 1e-3f);

        const FString SkCache = FPaths::CacheDir() + "/Assets/TestSkinnedTri.uasset";
        check(FAssetArchive::SaveStaticMesh(*SkMesh, SkCache, 333, 444));
        auto SkReloaded = FAssetArchive::LoadStaticMesh(SkCache, 333, 444);
        check(SkReloaded != nullptr && SkReloaded->HasSkeleton());
        check(SkReloaded->RenderData.Skeleton.GetBoneCount() == 2);
        check(SkReloaded->RenderData.Skeleton.GetClipCount() == Skel.GetClipCount());
        std::filesystem::remove(TmpGltf);
        std::filesystem::remove(SkCache);
        UNICORN_LOG(LogAssetCore, Display, "[PASS] Assimp glTF 骨骼蒙皮/关键帧动画导入、EvaluatePose 与 .uasset v8 往返测试");

        // 8. Test local pose evaluation & cross-fade blending (alpha = 0.0, 0.5, 1.0)
        auto MatDiff = [](const FMatrix& A, const FMatrix& B) -> float
        {
            float D = 0.0f;
            for (int r = 0; r < 4; ++r)
                for (int c = 0; c < 4; ++c)
                    D += std::abs(A.M[r][c] - B.M[r][c]);
            return D;
        };

        const auto& S = SkReloaded->RenderData.Skeleton;
        TArray<FMatrix> Blend0, BlendMid, Blend1, Ref0, Ref1;
        S.EvaluatePose(0, 0.0f, Ref0);
        S.EvaluatePose(0, 0.8f, Ref1);
        S.EvaluateBlendedPose(0, 0.0f, true, 0, 0.8f, true, 0.0f, Blend0);
        S.EvaluateBlendedPose(0, 0.0f, true, 0, 0.8f, true, 0.5f, BlendMid);
        S.EvaluateBlendedPose(0, 0.0f, true, 0, 0.8f, true, 1.0f, Blend1);
        check(MatDiff(Blend0[1], Ref0[1]) < 1e-4f);
        check(MatDiff(Blend1[1], Ref1[1]) < 1e-4f);
        check(MatDiff(BlendMid[1], Ref0[1]) > 1e-3f);
        check(MatDiff(BlendMid[1], Ref1[1]) > 1e-3f);

        check(S.GetClipCount() >= 2);
        TArray<FMatrix> Clip0Pose, Clip1Pose, ClipMidPose;
        S.EvaluateBlendedPose(0, 0.5f, true, 1, 0.5f, true, 0.0f, Clip0Pose);
        S.EvaluateBlendedPose(0, 0.5f, true, 1, 0.5f, true, 1.0f, Clip1Pose);
        S.EvaluateBlendedPose(0, 0.5f, true, 1, 0.5f, true, 0.5f, ClipMidPose);
        float DiffA = 0.0f, DiffB = 0.0f;
        for (size_t b = 0; b < Clip0Pose.size(); ++b)
        {
            DiffA += MatDiff(ClipMidPose[b], Clip0Pose[b]);
            DiffB += MatDiff(ClipMidPose[b], Clip1Pose[b]);
        }
        check(DiffA > 1e-3f && DiffB > 1e-3f);
        UNICORN_LOG(LogAssetCore, Display, "[PASS] 跨片段骨骼姿态 Cross-Fade 混合测试 (DiffClip0=%.2f, DiffClip1=%.2f)", DiffA, DiffB);
    }

    // 9. Test built-in zero-dependency DDS decoder (offline synthetic DXT1 + real ZeroDay DXT1/DXT5/ATI2 if present)
    {
        // Offline 4x4 DXT1 block test (solid bright red: C0=0xF800, C1=0x0000, bits=0)
        const FString TmpDds = FPaths::CacheDir() + "/Assets/TestSyntheticDXT1.dds";
        std::filesystem::create_directories(std::filesystem::path(TmpDds).parent_path());
        uint8 DdsBuf[136]{};
        std::memcpy(DdsBuf, "DDS ", 4);
        auto WriteU32 = [&](size_t Off, uint32 V) { std::memcpy(DdsBuf + Off, &V, 4); };
        WriteU32(4, 124);       // dwSize
        WriteU32(8, 0x1007);    // DDSD_CAPS|HEIGHT|WIDTH|PIXELFORMAT
        WriteU32(12, 4);        // height
        WriteU32(16, 4);        // width
        WriteU32(76, 32);       // pf.dwSize
        WriteU32(80, 0x4);      // DDPF_FOURCC
        std::memcpy(DdsBuf + 84, "DXT1", 4);
        WriteU32(108, 0x1000);  // DDSCAPS_TEXTURE
        DdsBuf[128] = 0x00; DdsBuf[129] = 0xF8; // C0 = 0xF800 (red)
        DdsBuf[130] = 0x00; DdsBuf[131] = 0x00; // C1 = 0x0000 (black)
        {
            std::ofstream Out(TmpDds, std::ios::binary | std::ios::trunc);
            Out.write(reinterpret_cast<const char*>(DdsBuf), sizeof(DdsBuf));
        }
        auto Dxt1Tex = FTextureImporter::LoadTextureRGBA8(TmpDds, true);
        check(Dxt1Tex != nullptr && Dxt1Tex->Width == 4 && Dxt1Tex->Height == 4);
        check(Dxt1Tex->PixelsRGBA8[0] == 255 && Dxt1Tex->PixelsRGBA8[1] == 0 && Dxt1Tex->PixelsRGBA8[2] == 0 && Dxt1Tex->PixelsRGBA8[3] == 255);
        std::filesystem::remove(TmpDds);

        const FString ZDDir = FPaths::ScenesDir() + "/ZeroDay/Assets/MEASURE_SEVEN/tex";
        if (std::filesystem::exists(ZDDir))
        {
            const FString BaseColPath = ZDDir + "/DOORS_BaseColor.dds";
            if (std::filesystem::exists(BaseColPath))
            {
                auto Tex = FTextureImporter::LoadTextureRGBA8(BaseColPath, true);
                check(Tex != nullptr && Tex->Width > 0 && Tex->Height > 0);
                uint64 Sum = 0;
                for (size_t i = 0; i < Tex->PixelsRGBA8.size(); i += 4)
                    Sum += Tex->PixelsRGBA8[i] + Tex->PixelsRGBA8[i + 1] + Tex->PixelsRGBA8[i + 2];
                check(Sum > 0 && Sum < static_cast<uint64>(Tex->Width) * Tex->Height * 3ull * 255ull);
            }
            const FString NormPath = ZDDir + "/BASE ROOM_Normal.dds";
            if (std::filesystem::exists(NormPath))
            {
                auto NTex = FTextureImporter::LoadTextureRGBA8(NormPath, false);
                check(NTex != nullptr && NTex->Width > 0 && NTex->Height > 0);
                uint64 SumB = 0;
                for (size_t i = 0; i < NTex->PixelsRGBA8.size(); i += 4) SumB += NTex->PixelsRGBA8[i + 2];
                check(SumB / (static_cast<uint64>(NTex->Width) * NTex->Height) > 128);
            }
        }
        UNICORN_LOG(LogAssetCore, Display, "[PASS] 内置 DDS 解码器测试 (DXT1/ATI2)");
    }

    // 10. Test M38-1 (VIS-01): Triangle winding vs vertex normal sign & Vulkan Y-flipped CW front face
    {
        const FVector Eye(-10.0f, 0.0f, 0.0f);
        const FVector Target(0.0f, 0.0f, 0.0f);
        const FMatrix View = FMatrix::LookAtLH(Eye, Target, FVector::UpVector());
        const FMatrix Proj = FMatrix::PerspectiveReversedZ(glm::radians(60.0f), 16.0f / 9.0f, 1.0f);
        const FMatrix VP = Proj * View;

        // Triangle facing -X toward camera: (P1-P0) x (P2-P0) points along -X
        const FVector P0(0.0f, -1.0f, -1.0f);
        const FVector P1(0.0f, -1.0f,  1.0f);
        const FVector P2(0.0f,  1.0f, -1.0f);
        const FVector GeomN = FVector::CrossProduct(P1 - P0, P2 - P0).GetSafeNormal();
        const FVector VertN(-1.0f, 0.0f, 0.0f);
        check(FVector::DotProduct(GeomN, VertN) > 0.999f);

        auto ToNDC = [&](const FVector& P) -> FVector2D {
            const glm::vec4 C = VP.M * glm::vec4(P.X, P.Y, P.Z, 1.0f);
            return FVector2D(C.x / C.w, C.y / C.w);
        };
        const FVector2D N0 = ToNDC(P0), N1 = ToNDC(P1), N2 = ToNDC(P2);
        // Vulkan framebuffer signed area: > 0 means VK_FRONT_FACE_CLOCKWISE (bFrontCounterClockwise = false)
        const float SignedArea2 = (N1.X - N0.X) * (N2.Y - N0.Y) - (N2.X - N0.X) * (N1.Y - N0.Y);
        check(SignedArea2 > 0.0f);
        UNICORN_LOG(LogAssetCore, Display, "[PASS] M38-1 三角面绕序与法线符号一致性测试 (SignedArea2=%.5f CW)", SignedArea2);
    }

    // 11. Test M38-2 (VIS-04): Mirrored UV tangent handedness W (+1 vs -1)
    {
        FStaticMeshLOD LOD;
        auto AddV = [&](float X, float Y, float Z, float U, float V) {
            FStaticMeshVertex Vert{};
            Vert.Position[0] = X; Vert.Position[1] = Y; Vert.Position[2] = Z;
            Vert.Normal[0] = 0.0f; Vert.Normal[1] = 0.0f; Vert.Normal[2] = 1.0f;
            Vert.UV[0] = U; Vert.UV[1] = V;
            LOD.Vertices.push_back(Vert);
        };
        // Standard UV triangle -> W = +1
        AddV(0, 0, 0, 0, 0); AddV(1, 0, 0, 1, 0); AddV(0, 1, 0, 0, 1);
        // Mirrored U triangle -> W = -1
        AddV(2, 0, 0, 1, 0); AddV(3, 0, 0, 0, 0); AddV(2, 1, 0, 1, 1);
        LOD.Indices = { 0, 1, 2, 3, 4, 5 };

        FMeshProcessor::ComputeTangents(LOD);
        check(LOD.Vertices[0].Tangent[3] > 0.5f);
        check(LOD.Vertices[3].Tangent[3] < -0.5f);
        UNICORN_LOG(LogAssetCore, Display, "[PASS] M38-2 镜像 UV 切线手性符号测试 (StdW=%.1f, MirroredW=%.1f)",
            LOD.Vertices[0].Tangent[3], LOD.Vertices[3].Tangent[3]);
    }

    // 12. Regression test: glTF import with bConvertToUECoords=true must preserve outward winding
    {
        const FString StagePath = FPaths::ScenesDir() + "/LuoTianyiDate/Assets/LuoTianyiConcertStage.gltf";
        if (std::filesystem::exists(StagePath))
        {
            FAssimpImporter StageImporter;
            FAssetImportOptions StageOpts;
            StageOpts.bConvertToUECoords = true;
            auto Stage = StageImporter.ImportStaticMesh(StagePath, StageOpts);
            check(Stage != nullptr && !Stage->RenderData.LODs.empty());
            const auto& LOD0 = Stage->RenderData.LODs[0];
            size_t PosCount = 0;
            size_t TotalCount = LOD0.Indices.size() / 3;
            for (size_t t = 0; t < TotalCount; ++t)
            {
                const auto& V0 = LOD0.Vertices[LOD0.Indices[t * 3 + 0]];
                const auto& V1 = LOD0.Vertices[LOD0.Indices[t * 3 + 1]];
                const auto& V2 = LOD0.Vertices[LOD0.Indices[t * 3 + 2]];
                const FVector P0(V0.Position[0], V0.Position[1], V0.Position[2]);
                const FVector P1(V1.Position[0], V1.Position[1], V1.Position[2]);
                const FVector P2(V2.Position[0], V2.Position[1], V2.Position[2]);
                const FVector GN = FVector::CrossProduct(P1 - P0, P2 - P0);
                const FVector VN(
                    V0.Normal[0] + V1.Normal[0] + V2.Normal[0],
                    V0.Normal[1] + V1.Normal[1] + V2.Normal[1],
                    V0.Normal[2] + V1.Normal[2] + V2.Normal[2]);
                if (FVector::DotProduct(GN, VN) >= 0.0f)
                {
                    ++PosCount;
                }
            }
            const float Ratio = TotalCount > 0 ? (static_cast<float>(PosCount) / static_cast<float>(TotalCount)) : 0.0f;
            checkf(Ratio > 0.90f, "Stage winding flipped! Positive ratio=%.3f (%zu/%zu)", Ratio, PosCount, TotalCount);
            UNICORN_LOG(LogAssetCore, Display,
                "[PASS] 坐标转换绕序反转回归测试 (LuoTianyiConcertStage 正向绕序=%.2f%%, %zu/%zu)",
                Ratio * 100.0f, PosCount, TotalCount);
        }
    }

    // 13. Regression test: OBJ/MTL material with Ks 0 0 0 must import as matte (even if Ns precedes Ks)
    {
        const std::filesystem::path TempDir = std::filesystem::temp_directory_path() / "unicorn_mtl_matte_test";
        std::filesystem::create_directories(TempDir);
        const std::filesystem::path MtlPath = TempDir / "matte.mtl";
        const std::filesystem::path ObjPath = TempDir / "matte.obj";
        {
            std::ofstream MtlOut(MtlPath, std::ios::binary | std::ios::trunc);
            MtlOut << "newmtl MatteWall\nNs 10.0000\nKd 0.72 0.71 0.68\nKs 0 0 0\n\n"
                   << "newmtl GlossyTrim\nNs 100.0000\nKd 0.5 0.5 0.5\nKs 0.5 0.5 0.5\n";
        }
        {
            std::ofstream ObjOut(ObjPath, std::ios::binary | std::ios::trunc);
            ObjOut << "mtllib matte.mtl\n"
                   << "v 0 0 0\nv 1 0 0\nv 0 1 0\n"
                   << "v 2 0 0\nv 3 0 0\nv 2 1 0\n"
                   << "usemtl MatteWall\nf 1 2 3\n"
                   << "usemtl GlossyTrim\nf 4 5 6\n";
        }

        FAssimpImporter MtlImporter;
        auto TestMesh = MtlImporter.ImportStaticMesh(ObjPath.string());
        std::error_code Ec;
        std::filesystem::remove_all(TempDir, Ec);

        check(TestMesh != nullptr && TestMesh->RenderData.Materials.size() >= 2);
        bool bFoundMatte = false;
        bool bFoundGlossy = false;
        for (const auto& M : TestMesh->RenderData.Materials)
        {
            if (M.Name == "MatteWall")
            {
                checkf(M.Roughness >= 0.90f, "MatteWall (Ks=0, Ns=10) roughness expected >= 0.90, got %.3f", M.Roughness);
                bFoundMatte = true;
            }
            else if (M.Name == "GlossyTrim")
            {
                const float Expected = std::sqrt(2.0f / (100.0f + 2.0f));
                checkf(std::abs(M.Roughness - Expected) < 0.03f, "GlossyTrim roughness expected ~%.3f, got %.3f", Expected, M.Roughness);
                bFoundGlossy = true;
            }
        }
        check(bFoundMatte && bFoundGlossy);
        UNICORN_LOG(LogAssetCore, Display, "[PASS] OBJ/MTL 零高光 (Ks=0) 哑光粗糙度回归测试");
    }

    // Multi-level Cluster DAG builder test (parallel group simplification -> 1 root cluster + 4-ary BVH)
    {
        FStaticMeshRenderData RD;
        FStaticMeshLOD LOD0;
        constexpr uint32 GridN = 24;
        for (uint32 y = 0; y <= GridN; ++y)
        {
            for (uint32 x = 0; x <= GridN; ++x)
            {
                FStaticMeshVertex V{};
                V.Position[0] = static_cast<float>(x) * 10.0f;
                V.Position[1] = static_cast<float>(y) * 10.0f;
                V.Position[2] = std::sin(static_cast<float>(x) * 0.3f) * std::cos(static_cast<float>(y) * 0.3f) * 5.0f;
                V.Normal[2] = 1.0f;
                V.UV[0] = static_cast<float>(x) / static_cast<float>(GridN);
                V.UV[1] = static_cast<float>(y) / static_cast<float>(GridN);
                LOD0.Vertices.push_back(V);
            }
        }
        for (uint32 y = 0; y < GridN; ++y)
        {
            for (uint32 x = 0; x < GridN; ++x)
            {
                const uint32 i0 = y * (GridN + 1u) + x;
                const uint32 i1 = i0 + 1u;
                const uint32 i2 = i0 + (GridN + 1u);
                const uint32 i3 = i2 + 1u;
                LOD0.Indices.push_back(i0); LOD0.Indices.push_back(i1); LOD0.Indices.push_back(i2);
                LOD0.Indices.push_back(i1); LOD0.Indices.push_back(i3); LOD0.Indices.push_back(i2);
            }
        }
        LOD0.Sections.push_back({ 0u, 0u, static_cast<uint32>(LOD0.Indices.size()) });
        RD.LODs.push_back(std::move(LOD0));
        RD.LocalBounds = FMeshProcessor::ComputeBounds(RD.LODs[0]);

        FMeshProcessor::BuildClusterDAG(RD);
        check(RD.ClusterDAG.IsValid());
        check(RD.ClusterDAG.Level0ClusterCount > 1u);
        check(RD.ClusterDAG.MaxLODLevel >= 1u);
        check(RD.ClusterDAG.Clusters.size() > RD.ClusterDAG.Level0ClusterCount);
        check(RD.ClusterDAG.ClusterLODInfos.size() == RD.ClusterDAG.Clusters.size());
        check(!RD.ClusterDAG.BVHNodes.empty());
        // Root cluster must have ParentLODError sentinel (1e30f)
        uint32 RootClusterCount = 0;
        for (const auto& Info : RD.ClusterDAG.ClusterLODInfos)
        {
            if (Info.ParentLODError >= 1e20f) ++RootClusterCount;
            check(Info.LODError < Info.ParentLODError);
        }
        check(RootClusterCount == 1u);
        UNICORN_LOG(LogAssetCore, Display,
            "[PASS] 多级 Cluster DAG 构建测试 (Level0=%u簇 -> Total=%zu簇, MaxLOD=%u, BVHNodes=%zu, Root=1)",
            RD.ClusterDAG.Level0ClusterCount, RD.ClusterDAG.Clusters.size(),
            RD.ClusterDAG.MaxLODLevel, RD.ClusterDAG.BVHNodes.size());
    }

    // 14. Regression test: multi-material ClusterDAG must NEVER merge across different MaterialIndex values
    {
        FStaticMeshRenderData RD;
        FStaticMeshLOD LOD0;
        constexpr uint32 NumMats = 7u;
        for (uint32 m = 0; m < NumMats; ++m)
        {
            const float x0 = static_cast<float>(m) * 100.0f;
            const uint32 BaseV = static_cast<uint32>(LOD0.Vertices.size());
            auto PushV = [&](float X, float Y, float Z) {
                FStaticMeshVertex V{};
                V.Position[0] = X; V.Position[1] = Y; V.Position[2] = Z;
                V.Normal[2] = 1.0f;
                LOD0.Vertices.push_back(V);
            };
            PushV(x0, 0.0f, 0.0f);
            PushV(x0 + 50.0f, 0.0f, 0.0f);
            PushV(x0 + 50.0f, 50.0f, 0.0f);
            PushV(x0, 50.0f, 0.0f);
            const uint32 FirstI = static_cast<uint32>(LOD0.Indices.size());
            LOD0.Indices.push_back(BaseV + 0); LOD0.Indices.push_back(BaseV + 1); LOD0.Indices.push_back(BaseV + 2);
            LOD0.Indices.push_back(BaseV + 0); LOD0.Indices.push_back(BaseV + 2); LOD0.Indices.push_back(BaseV + 3);
            LOD0.Sections.push_back({ m, FirstI, 6u });
        }
        RD.LODs.push_back(std::move(LOD0));
        RD.LocalBounds = FMeshProcessor::ComputeBounds(RD.LODs[0]);
        FMeshProcessor::BuildMeshlets(RD.LODs[0]);
        FMeshProcessor::BuildClusterDAG(RD);

        check(RD.ClusterDAG.IsValid());
        check(RD.ClusterDAG.Clusters.size() == NumMats);
        check(!RD.ClusterDAG.BVHNodes.empty());
        uint32 FoundMask = 0u;
        for (size_t i = 0; i < RD.ClusterDAG.Clusters.size(); ++i)
        {
            const uint32 Mat = RD.ClusterDAG.Clusters[i].MaterialIndex;
            check(Mat < NumMats);
            FoundMask |= (1u << Mat);
            check(RD.ClusterDAG.ClusterLODInfos[i].ParentLODError >= 1e20f);
        }
        check(FoundMask == ((1u << NumMats) - 1u));
        UNICORN_LOG(LogAssetCore, Display,
            "[PASS] 多材质 Cluster DAG 防串色回归测试 (%u 种材质均独立保留为根簇，无跨材质合并)", NumMats);
    }

    // 15. Regression test: multi-material hard-edge/UV-seam mesh with interleaved sparse vertex ranges
    {
        FStaticMeshRenderData RD;
        FStaticMeshLOD LOD0;
        constexpr uint32 GridN = 20u;
        constexpr uint32 NumMats = 3u;
        constexpr uint32 FillerVerts = 6000u;

        // Allocate sparse interleaved buffer so each section spans a wide vertex range
        LOD0.Vertices.reserve(NumMats * GridN * GridN * 4u + FillerVerts * 2u);
        for (uint32 i = 0; i < FillerVerts; ++i)
        {
            FStaticMeshVertex Dummy{};
            Dummy.Normal[2] = 1.0f;
            LOD0.Vertices.push_back(Dummy);
        }

        TArray<TArray<uint32>> SecIndices(NumMats);
        for (uint32 y = 0; y < GridN; ++y)
        {
            for (uint32 x = 0; x < GridN; ++x)
            {
                const uint32 Mat = (y * NumMats) / GridN;
                const float x0 = static_cast<float>(x) * 10.0f;
                const float y0 = static_cast<float>(y) * 10.0f;
                const float z0 = std::sin(static_cast<float>(x) * 0.25f) * 2.0f;
                const float z1 = std::sin(static_cast<float>(x + 1u) * 0.25f) * 2.0f;
                // Place separate vertices per quad (hard-edge / UV seams) to exercise position-welded edge graph
                const uint32 BaseV = static_cast<uint32>(LOD0.Vertices.size());
                auto PushQ = [&](float PX, float PY, float PZ, float U, float V)
                {
                    FStaticMeshVertex Vert{};
                    Vert.Position[0] = PX; Vert.Position[1] = PY; Vert.Position[2] = PZ;
                    Vert.Normal[0] = 0.0f; Vert.Normal[1] = 0.0f; Vert.Normal[2] = 1.0f;
                    Vert.UV[0] = U; Vert.UV[1] = V;
                    LOD0.Vertices.push_back(Vert);
                };
                PushQ(x0, y0, z0, 0.0f, 0.0f);
                PushQ(x0 + 10.0f, y0, z1, 1.0f, 0.0f);
                PushQ(x0 + 10.0f, y0 + 10.0f, z1, 1.0f, 1.0f);
                PushQ(x0, y0 + 10.0f, z0, 0.0f, 1.0f);

                SecIndices[Mat].push_back(BaseV + 0u);
                SecIndices[Mat].push_back(BaseV + 1u);
                SecIndices[Mat].push_back(BaseV + 2u);
                SecIndices[Mat].push_back(BaseV + 0u);
                SecIndices[Mat].push_back(BaseV + 2u);
                SecIndices[Mat].push_back(BaseV + 3u);

                // Interleave one vertex into the last material range halfway through to force sparse vertex span
                if (x == 0u && y == 1u && Mat == 0u)
                {
                    for (uint32 k = 0; k < FillerVerts; ++k)
                    {
                        FStaticMeshVertex Dummy{};
                        Dummy.Normal[2] = 1.0f;
                        LOD0.Vertices.push_back(Dummy);
                    }
                }
            }
        }
        // Connect first quad of material 0 across the filler gap to guarantee Span > ContigThreshold
        {
            const uint32 FarBase = static_cast<uint32>(LOD0.Vertices.size());
            auto PushFar = [&](float PX, float PY, float PZ, float U, float V)
            {
                FStaticMeshVertex Vert{};
                Vert.Position[0] = PX; Vert.Position[1] = PY; Vert.Position[2] = PZ;
                Vert.Normal[2] = 1.0f;
                Vert.UV[0] = U; Vert.UV[1] = V;
                LOD0.Vertices.push_back(Vert);
            };
            PushFar(0.0f, -10.0f, 0.0f, 0.0f, 0.0f);
            PushFar(10.0f, -10.0f, 0.0f, 1.0f, 0.0f);
            PushFar(10.0f, 0.0f, 0.0f, 1.0f, 1.0f);
            SecIndices[0].push_back(FarBase + 0u);
            SecIndices[0].push_back(FarBase + 1u);
            SecIndices[0].push_back(FarBase + 2u);
        }

        for (uint32 m = 0; m < NumMats; ++m)
        {
            const uint32 FirstI = static_cast<uint32>(LOD0.Indices.size());
            LOD0.Indices.insert(LOD0.Indices.end(), SecIndices[m].begin(), SecIndices[m].end());
            LOD0.Sections.push_back({ m, FirstI, static_cast<uint32>(SecIndices[m].size()) });
        }

        RD.LODs.push_back(std::move(LOD0));
        RD.LocalBounds = FMeshProcessor::ComputeBounds(RD.LODs[0]);

        FMeshProcessor::OptimizeLOD(RD.LODs[0]);
        FMeshProcessor::BuildMeshlets(RD.LODs[0]);
        FMeshProcessor::BuildClusterDAG(RD);

        check(FMeshProcessor::MaxMeshletVertices == 255u);
        check(RD.ClusterDAG.IsValid());
        check(RD.ClusterDAG.ClusterLODInfos.size() == RD.ClusterDAG.Clusters.size());

        const size_t VertCount = RD.LODs[0].Vertices.size();
        for (const auto& ML : RD.LODs[0].Meshlets)
        {
            check(ML.VertexCount <= 255u);
            check(ML.TriangleCount <= 128u);
        }
        for (size_t i = 0; i < RD.ClusterDAG.Clusters.size(); ++i)
        {
            const auto& ML = RD.ClusterDAG.Clusters[i];
            check(ML.VertexCount <= 255u);
            check(ML.TriangleCount <= 128u);
            const auto& Info = RD.ClusterDAG.ClusterLODInfos[i];
            check(std::isfinite(Info.LODError));
            check(Info.LODError < Info.ParentLODError);
        }
        for (uint32 Idx : RD.ClusterDAG.ClusterDrawIndices)
        {
            check(Idx < VertCount);
        }
        UNICORN_LOG(LogAssetCore, Display,
            "[PASS] 稀疏顶点区间 + 硬边/UV缝位置焊接 ClusterDAG 回归测试 (MaxVert<=255, Level0=%u -> Total=%zu, MaxLOD=%u)",
            RD.ClusterDAG.Level0ClusterCount, RD.ClusterDAG.Clusters.size(), RD.ClusterDAG.MaxLODLevel);

        // 16. Watertight ClusterDAG cut regression test: every parent link matches Self/Parent LODBounds & Error,
        // and along every Level 0 leaf-to-root lineage strictly 1 cluster is selected at every camera distance.
        {
            const auto& DAG = RD.ClusterDAG;
            TMap<uint32, TArray<uint32>> GroupParents;
            for (uint32 ci = 0; ci < static_cast<uint32>(DAG.Clusters.size()); ++ci)
            {
                const auto& Info = DAG.ClusterLODInfos[ci];
                if (Info.LODLevel > 0u)
                {
                    GroupParents[Info.GroupID].push_back(ci);
                }
            }

            // Build deterministic parent representative per cluster (matching GroupID, bounds, and error)
            TArray<int32> ParentOf(DAG.Clusters.size(), -1);
            for (uint32 ci = 0; ci < static_cast<uint32>(DAG.Clusters.size()); ++ci)
            {
                const auto& Child = DAG.ClusterLODInfos[ci];
                if (Child.ParentLODError >= 1e20f) continue;
                auto It = GroupParents.find(Child.GroupID);
                check(It != GroupParents.end() && !It->second.empty());
                for (uint32 PIdx : It->second)
                {
                    const auto& Parent = DAG.ClusterLODInfos[PIdx];
                    check(Parent.LODLevel == Child.LODLevel + 1u);
                    check(Parent.LODError == Child.ParentLODError);
                    check(Parent.SelfLODBoundsRadius == Child.ParentLODBoundsRadius);
                    check(Parent.SelfLODBoundsCenter[0] == Child.ParentLODBoundsCenter[0]);
                    check(Parent.SelfLODBoundsCenter[1] == Child.ParentLODBoundsCenter[1]);
                    check(Parent.SelfLODBoundsCenter[2] == Child.ParentLODBoundsCenter[2]);
                }
                ParentOf[ci] = static_cast<int32>(It->second[0]);
            }

            const float ProjScaleY = 600.0f;
            const float NearZ = 10.0f;
            const float Threshold = 1.0f;
            const FVector TestCams[] = {
                FVector(100.0f, 100.0f, 50.0f),
                FVector(100.0f, 100.0f, 500.0f),
                FVector(500.0f, -400.0f, 1500.0f),
                FVector(0.0f, 0.0f, 5000.0f),
                FVector(0.0f, 0.0f, 50000.0f)
            };
            auto ErrPx = [&](const float C[3], float Err, const FVector& Cam) -> float {
                if (Err <= 0.0f) return 0.0f;
                if (Err >= 1e20f) return 1e30f;
                const float Dx = C[0] - Cam.X;
                const float Dy = C[1] - Cam.Y;
                const float Dz = C[2] - Cam.Z;
                const float Dist = std::max(std::sqrt(Dx * Dx + Dy * Dy + Dz * Dz), NearZ);
                return (Err / Dist) * ProjScaleY;
            };
            for (const FVector& Cam : TestCams)
            {
                for (uint32 Leaf = 0; Leaf < DAG.Level0ClusterCount; ++Leaf)
                {
                    uint32 Active = 0u;
                    int32 Cur = static_cast<int32>(Leaf);
                    uint32 Steps = 0u;
                    while (Cur >= 0 && Steps++ <= 32u)
                    {
                        const auto& Info = DAG.ClusterLODInfos[static_cast<size_t>(Cur)];
                        const float SelfPx = ErrPx(Info.SelfLODBoundsCenter, Info.LODError, Cam);
                        const float ParentPx = ErrPx(Info.ParentLODBoundsCenter, Info.ParentLODError, Cam);
                        if (SelfPx <= Threshold && ParentPx > Threshold) ++Active;
                        Cur = ParentOf[static_cast<size_t>(Cur)];
                    }
                    check(Active == 1u);
                }
            }
            UNICORN_LOG(LogAssetCore, Display,
                "[PASS] 水密 ClusterDAG 裁剪回归测试 (5 组视距下所有 Level0 叶簇谱系严格命中 1 处切面，0 漏面 / 0 重叠)");
        }
    }

    UNICORN_LOG(LogAssetCore, Display, "AssetTests 全部通过！");
    return 0;
}
