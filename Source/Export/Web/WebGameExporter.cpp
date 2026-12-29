#include "WebGameExporter.h"
#include "AssetCooker.h"
#include "AssetArchive.h"
#include "AssetImporter.h"
#include "GameManifest.h"
#include "Misc/Paths.h"
#include "ShaderCompiler.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>

namespace fs = std::filesystem;

namespace
{
    bool WriteText(const fs::path& Path, const FString& Content)
    {
        std::error_code Ec;
        fs::create_directories(Path.parent_path(), Ec);
        std::ofstream Out(Path, std::ios::binary | std::ios::trunc);
        if (!Out.is_open()) return false;
        Out.write(Content.data(), static_cast<std::streamsize>(Content.size()));
        return Out.good();
    }

    FString ReadTextFile(const fs::path& Path)
    {
        std::ifstream In(Path, std::ios::binary);
        if (!In.is_open()) return {};
        std::ostringstream OS;
        OS << In.rdbuf();
        return OS.str();
    }

    FString JsonEscape(const FString& S)
    {
        FString Out;
        Out.reserve(S.size() + 8);
        for (char c : S)
        {
            switch (c)
            {
            case '\"': Out += "\\\""; break;
            case '\\': Out += "\\\\"; break;
            case '\n': Out += "\\n"; break;
            case '\r': Out += "\\r"; break;
            case '\t': Out += "\\t"; break;
            default:   Out += c; break;
            }
        }
        return Out;
    }

    FString Base64Encode(const uint8* Data, size_t Len)
    {
        static constexpr char Table[] =
            "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        FString Out;
        Out.reserve(((Len + 2) / 3) * 4);
        for (size_t i = 0; i < Len; i += 3)
        {
            const uint32 A = Data[i];
            const uint32 B = (i + 1 < Len) ? Data[i + 1] : 0u;
            const uint32 C = (i + 2 < Len) ? Data[i + 2] : 0u;
            const uint32 Triple = (A << 16) | (B << 8) | C;
            Out += Table[(Triple >> 18) & 0x3Fu];
            Out += Table[(Triple >> 12) & 0x3Fu];
            Out += (i + 1 < Len) ? Table[(Triple >> 6) & 0x3Fu] : '=';
            Out += (i + 2 < Len) ? Table[Triple & 0x3Fu] : '=';
        }
        return Out;
    }

    // Minimal robust JSON helpers for .uscene parsing
    size_t FindKeyValuePos(const FString& Json, const FString& Key, size_t StartPos = 0)
    {
        const FString Pattern = "\"" + Key + "\"";
        const size_t Pos = Json.find(Pattern, StartPos);
        if (Pos == FString::npos) return FString::npos;
        const size_t Colon = Json.find(':', Pos + Pattern.size());
        if (Colon == FString::npos) return FString::npos;
        size_t Val = Colon + 1;
        while (Val < Json.size() && (Json[Val] == ' ' || Json[Val] == '\t' || Json[Val] == '\r' || Json[Val] == '\n'))
            ++Val;
        return Val;
    }

    bool ParseJsonString(const FString& Json, const FString& Key, FString& OutVal, size_t StartPos = 0)
    {
        const size_t Val = FindKeyValuePos(Json, Key, StartPos);
        if (Val == FString::npos || Val >= Json.size() || Json[Val] != '\"') return false;
        const size_t End = Json.find('\"', Val + 1);
        if (End == FString::npos) return false;
        OutVal = Json.substr(Val + 1, End - Val - 1);
        return true;
    }

    bool ParseJsonFloat(const FString& Json, const FString& Key, float& OutVal, size_t StartPos = 0)
    {
        const size_t Val = FindKeyValuePos(Json, Key, StartPos);
        if (Val == FString::npos || Val >= Json.size()) return false;
        char* EndPtr = nullptr;
        const float V = std::strtof(Json.c_str() + Val, &EndPtr);
        if (EndPtr == Json.c_str() + Val) return false;
        OutVal = V;
        return true;
    }

    bool ParseJsonBool(const FString& Json, const FString& Key, bool& OutVal, size_t StartPos = 0)
    {
        const size_t Val = FindKeyValuePos(Json, Key, StartPos);
        if (Val == FString::npos || Val >= Json.size()) return false;
        if (Json.compare(Val, 4, "true") == 0) { OutVal = true; return true; }
        if (Json.compare(Val, 5, "false") == 0) { OutVal = false; return true; }
        return false;
    }

    bool ParseJsonFloat3(const FString& Json, const FString& Key, float Out[3], size_t StartPos = 0)
    {
        const size_t Val = FindKeyValuePos(Json, Key, StartPos);
        if (Val == FString::npos || Val >= Json.size() || Json[Val] != '[') return false;
        const char* P = Json.c_str() + Val + 1;
        for (int i = 0; i < 3; ++i)
        {
            while (*P && (*P == ' ' || *P == '\t' || *P == '\r' || *P == '\n' || *P == ',')) ++P;
            char* EndPtr = nullptr;
            const float V = std::strtof(P, &EndPtr);
            if (EndPtr == P) return false;
            Out[i] = V;
            P = EndPtr;
        }
        return true;
    }

    struct FWebSceneMeta
    {
        FString SceneName = "CornellBox";
        FString ModelRelPath;
        float CamPos[3]{ -198.0f, -114.0f, 207.0f };
        float CamYawDeg = 29.5f;
        float CamPitchDeg = -25.1f;
        float CamFovDeg = 52.0f;
        float CamNearZ = 10.0f;
        float CamFarZ = 12000.0f;
        float CamMoveSpeed = 150.0f;
        bool bDirLightEnabled = true;
        float DirLightDir[3]{ 0.62f, 0.38f, -0.68f };
        float DirLightColor[3]{ 1.0f, 0.96f, 0.88f };
        float DirLightIntensity = 5.2f;
    };

