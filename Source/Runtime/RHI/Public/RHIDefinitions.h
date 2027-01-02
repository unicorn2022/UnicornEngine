#pragma once

#include "CoreMinimal.h"
#include "Math/UnicornMath.h"

constexpr uint32 GMaxFramesInFlight = 2;
constexpr uint32 GMaxBindlessTextures = 16384;
constexpr uint32 GMaxBindlessSamplers = 256;
constexpr uint32 GMaxBindlessStorageImages = 8192;
constexpr uint32 GMaxBindlessStorageBuffers = 16384;
constexpr uint32 GMaxPushConstantSize = 128;

enum class EPixelFormat : uint8
{
    Unknown = 0,
    R8_UNORM,
    R8G8B8A8_UNORM,
    R8G8B8A8_SRGB,
    B8G8R8A8_UNORM,
    B8G8R8A8_SRGB,
    R16G16_SFLOAT,
    R32G32_SFLOAT,
    R16G16B16A16_UNORM,
    R16G16B16A16_SFLOAT,
    R32G32B32A32_SFLOAT,
    R32_SFLOAT,
    R32_UINT,
    D32_SFLOAT,
    D24_UNORM_S8_UINT
};

enum class EShaderFrequency : uint8
{
    Vertex = 0,
    Pixel,
    Compute,
    Task,
    Mesh,
    RayGen,
    ClosestHit,
    AnyHit,
    Miss,
    Count
};

enum class ERHIQueueType : uint8
{
    Graphics = 0,
    AsyncCompute = 1,
    Transfer = 2
};

struct FRHISplitBarrierHandle
{
    uint32 EventIndex = UINT32_MAX;
    bool IsValid() const { return EventIndex != UINT32_MAX; }
};

enum class ERHIAccess : uint32
{
    Unknown         = 0,
    Present         = 1 << 0,
    CopySrc         = 1 << 1,
    CopyDst         = 1 << 2,
    RTV             = 1 << 3,
    DSVWrite        = 1 << 4,
    DSVRead         = 1 << 5,
    SRVGraphics     = 1 << 6,
    SRVCompute      = 1 << 7,
    UAVGraphics     = 1 << 8,
    UAVCompute      = 1 << 9,
    VertexBuffer    = 1 << 10,
    IndexBuffer     = 1 << 11,
    IndirectArgs     = 1 << 12,
    SRVTaskMesh      = 1 << 13,
    SwapchainAcquire = 1 << 14,
    BVHRead          = 1 << 15,
    BVHWrite         = 1 << 16,
    RayTracingShader = 1 << 17,
    SBTRead          = 1 << 18
};

inline ERHIAccess operator|(ERHIAccess A, ERHIAccess B)
{
    return static_cast<ERHIAccess>(static_cast<uint32>(A) | static_cast<uint32>(B));
}

inline bool EnumHasAnyFlags(ERHIAccess Value, ERHIAccess Flags)
{
    return (static_cast<uint32>(Value) & static_cast<uint32>(Flags)) != 0;
}

enum class EBufferUsageFlags : uint32
{
    None                         = 0,
    VertexBuffer                 = 1 << 0,
    IndexBuffer                  = 1 << 1,
    UniformBuffer                = 1 << 2,
    StorageBuffer                = 1 << 3,
    IndirectBuffer               = 1 << 4,
    TransferSrc                  = 1 << 5,
    TransferDst                  = 1 << 6,
    ShaderDeviceAddress          = 1 << 7,
    CpuVisible                   = 1 << 8,
    AccelerationStructureInput   = 1 << 9,
    AccelerationStructureStorage = 1 << 10,
    AccelerationStructureScratch = 1 << 11
};

inline EBufferUsageFlags operator|(EBufferUsageFlags A, EBufferUsageFlags B)
{
    return static_cast<EBufferUsageFlags>(static_cast<uint32>(A) | static_cast<uint32>(B));
}

inline bool EnumHasAnyFlags(EBufferUsageFlags Value, EBufferUsageFlags Flags)
{
    return (static_cast<uint32>(Value) & static_cast<uint32>(Flags)) != 0;
}

