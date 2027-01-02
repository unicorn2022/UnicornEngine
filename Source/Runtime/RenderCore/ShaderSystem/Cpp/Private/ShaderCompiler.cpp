#include "ShaderCompiler.h"
#include "Misc/Paths.h"

#ifdef _WIN32
#include <windows.h>
#include <process.h>
#include <wrl/client.h>
#include <dxcapi.h>
using Microsoft::WRL::ComPtr;
#else
#include <spawn.h>
#include <sys/wait.h>
#include <dlfcn.h>
extern char** environ;
#endif
#if defined(UNICORN_HAS_SLANG_HEADER) && __has_include(<slang.h>)
#include <slang.h>
#include <slang-com-ptr.h>
#else
#undef UNICORN_HAS_SLANG_HEADER
#endif
#include <spirv_cross/spirv_reflect.hpp>
#include <thread>

DEFINE_LOG_CATEGORY(LogShader);

namespace
{
#ifdef _WIN32
    std::wstring Utf8ToWide(const FString& Str)
    {
        if (Str.empty()) return {};
        const int Len = MultiByteToWideChar(CP_UTF8, 0, Str.data(), static_cast<int>(Str.size()), nullptr, 0);
        std::wstring Out(static_cast<size_t>(Len), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, Str.data(), static_cast<int>(Str.size()), Out.data(), Len);
        return Out;
    }

    FString WideToUtf8(const std::wstring& WStr)
    {
        if (WStr.empty()) return {};
        const int Len = WideCharToMultiByte(CP_UTF8, 0, WStr.data(), static_cast<int>(WStr.size()), nullptr, 0, nullptr, nullptr);
        FString Out(static_cast<size_t>(Len), '\0');
        WideCharToMultiByte(CP_UTF8, 0, WStr.data(), static_cast<int>(WStr.size()), Out.data(), Len, nullptr, nullptr);
        return Out;
    }

    std::filesystem::path ToFsPath(const FString& Str)
    {
        return std::filesystem::path(Utf8ToWide(Str));
    }
#else
    std::filesystem::path ToFsPath(const FString& Str)
    {
        return std::filesystem::path(Str);
    }
#endif

    FString ReadTextFileUtf8(const FString& PhysicalPath)
    {
        std::ifstream File(ToFsPath(PhysicalPath), std::ios::binary);
        if (!File.is_open()) return {};
        std::ostringstream Ss;
        Ss << File.rdbuf();
        return Ss.str();
    }

    const char* ToDxcTargetProfileUtf8(EShaderFrequency Freq)
    {
        switch (Freq)
        {
        case EShaderFrequency::Vertex:  return "vs_6_6";
        case EShaderFrequency::Pixel:   return "ps_6_6";
        case EShaderFrequency::Compute: return "cs_6_6";
        case EShaderFrequency::Task:    return "as_6_6";
        case EShaderFrequency::Mesh:    return "ms_6_6";
        default:                        return "ps_6_6";
        }
    }

#ifdef _WIN32
    const wchar_t* ToDxcTargetProfile(EShaderFrequency Freq)
    {
        switch (Freq)
        {
        case EShaderFrequency::Vertex:  return L"vs_6_6";
        case EShaderFrequency::Pixel:   return L"ps_6_6";
        case EShaderFrequency::Compute: return L"cs_6_6";
        case EShaderFrequency::Task:    return L"as_6_6";
        case EShaderFrequency::Mesh:    return L"ms_6_6";
        default:                        return L"ps_6_6";
        }
    }
#endif

    FString GetLowerExtension(const FString& Path)
    {
        FString Ext = ToFsPath(Path).extension().string();
        std::transform(Ext.begin(), Ext.end(), Ext.begin(), [](unsigned char C) { return static_cast<char>(std::tolower(C)); });
        return Ext;
    }

    // ------------------------------------------------------------------------
    // Persistent Shader Disk Cache (cache/Shaders/*.ushader)
    // ------------------------------------------------------------------------
    constexpr uint32 GShaderCacheMagic = 0x55534843u; // 'USHC'
    constexpr uint32 GShaderCacheVersion = 3u;
    constexpr const char* GDeclaredDxcToolchainVersion   = "dxc-1.8.2407-vk1.3-ue59";
    constexpr const char* GDeclaredSlangToolchainVersion = "slang-2024.14.5-spirv1.6-ue59-epname";

    int SpawnProcessSync(const FString& ExePath, const TArray<FString>& Args)
    {
#ifdef _WIN32
        const std::wstring WExe = Utf8ToWide(ExePath);
        TArray<std::wstring> WArgs;
        WArgs.reserve(Args.size() + 1);
        WArgs.push_back(L"\"" + WExe + L"\"");
        for (const auto& A : Args)
        {
            const std::wstring WA = Utf8ToWide(A);
            if (WA.find(L' ') != std::wstring::npos || WA.find(L'\t') != std::wstring::npos)
            {
                WArgs.push_back(L"\"" + WA + L"\"");
            }
            else
            {
                WArgs.push_back(WA);
            }
        }
        TArray<const wchar_t*> Argv;
        Argv.reserve(WArgs.size() + 1);
        for (const auto& WA : WArgs) Argv.push_back(WA.c_str());
        Argv.push_back(nullptr);
        return static_cast<int>(_wspawnvp(_P_WAIT, WExe.c_str(), Argv.data()));
#else
        TArray<char*> Argv;
        Argv.reserve(Args.size() + 2);
        Argv.push_back(const_cast<char*>(ExePath.c_str()));
        for (const auto& A : Args) Argv.push_back(const_cast<char*>(A.c_str()));
        Argv.push_back(nullptr);
        pid_t Pid = -1;
        if (posix_spawnp(&Pid, ExePath.c_str(), nullptr, nullptr, Argv.data(), environ) != 0)
        {
            return -1;
        }
        int Status = 0;
        if (waitpid(Pid, &Status, 0) < 0) return -1;
        return WIFEXITED(Status) ? WEXITSTATUS(Status) : -1;
#endif
    }

    FString ToCacheRelativePath(const FString& PhysicalPath)
    {
        std::error_code Ec;
        const std::filesystem::path Root = ToFsPath(FPaths::ProjectDir());
        const std::filesystem::path Abs = ToFsPath(PhysicalPath);
        const std::filesystem::path Rel = std::filesystem::relative(Abs, Root, Ec);
        if (!Ec && !Rel.empty() && Rel.generic_string().rfind("..", 0) != 0)
        {
            return Rel.generic_string();
        }
        return Abs.generic_string();
    }

    FString FromCacheRelativePath(const FString& StoredPath)
    {
        const std::filesystem::path P = ToFsPath(StoredPath);
        if (P.is_absolute()) return P.generic_string();
        return (ToFsPath(FPaths::ProjectDir()) / P).generic_string();
    }

    void ParseDepFileInto(const std::filesystem::path& DepPath, TArray<FString>& OutDeps)
    {
        std::ifstream In(DepPath);
        if (!In.is_open()) return;
        std::ostringstream Ss;
        Ss << In.rdbuf();
        const FString Text = Ss.str();
        const size_t Colon = Text.find(':');
        if (Colon == FString::npos) return;
        FString Token;
        bool bEscaped = false;
        auto Flush = [&]() {
            if (!Token.empty())
            {
                std::error_code Ec;
                if (std::filesystem::exists(ToFsPath(Token), Ec))
                {
                    OutDeps.push_back(ToFsPath(Token).generic_string());
                }
                Token.clear();
            }
        };
        for (size_t i = Colon + 1; i < Text.size(); ++i)
        {
            const char C = Text[i];
            if (bEscaped)
            {
                if (C != '\n' && C != '\r') Token.push_back(C);
                bEscaped = false;
                continue;
            }
            if (C == '\\')
            {
                bEscaped = true;
                continue;
            }
            if (std::isspace(static_cast<unsigned char>(C)))
            {
                Flush();
            }
            else
            {
                Token.push_back(C);
            }
        }
        Flush();
    }