    FWebSceneMeta ParseSceneMeta(const fs::path& ScenePath)
    {
        FWebSceneMeta M;
        const FString Json = ReadTextFile(ScenePath);
        if (Json.empty()) return M;

        ParseJsonString(Json, "Name", M.SceneName);
        ParseJsonString(Json, "ModelRelativePath", M.ModelRelPath);

        const size_t CamPos = Json.find("\"Camera\"");
        if (CamPos != FString::npos)
        {
            ParseJsonFloat3(Json, "Position", M.CamPos, CamPos);
            ParseJsonFloat(Json, "YawDeg", M.CamYawDeg, CamPos);
            ParseJsonFloat(Json, "PitchDeg", M.CamPitchDeg, CamPos);
            ParseJsonFloat(Json, "FovDeg", M.CamFovDeg, CamPos);
            ParseJsonFloat(Json, "NearZ", M.CamNearZ, CamPos);
            ParseJsonFloat(Json, "FarZ", M.CamFarZ, CamPos);
            ParseJsonFloat(Json, "MoveSpeed", M.CamMoveSpeed, CamPos);
        }

        const size_t DirNodeTag = Json.find("\"DirectionalLight\"");
        if (DirNodeTag != FString::npos)
        {
            const size_t NodeStart = Json.rfind('{', DirNodeTag);
            const size_t SearchFrom = (NodeStart != FString::npos) ? NodeStart : DirNodeTag;
            ParseJsonBool(Json, "bEnabled", M.bDirLightEnabled, SearchFrom);
            float Rot[3]{ -45.0f, 35.0f, 0.0f };
            if (ParseJsonFloat3(Json, "Rotation", Rot, SearchFrom))
            {
                const float PitchRad = Rot[0] * 3.14159265f / 180.0f;
                const float YawRad = Rot[1] * 3.14159265f / 180.0f;
                const float CP = std::cos(PitchRad);
                M.DirLightDir[0] = CP * std::cos(YawRad);
                M.DirLightDir[1] = CP * std::sin(YawRad);
                M.DirLightDir[2] = std::sin(PitchRad);
            }
            ParseJsonFloat3(Json, "LightColor", M.DirLightColor, SearchFrom);
            ParseJsonFloat(Json, "LightIntensity", M.DirLightIntensity, SearchFrom);
        }
        return M;
    }

    // 12 floats per vertex: pos(3), norm(3), baseColor(3), emissive(3)
    void PushQuad(
        TArray<float>& Out,
        const float P0[3], const float P1[3], const float P2[3], const float P3[3],
        const float N[3], const float Col[3], const float Em[3])
    {
        auto PushVert = [&](const float P[3])
        {
            Out.push_back(P[0]); Out.push_back(P[1]); Out.push_back(P[2]);
            Out.push_back(N[0]); Out.push_back(N[1]); Out.push_back(N[2]);
            Out.push_back(Col[0]); Out.push_back(Col[1]); Out.push_back(Col[2]);
            Out.push_back(Em[0]); Out.push_back(Em[1]); Out.push_back(Em[2]);
        };
        PushVert(P0); PushVert(P1); PushVert(P2);
        PushVert(P0); PushVert(P2); PushVert(P3);
    }

    void BuildFallbackCornellBox(TArray<float>& OutVerts, float BoundsMin[3], float BoundsMax[3])
    {
        OutVerts.clear();
        const float White[3]{ 0.75f, 0.75f, 0.75f };
        const float Red[3]{ 0.75f, 0.12f, 0.10f };
        const float Green[3]{ 0.12f, 0.65f, 0.15f };
        const float ZeroEm[3]{ 0.0f, 0.0f, 0.0f };
        const float LightEm[3]{ 16.0f, 12.0f, 7.0f };

        const float W = 275.0f, H = 550.0f;
        // Floor (z=0)
        { float a[3]{ -W,-W,0 }, b[3]{ W,-W,0 }, c[3]{ W,W,0 }, d[3]{ -W,W,0 }, n[3]{ 0,0,1 }; PushQuad(OutVerts, a, b, c, d, n, White, ZeroEm); }
        // Ceiling (z=H)
        { float a[3]{ -W,W,H }, b[3]{ W,W,H }, c[3]{ W,-W,H }, d[3]{ -W,-W,H }, n[3]{ 0,0,-1 }; PushQuad(OutVerts, a, b, c, d, n, White, ZeroEm); }
        // Back wall (x=W)
        { float a[3]{ W,-W,0 }, b[3]{ W,W,0 }, c[3]{ W,W,H }, d[3]{ W,-W,H }, n[3]{ -1,0,0 }; PushQuad(OutVerts, a, b, c, d, n, White, ZeroEm); }
        // Left Red wall (y=W)
        { float a[3]{ -W,W,0 }, b[3]{ W,W,0 }, c[3]{ W,W,H }, d[3]{ -W,W,H }, n[3]{ 0,-1,0 }; PushQuad(OutVerts, a, b, c, d, n, Red, ZeroEm); }
        // Right Green wall (y=-W)
        { float a[3]{ W,-W,0 }, b[3]{ -W,-W,0 }, c[3]{ -W,-W,H }, d[3]{ W,-W,H }, n[3]{ 0,1,0 }; PushQuad(OutVerts, a, b, c, d, n, Green, ZeroEm); }
        // Ceiling area light
        { float a[3]{ -65,-65,H - 1.0f }, b[3]{ 65,-65,H - 1.0f }, c[3]{ 65,65,H - 1.0f }, d[3]{ -65,65,H - 1.0f }, n[3]{ 0,0,-1 }; PushQuad(OutVerts, a, b, c, d, n, White, LightEm); }

        // Short box
        auto PushBox = [&](float X0, float X1, float Y0, float Y1, float Z0, float Z1)
        {
            float p0[3]{ X0,Y0,Z1 }, p1[3]{ X1,Y0,Z1 }, p2[3]{ X1,Y1,Z1 }, p3[3]{ X0,Y1,Z1 }, nt[3]{ 0,0,1 };
            PushQuad(OutVerts, p0, p1, p2, p3, nt, White, ZeroEm);
            float f0[3]{ X0,Y0,Z0 }, f1[3]{ X0,Y1,Z0 }, f2[3]{ X0,Y1,Z1 }, f3[3]{ X0,Y0,Z1 }, nf[3]{ -1,0,0 };
            PushQuad(OutVerts, f0, f1, f2, f3, nf, White, ZeroEm);
            float b0[3]{ X1,Y1,Z0 }, b1[3]{ X1,Y0,Z0 }, b2[3]{ X1,Y0,Z1 }, b3[3]{ X1,Y1,Z1 }, nb[3]{ 1,0,0 };
            PushQuad(OutVerts, b0, b1, b2, b3, nb, White, ZeroEm);
            float l0[3]{ X1,Y0,Z0 }, l1[3]{ X0,Y0,Z0 }, l2[3]{ X0,Y0,Z1 }, l3[3]{ X1,Y0,Z1 }, nl[3]{ 0,-1,0 };
            PushQuad(OutVerts, l0, l1, l2, l3, nl, White, ZeroEm);
            float r0[3]{ X0,Y1,Z0 }, r1[3]{ X1,Y1,Z0 }, r2[3]{ X1,Y1,Z1 }, r3[3]{ X0,Y1,Z1 }, nr[3]{ 0,1,0 };
            PushQuad(OutVerts, r0, r1, r2, r3, nr, White, ZeroEm);
        };
        PushBox(40.0f, 190.0f, -190.0f, -40.0f, 0.0f, 165.0f);
        PushBox(-140.0f, 20.0f, 30.0f, 190.0f, 0.0f, 330.0f);

        BoundsMin[0] = -W; BoundsMin[1] = -W; BoundsMin[2] = 0.0f;
        BoundsMax[0] = W;  BoundsMax[1] = W;  BoundsMax[2] = H;
    }