enum class ETextureUsageFlags : uint32
{
    None         = 0,
    Sampled      = 1 << 0,
    RenderTarget = 1 << 1,
    DepthStencil = 1 << 2,
    Storage      = 1 << 3,
    TransferSrc  = 1 << 4,
    TransferDst  = 1 << 5
};

inline ETextureUsageFlags operator|(ETextureUsageFlags A, ETextureUsageFlags B)
{
    return static_cast<ETextureUsageFlags>(static_cast<uint32>(A) | static_cast<uint32>(B));
}

inline bool EnumHasAnyFlags(ETextureUsageFlags Value, ETextureUsageFlags Flags)
{
    return (static_cast<uint32>(Value) & static_cast<uint32>(Flags)) != 0;
}

enum class EVertexElementType : uint8
{
    Float2 = 0,
    Float3,
    Float4
};

struct FVertexElement
{
    uint32 Location = 0;
    uint32 Offset = 0;
    EVertexElementType Type = EVertexElementType::Float3;
};

struct FVertexLayoutDesc
{
    uint32 Stride = 0;
    TArray<FVertexElement> Elements;
};

enum class ECompareOp : uint8
{
    Always = 0,
    GreaterOrEqual, // Reversed-Z default
    Greater,
    LessOrEqual,
    Less,
    Equal
};

enum class ECullMode : uint8
{
    None = 0,
    Back,
    Front
};

enum class ELoadOp : uint8
{
    Load = 0,
    Clear,
    DontCare
};

enum class EStoreOp : uint8
{
    Store = 0,
    DontCare
};

struct FLinearColor
{
    float R = 0.0f;
    float G = 0.0f;
    float B = 0.0f;
    float A = 1.0f;

    constexpr FLinearColor() = default;
    constexpr FLinearColor(float InR, float InG, float InB, float InA = 1.0f)
        : R(InR), G(InG), B(InB), A(InA)
    {
    }
};

struct FRHIBufferDesc
{
    uint64 SizeBytes = 0;
    uint32 Stride = 0;
    EBufferUsageFlags Usage = EBufferUsageFlags::None;
    FString DebugName;
};

struct FRHIBLASGeometryDesc
{
    TSharedPtr<class FRHIBuffer> VertexBuffer;
    uint64 VertexOffsetBytes = 0;
    uint32 VertexStride = 0;
    uint32 VertexCount = 0;
    TSharedPtr<class FRHIBuffer> IndexBuffer;
    uint64 IndexOffsetBytes = 0;
    uint32 TriangleCount = 0;
    bool bOpaque = true;
    bool bPreferFastBuild = false;
    bool bAllowUpdate = false;
};

struct FRHITLASInstanceDesc
{
    uint64 BlasDeviceAddress = 0;
    uint32 CustomInstanceId = 0;
    uint32 Mask = 0xFFu;
    FMatrix WorldMatrix = FMatrix::Identity();
};

struct FRHITextureDesc
{
    uint32 Width = 1;
    uint32 Height = 1;
    uint32 Depth = 1;
    uint32 MipLevels = 1;
    EPixelFormat Format = EPixelFormat::R8G8B8A8_UNORM;
    ETextureUsageFlags Usage = ETextureUsageFlags::Sampled;
    FString DebugName;
    uint32 ArrayLayers = 1;
};

enum class ESamplerFilter : uint8
{
    Nearest = 0,
    Linear
};

enum class ESamplerAddressMode : uint8
{
    Repeat = 0,
    ClampToEdge
};

struct FRHISamplerDesc
{
    ESamplerFilter Filter = ESamplerFilter::Linear;
    ESamplerAddressMode AddressMode = ESamplerAddressMode::Repeat;
    float MaxAnisotropy = 4.0f;
    float MipLodBias = 0.0f;
};

struct FRHIDeviceCapabilities
{
    FString DeviceName;
    bool bDynamicRendering = false;
    bool bSynchronization2 = false;
    bool bTimelineSemaphore = false;
    bool bDescriptorIndexing = false;
    bool bBufferDeviceAddress = false;
    bool bMeshShader = false;
    bool bBufferInt64Atomics = false;
    bool bRayQuery = false;
    bool bCalibratedTimestamps = false;
    uint32 ApiVersionMajor = 1;
    uint32 ApiVersionMinor = 3;
};
