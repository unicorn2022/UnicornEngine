#include "CoreMinimal.h"
#include "Logging/LogMacros.h"
#include "AssetImporter.h"
#include "AssetArchive.h"
#include "MeshProcessor.h"

int main()
{
    SetCurrentThreadName("AssetTestThread");
    UNICORN_LOG(LogAssetCore, Display, "开始运行 AssetTests 单元测试...");

    const FString SampleObj = FString(UNICORN_SOURCE_DIR) + "/Content/Samples/SampleScene.obj";
    const FString CookedUAsset = FString(UNICORN_SOURCE_DIR) + "/Content/Cooked/SampleScene.uasset";

    // 1. Import via Assimp + LH Z-Up (1cm) normalization + meshoptimizer Meshlets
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
    for (const auto& ML : LOD0.Meshlets)
    {
        check(ML.VertexCount <= FMeshProcessor::MaxMeshletVertices);
        check(ML.TriangleCount <= FMeshProcessor::MaxMeshletTriangles);
        check(ML.BoundsRadius > 0.0f);
    }
    // Floor is 6m x 6m -> 600cm x 600cm in UE units
    check(Mesh->RenderData.LocalBounds.bIsValid);
    const float ExtentX = Mesh->RenderData.LocalBounds.Max.X - Mesh->RenderData.LocalBounds.Min.X;
    checkf(ExtentX > 500.0f && ExtentX < 700.0f, "Expected ~600cm span, got %f", ExtentX);
    UNICORN_LOG(LogAssetCore, Display, "[PASS] Assimp 导入 + 左手 Z-Up (1cm) + Meshlet 构建测试 (SpanX=%.1f cm, Meshlets=%zu)",
        ExtentX, LOD0.Meshlets.size());

    // 2. Cook & reload binary .uasset cache
    check(FAssetArchive::SaveStaticMesh(*Mesh, CookedUAsset));
    TSharedPtr<UStaticMesh> Reloaded = FAssetArchive::LoadStaticMesh(CookedUAsset);
    check(Reloaded != nullptr && Reloaded->IsValid());
    check(Reloaded->Name == Mesh->Name);
    check(Reloaded->RenderData.LODs[0].Vertices.size() == LOD0.Vertices.size());
    check(Reloaded->RenderData.LODs[0].Indices.size() == LOD0.Indices.size());
    check(Reloaded->RenderData.LODs[0].Meshlets.size() == LOD0.Meshlets.size());
    check(Reloaded->RenderData.Materials.size() == Mesh->RenderData.Materials.size());
    UNICORN_LOG(LogAssetCore, Display, "[PASS] .uasset 二进制序列化往返测试");

    UNICORN_LOG(LogAssetCore, Display, "AssetTests 全部通过！");
    return 0;
}