    void PackSceneVertices(
        const fs::path& ScenePath,
        const FWebSceneMeta& Meta,
        TArray<float>& OutVerts,
        float BoundsMin[3],
        float BoundsMax[3],
        uint32& OutTriCount)
    {
        OutVerts.clear();
        BoundsMin[0] = BoundsMin[1] = BoundsMin[2] = -300.0f;
        BoundsMax[0] = BoundsMax[1] = BoundsMax[2] = 300.0f;

        if (!Meta.ModelRelPath.empty())
        {
            const fs::path ModelPath = ScenePath.parent_path() / Meta.ModelRelPath;
            std::error_code Ec;
            if (fs::exists(ModelPath, Ec))
            {
                FAssetImportOptions Opts;
                Opts.bConvertToUECoords = true;
                Opts.UniformScale = 100.0f;
                Opts.bGenerateLODs = true;
                Opts.bBuildMeshlets = true;

                const FString CacheDir = FPaths::SceneAssetCacheDir(ScenePath.parent_path().generic_string());
                TSharedPtr<UStaticMesh> Mesh = FAssetArchive::LoadOrCookStaticMesh(ModelPath.generic_string(), Opts, CacheDir);
                if (Mesh && Mesh->IsValid())
                {
                    constexpr size_t MaxWebTriangles = 120000;
                    const auto& LODs = Mesh->RenderData.LODs;
                    size_t PickedLOD = 0;
                    for (size_t i = 0; i < LODs.size(); ++i)
                    {
                        PickedLOD = i;
                        if (LODs[i].Indices.size() / 3u <= MaxWebTriangles)
                        {
                            break;
                        }
                    }

                    const FStaticMeshLOD& LOD = LODs[PickedLOD];
                    const size_t TotalTris = LOD.Indices.size() / 3u;
                    const size_t Stride = (TotalTris > MaxWebTriangles)
                        ? ((TotalTris + MaxWebTriangles - 1) / MaxWebTriangles)
                        : 1;

                    const auto& Mats = Mesh->RenderData.Materials;
                    BoundsMin[0] = Mesh->RenderData.LocalBounds.Min.X;
                    BoundsMin[1] = Mesh->RenderData.LocalBounds.Min.Y;
                    BoundsMin[2] = Mesh->RenderData.LocalBounds.Min.Z;
                    BoundsMax[0] = Mesh->RenderData.LocalBounds.Max.X;
                    BoundsMax[1] = Mesh->RenderData.LocalBounds.Max.Y;
                    BoundsMax[2] = Mesh->RenderData.LocalBounds.Max.Z;

                    OutVerts.reserve(std::min(TotalTris, MaxWebTriangles) * 3u * 12u);

                    auto AppendTri = [&](uint32 TIdx, uint32 MatIdx)
                    {
                        const uint32 I0 = LOD.Indices[TIdx * 3u + 0u];
                        const uint32 I1 = LOD.Indices[TIdx * 3u + 1u];
                        const uint32 I2 = LOD.Indices[TIdx * 3u + 2u];
                        if (I0 >= LOD.Vertices.size() || I1 >= LOD.Vertices.size() || I2 >= LOD.Vertices.size()) return;

                        float BaseCol[3]{ 0.78f, 0.78f, 0.80f };
                        float Emissive[3]{ 0.0f, 0.0f, 0.0f };
                        if (MatIdx < Mats.size())
                        {
                            BaseCol[0] = Mats[MatIdx].BaseColor[0];
                            BaseCol[1] = Mats[MatIdx].BaseColor[1];
                            BaseCol[2] = Mats[MatIdx].BaseColor[2];
                            Emissive[0] = Mats[MatIdx].EmissiveColor[0];
                            Emissive[1] = Mats[MatIdx].EmissiveColor[1];
                            Emissive[2] = Mats[MatIdx].EmissiveColor[2];
                        }

                        const uint32 Idx[3]{ I0, I1, I2 };
                        for (int k = 0; k < 3; ++k)
                        {
                            const FStaticMeshVertex& V = LOD.Vertices[Idx[k]];
                            const float NX = std::isfinite(V.Normal[0]) ? V.Normal[0] : 0.0f;
                            const float NY = std::isfinite(V.Normal[1]) ? V.Normal[1] : 0.0f;
                            const float NZ = std::isfinite(V.Normal[2]) ? V.Normal[2] : 1.0f;
                            OutVerts.push_back(std::isfinite(V.Position[0]) ? V.Position[0] : 0.0f);
                            OutVerts.push_back(std::isfinite(V.Position[1]) ? V.Position[1] : 0.0f);
                            OutVerts.push_back(std::isfinite(V.Position[2]) ? V.Position[2] : 0.0f);
                            OutVerts.push_back(NX);
                            OutVerts.push_back(NY);
                            OutVerts.push_back(NZ);
                            OutVerts.push_back(BaseCol[0]);
                            OutVerts.push_back(BaseCol[1]);
                            OutVerts.push_back(BaseCol[2]);
                            OutVerts.push_back(Emissive[0]);
                            OutVerts.push_back(Emissive[1]);
                            OutVerts.push_back(Emissive[2]);
                        }
                    };

                    if (!LOD.Sections.empty())
                    {
                        size_t GlobalTri = 0;
                        for (const auto& Sec : LOD.Sections)
                        {
                            const uint32 SecStartTri = Sec.FirstIndex / 3u;
                            const uint32 SecTriCount = Sec.IndexCount / 3u;
                            for (uint32 t = 0; t < SecTriCount; ++t, ++GlobalTri)
                            {
                                if ((GlobalTri % Stride) != 0) continue;
                                AppendTri(SecStartTri + t, Sec.MaterialIndex);
                            }
                        }
                    }
                    else
                    {
                        for (size_t t = 0; t < TotalTris; t += Stride)
                        {
                            AppendTri(static_cast<uint32>(t), 0u);
                        }
                    }
                }
            }
        }

        if (OutVerts.empty())
        {
            BuildFallbackCornellBox(OutVerts, BoundsMin, BoundsMax);
        }
        OutTriCount = static_cast<uint32>(OutVerts.size() / 36u);
    }

