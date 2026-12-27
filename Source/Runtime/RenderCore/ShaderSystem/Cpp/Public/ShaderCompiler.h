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
    TArray<FShaderReflectionBinding> Bindings;
    uint32 ThreadGroupSizeX = 0;
    uint32 ThreadGroupSizeY = 0;
    uint32 ThreadGroupSizeZ = 0;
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

private:
    FShaderCompilerManager();

    static bool ReflectSpirv(TSpan<const uint8> SpirvBytes, FShaderReflectionData& OutReflection);

    TMap<FString, FString> VirtualMappings;
    TUniquePtr<IShaderCompiler> DxcCompiler;
    TUniquePtr<IShaderCompiler> SlangCompiler;
    mutable std::shared_mutex MappingMutex;
};