    uint64 HashFNV1a64(const void* Data, size_t Size, uint64 Seed = 14695981039346656037ull)
    {
        const uint8* Bytes = static_cast<const uint8*>(Data);
        uint64 H = Seed;
        for (size_t i = 0; i < Size; ++i)
        {
            H ^= static_cast<uint64>(Bytes[i]);
            H *= 1099511628211ull;
        }
        return H;
    }

    uint64 HashString64(const FString& S, uint64 Seed = 14695981039346656037ull)
    {
        return HashFNV1a64(S.data(), S.size(), Seed);
    }

    bool HashFileContents64(const FString& PhysicalPath, uint64& OutHash)
    {
        const FString Text = ReadTextFileUtf8(PhysicalPath);
        if (Text.empty() && !std::filesystem::exists(ToFsPath(PhysicalPath)))
        {
            return false;
        }
        OutHash = HashString64(Text);
        return true;
    }

    FString ComputeShaderCachePath(const FShaderCompileRequest& Request)
    {
        uint64 Key = HashString64(Request.VirtualPath);
        Key = HashFNV1a64("\0", 1, Key);
        Key = HashString64(Request.EntryPoint, Key);
        const uint8 FreqByte = static_cast<uint8>(Request.Frequency);
        const uint8 DbgByte = Request.bGenerateDebugInfo ? 1u : 0u;
        const FString Ext = GetLowerExtension(Request.VirtualPath);
        const bool bIsSlang = (Ext == ".slang");
        Key = HashFNV1a64(&FreqByte, 1, Key);
        Key = HashFNV1a64(&DbgByte, 1, Key);
        Key = HashFNV1a64(&GShaderCacheVersion, sizeof(GShaderCacheVersion), Key);
        // Hash compiler backend, target profile, optimization level, and SPIR-V target version
        Key = HashString64(bIsSlang ? GDeclaredSlangToolchainVersion : GDeclaredDxcToolchainVersion, Key);
        Key = HashString64(ToDxcTargetProfileUtf8(Request.Frequency), Key);
        Key = HashString64(bIsSlang ? "spirv_1_6" : "vulkan1.3", Key);
        Key = HashString64(Request.bGenerateDebugInfo ? "O0_DBG" : "O3", Key);

        TArray<FShaderDefine> SortedDefines = Request.Defines;
        std::sort(SortedDefines.begin(), SortedDefines.end(), [](const FShaderDefine& A, const FShaderDefine& B) {
            return (A.Name != B.Name) ? (A.Name < B.Name) : (A.Value < B.Value);
        });
        for (const auto& D : SortedDefines)
        {
            Key = HashString64(D.Name, Key);
            Key = HashFNV1a64("=", 1, Key);
            Key = HashString64(D.Value, Key);
            Key = HashFNV1a64(";", 1, Key);
        }

        FString Stem = ToFsPath(Request.VirtualPath).stem().string();
        for (char& C : Stem)
        {
            if (!std::isalnum(static_cast<unsigned char>(C)) && C != '_' && C != '-') C = '_';
        }
        char Hex[17]{};
        std::snprintf(Hex, sizeof(Hex), "%016llx", static_cast<unsigned long long>(Key));
        return FPaths::ShaderCacheDir() + "/" + Stem + "_" + Request.EntryPoint + "_" + Hex + ".ushader";
    }

    template<typename T>
    bool WriteCachePOD(std::ofstream& Out, const T& Val)
    {
        Out.write(reinterpret_cast<const char*>(&Val), sizeof(T));
        return Out.good();
    }

    template<typename T>
    bool ReadCachePOD(std::ifstream& In, T& Val)
    {
        In.read(reinterpret_cast<char*>(&Val), sizeof(T));
        return In.good();
    }

    bool WriteCacheString(std::ofstream& Out, const FString& S)
    {
        const uint32 Len = static_cast<uint32>(S.size());
        if (!WriteCachePOD(Out, Len)) return false;
        if (Len > 0) Out.write(S.data(), Len);
        return Out.good();
    }

    bool ReadCacheString(std::ifstream& In, FString& S)
    {
        uint32 Len = 0;
        if (!ReadCachePOD(In, Len) || Len > 16u * 1024u * 1024u) return false;
        S.resize(Len);
        if (Len > 0) In.read(S.data(), Len);
        return In.good();
    }

    bool TryLoadShaderCache(const FString& CachePath, FShaderCompileOutput& Out)
    {
        const std::filesystem::path FsPath = ToFsPath(CachePath);
        if (!std::filesystem::exists(FsPath))
        {
            return false;
        }
        std::ifstream In(FsPath, std::ios::binary);
        if (!In.is_open()) return false;

        uint32 Magic = 0, Version = 0;
        uint8 Lang = 0;
        if (!ReadCachePOD(In, Magic) || Magic != GShaderCacheMagic ||
            !ReadCachePOD(In, Version) || Version != GShaderCacheVersion ||
            !ReadCachePOD(In, Lang))
        {
            return false;
        }

        uint32 DepCount = 0;
        if (!ReadCachePOD(In, DepCount) || DepCount == 0 || DepCount > 1024)
        {
            return false;
        }
        TArray<FString> Deps;
        Deps.reserve(DepCount);
        for (uint32 i = 0; i < DepCount; ++i)
        {
            FString StoredDepPath;
            uint64 StoredHash = 0;
            if (!ReadCacheString(In, StoredDepPath) || !ReadCachePOD(In, StoredHash))
            {
                return false;
            }
            FString DepPath = FromCacheRelativePath(StoredDepPath);
            uint64 LiveHash = 0;
            if (!HashFileContents64(DepPath, LiveHash) || LiveHash != StoredHash)
            {
                return false; // Dependency modified or removed -> invalidate cache
            }
            if (i > 0) Deps.push_back(std::move(DepPath));
        }

        uint32 SpirvSize = 0;
        if (!ReadCachePOD(In, SpirvSize) || SpirvSize == 0 || (SpirvSize % 4) != 0 || SpirvSize > 64u * 1024u * 1024u)
        {
            return false;
        }
        TArray<uint8> Spirv(SpirvSize);
        In.read(reinterpret_cast<char*>(Spirv.data()), SpirvSize);
        if (!In.good()) return false;

        FShaderReflectionData Refl;
        uint32 BindingCount = 0;
        if (!ReadCachePOD(In, Refl.PushConstantSizeBytes) ||
            !ReadCachePOD(In, Refl.ThreadGroupSizeX) ||
            !ReadCachePOD(In, Refl.ThreadGroupSizeY) ||
            !ReadCachePOD(In, Refl.ThreadGroupSizeZ) ||
            !ReadCachePOD(In, BindingCount) || BindingCount > 4096)
        {
            return false;
        }
        Refl.Bindings.resize(BindingCount);
        Refl.DescriptorSetMask = 0u;
        for (uint32 i = 0; i < BindingCount; ++i)
        {
            auto& B = Refl.Bindings[i];
            if (!ReadCachePOD(In, B.Set) || !ReadCachePOD(In, B.Binding) ||
                !ReadCacheString(In, B.Name) || !ReadCacheString(In, B.TypeName))
            {
                return false;
            }
            if (B.Set < 32u)
            {
                Refl.DescriptorSetMask |= (1u << B.Set);
            }
        }

        Out.bSuccess = true;
        Out.Language = static_cast<EShaderSourceLanguage>(Lang);
        Out.SpirvBytes = std::move(Spirv);
        Out.Reflection = std::move(Refl);
        Out.IncludedPhysicalPaths = std::move(Deps);
        return true;
    }