    FString BuildSceneWebJs(
        const FString& SafeName,
        const FWebSceneMeta& Meta,
        const TArray<float>& Verts,
        const float BoundsMin[3],
        const float BoundsMax[3],
        uint32 TriCount)
    {
        const uint32 VertexCount = static_cast<uint32>(Verts.size() / 12u);
        const FString B64 = Base64Encode(
            reinterpret_cast<const uint8*>(Verts.data()),
            Verts.size() * sizeof(float));

        std::ostringstream OS;
        OS << std::fixed << std::setprecision(4);
        OS << "// Auto-generated by UnicornEngine WebGameExporter (works over both file:// and http://)\n";
        OS << "window.UNICORN_WEB_SCENE = {\n";
        OS << "  gameName: \"" << JsonEscape(SafeName) << "\",\n";
        OS << "  sceneName: \"" << JsonEscape(Meta.SceneName) << "\",\n";
        OS << "  triangleCount: " << TriCount << ",\n";
        OS << "  vertexCount: " << VertexCount << ",\n";
        OS << "  vertexFloatStride: 12,\n";
        OS << "  boundsMin: [" << BoundsMin[0] << ", " << BoundsMin[1] << ", " << BoundsMin[2] << "],\n";
        OS << "  boundsMax: [" << BoundsMax[0] << ", " << BoundsMax[1] << ", " << BoundsMax[2] << "],\n";
        OS << "  camera: {\n";
        OS << "    pos: [" << Meta.CamPos[0] << ", " << Meta.CamPos[1] << ", " << Meta.CamPos[2] << "],\n";
        OS << "    yawDeg: " << Meta.CamYawDeg << ",\n";
        OS << "    pitchDeg: " << Meta.CamPitchDeg << ",\n";
        OS << "    fovDeg: " << Meta.CamFovDeg << ",\n";
        OS << "    nearZ: " << std::max(1.0f, Meta.CamNearZ) << ",\n";
        OS << "    farZ: " << std::max(1000.0f, Meta.CamFarZ) << ",\n";
        OS << "    moveSpeed: " << std::max(20.0f, Meta.CamMoveSpeed) << "\n";
        OS << "  },\n";
        OS << "  dirLight: {\n";
        OS << "    enabled: " << (Meta.bDirLightEnabled ? "true" : "false") << ",\n";
        OS << "    dir: [" << Meta.DirLightDir[0] << ", " << Meta.DirLightDir[1] << ", " << Meta.DirLightDir[2] << "],\n";
        OS << "    color: [" << Meta.DirLightColor[0] << ", " << Meta.DirLightColor[1] << ", " << Meta.DirLightColor[2] << "],\n";
        OS << "    intensity: " << Meta.DirLightIntensity << "\n";
        OS << "  },\n";
        OS << "  vertexDataBase64: \"" << B64 << "\"\n";
        OS << "};\n";
        return OS.str();
    }

