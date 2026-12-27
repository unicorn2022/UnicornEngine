#include "CoreMinimal.h"
#include "Logging/LogMacros.h"
#include "Misc/Paths.h"
#include "AssetImporter.h"
#include "AssetArchive.h"
#include "MeshProcessor.h"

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

    UNICORN_LOG(LogAssetCore, Display, "AssetTests 全部通过！");
    return 0;
}