    void SaveShaderCache(const FString& CachePath, const FString& MainPhysicalPath, const FShaderCompileOutput& Compiled)
    {
        if (!Compiled.bSuccess || Compiled.SpirvBytes.empty()) return;
        std::error_code Ec;
        const std::filesystem::path FsPath = ToFsPath(CachePath);
        std::filesystem::create_directories(FsPath.parent_path(), Ec);

        // Deduplicate dependency files (main file first, then all included .ush headers)
        TArray<FString> UniqueDeps;
        UniqueDeps.push_back(MainPhysicalPath);
        for (const auto& P : Compiled.IncludedPhysicalPaths)
        {
            if (std::find(UniqueDeps.begin(), UniqueDeps.end(), P) == UniqueDeps.end())
            {
                UniqueDeps.push_back(P);
            }
        }

        TArray<std::pair<FString, uint64>> DepHashes;
        DepHashes.reserve(UniqueDeps.size());
        for (const auto& P : UniqueDeps)
        {
            uint64 H = 0;
            if (!HashFileContents64(P, H)) return;
            DepHashes.emplace_back(P, H);
        }

        std::ofstream Out(FsPath, std::ios::binary | std::ios::trunc);
        if (!Out.is_open()) return;

        const uint8 Lang = static_cast<uint8>(Compiled.Language);
        const uint32 DepCount = static_cast<uint32>(DepHashes.size());
        const uint32 SpirvSize = static_cast<uint32>(Compiled.SpirvBytes.size());
        const uint32 BindingCount = static_cast<uint32>(Compiled.Reflection.Bindings.size());

        WriteCachePOD(Out, GShaderCacheMagic);
        WriteCachePOD(Out, GShaderCacheVersion);
        WriteCachePOD(Out, Lang);
        WriteCachePOD(Out, DepCount);
        for (const auto& [P, H] : DepHashes)
        {
            WriteCacheString(Out, ToCacheRelativePath(P));
            WriteCachePOD(Out, H);
        }
        WriteCachePOD(Out, SpirvSize);
        Out.write(reinterpret_cast<const char*>(Compiled.SpirvBytes.data()), SpirvSize);
        WriteCachePOD(Out, Compiled.Reflection.PushConstantSizeBytes);
        WriteCachePOD(Out, Compiled.Reflection.ThreadGroupSizeX);
        WriteCachePOD(Out, Compiled.Reflection.ThreadGroupSizeY);
        WriteCachePOD(Out, Compiled.Reflection.ThreadGroupSizeZ);
        WriteCachePOD(Out, BindingCount);
        for (const auto& B : Compiled.Reflection.Bindings)
        {
            WriteCachePOD(Out, B.Set);
            WriteCachePOD(Out, B.Binding);
            WriteCacheString(Out, B.Name);
            WriteCacheString(Out, B.TypeName);
        }
    }

#ifdef _WIN32
    class FUnicornDxcIncludeHandler final : public IDxcIncludeHandler
    {
    public:
        FUnicornDxcIncludeHandler(IDxcUtils* InUtils, FShaderCompilerManager* InManager, TArray<FString>& InTrackedPaths)
            : Utils(InUtils), Manager(InManager), TrackedPaths(InTrackedPaths)
        {
        }

        HRESULT STDMETHODCALLTYPE LoadSource(LPCWSTR pFilename, IDxcBlob** ppIncludeSource) override
        {
            if (!pFilename || !ppIncludeSource) return E_INVALIDARG;
            FString Requested = WideToUtf8(pFilename);
            std::replace(Requested.begin(), Requested.end(), '\\', '/');
            if (Requested.starts_with("./"))
            {
                Requested = Requested.substr(2);
            }
            // Strip Windows drive prefix or DXC-prepended parent dir (e.g. "E:/.../Shaders//RenderCore/Common/Platform.ush")
            static const char* KnownRoots[] = { "/RenderCore/", "/AssetCore/", "/Engine/", "/Features/", "/Editor/" };
            for (const char* RootPrefix : KnownRoots)
            {
                const size_t DoublePos = Requested.find(FString("/") + RootPrefix);
                if (DoublePos != FString::npos)
                {
                    Requested = Requested.substr(DoublePos + 1);
                    break;
                }
                if (Requested.size() > 2 && Requested[1] == ':' && Requested.find(RootPrefix) == 2)
                {
                    Requested = Requested.substr(2);
                    break;
                }
            }
            FString Physical;
            if (Requested.starts_with("/"))
            {
                if (!Manager->ResolveVirtualPath(Requested, Physical))
                {
                    UNICORN_LOG(LogShader, Warning, "IncludeHandler 无法解析虚拟路径: '%s'", Requested.c_str());
                    return E_FAIL;
                }
            }
            else if (std::filesystem::exists(std::filesystem::path(Utf8ToWide(Requested))))
            {
                Physical = Requested;
            }
            else
            {
                // Newer DXC (e.g. Vulkan SDK 1.4.370+) collapses double slashes when prepending parent dirs
                // (e.g. "D:/.../Shaders/Engine/Common/Common.ush" instead of ".../Shaders//Engine/Common/Common.ush").
                const size_t ShadersPos = Requested.rfind("/Shaders/");
                if (ShadersPos != FString::npos)
                {
                    const FString Candidate = Requested.substr(ShadersPos + 8);
                    FString Resolved;
                    if (Manager->ResolveVirtualPath(Candidate, Resolved) &&
                        std::filesystem::exists(std::filesystem::path(Utf8ToWide(Resolved))))
                    {
                        Physical = Resolved;
                    }
                }
                if (Physical.empty())
                {
                    for (const char* RootPrefix : KnownRoots)
                    {
                        const size_t Pos = Requested.rfind(RootPrefix);
                        if (Pos != FString::npos)
                        {
                            const FString Candidate = Requested.substr(Pos);
                            FString Resolved;
                            if (Manager->ResolveVirtualPath(Candidate, Resolved) &&
                                std::filesystem::exists(std::filesystem::path(Utf8ToWide(Resolved))))
                            {
                                Physical = Resolved;
                                break;
                            }
                        }
                    }
                }
                if (Physical.empty())
                {
                    UNICORN_LOG(LogShader, Warning, "IncludeHandler 文件不存在: '%s'", Requested.c_str());
                    return E_FAIL;
                }
            }

            const FString Source = ReadTextFileUtf8(Physical);
            if (Source.empty())
            {
                return E_FAIL;
            }
            TrackedPaths.push_back(Physical);

            ComPtr<IDxcBlobEncoding> Blob;
            const HRESULT Hr = Utils->CreateBlob(Source.data(), static_cast<UINT32>(Source.size()), CP_UTF8, &Blob);
            if (FAILED(Hr)) return Hr;
            *ppIncludeSource = Blob.Detach();
            return S_OK;
        }

        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override
        {
            if (!ppvObject) return E_POINTER;
            if (riid == __uuidof(IUnknown) || riid == __uuidof(IDxcIncludeHandler))
            {
                *ppvObject = static_cast<IDxcIncludeHandler*>(this);
                AddRef();
                return S_OK;
            }
            *ppvObject = nullptr;
            return E_NOINTERFACE;
        }

        ULONG STDMETHODCALLTYPE AddRef() override { return ++RefCount; }
        ULONG STDMETHODCALLTYPE Release() override { return --RefCount; }

    private:
        IDxcUtils* Utils = nullptr;
        FShaderCompilerManager* Manager = nullptr;
        TArray<FString>& TrackedPaths;
        std::atomic<ULONG> RefCount{ 1 };
    };