    FString BuildIndexHtml(const FString& SafeName)
    {
        return
            "<!doctype html>\n"
            "<html lang=\"zh-CN\">\n<head>\n<meta charset=\"utf-8\">\n"
            "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">\n"
            "<title>" + SafeName + " - UnicornEngine WebGPU</title>\n"
            "<style>\n"
            "html,body{margin:0;height:100%;background:#0e1116;color:#e5e7eb;font-family:-apple-system,BlinkMacSystemFont,'Segoe UI',sans-serif;overflow:hidden}\n"
            "canvas{width:100vw;height:100vh;display:block;cursor:grab}\n"
            "canvas:active{cursor:grabbing}\n"
            "#hud{position:fixed;top:14px;left:14px;padding:10px 14px;background:rgba(16,20,28,.82);border:1px solid rgba(255,255,255,.12);border-radius:8px;font-size:13px;line-height:1.55;backdrop-filter:blur(8px);max-width:440px;user-select:none}\n"
            "#hud .title{font-weight:600;color:#93c5fd;margin-bottom:2px}\n"
            "#hud .dim{color:#9ca3af;font-size:12px}\n"
            "#error{position:fixed;inset:0;display:none;align-items:center;justify-content:center;background:#0e1116;padding:24px}\n"
            "#error .card{max-width:560px;padding:24px 28px;background:#161b24;border:1px solid rgba(255,255,255,.12);border-radius:12px;line-height:1.7}\n"
            "</style>\n</head>\n<body>\n"
            "<canvas id=\"canvas\"></canvas>\n"
            "<div id=\"hud\">\n"
            "  <div class=\"title\" id=\"hud-title\">" + SafeName + " — UnicornEngine WebGPU</div>\n"
            "  <div id=\"hud-status\">正在初始化 WebGPU 实时渲染器...</div>\n"
            "  <div class=\"dim\" id=\"hud-help\">鼠标拖拽旋转 | WASD/QE 漫游 | Shift 加速 | 滚轮调速 | R 重置视角</div>\n"
            "</div>\n"
            "<div id=\"error\"><div class=\"card\"><h3 style=\"margin-top:0;color:#fca5a5\">无法启动 WebGPU</h3><div id=\"error-msg\"></div></div></div>\n"
            "<script src=\"scene_web.js\"></script>\n"
            "<script>\n"
            "(async () => {\n"
            "  const statusEl = document.getElementById('hud-status');\n"
            "  const titleEl = document.getElementById('hud-title');\n"
            "  const errorBox = document.getElementById('error');\n"
            "  const errorMsg = document.getElementById('error-msg');\n"
            "  const canvas = document.getElementById('canvas');\n"
            "\n"
            "  function showError(html) {\n"
            "    errorMsg.innerHTML = html;\n"
            "    errorBox.style.display = 'flex';\n"
            "    statusEl.textContent = 'WebGPU 初始化失败';\n"
            "  }\n"
            "\n"
            "  // If served over HTTP and Emscripten WASM build exists, automatically boot full native runtime.\n"
            "  if (location.protocol === 'http:' || location.protocol === 'https:') {\n"
            "    try {\n"
            "      const probe = await fetch('UnicornGame.wasm', { method: 'HEAD' });\n"
            "      if (probe.ok) {\n"
            "        statusEl.textContent = '检测到 UnicornGame.wasm，正在加载原生 WebAssembly 运行时...';\n"
            "        const s = document.createElement('script');\n"
            "        s.src = 'UnicornGame.js';\n"
            "        document.body.appendChild(s);\n"
            "        return;\n"
            "      }\n"
            "    } catch (_) {}\n"
            "  }\n"
            "\n"
            "  if (!navigator.gpu) {\n"
            "    showError('当前浏览器不支持 WebGPU。<br>请使用 <b>Chrome 113+</b> 或 <b>Edge 113+</b> 并开启硬件加速；若仍不可用，请在地址栏访问 <code>chrome://flags/#enable-unsafe-webgpu</code> 启用后重启浏览器。');\n"
            "    return;\n"
            "  }\n"
            "  const scene = window.UNICORN_WEB_SCENE;\n"
            "  if (!scene || !scene.vertexDataBase64) {\n"
            "    showError('未找到 <code>scene_web.js</code> 场景数据包，请确认与 <code>index.html</code> 位于同一目录。');\n"
            "    return;\n"
            "  }\n"
            "\n"
            "  const adapter = await navigator.gpu.requestAdapter();\n"
            "  if (!adapter) {\n"
            "    showError('未检测到可用 WebGPU 图形适配器，请检查显卡驱动与浏览器硬件加速设置。');\n"
            "    return;\n"
            "  }\n"
            "  const device = await adapter.requestDevice();\n"
            "  const context = canvas.getContext('webgpu');\n"
            "  const format = navigator.gpu.getPreferredCanvasFormat();\n"
            "  context.configure({ device, format, alphaMode: 'opaque' });\n"
            "\n"
            "  // Decode Base64 float32 vertex buffer (12 floats = 48 bytes per vertex)\n"
            "  const rawStr = atob(scene.vertexDataBase64);\n"
            "  const bytes = new Uint8Array(rawStr.length);\n"
            "  for (let i = 0; i < rawStr.length; i++) bytes[i] = rawStr.charCodeAt(i);\n"
            "  const vertexFloats = new Float32Array(bytes.buffer);\n"
            "  const vertexBuffer = device.createBuffer({\n"
            "    size: bytes.byteLength,\n"
            "    usage: GPUBufferUsage.VERTEX | GPUBufferUsage.COPY_DST,\n"
            "    mappedAtCreation: true,\n"
            "  });\n"
            "  new Float32Array(vertexBuffer.getMappedRange()).set(vertexFloats);\n"
            "  vertexBuffer.unmap();\n"
            "\n"
            "  // Extract up to 8 approximate point light proxies from emissive triangles for ambient bounce\n"
            "  const emCenters = [];\n"
            "  const stride = 12;\n"
            "  const triCount = scene.triangleCount;\n"
            "  const emAcc = new Float32Array(4);\n"
            "  let emSumW = 0;\n"
            "  for (let t = 0; t < triCount; t++) {\n"
            "    const b = t * 3 * stride;\n"
            "    const ex = vertexFloats[b + 9], ey = vertexFloats[b + 10], ez = vertexFloats[b + 11];\n"
            "    const lum = 0.2126 * ex + 0.7152 * ey + 0.0722 * ez;\n"
            "    if (lum > 0.08) {\n"
            "      const cx = (vertexFloats[b] + vertexFloats[b + stride] + vertexFloats[b + 2 * stride]) / 3;\n"
            "      const cy = (vertexFloats[b + 1] + vertexFloats[b + stride + 1] + vertexFloats[b + 2 * stride + 1]) / 3;\n"
            "      const cz = (vertexFloats[b + 2] + vertexFloats[b + stride + 2] + vertexFloats[b + 2 * stride + 2]) / 3;\n"
            "      emCenters.push({ cx, cy, cz, ex, ey, ez, lum });\n"
            "      emAcc[0] += ex * lum; emAcc[1] += ey * lum; emAcc[2] += ez * lum; emSumW += lum;\n"
            "    }\n"
            "  }\n"
            "  const avgEmPos = [0, 0, 200];\n"
            "  const avgEmCol = [0, 0, 0];\n"
            "  if (emCenters.length > 0 && emSumW > 0) {\n"
            "    let px = 0, py = 0, pz = 0;\n"
            "    for (const e of emCenters) { px += e.cx * e.lum; py += e.cy * e.lum; pz += e.cz * e.lum; }\n"
            "    avgEmPos[0] = px / emSumW; avgEmPos[1] = py / emSumW; avgEmPos[2] = pz / emSumW;\n"
            "    avgEmCol[0] = emAcc[0] / emSumW; avgEmCol[1] = emAcc[1] / emSumW; avgEmCol[2] = emAcc[2] / emSumW;\n"
            "  }\n"
            "\n"
            "  const wgsl = `\n"
            "  struct Uniforms {\n"
            "    viewProj: mat4x4<f32>,\n"
            "    camPos: vec4<f32>,\n"
            "    dirLightDir: vec4<f32>,\n"
            "    dirLightCol: vec4<f32>,\n"
            "    emLightPos: vec4<f32>,\n"
            "    emLightCol: vec4<f32>,\n"
            "  };\n"
            "  @group(0) @binding(0) var<uniform> U: Uniforms;\n"
            "\n"
            "  struct VSIn {\n"
            "    @location(0) pos: vec3<f32>,\n"
            "    @location(1) norm: vec3<f32>,\n"
            "    @location(2) color: vec3<f32>,\n"
            "    @location(3) emissive: vec3<f32>,\n"
            "  };\n"
            "  struct VSOut {\n"
            "    @builtin(position) clipPos: vec4<f32>,\n"
            "    @location(0) worldPos: vec3<f32>,\n"
            "    @location(1) worldNorm: vec3<f32>,\n"
            "    @location(2) baseColor: vec3<f32>,\n"
            "    @location(3) emissive: vec3<f32>,\n"
            "  };\n"
            "\n"
            "  fn acesFilm(x: vec3<f32>) -> vec3<f32> {\n"
            "    let a = 2.51; let b = 0.03; let c = 2.43; let d = 0.59; let e = 0.14;\n"
            "    return clamp((x * (a * x + b)) / (x * (c * x + d) + e), vec3<f32>(0.0), vec3<f32>(1.0));\n"
            "  }\n"
            "\n"
            "  @vertex\n"
            "  fn vsMain(v: VSIn) -> VSOut {\n"
            "    var o: VSOut;\n"
            "    o.clipPos = U.viewProj * vec4<f32>(v.pos, 1.0);\n"
            "    o.worldPos = v.pos;\n"
            "    o.worldNorm = v.norm;\n"
            "    o.baseColor = v.color;\n"
            "    o.emissive = v.emissive;\n"
            "    return o;\n"
            "  }\n"
            "\n"
            "  @fragment\n"
            "  fn fsMain(i: VSOut) -> @location(0) vec4<f32> {\n"
            "    var n = normalize(i.worldNorm);\n"
            "    let v = normalize(U.camPos.xyz - i.worldPos);\n"
            "    if (dot(n, v) < 0.0) { n = -n; }\n"
            "    var color = i.emissive;\n"
            "    // Directional sun (Lambert + Blinn-Phong)\n"
            "    if (U.dirLightDir.w > 0.5) {\n"
            "      let l = normalize(-U.dirLightDir.xyz);\n"
            "      let ndl = max(dot(n, l), 0.0);\n"
            "      let h = normalize(l + v);\n"
            "      let spec = pow(max(dot(n, h), 0.0), 48.0) * 0.12;\n"
            "      color += (i.baseColor / 3.14159265) * U.dirLightCol.rgb * U.dirLightCol.w * ndl;\n"
            "      color += U.dirLightCol.rgb * U.dirLightCol.w * spec * ndl;\n"
            "    }\n"
            "    // Emissive area-light proxy illumination & soft bounce\n"
            "    if (U.emLightPos.w > 0.5) {\n"
            "      let toL = U.emLightPos.xyz - i.worldPos;\n"
            "      let d = length(toL);\n"
            "      let l = toL / max(d, 1.0);\n"
            "      let ndl = max(dot(n, l), 0.0);\n"
            "      let atten = 1.0 / (1.0 + (d * 0.004) * (d * 0.004));\n"
            "      color += (i.baseColor / 3.14159265) * U.emLightCol.rgb * (ndl * atten * 0.55 + atten * 0.10);\n"
            "    }\n"
            "    let mapped = acesFilm(color * 1.15);\n"
            "    return vec4<f32>(pow(mapped, vec3<f32>(1.0 / 2.2)), 1.0);\n"
            "  }\n"
            "  `;\n"
            "\n"
            "  const shader = device.createShaderModule({ code: wgsl });\n"
            "  const pipeline = device.createRenderPipeline({\n"
            "    layout: 'auto',\n"
            "    vertex: {\n"
            "      module: shader,\n"
            "      entryPoint: 'vsMain',\n"
            "      buffers: [{\n"
            "        arrayStride: 48,\n"
            "        attributes: [\n"
            "          { shaderLocation: 0, offset: 0, format: 'float32x3' },\n"
            "          { shaderLocation: 1, offset: 12, format: 'float32x3' },\n"
            "          { shaderLocation: 2, offset: 24, format: 'float32x3' },\n"
            "          { shaderLocation: 3, offset: 36, format: 'float32x3' },\n"
            "        ],\n"
            "      }],\n"
            "    },\n"
            "    fragment: {\n"
            "      module: shader,\n"
            "      entryPoint: 'fsMain',\n"
            "      targets: [{ format }],\n"
            "    },\n"
            "    primitive: { topology: 'triangle-list', cullMode: 'none' },\n"
            "    depthStencil: { format: 'depth24plus', depthWriteEnabled: true, depthCompare: 'less' },\n"
            "  });\n"
            "\n"
            "  const uniformBuf = device.createBuffer({ size: 144, usage: GPUBufferUsage.UNIFORM | GPUBufferUsage.COPY_DST });\n"
            "  const bindGroup = device.createBindGroup({\n"
            "    layout: pipeline.getBindGroupLayout(0),\n"
            "    entries: [{ binding: 0, resource: { buffer: uniformBuf } }],\n"
            "  });\n"
            "\n"
            "  let depthTex = null;\n"
            "  function ensureSize() {\n"
            "    const dpr = Math.min(window.devicePixelRatio || 1, 2);\n"
            "    const w = Math.max(1, Math.floor(canvas.clientWidth * dpr));\n"
            "    const h = Math.max(1, Math.floor(canvas.clientHeight * dpr));\n"
            "    if (canvas.width !== w || canvas.height !== h || !depthTex) {\n"
            "      canvas.width = w; canvas.height = h;\n"
            "      if (depthTex) depthTex.destroy();\n"
            "      depthTex = device.createTexture({ size: [w, h], format: 'depth24plus', usage: GPUTextureUsage.RENDER_ATTACHMENT });\n"
            "    }\n"
            "  }\n"
            "  ensureSize();\n"
            "  window.addEventListener('resize', ensureSize);\n"
            "\n"
            "  // UE Left-Handed Z-Up Camera\n"
            "  const cam = { pos: [...scene.camera.pos], yaw: scene.camera.yawDeg, pitch: scene.camera.pitchDeg, speed: scene.camera.moveSpeed };\n"
            "  const keys = new Set();\n"
            "  let dragging = false, lastX = 0, lastY = 0;\n"
            "  canvas.addEventListener('contextmenu', e => e.preventDefault());\n"
            "  canvas.addEventListener('mousedown', e => { dragging = true; lastX = e.clientX; lastY = e.clientY; });\n"
            "  window.addEventListener('mouseup', () => { dragging = false; });\n"
            "  window.addEventListener('mousemove', e => {\n"
            "    if (!dragging) return;\n"
            "    const dx = e.clientX - lastX, dy = e.clientY - lastY;\n"
            "    lastX = e.clientX; lastY = e.clientY;\n"
            "    cam.yaw += dx * 0.22;\n"
            "    cam.pitch = Math.max(-89, Math.min(89, cam.pitch - dy * 0.22));\n"
            "  });\n"
            "  canvas.addEventListener('wheel', e => {\n"
            "    cam.speed = Math.max(20, Math.min(8000, cam.speed * (e.deltaY < 0 ? 1.15 : 0.87)));\n"
            "  }, { passive: true });\n"
            "  window.addEventListener('keydown', e => {\n"
            "    const k = e.key.toLowerCase();\n"
            "    keys.add(k);\n"
            "    if (k === 'r') { cam.pos = [...scene.camera.pos]; cam.yaw = scene.camera.yawDeg; cam.pitch = scene.camera.pitchDeg; cam.speed = scene.camera.moveSpeed; }\n"
            "  });\n"
            "  window.addEventListener('keyup', e => keys.delete(e.key.toLowerCase()));\n"
            "\n"
            "  function getBasis() {\n"
            "    const yr = cam.yaw * Math.PI / 180, pr = cam.pitch * Math.PI / 180;\n"
            "    const cp = Math.cos(pr);\n"
            "    const fwd = [cp * Math.cos(yr), cp * Math.sin(yr), Math.sin(pr)];\n"
            "    const rx = -fwd[1], ry = fwd[0], rz = 0;\n"
            "    const rl = Math.hypot(rx, ry, rz) || 1;\n"
            "    const right = [rx / rl, ry / rl, 0];\n"
            "    const up = [\n"
            "      fwd[1] * right[2] - fwd[2] * right[1],\n"
            "      fwd[2] * right[0] - fwd[0] * right[2],\n"
            "      fwd[0] * right[1] - fwd[1] * right[0],\n"
            "    ];\n"
            "    return { fwd, right, up };\n"
            "  }\n"
            "\n"
            "  function buildViewProj(aspect) {\n"
            "    const { fwd, right, up } = getBasis();\n"
            "    const p = cam.pos;\n"
            "    const fov = (scene.camera.fovDeg || 52) * Math.PI / 180;\n"
            "    const f = 1 / Math.tan(fov * 0.5);\n"
            "    const zn = Math.max(1, scene.camera.nearZ || 10);\n"
            "    const zf = Math.max(zn + 100, scene.camera.farZ || 12000);\n"
            "    const dot = (a, b) => a[0]*b[0] + a[1]*b[1] + a[2]*b[2];\n"
            "    const sx = f / aspect, sy = f, sz = zf / (zf - zn), tz = -(zf * zn) / (zf - zn);\n"
            "    const dr = -dot(right, p), du = -dot(up, p), df = -dot(fwd, p);\n"
            "    // Column-major mat4x4 for WGSL\n"
            "    return new Float32Array([\n"
            "      right[0]*sx, up[0]*sy, fwd[0]*sz, fwd[0],\n"
            "      right[1]*sx, up[1]*sy, fwd[1]*sz, fwd[1],\n"
            "      right[2]*sx, up[2]*sy, fwd[2]*sz, fwd[2],\n"
            "      dr*sx,       du*sy,    df*sz+tz,  df,\n"
            "    ]);\n"
            "  }\n"
            "\n"
            "  titleEl.textContent = `${scene.gameName} — ${scene.sceneName} (WebGPU)`;\n"
            "  const uData = new Float32Array(36);\n"
            "  let lastT = performance.now(), frames = 0, fpsAcc = 0, fps = 0;\n"
            "\n"
            "  function frame(now) {\n"
            "    const dt = Math.min(0.1, (now - lastT) * 0.001);\n"
            "    lastT = now;\n"
            "    frames++; fpsAcc += dt;\n"
            "    if (fpsAcc >= 0.4) {\n"
            "      fps = Math.round(frames / fpsAcc);\n"
            "      frames = 0; fpsAcc = 0;\n"
            "      statusEl.textContent = `WebGPU 实时渲染中 | 三角面: ${triCount.toLocaleString()} | ${fps} FPS | 速度: ${Math.round(cam.speed)} cm/s`;\n"
            "    }\n"
            "\n"
            "    const { fwd, right } = getBasis();\n"
            "    const spd = cam.speed * (keys.has('shift') ? 2.5 : 1.0) * dt;\n"
            "    if (keys.has('w')) { cam.pos[0] += fwd[0]*spd; cam.pos[1] += fwd[1]*spd; cam.pos[2] += fwd[2]*spd; }\n"
            "    if (keys.has('s')) { cam.pos[0] -= fwd[0]*spd; cam.pos[1] -= fwd[1]*spd; cam.pos[2] -= fwd[2]*spd; }\n"
            "    if (keys.has('d')) { cam.pos[0] += right[0]*spd; cam.pos[1] += right[1]*spd; cam.pos[2] += right[2]*spd; }\n"
            "    if (keys.has('a')) { cam.pos[0] -= right[0]*spd; cam.pos[1] -= right[1]*spd; cam.pos[2] -= right[2]*spd; }\n"
            "    if (keys.has('e')) cam.pos[2] += spd;\n"
            "    if (keys.has('q')) cam.pos[2] -= spd;\n"
            "\n"
            "    ensureSize();\n"
            "    const vp = buildViewProj(canvas.width / canvas.height);\n"
            "    uData.set(vp, 0);\n"
            "    uData[16] = cam.pos[0]; uData[17] = cam.pos[1]; uData[18] = cam.pos[2]; uData[19] = 1;\n"
            "    uData[20] = scene.dirLight.dir[0]; uData[21] = scene.dirLight.dir[1]; uData[22] = scene.dirLight.dir[2]; uData[23] = scene.dirLight.enabled ? 1 : 0;\n"
            "    uData[24] = scene.dirLight.color[0]; uData[25] = scene.dirLight.color[1]; uData[26] = scene.dirLight.color[2]; uData[27] = scene.dirLight.intensity;\n"
            "    uData[28] = avgEmPos[0]; uData[29] = avgEmPos[1]; uData[30] = avgEmPos[2]; uData[31] = emCenters.length > 0 ? 1 : 0;\n"
            "    uData[32] = avgEmCol[0]; uData[33] = avgEmCol[1]; uData[34] = avgEmCol[2]; uData[35] = 1;\n"
            "    device.queue.writeBuffer(uniformBuf, 0, uData);\n"
            "\n"
            "    const enc = device.createCommandEncoder();\n"
            "    const pass = enc.beginRenderPass({\n"
            "      colorAttachments: [{\n"
            "        view: context.getCurrentTexture().createView(),\n"
            "        clearValue: { r: 0.01, g: 0.012, b: 0.018, a: 1.0 },\n"
            "        loadOp: 'clear',\n"
            "        storeOp: 'store',\n"
            "      }],\n"
            "      depthStencilAttachment: {\n"
            "        view: depthTex.createView(),\n"
            "        depthClearValue: 1.0,\n"
            "        depthLoadOp: 'clear',\n"
            "        depthStoreOp: 'store',\n"
            "      },\n"
            "    });\n"
            "    pass.setPipeline(pipeline);\n"
            "    pass.setBindGroup(0, bindGroup);\n"
            "    pass.setVertexBuffer(0, vertexBuffer);\n"
            "    pass.draw(scene.vertexCount);\n"
            "    pass.end();\n"
            "    device.queue.submit([enc.finish()]);\n"
            "    requestAnimationFrame(frame);\n"
            "  }\n"
            "  requestAnimationFrame(frame);\n"
            "})();\n"
            "</script>\n"
            "</body>\n</html>\n";
    }

