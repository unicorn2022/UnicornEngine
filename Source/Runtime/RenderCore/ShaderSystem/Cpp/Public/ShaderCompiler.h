#pragma once

#include "RHIDefinitions.h"
#include "Logging/LogMacros.h"

DECLARE_LOG_CATEGORY_EXTERN(LogShader, Log);

enum class EShaderSourceLanguage : uint8
{
    HLSL = 0, // .usf / .ush / .hlsl (primary core pipeline via DXC)
    Slang     // .slang (first-class extension via libslang / slangc)
};

struct FShaderDefine
{
    FString Name;
    FString Value;
};

struct FShaderReflectionBinding
{
    uint32 Set = 0;
    uint32 Binding = 0;
    FString Name;
    FString TypeName;
};

struct FShaderReflectionData
{
    uint32 PushConstantSizeBytes = 0;
    uint32 DescriptorSetMask = 0;
    TArray<FShaderReflectionBinding> Bindings;
    uint32 ThreadGroupSizeX = 0;
    uint32 ThreadGroupSizeY = 0;
    uint32 ThreadGroupSizeZ = 0;
};

struct FShaderPermutationKey
{
    TMap<FString, uint32> Values;

    void SetValue(FStringView Name, uint32 Val)
    {
        Values[FString(Name)] = Val;
    }

    void SetBool(FStringView Name, bool bEnabled)
    {
        SetValue(Name, bEnabled ? 1u : 0u);
    }

    uint64 GetHash() const
    {
        TArray<std::pair<FString, uint32>> Sorted(Values.begin(), Values.end());
        std::sort(Sorted.begin(), Sorted.end(), [](const auto& A, const auto& B) {
            return A.first < B.first;
        });
        uint64 H = 14695981039346656037ull;
        auto Mix = [&H](const void* Data, size_t Len) {
            const uint8* B = static_cast<const uint8*>(Data);
            for (size_t i = 0; i < Len; ++i)
            {
                H ^= static_cast<uint64>(B[i]);
                H *= 1099511628211ull;
            }
        };
        for (const auto& [K, V] : Sorted)
        {
            Mix(K.data(), K.size());
            const char Eq = '=';
            Mix(&Eq, 1);
            Mix(&V, sizeof(V));
        }
        return H;
    }

    TArray<FShaderDefine> ToDefines() const
    {
        TArray<FShaderDefine> Out;
        Out.reserve(Values.size());
        for (const auto& [K, V] : Values)
        {
            Out.push_back({ K, std::to_string(V) });
        }
        return Out;
    }
};

struct FShaderCompileRequest
{
    FString VirtualPath;                // e.g. "/RenderCore/Common/M1TestCube.usf"
    FString EntryPoint = "MainVS";
    EShaderFrequency Frequency = EShaderFrequency::Vertex;
    TArray<FShaderDefine> Defines;
    bool bGenerateDebugInfo = true;
};

struct FShaderCompileOutput
{
    bool bSuccess = false;
    EShaderSourceLanguage Language = EShaderSourceLanguage::HLSL;
    TArray<uint8> SpirvBytes;
    FShaderReflectionData Reflection;
    TArray<FString> IncludedPhysicalPaths;
    FString ErrorMessage;
};

// Unified shader compiler interface (routes .usf/.hlsl -> DXC, .slang -> Slang)
class IShaderCompiler
{
public:
    virtual ~IShaderCompiler() = default;
    virtual EShaderSourceLanguage GetLanguage() const = 0;
    virtual FShaderCompileOutput Compile(const FShaderCompileRequest& Request, const FString& PhysicalPath) = 0;
};

class FShaderCompilerManager
{
public:
    static FShaderCompilerManager& Get();

    void InitializeDefaultMappings();
    void RegisterVirtualPath(const FString& VirtualPrefix, const FString& PhysicalDirectory);
    bool ResolveVirtualPath(const FString& VirtualPath, FString& OutPhysicalPath) const;
    TArray<FString> GetAllPhysicalShaderDirs() const;

    FShaderCompileOutput CompileShader(const FShaderCompileRequest& Request);
    FShaderCompileOutput CompilePermutation(const FShaderCompileRequest& BaseRequest, const FShaderPermutationKey& Key);

    static bool ValidatePushConstantSizeBytes(const FShaderReflectionData& Refl, uint32 CppStructBytes, FStringView DebugName = "");
    template<typename T>
    static bool ValidatePushConstantSize(const FShaderReflectionData& Refl, FStringView DebugName = "")
    {
        return ValidatePushConstantSizeBytes(Refl, static_cast<uint32>(sizeof(T)), DebugName);
    }

    // M18 Offline Precompiled SPIR-V export/lookup for standalone packaged builds
    static FString ComputePrecompiledSpirvFilename(const FShaderCompileRequest& Request);
    uint32 ExportCachedSpirvToDir(const FString& OutDir) const;
    uint32 PrecompilePipelineShadersToDir(const FString& OutDir);

private:
    FShaderCompilerManager();

    static bool ReflectSpirv(TSpan<const uint8> SpirvBytes, FShaderReflectionData& OutReflection);

    TMap<FString, FString> VirtualMappings;
    TUniquePtr<IShaderCompiler> DxcCompiler;
    TUniquePtr<IShaderCompiler> SlangCompiler;
    mutable std::shared_mutex MappingMutex;
    mutable std::mutex PermutationCacheMutex;
    TMap<FString, FShaderCompileOutput> PermutationCache;
};