    // ========================================================================
    // HLSL Backend via DXC (Primary Core Pipeline Compiler)
    // ========================================================================
    class FDxcShaderCompiler final : public IShaderCompiler
    {
    public:
        explicit FDxcShaderCompiler(FShaderCompilerManager* InManager) : Manager(InManager)
        {
            DxcCreateInstance(CLSID_DxcUtils, IID_PPV_ARGS(&Utils));
            DxcCreateInstance(CLSID_DxcCompiler, IID_PPV_ARGS(&Compiler));
        }

        EShaderSourceLanguage GetLanguage() const override { return EShaderSourceLanguage::HLSL; }

        FShaderCompileOutput Compile(const FShaderCompileRequest& Request, const FString& PhysicalPath) override
        {
            FShaderCompileOutput Out;
            Out.Language = EShaderSourceLanguage::HLSL;

            if (!Utils || !Compiler)
            {
                Out.ErrorMessage = "DXC COM 实例初始化失败。";
                return Out;
            }

            const FString Source = ReadTextFileUtf8(PhysicalPath);
            if (Source.empty())
            {
                Out.ErrorMessage = "无法读取 Shader 文件: " + PhysicalPath;
                return Out;
            }

            DxcBuffer SourceBuf{};
            SourceBuf.Ptr = Source.data();
            SourceBuf.Size = Source.size();
            SourceBuf.Encoding = DXC_CP_UTF8;

            const std::wstring WEntry = Utf8ToWide(Request.EntryPoint);
            const std::wstring WProfile = ToDxcTargetProfile(Request.Frequency);
            const std::wstring WSourceName = Utf8ToWide(PhysicalPath);

            TArray<std::wstring> OwnedArgs;
            OwnedArgs.push_back(WSourceName);
            OwnedArgs.push_back(L"-E"); OwnedArgs.push_back(WEntry);
            OwnedArgs.push_back(L"-T"); OwnedArgs.push_back(WProfile);
            OwnedArgs.push_back(L"-spirv");
            OwnedArgs.push_back(L"-fspv-target-env=vulkan1.3");
            OwnedArgs.push_back(L"-fvk-use-scalar-layout"); // Unified scalar layout contract (HLSL + Slang)
            OwnedArgs.push_back(L"-O3");
            if (Request.bGenerateDebugInfo)
            {
                OwnedArgs.push_back(L"-Zi");
            }
            for (const auto& Def : Request.Defines)
            {
                OwnedArgs.push_back(L"-D" + Utf8ToWide(Def.Name + "=" + Def.Value));
            }

            TArray<LPCWSTR> Args;
            Args.reserve(OwnedArgs.size());
            for (const auto& S : OwnedArgs) Args.push_back(S.c_str());

            FUnicornDxcIncludeHandler IncludeHandler(Utils.Get(), Manager, Out.IncludedPhysicalPaths);
            ComPtr<IDxcResult> Result;
            const HRESULT Hr = Compiler->Compile(
                &SourceBuf, Args.data(), static_cast<UINT32>(Args.size()),
                &IncludeHandler, IID_PPV_ARGS(&Result));

            if (FAILED(Hr) || !Result)
            {
                Out.ErrorMessage = "DXC Compile 调用失败。";
                return Out;
            }

            ComPtr<IDxcBlobUtf8> Errors;
            Result->GetOutput(DXC_OUT_ERRORS, IID_PPV_ARGS(&Errors), nullptr);

            HRESULT Status = S_OK;
            Result->GetStatus(&Status);
            if (FAILED(Status))
            {
                Out.ErrorMessage = (Errors && Errors->GetStringLength() > 0)
                    ? FString(Errors->GetStringPointer(), Errors->GetStringLength())
                    : "DXC 编译失败（无详细诊断输出）。";
                return Out;
            }

            ComPtr<IDxcBlob> SpirvBlob;
            Result->GetOutput(DXC_OUT_OBJECT, IID_PPV_ARGS(&SpirvBlob), nullptr);
            if (!SpirvBlob || SpirvBlob->GetBufferSize() == 0)
            {
                Out.ErrorMessage = "DXC 未产出 SPIR-V 字节码。";
                return Out;
            }

            Out.SpirvBytes.resize(SpirvBlob->GetBufferSize());
            std::memcpy(Out.SpirvBytes.data(), SpirvBlob->GetBufferPointer(), SpirvBlob->GetBufferSize());
            Out.bSuccess = true;
            return Out;
        }

    private:
        FShaderCompilerManager* Manager = nullptr;
        ComPtr<IDxcUtils> Utils;
        ComPtr<IDxcCompiler3> Compiler;
    };
#else
    FString ExpandVirtualIncludesForCli(
        const FString& PhysicalPath,
        FShaderCompilerManager* Manager,
        std::unordered_set<FString>& Visited,
        TArray<FString>& OutTrackedPaths)
    {
        std::error_code Ec;
        const FString Canon = std::filesystem::weakly_canonical(ToFsPath(PhysicalPath), Ec).generic_string();
        const FString Key = Ec ? PhysicalPath : Canon;
        if (!Visited.insert(Key).second)
        {
            return {};
        }
        const FString Content = ReadTextFileUtf8(PhysicalPath);
        if (Content.empty())
        {
            return {};
        }
        std::istringstream In(Content);
        std::ostringstream Out;
        Out << "#line 1 \"" << PhysicalPath << "\"\n";
        FString Line;
        size_t LineNo = 1;
        while (std::getline(In, Line))
        {
            ++LineNo;
            if (!Line.empty() && Line.back() == '\r') Line.pop_back();
            const size_t IncPos = Line.find("#include");
            if (IncPos != FString::npos)
            {
                const size_t Q1 = Line.find('"', IncPos);
                const size_t Q2 = (Q1 != FString::npos) ? Line.find('"', Q1 + 1) : FString::npos;
                if (Q1 != FString::npos && Q2 != FString::npos && Q2 > Q1 + 1)
                {
                    const FString IncPath = Line.substr(Q1 + 1, Q2 - Q1 - 1);
                    if (!IncPath.empty() && IncPath[0] == '/')
                    {
                        FString Resolved;
                        if (Manager && Manager->ResolveVirtualPath(IncPath, Resolved))
                        {
                            OutTrackedPaths.push_back(Resolved);
                            Out << ExpandVirtualIncludesForCli(Resolved, Manager, Visited, OutTrackedPaths) << "\n";
                            Out << "#line " << LineNo << " \"" << PhysicalPath << "\"\n";
                            continue;
                        }
                    }
                }
            }
            Out << Line << "\n";
        }
        return Out.str();
    }

    FString FindPosixShaderTool(const char* ToolName, const char* ExtraSdkEnv = nullptr)
    {
        const char* EnvVulkan = std::getenv("VULKAN_SDK");
        if (EnvVulkan)
        {
            const FString Cand = FString(EnvVulkan) + "/bin/" + ToolName;
            if (std::filesystem::exists(ToFsPath(Cand))) return Cand;
        }
        if (ExtraSdkEnv)
        {
            const char* EnvExtra = std::getenv(ExtraSdkEnv);
            if (EnvExtra)
            {
                const FString Cand = FString(EnvExtra) + "/bin/" + ToolName;
                if (std::filesystem::exists(ToFsPath(Cand))) return Cand;
            }
        }
        return ToolName; // fallback to PATH
    }

    class FDxcShaderCompiler final : public IShaderCompiler
    {
    public:
        explicit FDxcShaderCompiler(FShaderCompilerManager* InManager) : Manager(InManager) {}

        EShaderSourceLanguage GetLanguage() const override { return EShaderSourceLanguage::HLSL; }