    FString BuildReadmeMd(const FString& SafeName, const FWebSceneMeta& Meta, uint32 TriCount)
    {
        return
            "# " + SafeName + " — UnicornEngine WebGPU 导出包\n\n"
            "> 默认场景：**" + Meta.SceneName + "**（已烘焙三角面数：`" + std::to_string(TriCount) + "`）\n"
            "> 目标平台：**Web (WebGPU + 可选 Emscripten WASM)**\n\n"
            "## 快速运行\n\n"
            "### 方式一：直接双击打开（零依赖）\n"
            "直接用 **Chrome 113+** 或 **Edge 113+** 双击打开本目录下的 `index.html` 即可立即通过内置 WebGPU WGSL 渲染器实时预览导出场景（`scene_web.js` 内嵌几何数据，无 `file://` CORS 报错）。\n\n"
            "### 方式二：本地 HTTP 服务预览（推荐）\n"
            "双击运行 `StartWebPreview.bat`，或在终端执行：\n"
            "```bash\n"
            "python serve_local.py\n"
            "```\n"
            "然后浏览器访问 `http://127.0.0.1:8080`。\n\n"
            "## 视口操作快捷键\n\n"
            "| 操作 | 功能 |\n"
            "| :--- | :--- |\n"
            "| 鼠标左/右键拖拽 | 旋转视角 |\n"
            "| `W` / `A` / `S` / `D` | 前后左右移动 |\n"
            "| `Q` / `E` | 下降 / 上升 |\n"
            "| `Shift`（按住） | 2.5× 加速移动 |\n"
            "| 鼠标滚轮 | 调节移动速度 |\n"
            "| `R` | 重置为默认摄像机视角 |\n\n"
            "## 目录说明\n\n"
            "- `index.html`：WebGPU 实时渲染宿主页（自动检测并优先加载同目录 `UnicornGame.wasm`，否则启动内置 WGSL 渲染器）。\n"
            "- `scene_web.js`：从 `.uscene` 自动烘焙的 Web 几何与相机/光照数据包（Base64 Float32 顶点缓冲）。\n"
            "- `GameManifest.json`：运行时游戏清单。\n"
            "- `Content/`：打包后的场景、材质与默认渲染管线配置（`Default.ugraph`）。\n"
            "- `Shaders/Compiled/`：离线预编译 SPIR-V 着色器清单（供 SPIR-V -> WGSL 工具链使用）。\n"
            "- `StartWebPreview.bat`：Windows 一键启动本地 HTTP 服务并自动打开浏览器。\n"
            "- `serve_local.py`：本地静态文件预览服务（已配置 `.wasm` / `.wgsl` MIME 类型）。\n"
            "- `build_wasm.bat` / `build_wasm.sh`：Emscripten 编译完整 C++ `UnicornGame.wasm` 的构建脚本。\n"
            "- `README.md`：本说明文档。\n\n"
            "## 进阶：编译完整 C++ WASM 运行时\n\n"
            "如需在浏览器中运行完整 C++ UnicornEngine（含完整 RDG / 物理 / 动画系统），请安装并激活 [Emscripten SDK](https://emscripten.org/)，然后运行：\n"
            "```bat\n"
            "set UNICORN_ENGINE_ROOT=<你的 UnicornEngine 仓库绝对路径>\n"
            "build_wasm.bat\n"
            "```\n"
            "编译完成后将生成的 `UnicornGame.js` 与 `UnicornGame.wasm` 复制到本目录，通过 `StartWebPreview.bat` 打开即可自动升级为原生 WASM 运行时。\n\n"
            "## 浏览器兼容性与排查\n\n"
            "- **推荐浏览器**：Chrome 113+、Edge 113+（需启用硬件加速）。\n"
            "- **提示不支持 WebGPU**：在地址栏打开 `chrome://flags/#enable-unsafe-webgpu` 或 `edge://flags/#enable-unsafe-webgpu`，设为 **Enabled** 后重启浏览器。\n"
            "- **画面异常或卡顿**：请确认已更新独立显卡驱动，并在浏览器设置中开启「使用图形加速功能」。\n";
    }
}