        FShaderCompileOutput Compile(const FShaderCompileRequest& Request, const FString& PhysicalPath) override
        {
            FShaderCompileOutput Out;
            Out.Language = EShaderSourceLanguage::HLSL;

            static std::atomic<uint64> TempSeq{ 0 };
            const uint64 Hash = HashString64(PhysicalPath + "|" + Request.EntryPoint);
            const uint64 TidHash = static_cast<uint64>(std::hash<std::thread::id>{}(std::this_thread::get_id()));
            const uint64 Seq = TempSeq.fetch_add(1, std::memory_order_relaxed);
            char BaseBuf[128]{};
            std::snprintf(BaseBuf, sizeof(BaseBuf), "unicorn_dxc_%016llx_%016llx_%llu",
                static_cast<unsigned long long>(Hash), static_cast<unsigned long long>(TidHash), static_cast<unsigned long long>(Seq));
            const std::filesystem::path TempSrc = std::filesystem::temp_directory_path() / (FString(BaseBuf) + ".hlsl");
            const std::filesystem::path TempSpv = std::filesystem::temp_directory_path() / (FString(BaseBuf) + ".spv");

            std::unordered_set<FString> Visited;
            const FString Expanded = ExpandVirtualIncludesForCli(PhysicalPath, Manager, Visited, Out.IncludedPhysicalPaths);
            if (Expanded.empty())
            {
                Out.ErrorMessage = "无法读取或展开 Shader 文件: " + PhysicalPath;
                return Out;
            }
            {
                std::ofstream SrcOut(TempSrc, std::ios::binary);
                SrcOut.write(Expanded.data(), static_cast<std::streamsize>(Expanded.size()));
            }

            const FString DxcExe = FindPosixShaderTool("dxc");
            TArray<FString> Args = {
                TempSrc.string(),
                "-E", Request.EntryPoint,
                "-T", ToDxcTargetProfileUtf8(Request.Frequency),
                "-spirv",
                "-fspv-target-env=vulkan1.3",
                "-fvk-use-scalar-layout",
                Request.bGenerateDebugInfo ? "-Od" : "-O3"
            };
            for (const auto& Dir : Manager->GetAllPhysicalShaderDirs())
            {
                Args.push_back("-I");
                Args.push_back(Dir);
            }
            for (const auto& Def : Request.Defines)
            {
                Args.push_back("-D" + Def.Name + "=" + Def.Value);
            }
            Args.push_back("-Fo");
            Args.push_back(TempSpv.string());

            const int Ret = SpawnProcessSync(DxcExe, Args);
            std::error_code Ec;
            std::filesystem::remove(TempSrc, Ec);
            if (Ret != 0 || !std::filesystem::exists(TempSpv))
            {
                std::filesystem::remove(TempSpv, Ec);
                Out.ErrorMessage = "POSIX dxc CLI 编译失败: " + PhysicalPath;
                return Out;
            }

            std::ifstream File(TempSpv, std::ios::binary | std::ios::ate);
            const auto Size = static_cast<size_t>(File.tellg());
            File.seekg(0, std::ios::beg);
            Out.SpirvBytes.resize(Size);
            File.read(reinterpret_cast<char*>(Out.SpirvBytes.data()), Size);
            File.close();
            std::filesystem::remove(TempSpv, Ec);
            Out.bSuccess = !Out.SpirvBytes.empty();
            return Out;
        }

    private:
        FShaderCompilerManager* Manager = nullptr;
    };
#endif

    // ========================================================================
    // Slang Backend (Thread-safe temp files + cross-platform extension routing)
    // ========================================================================
    class FSlangShaderCompiler final : public IShaderCompiler
    {
    public:
        explicit FSlangShaderCompiler(FShaderCompilerManager* InManager) : Manager(InManager) {}

        EShaderSourceLanguage GetLanguage() const override { return EShaderSourceLanguage::Slang; }

        FShaderCompileOutput Compile(const FShaderCompileRequest& Request, const FString& PhysicalPath) override
        {
            FShaderCompileOutput Out;
            Out.Language = EShaderSourceLanguage::Slang;

#if defined(UNICORN_HAS_SLANG_HEADER)
            if (TryCompileInProcess(Request, PhysicalPath, Out))
            {
                return Out;
            }
#endif

#ifdef _WIN32
            const char* SlangName = "slangc.exe";
            FString SlangExe;
            const char* EnvVulkan = std::getenv("VULKAN_SDK");
            if (EnvVulkan)
            {
                const FString Cand = FString(EnvVulkan) + "/Bin/" + SlangName;
                if (std::filesystem::exists(ToFsPath(Cand))) SlangExe = Cand;
            }
            if (SlangExe.empty())
            {
                const char* EnvSlang = std::getenv("SLANG_SDK");
                if (EnvSlang)
                {
                    const FString Cand = FString(EnvSlang) + "/bin/" + SlangName;
                    if (std::filesystem::exists(ToFsPath(Cand))) SlangExe = Cand;
                }
            }
            if (SlangExe.empty())
            {
                Out.ErrorMessage = "当前环境未检测到 slangc（Vulkan SDK 1.3.296+ 自带 Slang，或可设置 SLANG_SDK 环境变量）。";
                return Out;
            }
#else
            const FString SlangExe = FindPosixShaderTool("slangc", "SLANG_SDK");
#endif

            static std::atomic<uint64> TempSeq{ 0 };
            const uint64 Hash = HashString64(PhysicalPath + "|" + Request.EntryPoint);
            const uint64 TidHash = static_cast<uint64>(std::hash<std::thread::id>{}(std::this_thread::get_id()));
            const uint64 Seq = TempSeq.fetch_add(1, std::memory_order_relaxed);
            char NameBuf[128]{};
            std::snprintf(NameBuf, sizeof(NameBuf), "unicorn_slang_%016llx_%016llx_%llu.spv",
                static_cast<unsigned long long>(Hash),
                static_cast<unsigned long long>(TidHash),
                static_cast<unsigned long long>(Seq));
            const std::filesystem::path TempSpv = std::filesystem::temp_directory_path() / NameBuf;
            const std::filesystem::path TempDep = std::filesystem::temp_directory_path() / (FString(NameBuf) + ".d");

            TArray<FString> Args = {
                PhysicalPath,
                "-target", "spirv",
                "-profile", "spirv_1_6",
                "-entry", Request.EntryPoint,
                "-fvk-use-scalar-layout",
                "-fvk-use-entrypoint-name",
                "-depfile", TempDep.string()
            };
            for (const auto& Dir : Manager->GetAllPhysicalShaderDirs())
            {
                Args.push_back("-I");
                Args.push_back(Dir);
            }
            for (const auto& Def : Request.Defines)
            {
                Args.push_back("-D" + Def.Name + "=" + Def.Value);
            }
            Args.push_back("-o");
            Args.push_back(TempSpv.string());

            const int Ret = SpawnProcessSync(SlangExe, Args);
            ParseDepFileInto(TempDep, Out.IncludedPhysicalPaths);
            {
                std::error_code DepEc;
                std::filesystem::remove(TempDep, DepEc);
            }
            if (Ret != 0 || !std::filesystem::exists(TempSpv))
            {
                std::error_code Ec;
                std::filesystem::remove(TempSpv, Ec);
                Out.ErrorMessage = "slangc 编译失败: " + PhysicalPath;
                return Out;
            }

            std::ifstream File(TempSpv, std::ios::binary | std::ios::ate);
            const auto Size = static_cast<size_t>(File.tellg());
            File.seekg(0, std::ios::beg);
            Out.SpirvBytes.resize(Size);
            File.read(reinterpret_cast<char*>(Out.SpirvBytes.data()), Size);
            File.close();
            std::error_code Ec;
            std::filesystem::remove(TempSpv, Ec);

            Out.bSuccess = !Out.SpirvBytes.empty();
            return Out;
        }

    private:
        FShaderCompilerManager* Manager = nullptr;

#if defined(UNICORN_HAS_SLANG_HEADER)
        using PFN_slang_createGlobalSession = SlangResult(*)(SlangInt, slang::IGlobalSession**);

        static PFN_slang_createGlobalSession LoadSlangEntryPoint()
        {
            static std::once_flag Once;
            static PFN_slang_createGlobalSession Fn = nullptr;
            std::call_once(Once, []() {
#ifdef _WIN32
                TArray<FString> Candidates;
                if (const char* EnvVulkan = std::getenv("VULKAN_SDK"))
                {
                    Candidates.push_back(FString(EnvVulkan) + "/Bin/slang.dll");
                }
                if (const char* EnvSlang = std::getenv("SLANG_SDK"))
                {
                    Candidates.push_back(FString(EnvSlang) + "/bin/slang.dll");
                }
#ifdef UNICORN_VULKAN_SDK_DIR
                Candidates.push_back(FString(UNICORN_VULKAN_SDK_DIR) + "/Bin/slang.dll");
#endif
                Candidates.push_back("slang.dll");

                for (const auto& Cand : Candidates)
                {
                    const std::wstring WPath = Utf8ToWide(Cand);
                    HMODULE Mod = LoadLibraryExW(WPath.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
                    if (!Mod) Mod = LoadLibraryW(WPath.c_str());
                    if (Mod)
                    {
                        Fn = reinterpret_cast<PFN_slang_createGlobalSession>(
                            GetProcAddress(Mod, "slang_createGlobalSession"));
                        if (Fn)
                        {
                            UNICORN_LOG(LogShader, Display, "已加载进程内 Slang API: %s", Cand.c_str());
                            return;
                        }
                    }
                }
                UNICORN_LOG(LogShader, Warning, "未加载到进程内 slang.dll，回退至 slangc CLI 编译");
#else
                TArray<FString> Candidates;
                if (const char* EnvSlang = std::getenv("SLANG_SDK"))
                {
                    Candidates.push_back(FString(EnvSlang) + "/lib/libslang.so");
                }
                if (const char* EnvVulkan = std::getenv("VULKAN_SDK"))
                {
                    Candidates.push_back(FString(EnvVulkan) + "/lib/libslang.so");
                }
                Candidates.push_back("libslang.so");
                Candidates.push_back("libslang.so.0");
                for (const auto& Cand : Candidates)
                {
                    void* Handle = dlopen(Cand.c_str(), RTLD_LAZY | RTLD_LOCAL);
                    if (Handle)
                    {
                        Fn = reinterpret_cast<PFN_slang_createGlobalSession>(
                            dlsym(Handle, "slang_createGlobalSession"));
                        if (Fn)
                        {
                            UNICORN_LOG(LogShader, Display, "已加载进程内 Slang API: %s", Cand.c_str());
                            return;
                        }
                    }
                }
                UNICORN_LOG(LogShader, Warning, "未加载到进程内 libslang.so，回退至 slangc CLI 编译");
#endif
            });
            return Fn;
        }

        bool TryCompileInProcess(const FShaderCompileRequest& Request, const FString& PhysicalPath, FShaderCompileOutput& Out)
        {
            PFN_slang_createGlobalSession CreateFn = LoadSlangEntryPoint();
            if (!CreateFn)
            {
                return false;
            }

            static std::mutex SlangMutex;
            std::lock_guard Lock(SlangMutex);

            static Slang::ComPtr<slang::IGlobalSession> GlobalSession;
            if (!GlobalSession)
            {
                if (SLANG_FAILED(CreateFn(SLANG_API_VERSION, GlobalSession.writeRef())) || !GlobalSession)
                {
                    return false;
                }
            }

            slang::TargetDesc Target{};
            Target.format = SLANG_SPIRV;
            Target.profile = GlobalSession->findProfile("spirv_1_6");

            const TArray<FString> SearchDirs = Manager->GetAllPhysicalShaderDirs();
            TArray<const char*> SearchPathPtrs;
            SearchPathPtrs.reserve(SearchDirs.size());
            for (const auto& D : SearchDirs)
            {
                SearchPathPtrs.push_back(D.c_str());
            }

            TArray<slang::PreprocessorMacroDesc> Macros;
            Macros.reserve(Request.Defines.size());
            for (const auto& Def : Request.Defines)
            {
                Macros.push_back({ Def.Name.c_str(), Def.Value.c_str() });
            }

            slang::CompilerOptionEntry Opts[3]{};
            Opts[0].name = slang::CompilerOptionName::EmitSpirvDirectly;
            Opts[0].value.kind = slang::CompilerOptionValueKind::Int;
            Opts[0].value.intValue0 = 1;
            Opts[1].name = slang::CompilerOptionName::VulkanUseEntryPointName;
            Opts[1].value.kind = slang::CompilerOptionValueKind::Int;
            Opts[1].value.intValue0 = 1;
            Opts[2].name = slang::CompilerOptionName::GLSLForceScalarLayout;
            Opts[2].value.kind = slang::CompilerOptionValueKind::Int;
            Opts[2].value.intValue0 = 1;

            slang::SessionDesc SessionDesc{};
            SessionDesc.targets = &Target;
            SessionDesc.targetCount = 1;
            SessionDesc.defaultMatrixLayoutMode = SLANG_MATRIX_LAYOUT_COLUMN_MAJOR;
            SessionDesc.searchPaths = SearchPathPtrs.empty() ? nullptr : SearchPathPtrs.data();
            SessionDesc.searchPathCount = static_cast<SlangInt>(SearchPathPtrs.size());
            SessionDesc.preprocessorMacros = Macros.empty() ? nullptr : Macros.data();
            SessionDesc.preprocessorMacroCount = static_cast<SlangInt>(Macros.size());
            SessionDesc.compilerOptionEntries = Opts;
            SessionDesc.compilerOptionEntryCount = 3;

            Slang::ComPtr<slang::ISession> Session;
            if (SLANG_FAILED(GlobalSession->createSession(SessionDesc, Session.writeRef())) || !Session)
            {
                return false;
            }

            const FString SourceCode = ReadTextFileUtf8(PhysicalPath);
            if (SourceCode.empty())
            {
                return false;
            }

            const FString ModuleName = ToFsPath(PhysicalPath).stem().string();
            Slang::ComPtr<slang::IBlob> Diag;
            slang::IModule* Module = Session->loadModuleFromSourceString(
                ModuleName.c_str(), PhysicalPath.c_str(), SourceCode.c_str(), Diag.writeRef());
            if (!Module)
            {
                if (Diag && Diag->getBufferSize() > 0)
                {
                    Out.ErrorMessage = FString(static_cast<const char*>(Diag->getBufferPointer()), Diag->getBufferSize());
                }
                return false;
            }

            Slang::ComPtr<slang::IEntryPoint> EntryPoint;
            if (SLANG_FAILED(Module->findEntryPointByName(Request.EntryPoint.c_str(), EntryPoint.writeRef())) || !EntryPoint)
            {
                return false;
            }

            slang::IComponentType* Components[2] = { Module, EntryPoint.get() };
            Slang::ComPtr<slang::IComponentType> Program;
            if (SLANG_FAILED(Session->createCompositeComponentType(Components, 2, Program.writeRef(), Diag.writeRef())) || !Program)
            {
                return false;
            }

            Slang::ComPtr<slang::IComponentType> Linked;
            if (SLANG_FAILED(Program->link(Linked.writeRef(), Diag.writeRef())) || !Linked)
            {
                return false;
            }

            Slang::ComPtr<slang::IBlob> SpirvBlob;
            if (SLANG_FAILED(Linked->getEntryPointCode(0, 0, SpirvBlob.writeRef(), Diag.writeRef())) || !SpirvBlob || SpirvBlob->getBufferSize() == 0)
            {
                return false;
            }

            const uint8* Bytes = static_cast<const uint8*>(SpirvBlob->getBufferPointer());
            Out.SpirvBytes.assign(Bytes, Bytes + SpirvBlob->getBufferSize());
            Out.bSuccess = true;
            return true;
        }
#endif
    };
}

// ============================================================================
// FShaderCompilerManager
// ============================================================================
FShaderCompilerManager& FShaderCompilerManager::Get()
{
    static FShaderCompilerManager Instance;
    return Instance;
}

FShaderCompilerManager::FShaderCompilerManager()
    : DxcCompiler(std::make_unique<FDxcShaderCompiler>(this))
    , SlangCompiler(std::make_unique<FSlangShaderCompiler>(this))
{
}

void FShaderCompilerManager::InitializeDefaultMappings()
{
    const std::filesystem::path Root(FPaths::ProjectDir());
    auto MountSubModuleShaders = [this](const FString& VirtualBase, const std::filesystem::path& ScanRoot) {
        if (!std::filesystem::exists(ScanRoot)) return;
        for (const auto& Entry : std::filesystem::recursive_directory_iterator(ScanRoot))
        {
            if (Entry.is_directory() && Entry.path().filename() == "Shaders")
            {
                const auto Rel = std::filesystem::relative(Entry.path().parent_path(), ScanRoot);
                FString RelStr = Rel.generic_string();
                if (RelStr == ".") RelStr.clear();
                FString Prefix = VirtualBase;
                if (!RelStr.empty()) Prefix += "/" + RelStr;
                Prefix += "/";
                RegisterVirtualPath(Prefix, Entry.path().generic_string() + "/");
            }
        }
    };

    // Unified shader virtual path mounting (matches architecture doc Section 4.5)
    MountSubModuleShaders("/RenderCore", Root / "Source/Runtime/RenderCore");
    MountSubModuleShaders("/AssetCore",  Root / "Source/Runtime/AssetCore");
    MountSubModuleShaders("/Features",   Root / "Source/Runtime/Renderer/Features");
    MountSubModuleShaders("/Editor",     Root / "Source/Editor/UnicornEditor");

    const auto EngineCommon = Root / "Source/Runtime/Renderer/Common/Shaders";
    if (std::filesystem::exists(EngineCommon))
    {
        RegisterVirtualPath("/Engine/Common/", EngineCommon.generic_string() + "/");
    }
}

void FShaderCompilerManager::RegisterVirtualPath(const FString& VirtualPrefix, const FString& PhysicalDirectory)
{
    std::unique_lock Lock(MappingMutex);
    VirtualMappings[VirtualPrefix] = PhysicalDirectory;
    UNICORN_LOG(LogShader, Display, "挂载 Shader 虚拟路径: %s -> %s", VirtualPrefix.c_str(), PhysicalDirectory.c_str());
}

bool FShaderCompilerManager::ResolveVirtualPath(const FString& VirtualPath, FString& OutPhysicalPath) const
{
    std::shared_lock Lock(MappingMutex);
    for (const auto& [Prefix, PhysDir] : VirtualMappings)
    {
        if (VirtualPath.starts_with(Prefix))
        {
            OutPhysicalPath = PhysDir + VirtualPath.substr(Prefix.size());
            return true;
        }
    }
    return false;
}

TArray<FString> FShaderCompilerManager::GetAllPhysicalShaderDirs() const
{
    std::shared_lock Lock(MappingMutex);
    TArray<FString> Out;
    for (const auto& [Prefix, PhysDir] : VirtualMappings)
    {
        Out.push_back(PhysDir);
    }
    return Out;
}

bool FShaderCompilerManager::ReflectSpirv(TSpan<const uint8> SpirvBytes, FShaderReflectionData& OutReflection)
{
    if (SpirvBytes.size() < 4 || (SpirvBytes.size() % 4) != 0)
    {
        return false;
    }

    try
    {
        const uint32* Words = reinterpret_cast<const uint32*>(SpirvBytes.data());
        spirv_cross::CompilerReflection Reflect(Words, SpirvBytes.size() / 4);
        const auto Resources = Reflect.get_shader_resources();

        auto Collect = [&](const auto& List, const char* TypeLabel) {
            for (const auto& Res : List)
            {
                FShaderReflectionBinding B;
                B.Set = Reflect.get_decoration(Res.id, spv::DecorationDescriptorSet);
                B.Binding = Reflect.get_decoration(Res.id, spv::DecorationBinding);
                B.Name = Res.name;
                B.TypeName = TypeLabel;
                if (B.Set < 32u)
                {
                    OutReflection.DescriptorSetMask |= (1u << B.Set);
                }
                OutReflection.Bindings.push_back(std::move(B));
            }
        };

        OutReflection.DescriptorSetMask = 0u;
        Collect(Resources.separate_images, "Texture");
        Collect(Resources.separate_samplers, "Sampler");
        Collect(Resources.sampled_images, "CombinedImageSampler");
        Collect(Resources.storage_images, "RWTexture");
        Collect(Resources.storage_buffers, "StorageBuffer");
        Collect(Resources.uniform_buffers, "UniformBuffer");
        Collect(Resources.acceleration_structures, "AccelerationStructure");

        if (!Resources.push_constant_buffers.empty())
        {
            const auto& PC = Resources.push_constant_buffers[0];
            const auto& Type = Reflect.get_type(PC.base_type_id);
            OutReflection.PushConstantSizeBytes = static_cast<uint32>(Reflect.get_declared_struct_size(Type));
        }
        return true;
    }
    catch (const std::exception& Ex)
    {
        UNICORN_LOG(LogShader, Warning, "SPIRV-Cross 反射异常: %s", Ex.what());
        return false;
    }
}

bool FShaderCompilerManager::ValidatePushConstantSizeBytes(
    const FShaderReflectionData& Refl,
    uint32 CppStructBytes,
    FStringView DebugName)
{
    if (Refl.PushConstantSizeBytes == 0u)
    {
        return true;
    }
    if (CppStructBytes != Refl.PushConstantSizeBytes)
    {
        UNICORN_LOG(LogShader, Warning,
            "PushConstant 尺寸校验不一致 [%.*s]: C++=%uB, SPIR-V=%uB",
            static_cast<int>(DebugName.size()), DebugName.data(),
            CppStructBytes, Refl.PushConstantSizeBytes);
        return false;
    }
    return true;
}

FString FShaderCompilerManager::ComputePrecompiledSpirvFilename(const FShaderCompileRequest& Request)
{
    uint64 Key = HashString64(Request.VirtualPath);
    Key = HashFNV1a64("\0", 1, Key);
    Key = HashString64(Request.EntryPoint, Key);
    const uint8 FreqByte = static_cast<uint8>(Request.Frequency);
    Key = HashFNV1a64(&FreqByte, 1, Key);

    TArray<FShaderDefine> SortedDefines = Request.Defines;
    std::sort(SortedDefines.begin(), SortedDefines.end(), [](const FShaderDefine& A, const FShaderDefine& B) {
        return (A.Name != B.Name) ? (A.Name < B.Name) : (A.Value < B.Value);
    });
    for (const auto& D : SortedDefines)
    {
        Key = HashString64(D.Name, Key);
        Key = HashFNV1a64("=", 1, Key);
        Key = HashString64(D.Value, Key);
        Key = HashFNV1a64(";", 1, Key);
    }

    FString Stem = ToFsPath(Request.VirtualPath).stem().string();
    for (char& C : Stem)
    {
        if (!std::isalnum(static_cast<unsigned char>(C)) && C != '_' && C != '-') C = '_';
    }
    char Hex[17]{};
    std::snprintf(Hex, sizeof(Hex), "%016llx", static_cast<unsigned long long>(Key));
    return Stem + "_" + Request.EntryPoint + "_" + Hex + ".spv";
}

uint32 FShaderCompilerManager::ExportCachedSpirvToDir(const FString& OutDir) const
{
    std::error_code Ec;
    const std::filesystem::path SrcDir = ToFsPath(FPaths::ShaderCacheDir() + "/Precompiled");
    const std::filesystem::path DstDir = ToFsPath(OutDir);
    std::filesystem::create_directories(DstDir, Ec);
    if (!std::filesystem::exists(SrcDir, Ec))
    {
        return 0;
    }

    uint32 Count = 0;
    for (const auto& Entry : std::filesystem::directory_iterator(SrcDir, Ec))
    {
        if (Entry.is_regular_file(Ec) && Entry.path().extension() == ".spv")
        {
            std::filesystem::copy_file(
                Entry.path(),
                DstDir / Entry.path().filename(),
                std::filesystem::copy_options::overwrite_existing,
                Ec);
            if (!Ec) ++Count;
        }
    }
    return Count;
}

uint32 FShaderCompilerManager::PrecompilePipelineShadersToDir(const FString& OutDir)
{
    // Export any already-compiled sidecar SPIR-V files directly to OutDir.
    // Note: callers exporting from an active dev tree can run a quick smoke pass to warm new shaders.
    return ExportCachedSpirvToDir(OutDir);
}

FShaderCompileOutput FShaderCompilerManager::CompileShader(const FShaderCompileRequest& Request)
{
    FShaderCompileOutput Out;

    // 1. Check offline precompiled SPIR-V first (enables standalone packaged builds without Source/ or Vulkan SDK)
    const FString PrecompName = ComputePrecompiledSpirvFilename(Request);
    const std::filesystem::path PrecompPath = ToFsPath(FPaths::PrecompiledShadersDir() + "/" + PrecompName);
    std::error_code Ec;
    if (std::filesystem::exists(PrecompPath, Ec))
    {
        std::ifstream In(PrecompPath, std::ios::binary | std::ios::ate);
        if (In.is_open())
        {
            const auto Size = static_cast<size_t>(In.tellg());
            if (Size >= 4 && (Size % 4) == 0)
            {
                In.seekg(0, std::ios::beg);
                Out.SpirvBytes.resize(Size);
                In.read(reinterpret_cast<char*>(Out.SpirvBytes.data()), Size);
                Out.Language = (GetLowerExtension(Request.VirtualPath) == ".slang")
                    ? EShaderSourceLanguage::Slang
                    : EShaderSourceLanguage::HLSL;
                ReflectSpirv(Out.SpirvBytes, Out.Reflection);
                Out.bSuccess = true;
                UNICORN_LOG(LogShader, Display, "加载预编译 SPIR-V [%s:%s] (%zu 字节, 绑定=%zu, PushConst=%uB)",
                    Request.VirtualPath.c_str(), Request.EntryPoint.c_str(),
                    Out.SpirvBytes.size(), Out.Reflection.Bindings.size(), Out.Reflection.PushConstantSizeBytes);
                return Out;
            }
        }
    }

    FString PhysicalPath;
    if (!ResolveVirtualPath(Request.VirtualPath, PhysicalPath))
    {
        Out.ErrorMessage = "无法解析 Shader 虚拟路径: " + Request.VirtualPath;
        UNICORN_LOG(LogShader, Error, "%s", Out.ErrorMessage.c_str());
        return Out;
    }

    auto ExportSidecar = [&](const FShaderCompileOutput& Compiled) {
        if (!Compiled.bSuccess || Compiled.SpirvBytes.empty() || FPaths::IsPackagedBuild()) return;
        std::error_code SideEc;
        const std::filesystem::path SideDir = ToFsPath(FPaths::ShaderCacheDir() + "/Precompiled");
        std::filesystem::create_directories(SideDir, SideEc);
        const std::filesystem::path SidePath = SideDir / PrecompName;
        if (!std::filesystem::exists(SidePath, SideEc))
        {
            std::ofstream SideOut(SidePath, std::ios::binary | std::ios::trunc);
            if (SideOut.is_open())
            {
                SideOut.write(reinterpret_cast<const char*>(Compiled.SpirvBytes.data()), Compiled.SpirvBytes.size());
            }
        }
    };

    const FString CachePath = ComputeShaderCachePath(Request);
    if (TryLoadShaderCache(CachePath, Out))
    {
        ExportSidecar(Out);
        UNICORN_LOG(LogShader, Display, "命中 Shader 缓存 [%s:%s] (%s -> SPIR-V %zu 字节, 绑定=%zu, PushConst=%uB)",
            Request.VirtualPath.c_str(), Request.EntryPoint.c_str(),
            (Out.Language == EShaderSourceLanguage::Slang) ? "Slang" : "HLSL/DXC",
            Out.SpirvBytes.size(), Out.Reflection.Bindings.size(), Out.Reflection.PushConstantSizeBytes);
        return Out;
    }

    const FString Ext = GetLowerExtension(PhysicalPath);
    IShaderCompiler* Backend = (Ext == ".slang") ? SlangCompiler.get() : DxcCompiler.get();

    Out = Backend->Compile(Request, PhysicalPath);
    if (!Out.bSuccess)
    {
        UNICORN_LOG(LogShader, Error, "编译失败 [%s:%s]: %s",
            Request.VirtualPath.c_str(), Request.EntryPoint.c_str(), Out.ErrorMessage.c_str());
        return Out;
    }

    // Unified reflection口径 via SPIRV-Cross regardless of HLSL or Slang source
    ReflectSpirv(Out.SpirvBytes, Out.Reflection);
    SaveShaderCache(CachePath, PhysicalPath, Out);
    ExportSidecar(Out);

    UNICORN_LOG(LogShader, Display, "编译成功并缓存 [%s:%s] (%s -> SPIR-V %zu 字节, 绑定=%zu, PushConst=%uB)",
        Request.VirtualPath.c_str(), Request.EntryPoint.c_str(),
        (Out.Language == EShaderSourceLanguage::Slang) ? "Slang" : "HLSL/DXC",
        Out.SpirvBytes.size(), Out.Reflection.Bindings.size(), Out.Reflection.PushConstantSizeBytes);
    return Out;
}

FShaderCompileOutput FShaderCompilerManager::CompilePermutation(const FShaderCompileRequest& BaseRequest, const FShaderPermutationKey& Key)
{
    char KeyBuf[256]{};
    std::snprintf(KeyBuf, sizeof(KeyBuf), "%s|%s|%u|%016llx",
        BaseRequest.VirtualPath.c_str(),
        BaseRequest.EntryPoint.c_str(),
        static_cast<uint32>(BaseRequest.Frequency),
        static_cast<unsigned long long>(Key.GetHash()));
    const FString MemKey(KeyBuf);

    {
        std::lock_guard<std::mutex> Lock(PermutationCacheMutex);
        auto It = PermutationCache.find(MemKey);
        if (It != PermutationCache.end())
        {
            return It->second;
        }
    }

    FShaderCompileRequest Req = BaseRequest;
    const TArray<FShaderDefine> PermDefines = Key.ToDefines();
    Req.Defines.insert(Req.Defines.end(), PermDefines.begin(), PermDefines.end());
    FShaderCompileOutput Out = CompileShader(Req);
    if (Out.bSuccess)
    {
        std::lock_guard<std::mutex> Lock(PermutationCacheMutex);
        PermutationCache[MemKey] = Out;
    }
    return Out;
}