FExportResult FWebGameExporter::Export(const FGameExportConfig& Config, FExportProgress* Progress)
{
    FExportResult Res;
    std::error_code Ec;

    const FString SafeName = Config.GameName.empty() ? "UnicornDemo" : Config.GameName;
    const fs::path OutRoot = fs::path(Config.OutputDir) / (SafeName + "_Web");
    fs::create_directories(OutRoot, Ec);

    if (Progress) Progress->SetStage(0.15f, "正在生成 Web (WebGPU) 宿主页面与场景数据包...");

    const FCookResult Cook = FAssetCooker::CookScenePackage(Config, OutRoot.generic_string(), Progress);
    if (!Cook.bSuccess)
    {
        Res.ErrorMessage = Cook.ErrorMessage;
        return Res;
    }
    Res.CopiedFiles += Cook.CopiedFiles;

    if (Config.bIncludePrecompiledShaders)
    {
        if (Progress) Progress->SetStage(0.55f, "正在导出离线 Shader 清单 (SPIR-V -> WGSL 预处理输入)...");
        Res.CopiedShaders = FShaderCompilerManager::Get().ExportCachedSpirvToDir(
            (OutRoot / "Shaders" / "Compiled").generic_string());
    }

    if (Progress) Progress->SetStage(0.75f, "正在烘焙 WebGPU 实时几何数据包 (scene_web.js)...");
    const fs::path PackagedScenePath = OutRoot / Cook.PackagedSceneRelPath;
    const FWebSceneMeta Meta = ParseSceneMeta(PackagedScenePath);
    TArray<float> PackedVerts;
    float BoundsMin[3]{};
    float BoundsMax[3]{};
    uint32 TriCount = 0;
    PackSceneVertices(PackagedScenePath, Meta, PackedVerts, BoundsMin, BoundsMax, TriCount);

    FGameManifest Manifest;
    Manifest.GameName = SafeName;
    Manifest.DefaultScene = Cook.PackagedSceneRelPath;
    Manifest.WindowTitle = SafeName;
    Manifest.RenderGraph = "Content/Engine/RenderGraphs/Default.ugraph";
    Manifest.Platform = "web";
    Manifest.QualityPreset = ExportQualityToString(Config.QualityPreset);
    Manifest.Width = std::max(320u, Config.Width);
    Manifest.Height = std::max(240u, Config.Height);
    Manifest.bEnableDLSS = false;
    Manifest.bEnableRayQuery = false;
    Manifest.SaveToFile((OutRoot / "GameManifest.json").generic_string());
    ++Res.CopiedFiles;

    WriteText(OutRoot / "scene_web.js", BuildSceneWebJs(SafeName, Meta, PackedVerts, BoundsMin, BoundsMax, TriCount));
    WriteText(OutRoot / "index.html", BuildIndexHtml(SafeName));
    WriteText(OutRoot / "README.md", BuildReadmeMd(SafeName, Meta, TriCount));

    // One-click local HTTP preview launcher for Windows
    WriteText(OutRoot / "StartWebPreview.bat",
        "@echo off\r\n"
        "cd /d \"%~dp0\"\r\n"
        "where python >nul 2>nul && (\r\n"
        "  start \"\" \"http://127.0.0.1:8080\"\r\n"
        "  python serve_local.py\r\n"
        "  goto :eof\r\n"
        ")\r\n"
        "where py >nul 2>nul && (\r\n"
        "  start \"\" \"http://127.0.0.1:8080\"\r\n"
        "  py -3 serve_local.py\r\n"
        "  goto :eof\r\n"
        ")\r\n"
        "echo [UnicornEngine] Python not found, opening index.html directly via WebGPU...\r\n"
        "start \"\" \"%~dp0index.html\"\r\n");

    // Local preview HTTP server script
    WriteText(OutRoot / "serve_local.py",
        "#!/usr/bin/env python3\n"
        "import http.server, socketserver, pathlib, os\n"
        "os.chdir(pathlib.Path(__file__).resolve().parent)\n"
        "class H(http.server.SimpleHTTPRequestHandler):\n"
        "    extensions_map = {**http.server.SimpleHTTPRequestHandler.extensions_map, '.wasm': 'application/wasm', '.wgsl': 'text/wgsl'}\n"
        "with socketserver.TCPServer(('127.0.0.1', 8080), H) as httpd:\n"
        "    print('Serving UnicornEngine WebGPU at http://127.0.0.1:8080')\n"
        "    httpd.serve_forever()\n");

    // Emscripten W2 build scripts
    WriteText(OutRoot / "build_wasm.bat",
        "@echo off\n"
        "echo [UnicornEngine M18 Web W2] Building UnicornGame.wasm via Emscripten...\n"
        "where emcmake >nul 2>nul || (echo Please activate emsdk first. & exit /b 1)\n"
        "emcmake cmake -S %UNICORN_ENGINE_ROOT% -B build-web -DUNICORN_ENABLE_DLSS=OFF -DUNICORN_BUILD_TESTS=OFF\n"
        "cmake --build build-web --target UnicornGame --parallel\n");

    WriteText(OutRoot / "build_wasm.sh",
        "#!/usr/bin/env bash\nset -e\n"
        "emcmake cmake -S \"${UNICORN_ENGINE_ROOT}\" -B build-web -DUNICORN_ENABLE_DLSS=OFF -DUNICORN_BUILD_TESTS=OFF\n"
        "cmake --build build-web --target UnicornGame --parallel\n");

    Res.CopiedFiles += 7;

    Res.bSuccess = true;
    Res.OutputPath = OutRoot.generic_string();
    Res.Summary = "Web (WebGPU) 导出包已生成: " + OutRoot.generic_string()
                + " (三角面=" + std::to_string(TriCount)
                + ", 文件=" + std::to_string(Res.CopiedFiles)
                + ", 预编译Shader=" + std::to_string(Res.CopiedShaders) + ")";
    return Res;
}
