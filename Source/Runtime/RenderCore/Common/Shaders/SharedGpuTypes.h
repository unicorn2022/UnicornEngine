// ============================================================================
// UnicornEngine Shared C++ / HLSL / Slang GPU Struct Layout Contract
// Always compiled with DXC/Slang `-fvk-use-scalar-layout`.
// ============================================================================
#ifndef UNICORN_SHARED_GPU_TYPES_H
#define UNICORN_SHARED_GPU_TYPES_H

#ifdef __cplusplus
    #include <cstdint>
    #include <cstring>
    #include "Math/UnicornMath.h"

    using UNICORN_UINT = uint32_t;
    using UNICORN_INT  = int32_t;

    struct UNICORN_FLOAT2 { float x = 0.0f, y = 0.0f; };
    struct UNICORN_FLOAT3 { float x = 0.0f, y = 0.0f, z = 0.0f; };
    struct UNICORN_FLOAT4 { float x = 0.0f, y = 0.0f, z = 0.0f, w = 0.0f; };

    // Column-major 4x4 matrix matching FMatrix / glm::mat4 memory layout (64 bytes)
    struct FShaderMat4
    {
        float M[16]{};

        void StoreFrom(const FMatrix& Src)
        {
            std::memcpy(M, Src.Data(), sizeof(M));
        }
    };
    static_assert(sizeof(FShaderMat4) == 64, "FShaderMat4 must be 64 bytes");
#else
    #define UNICORN_UINT   uint
    #define UNICORN_INT    int
    #define UNICORN_FLOAT2 float2
    #define UNICORN_FLOAT3 float3
    #define UNICORN_FLOAT4 float4

    struct FShaderMat4
    {
        float4 C0;
        float4 C1;
        float4 C2;
        float4 C3;
    };

    float4x4 UnpackMat4(FShaderMat4 In)
    {
        return float4x4(
            In.C0.x, In.C1.x, In.C2.x, In.C3.x,
            In.C0.y, In.C1.y, In.C2.y, In.C3.y,
            In.C0.z, In.C1.z, In.C2.z, In.C3.z,
            In.C0.w, In.C1.w, In.C2.w, In.C3.w
        );
    }

    float4x4 LoadMat4TypedRO(ByteAddressBuffer Buf, uint ByteOffset)
    {
        return UnpackMat4(Buf.Load<FShaderMat4>(ByteOffset));
    }

    float4x4 LoadMat4TypedRW(RWByteAddressBuffer Buf, uint ByteOffset)
    {
        return UnpackMat4(Buf.Load<FShaderMat4>(ByteOffset));
    }

    float4x4 UnpackMat4FromArray(float M[16])
    {
        return float4x4(
            M[0], M[4], M[8],  M[12],
            M[1], M[5], M[9],  M[13],
            M[2], M[6], M[10], M[14],
            M[3], M[7], M[11], M[15]
        );
    }
#endif

// ----------------------------------------------------------------------------
// FGPUScene Core Structures
// ----------------------------------------------------------------------------

// 64 bytes GPU Meshlet cluster descriptor (deduplicated per unique UStaticMesh)
struct FGPUMeshlet
{
    float BoundsCenter[3];
    float BoundsRadius;
    float ConeApex[3];
    float ConeCutoff;
    float ConeAxis[3];
    UNICORN_UINT FirstDrawIndex;
    UNICORN_UINT VertexCount; // bits 0..15=VertexCount, bit16=bAlphaMasked, bit17=bDoubleSided
    UNICORN_UINT TriangleCount;
    UNICORN_UINT MaterialIndex;
    UNICORN_UINT FirstUniqueVertex;
#ifdef __cplusplus
    FGPUMeshlet()
    {
        std::memset(this, 0, sizeof(*this));
        ConeCutoff = 1.0f;
    }
#endif
};

// 160 bytes GPU scene instance record (one per visible FPrimitiveSceneProxy)
struct FGPUSceneInstance
{
    float WorldMatrix[16];
    float PrevWorldMatrix[16];
    float WorldBoundsSphere[4];
    UNICORN_UINT BaseVertex;
    UNICORN_UINT MeshletOffset;
    UNICORN_UINT MeshletCount;
    UNICORN_UINT MaterialBase;
#ifdef __cplusplus
    FGPUSceneInstance()
    {
        std::memset(this, 0, sizeof(*this));
    }
#endif
};

// 8 bytes per-cluster work item dispatched in GPU-Driven culling
struct FGPUMeshletInstance
{
    UNICORN_UINT InstanceID;
    UNICORN_UINT GlobalMeshletID;
#ifdef __cplusplus
    FGPUMeshletInstance() : InstanceID(0), GlobalMeshletID(0) {}
    FGPUMeshletInstance(uint32_t InInst, uint32_t InML) : InstanceID(InInst), GlobalMeshletID(InML) {}
#endif
};

// 64 bytes GPU material record matching HLSL scalar layout (M16-2: ClearCoat + NormalScale + NormalTexIdx)
struct FGPUMaterialData
{
    float BaseColor[3];
    UNICORN_UINT Flags; // bit0=bAlphaMasked, bit1=bDoubleSided, high16=Cutoff*65535
    float Metallic;
    float Roughness;
    float ShadingModelId;
    UNICORN_UINT PackTexIndices; // low16=Albedo, high16=MetallicRoughness
    float EmissiveColor[3];
    UNICORN_UINT EmissiveTexIdx; // low16=EmissiveTexIdx, high16=NormalTexIdx
    float ClearCoat;
    float ClearCoatRoughness;
    float NormalScale;
    UNICORN_UINT PackedTexLog2Area; // 4x uint8: Albedo/MR/Emissive/Normal 0.5*log2(W*H)*16
#ifdef __cplusplus
    FGPUMaterialData()
    {
        BaseColor[0] = 0.78f; BaseColor[1] = 0.78f; BaseColor[2] = 0.80f;
        Flags = 0;
        Metallic = 0.0f;
        Roughness = 0.55f;
        ShadingModelId = 0.0f;
        PackTexIndices = 0xFFFFFFFFu;
        EmissiveColor[0] = 0.0f; EmissiveColor[1] = 0.0f; EmissiveColor[2] = 0.0f;
        EmissiveTexIdx = 0xFFFFFFFFu;
        ClearCoat = 0.0f;
        ClearCoatRoughness = 0.1f;
        NormalScale = 1.0f;
        PackedTexLog2Area = 0u;
    }
#endif
};

// 20 bytes matching VkDrawIndexedIndirectCommand
struct FGPUDrawIndexedIndirectCommand
{
    UNICORN_UINT IndexCount;
    UNICORN_UINT InstanceCount;
    UNICORN_UINT FirstIndex;
    UNICORN_INT  VertexOffset;
    UNICORN_UINT FirstInstance;
#ifdef __cplusplus
    FGPUDrawIndexedIndirectCommand()
        : IndexCount(0), InstanceCount(0), FirstIndex(0), VertexOffset(0), FirstInstance(0) {}
#endif
};

// 12 bytes matching VkDrawMeshTasksIndirectCommandEXT
struct FGPUDrawMeshTasksIndirectCommand
{
    UNICORN_UINT GroupCountX;
    UNICORN_UINT GroupCountY;
    UNICORN_UINT GroupCountZ;
};

// 8 bytes per-compacted-triangle metadata for Compute Index Compaction VisRaster fallback
struct FCompactedTriMetaGPU
{
    UNICORN_UINT PackedVisID;
    UNICORN_UINT MaterialIndex;
};

// 288 bytes LightingComposite / SpecularReflection uniform buffer (camera, sun, RayQuery RT bindings)
struct FLightingCompositeUniformGPU
{
    FShaderMat4 InvViewProj;               //   0..63
    FShaderMat4 ViewProj;                  //  64..127
    FShaderMat4 PrevViewProj;              // 128..191
    UNICORN_FLOAT3 CameraPos;              // 192..203
    float NearZ;                           // 204..207
    UNICORN_FLOAT3 DirLightDir;            // 208..219
    float DirLightIntensity;               // 220..223
    UNICORN_FLOAT3 DirLightColor;          // 224..235
    UNICORN_UINT FrameIndex;               // 236..239
    UNICORN_UINT bUseHardwareRayQuery;     // 240..243
    UNICORN_UINT TLASSlot;                 // 244..247
    UNICORN_UINT LinearRepeatSamplerIdx;   // 248..251
    UNICORN_UINT GPUSceneInstanceBufIdx;   // 252..255
    UNICORN_UINT GPUSceneVertexBufIdx;     // 256..259
    UNICORN_UINT GPUSceneRTIndexBufIdx;    // 260..263
    UNICORN_UINT GPUSceneRTTriMatBufIdx;   // 264..267
    UNICORN_UINT GPUSceneMaterialBufIdx;   // 268..271
    UNICORN_UINT GPUSceneRTInstInfoBufIdx; // 272..275
    UNICORN_UINT SkinnedRTInstBufIdx;      // 276..279
    UNICORN_UINT SkinnedRTInstCount;       // 280..283
    UNICORN_UINT Pad0;                     // 284..287
};
// 336-byte UE 5.9 MegaLights stochastic direct lighting & ray-traced shadow uniform
struct FMegaLightsUniformGPU
{
    FShaderMat4       InvViewProj;              //   0..63
    FShaderMat4       PrevViewProj;             //  64..127
    UNICORN_FLOAT3 CameraPos;                // 128..139
    float          NearZ;                    // 140..143
    UNICORN_FLOAT3 DirLightDir;              // 144..155
    float          DirLightIntensity;        // 156..159
    UNICORN_FLOAT3 DirLightColor;            // 160..171
    float          FarZ;                     // 172..175
    UNICORN_UINT   ViewportW;                // 176..179
    UNICORN_UINT   ViewportH;                // 180..183
    UNICORN_UINT   FrameIndex;               // 184..187
    UNICORN_UINT   LocalLightCount;          // 188..191
    UNICORN_UINT   LocalLightBufIdx;         // 192..195
    UNICORN_UINT   ShadowDataBufIdx;         // 196..199
    UNICORN_UINT   bUseHardwareRayQuery;     // 200..203
    UNICORN_UINT   TLASSlot;                 // 204..207
    UNICORN_UINT   GPUSceneRTInstInfoBufIdx; // 208..211
    UNICORN_UINT   GPUSceneRTIndexBufIdx;    // 212..215
    UNICORN_UINT   GPUSceneVertexBufIdx;     // 216..219
    UNICORN_UINT   GPUSceneRTTriMatBufIdx;   // 220..223
    UNICORN_UINT   GPUSceneMaterialBufIdx;   // 224..227
    UNICORN_UINT   SkinnedRTInstBufIdx;      // 228..231
    UNICORN_UINT   SkinnedRTInstCount;       // 232..235
    UNICORN_UINT   LinearRepeatSamplerIdx;   // 236..239
    UNICORN_UINT   SamplesPerPixel;          // 240..243
    float          SourceRadiusCm;           // 244..247
    float          TemporalMaxFrames;        // 248..251
    UNICORN_UINT   bSuppressDiffuseIBL;      // 252..255
    UNICORN_FLOAT4 Reserved[5];              // 256..335
};

// 16-byte compact MegaLights per-pixel RIS direct-light reservoir
struct FMegaLightsReservoirGPU
{
    UNICORN_UINT SelectedLightIdx; // 0..3  (0xFFFFFFFF = invalid, 0x7FFFFFFF = sun)
    float        WeightSum;        // 4..7
    float        ContributionW;    // 8..11
    UNICORN_UINT PackedMAndVis;    // 12..15 (low16 = M, bit16 = unoccluded)
};

#ifdef __cplusplus
static_assert(sizeof(FMegaLightsUniformGPU) == 336, "FMegaLightsUniformGPU must be 336 bytes");
static_assert(sizeof(FMegaLightsReservoirGPU) == 16, "FMegaLightsReservoirGPU must be 16 bytes");
static_assert(sizeof(FLightingCompositeUniformGPU) == 288, "FLightingCompositeUniformGPU must be 288 bytes");
#endif

// 304 bytes standalone Path Tracing uniform buffer (M23 Ground Truth + Shared Depth/Decals)
struct FPathTracingUniformGPU
{
    FShaderMat4 InvViewProj;               //   0..63
    UNICORN_FLOAT3 CameraPos;              //  64..75
    float NearZ;                           //  76..79
    UNICORN_FLOAT3 DirLightDir;            //  80..91
    float DirLightIntensity;               //  92..95
    UNICORN_FLOAT3 DirLightColor;          //  96..107
    UNICORN_UINT PointLightBufIdx;         // 108..111
    UNICORN_UINT PointLightCount;          // 112..115
    UNICORN_UINT ViewportW;                // 116..119
    UNICORN_UINT ViewportH;                // 120..123
    UNICORN_UINT FrameIndex;               // 124..127
    UNICORN_UINT SamplesPerPixel;          // 128..131
    UNICORN_UINT MaxBounces;               // 132..135
    UNICORN_UINT RRStartBounce;            // 136..139
    UNICORN_UINT ModeFlags;                // 140..143 (bit0=DirectOnly, bit1=EmissiveNEE, bit2=EnableSky)
    UNICORN_UINT TLASSlot;                 // 144..147
    UNICORN_UINT LinearRepeatSamplerIdx;   // 148..151
    UNICORN_UINT GPUSceneInstanceBufIdx;   // 152..155
    UNICORN_UINT GPUSceneVertexBufIdx;     // 156..159
    UNICORN_UINT GPUSceneRTIndexBufIdx;    // 160..163
    UNICORN_UINT GPUSceneRTTriMatBufIdx;   // 164..167
    UNICORN_UINT GPUSceneMaterialBufIdx;   // 168..171
    UNICORN_UINT GPUSceneRTInstInfoBufIdx; // 172..175
    UNICORN_UINT EmissiveTriBufIdx;        // 176..179
    UNICORN_UINT EmissiveTriCount;         // 180..183
    UNICORN_UINT SkinnedRTInstBufIdx;      // 184..187
    UNICORN_UINT SkinnedRTInstCount;       // 188..191
    UNICORN_FLOAT3 SkyTint;                // 192..203
    float CloudCoverage;                   // 204..207
    float CloudDensity;                    // 208..211
    float WindSpeed;                       // 212..215
    float TimeSec;                         // 216..219
    UNICORN_UINT EmissiveTriLookupBufIdx;  // 220..223 (global RT tri -> EmissiveTriangleBuffer index, or UINT32_MAX)
    FShaderMat4 ViewProjUnjit;             // 224..287
    UNICORN_UINT DecalBufIdx;              // 288..291
    UNICORN_UINT DecalCount;               // 292..295
    UNICORN_UINT LinearClampSamplerIdx;    // 296..299
    UNICORN_UINT OutDepthUavIdx;           // 300..303
    FShaderMat4 PrevViewProjUnjit;         // 304..367
};

// 16 bytes per-TLAS-instance ray tracing lookup info
struct FRTInstanceInfo
{
    UNICORN_UINT BaseVertex;
    UNICORN_UINT RTFirstTriangle;
    UNICORN_UINT TriangleCount;
    UNICORN_UINT SceneInstanceIdx;
#ifdef __cplusplus
    FRTInstanceInfo()
        : BaseVertex(0), RTFirstTriangle(0), TriangleCount(0), SceneInstanceIdx(0) {}
    FRTInstanceInfo(uint32_t InBV, uint32_t InFT, uint32_t InTC, uint32_t InSI)
        : BaseVertex(InBV), RTFirstTriangle(InFT), TriangleCount(InTC), SceneInstanceIdx(InSI) {}
#endif
};

// ----------------------------------------------------------------------------
// DDGI Structures
// ----------------------------------------------------------------------------

// 32 bytes point light record for DDGI ray bounce evaluation
struct FDDGIPointLightGPU
{
    UNICORN_FLOAT3 Position;
    float Radius;
    UNICORN_FLOAT3 Color;
    float Intensity;
};

// 304 bytes DDGI volume uniform buffer (shared across RayTrace/Update/Evaluate)
struct FDDGIVolumeUniformGPU
{
    UNICORN_FLOAT3 VolumeMin;
    float ProbeSpacingX;
    UNICORN_FLOAT3 VolumeMax;
    float ProbeSpacingY;
    UNICORN_UINT ProbeCountX;
    UNICORN_UINT ProbeCountY;
    UNICORN_UINT ProbeCountZ;
    float ProbeSpacingZ;
    UNICORN_FLOAT3 RandomBasis0;
    float Hysteresis;
    UNICORN_FLOAT3 RandomBasis1;
    float NormalBiasCm;
    UNICORN_FLOAT3 RandomBasis2;
    UNICORN_UINT RaysPerProbe;
    UNICORN_FLOAT3 DirLightDir;
    float DirLightIntensity;
    UNICORN_FLOAT3 DirLightColor;
    UNICORN_UINT ShadowDataBufIdx;
    UNICORN_UINT PointLightBufIdx;
    UNICORN_UINT PointLightCount;
    UNICORN_UINT FrameIndex;
    UNICORN_UINT bUseHardwareRayQuery;
    FShaderMat4 InvViewProj;
    UNICORN_FLOAT3 CameraPos;
    float NearZ;
    UNICORN_UINT ViewportWidth;
    UNICORN_UINT ViewportHeight;
    UNICORN_UINT bHasPrevAtlas;
    UNICORN_UINT GPUSceneInstanceBufIdx;
    UNICORN_UINT GPUSceneVertexBufIdx;
    UNICORN_UINT GPUSceneRTIndexBufIdx;
    UNICORN_UINT GPUSceneRTTriMatBufIdx;
    UNICORN_UINT GPUSceneMaterialBufIdx;
    UNICORN_UINT GPUSceneRTInstInfoBufIdx;
    UNICORN_UINT VoxelGridBufIdx;
    UNICORN_UINT LinearRepeatSamplerIdx;
    UNICORN_UINT VoxelGridDimX;
    UNICORN_UINT VoxelGridDimY;
    UNICORN_UINT VoxelGridDimZ;
    UNICORN_UINT bHasVoxelGrid;
    UNICORN_UINT MaxBounces;
    UNICORN_UINT TLASSlot;
    UNICORN_UINT SkinnedRTInstBufIdx;
    UNICORN_UINT SkinnedRTInstCount;
    UNICORN_UINT EmissiveTriBufIdx;
    UNICORN_UINT EmissiveTriCount;
    UNICORN_UINT EmissiveTriLookupBufIdx;
    UNICORN_UINT RTPad0;
    UNICORN_UINT RTPad1;
};

// ----------------------------------------------------------------------------
// CSM & Dynamic Point Light Shadow Atlas Structures
// ----------------------------------------------------------------------------

// 80 bytes per point light cube face inside the dynamic 2048x2048 shadow atlas
struct FPointShadowFaceGPU
{
    FShaderMat4 FaceViewProj;
    UNICORN_FLOAT4 AtlasRect; // xy = TileOffsetUV, z = TileScaleUV, w = TileSizePx
};

// 448 bytes CSM + local shadow atlas + VSM/ContactShadow header
struct FCSMShadowHeaderGPU
{
    FShaderMat4 CascadeViewProj[4];
    UNICORN_FLOAT4 CascadeSplits;
    UNICORN_UINT ShadowAtlasTexIdx;
    UNICORN_UINT ShadowSamplerIdx;
    float AtlasResolution;
    float NormalBiasCm;
    UNICORN_UINT bDirectionalCastShadow;
    UNICORN_UINT LocalShadowAtlasTexIdx;
    UNICORN_UINT LocalShadowCount;
    float LocalAtlasResolution;
    UNICORN_FLOAT4 CascadeTexelWorld;
    UNICORN_FLOAT4 CascadeDepthRange;
    UNICORN_FLOAT3 SunDirToLight;
    float Pad0;
    // UE 5.9 Virtual Shadow Map & Contact Shadow bindings
    FShaderMat4 VSMLightViewProj;
    UNICORN_UINT VSMPageTableBufIdx;
    UNICORN_UINT VSMPhysicalPoolBufIdx;
    UNICORN_UINT ContactShadowMaskTexIdx;
    UNICORN_UINT VSMVirtualPageDim;
    UNICORN_UINT VSMPhysicalPoolPagesX;
    UNICORN_UINT VSMPageTexelSize;
    float VSMHalfExtentCm;
    UNICORN_UINT VSMFlags; // bit0=bEnableVSM, bit1=bEnableContactShadow
};

// 448 + 48 * 80 = 4288 bytes full shadow data buffer
struct FCSMShadowDataGPU
{
    FCSMShadowHeaderGPU Header;
    FPointShadowFaceGPU PointFaces[48];
};

// ----------------------------------------------------------------------------
// ReSTIR GI Structures
// ----------------------------------------------------------------------------

// 352 bytes ReSTIR GI view & ray-query scene uniform buffer
// First 256 bytes keep exact byte compatibility with legacy temporal/denoise shaders.
struct FReSTIRViewUniformGPU
{
    FShaderMat4 ViewProj;                  //   0..63
    FShaderMat4 InvViewProj;               //  64..127
    FShaderMat4 PrevViewProj;              // 128..191
    UNICORN_FLOAT3 CameraPos;              // 192..203
    float NearZ;                           // 204..207
    float FarZ;                            // 208..211
    UNICORN_UINT FullW;                    // 212..215
    UNICORN_UINT FullH;                    // 216..219
    UNICORN_UINT HalfW;                    // 220..223
    UNICORN_UINT HalfH;                    // 224..227
    UNICORN_UINT FrameIdx;                 // 228..231
    UNICORN_UINT RaySteps;                 // 232..235
    float RayRadiusCm;                     // 236..239
    float ThicknessCm;                     // 240..243
    UNICORN_UINT bHasHiZ;                  // 244..247
    UNICORN_UINT bHasPrevColor;            // 248..251
    UNICORN_UINT bUseHardwareRayQuery;     // 252..255
    UNICORN_FLOAT3 DirLightDir;            // 256..267
    float DirLightIntensity;               // 268..271
    UNICORN_FLOAT3 DirLightColor;          // 272..283
    UNICORN_UINT ShadowDataBufIdx;         // 284..287
    UNICORN_UINT PointLightBufIdx;         // 288..291
    UNICORN_UINT PointLightCount;          // 292..295
    UNICORN_UINT LinearRepeatSamplerIdx;   // 296..299
    UNICORN_UINT GPUSceneInstanceBufIdx;   // 300..303
    UNICORN_UINT GPUSceneVertexBufIdx;     // 304..307
    UNICORN_UINT GPUSceneRTIndexBufIdx;    // 308..311
    UNICORN_UINT GPUSceneRTTriMatBufIdx;   // 312..315
    UNICORN_UINT GPUSceneMaterialBufIdx;   // 316..319
    UNICORN_UINT GPUSceneRTInstInfoBufIdx; // 320..323
    UNICORN_UINT EmissiveTriBufIdx;        // 324..327
    UNICORN_UINT EmissiveTriCount;         // 328..331
    UNICORN_UINT MaxBounces;               // 332..335
    UNICORN_UINT TLASSlot;                 // 336..339
    UNICORN_UINT SkinnedRTInstBufIdx;      // 340..343
    UNICORN_UINT SkinnedRTInstCount;       // 344..347
    UNICORN_UINT EmissiveTriLookupBufIdx;  // 348..351 (global RT tri -> EmissiveTriangleBuffer index, or UINT32_MAX)
};

// 64 bytes world-space emissive triangle for explicit NEE / ReSTIR light sampling
struct FGPUEmissiveTriangle
{
    UNICORN_FLOAT3 V0;        //  0..11
    float Area;               // 12..15
    UNICORN_FLOAT3 V1;        // 16..27
    float CumulativeCDF;      // 28..31 (monotone in (0, 1])
    UNICORN_FLOAT3 V2;        // 32..43
    float Power;              // 44..47 (Area * Luminance(Emissive))
    UNICORN_FLOAT3 Emissive;  // 48..59
    float TotalPower;         // 60..63 (sum of Power over all emissive triangles)
};

// 64 bytes local-space source emissive triangle for GPU dynamic emissive table updates
struct FGPUEmissiveSourceTriangle
{
    UNICORN_FLOAT3 LocalV0;   //  0..11
    UNICORN_UINT InstanceID;  // 12..15
    UNICORN_FLOAT3 LocalV1;   // 16..27
    UNICORN_UINT Pad0;        // 28..31
    UNICORN_FLOAT3 LocalV2;   // 32..43
    UNICORN_UINT Pad1;        // 44..47
    UNICORN_FLOAT3 Emissive;  // 48..59
    float Pad2;               // 60..63
};

// 112 bytes dynamic skinned RT instance descriptor
struct FSkinnedRTInstanceGPU
{
    FShaderMat4 WorldMatrix;      //   0..63
    UNICORN_UINT VertexBufIdx;    //  64..67
    UNICORN_UINT IndexBufIdx;     //  68..71
    UNICORN_UINT AlbedoTexIdx;    //  72..75
    UNICORN_UINT Pad0;            //  76..79
    UNICORN_FLOAT3 BaseColor;     //  80..91
    float Roughness;              //  92..95
    UNICORN_UINT TriMatBufIdx;    //  96..99
    UNICORN_UINT MatBufIdx;       // 100..103
    UNICORN_UINT Pad1;            // 104..107
    UNICORN_UINT Pad2;            // 108..111
};

// 32-byte UE 5.9 compressed ray tracing closest-hit material payload (64B -> 32B)
struct FPackedMaterialClosestHitPayload
{
    float        HitT;                  //  0..3  (<0 = miss)
    UNICORN_UINT PackedGeometryNormal;  //  4..7  (Oct16x2 geometry normal)
    UNICORN_UINT PackedShadingNormal;   //  8..11 (Oct16x2 shading normal)
    UNICORN_UINT PackedBaseColorMetal;  // 12..15 (RGBA8 BaseColor + Metallic)
    UNICORN_UINT PackedRoughnessFlags;  // 16..19 (Low8=Roughness, Mid8=SlabModel, High16=Flags)
    UNICORN_UINT PackedEmissiveRGB9E5;  // 20..23 (RGB9E5 HDR emissive)
    UNICORN_UINT PackedTangentAndIOR;   // 24..27 (Oct16 tangent + IOR)
    UNICORN_UINT PrimitiveAndMatId;     // 28..31 (Low20=PrimitiveId, High12=MaterialId)
};

// ----------------------------------------------------------------------------
// M15-1 Shared Uniform & Buffer Contracts (eliminates raw byte-offset Loads)
// ----------------------------------------------------------------------------

// 48 bytes static mesh vertex layout (Pos, Normal, Tangent4, UV)
struct FStaticMeshVertexGPU
{
    UNICORN_FLOAT3 Position; //  0..11
    UNICORN_FLOAT3 Normal;   // 12..23
    UNICORN_FLOAT4 Tangent;  // 24..39
    UNICORN_FLOAT2 UV;       // 40..47
};

// 256 bytes clustered deferred lighting view uniform (matches ClusteredDeferredLightingPass.cpp)
struct FClusterViewUniformGPU
{
    FShaderMat4 View;           //   0..63
    FShaderMat4 InvProj;        //  64..127
    FShaderMat4 InvViewProj;    // 128..191
    UNICORN_FLOAT3 CameraPos;   // 192..203
    float NearZ;                // 204..207
    UNICORN_FLOAT3 DirLightDir; // 208..219
    float FarZ;                 // 220..223
    UNICORN_FLOAT3 DirLightColor; // 224..235
    float DirLightInt;          // 236..239
    UNICORN_UINT ViewportW;     // 240..243
    UNICORN_UINT ViewportH;     // 244..247
    UNICORN_UINT LightCount;    // 248..251
    UNICORN_UINT ShadowDataIdx; // 252..255
};

// 8 bytes clustered light grid entry (Offset, Count)
struct FClusterGridEntryGPU
{
    UNICORN_UINT Offset;
    UNICORN_UINT Count;
};

// 4 bytes index element
struct FUIntElemGPU
{
    UNICORN_UINT Value;
};

// 8 bytes 64-bit unsigned element (Nanite VisBuffer64)
struct FUInt64ElemGPU
{
#ifdef __cplusplus
    uint64_t Value;
#else
    uint2 Value;
#endif
};

// 12 bytes triangle indices (3 * uint32)
struct FTriangleIndicesGPU
{
    UNICORN_UINT I0;
    UNICORN_UINT I1;
    UNICORN_UINT I2;
};

// 16 bytes ray payload (RadianceRGB + HitDist)
struct FDDGIRayPayloadGPU
{
    float RadianceR;
    float RadianceG;
    float RadianceB;
    float HitDist;
};

// 16 bytes voxel cell (AlbedoRGB + Occupancy)
struct FDDGIVoxelCellGPU
{
    float R;
    float G;
    float B;
    float Occupied;
};

// 336 bytes VisibilityResolve camera uniform
struct FVisResolveCameraGPU
{
    FShaderMat4 ViewProj;          //   0..63
    FShaderMat4 PrevViewProj;      //  64..127
    UNICORN_FLOAT3 CameraPos;      // 128..139
    float Pad0;                    // 140..143
    FShaderMat4 ViewProjUnjit;     // 144..207
    FShaderMat4 PrevViewProjUnjit; // 208..271
    FShaderMat4 InvViewProjUnjit;  // 272..335
};

// 128 bytes TAA view uniform
struct FTAAViewUniformGPU
{
    FShaderMat4 InvViewProjUnjit;  //  0..63
    FShaderMat4 PrevViewProjUnjit; // 64..127
};

// 144 bytes forward G-buffer draw matrices
struct FForwardDrawMatricesGPU
{
    FShaderMat4  CurrMVPUnjit;   //   0..63
    FShaderMat4  PrevMVPUnjit;   //  64..127
    UNICORN_UINT ExtraParams[4]; // 128..143: [0]=NormalTexIdx, [1]=asuint(NormalScale), [2]=asuint(ShadingModelId), [3]=pack16(ClearCoat, ClearCoatRoughness)
};

// 160 bytes skeletal draw matrices
struct FSkeletalDrawMatricesGPU
{
    FShaderMat4 CurrMVPUnjit;   //   0..63
    FShaderMat4 PrevMVPUnjit;   //  64..127
    UNICORN_UINT TexParams[4];  // 128..143 (AlbedoTexIdx, MRTexIdx, SamplerIdx, Flags)
    UNICORN_UINT ExtraParams[4];// 144..159 (PrevSkinnedVBBufIdx, NormalTexIdx, Reserved, bHasPrevSkinnedVB)
};

// 192 bytes vegetation draw matrices (includes exact cofactor normal rows for instanced foliage)
struct FVegetationDrawMatricesGPU
{
    FShaderMat4 CurrMVPUnjit;  //   0..63
    FShaderMat4 PrevMVPUnjit;  //  64..127
    float PrevTime;            // 128..131
    float Pad[3];              // 132..143 (Pad[0..1] = JitterOffset NDC xy)
    UNICORN_FLOAT4 NormalRow0; // 144..159 (cofactor row 0)
    UNICORN_FLOAT4 NormalRow1; // 160..175 (cofactor row 1)
    UNICORN_FLOAT4 NormalRow2; // 176..191 (cofactor row 2)
};

// 32 bytes skinned output vertex (Pos, Normal, UV)
struct FSkinnedOutVertexGPU
{
    float PosX;
    float PosY;
    float PosZ;
    float NormX;
    float NormY;
    float NormZ;
    float U;
    float V;
};

// 368 bytes translucent view uniform (112B header + 8 * 32B point lights)
struct FTranslucentViewFullGPU
{
    FShaderMat4 ViewProj;            //   0..63
    UNICORN_FLOAT4 CamPosTime;       //  64..79
    UNICORN_FLOAT4 SunDirInt;        //  80..95
    UNICORN_FLOAT4 SunColCnt;        //  96..111
    FDDGIPointLightGPU PointLights[8]; // 112..367
};

// 48 bytes clustered point light record
struct FClusterLightGPU
{
    UNICORN_FLOAT4 PosRad;   //  0..15
    UNICORN_FLOAT4 ColInt;   // 16..31
    UNICORN_INT ShadowSlot;  // 32..35
    UNICORN_UINT Pad0;       // 36..39
    UNICORN_UINT Pad1;       // 40..43
    UNICORN_UINT Pad2;       // 44..47
};

// 32 bytes cluster AABB record
struct FClusterAABBGPU
{
    UNICORN_FLOAT4 MinAndPad; //  0..15
    UNICORN_FLOAT4 MaxAndPad; // 16..31
};

// 16 bytes denoiser view header
struct FDenoiseViewUniformGPU
{
    UNICORN_UINT HalfW;
    UNICORN_UINT HalfH;
    float NearZ;
    UNICORN_UINT MaxBounces;
};

// 80 bytes deferred decal view uniform
struct FDecalViewUniformGPU
{
    FShaderMat4 InvViewProj;    //  0..63
    UNICORN_UINT Pad0;          // 64..67
    UNICORN_UINT Pad1;          // 68..71
    UNICORN_UINT DecalCount;    // 72..75
    UNICORN_UINT LinearSampIdx; // 76..79
};

// 128 bytes deferred decal record
struct FDecalEntryGPU
{
    FShaderMat4 InvWorld;       //   0..63
    UNICORN_FLOAT4 UpStyle;     //  64..79
    UNICORN_FLOAT4 ColOpacity;  //  80..95
    UNICORN_FLOAT4 RoughMetal;  //  96..111
    UNICORN_UINT TexBlend[4];   // 112..127
};

// 128 bytes sky & cloud uniform
struct FSkyCloudUniformGPU
{
    FShaderMat4 InvViewProj;    //   0..63
    UNICORN_FLOAT4 CamPosTime;  //  64..79
    UNICORN_FLOAT4 SunDirInt;   //  80..95
    UNICORN_FLOAT4 SunColCov;   //  96..111
    UNICORN_FLOAT4 CloudParams; // 112..127
};

// 64 bytes ReSTIR GI reservoir
struct FReSTIRReservoirGPU
{
    UNICORN_UINT A[4]; //  0..15
    UNICORN_UINT B[4]; // 16..31
    UNICORN_UINT C[4]; // 32..47
    UNICORN_UINT D[4]; // 48..63
};

// 64 bytes GPU particle state
struct FParticleGPU
{
    UNICORN_FLOAT4 PosAndSize; //  0..15
    UNICORN_FLOAT4 VelAndAge;  // 16..31
    UNICORN_FLOAT4 ColAndA;    // 32..47
    UNICORN_FLOAT4 LifeSeed;   // 48..63
};

// 80 bytes GPU particle emitter
struct FParticleEmitterGPU
{
    UNICORN_FLOAT4 BMin;          //  0..15: xyz = min, w = emission scale
    UNICORN_FLOAT4 BMax;          // 16..31: xyz = max, w = size scale
    UNICORN_FLOAT4 ColASpd;       // 32..47: rgb = ColorA, w = sim speed
    UNICORN_FLOAT4 ColBFad;       // 48..63: rgb = ColorB, w = soft fade cm
    UNICORN_UINT RangeAndStyle[4];// 64..79: x = StartParticle, y = EndParticle, z = Style, w = Pad
};

// 64 bytes standalone billboard record
struct FStandaloneBillboardGPU
{
    UNICORN_FLOAT4 PosSizeX;   //  0..15
    UNICORN_FLOAT4 ColInt;     // 16..31
    UNICORN_FLOAT4 StyleSizeY; // 32..47
    UNICORN_FLOAT4 Pad;        // 48..63
};

// 240 bytes particle/billboard view uniform
struct FParticleViewUniformGPU
{
    FShaderMat4 ViewProj;       //   0..63
    FShaderMat4 InvViewProj;    //  64..127
    UNICORN_FLOAT3 CamPos;      // 128..139
    float TimeSec;              // 140..143
    UNICORN_FLOAT4 RightDt;     // 144..159 (w=DeltaSec)
    UNICORN_FLOAT4 UpEmit;      // 160..175
    UNICORN_UINT Pad0[3];       // 176..187
    float SizeScale;            // 188..191
    UNICORN_UINT Pad1[3];       // 192..203
    float SoftFadeCm;           // 204..207
    UNICORN_UINT Params[4];     // 208..223 (z=ViewportW? Wait, w=ViewportW)
    UNICORN_FLOAT4 ViewportExt; // 224..239 (x=ViewportH, z=NearZ)
};

// 112 bytes translucent view uniform
struct FTranslucentViewUniformGPU
{
    FShaderMat4 ViewProj;       //  0..63
    UNICORN_FLOAT4 CamPosTime;  // 64..79
    UNICORN_FLOAT4 SunDirInt;   // 80..95
    UNICORN_FLOAT4 SunColCnt;   // 96..111
};

// 128 bytes translucent asset object record
struct FTranslucentAssetGPU
{
    FShaderMat4 World;           //   0..63
    UNICORN_FLOAT4 BaseColTrans; //  64..79
    UNICORN_FLOAT4 AttenColDist; //  80..95
    UNICORN_FLOAT4 Params;       //  96..111
    UNICORN_UINT TexIdx[4];      // 112..127
};

// 96 bytes translucent procedural object record
struct FTranslucentProcGPU
{
    FShaderMat4 World;         //  0..63
    UNICORN_FLOAT4 BaseColOp;  // 64..79
    UNICORN_FLOAT4 Params;     // 80..95
};

// 64 bytes skeletal rest vertex record
struct FSkinRestVertexGPU
{
    UNICORN_FLOAT4 Pos;     //  0..15
    UNICORN_FLOAT4 Norm;    // 16..31
    UNICORN_UINT BIdx[4];   // 32..47
    UNICORN_FLOAT4 BWgt;    // 48..63
};

// 144 bytes GPU-Driven culling camera uniform
// 608 bytes GPU-driven visibility culling camera uniform (CPU pre-normalized frustum planes + material/override bindless indices)
struct FVisCullCameraGPU
{
    FShaderMat4 CurrViewProj;          //   0..63
    FShaderMat4 PrevViewProj;          //  64..127
    UNICORN_FLOAT3 CameraPos;          // 128..139
    float Pad0;                        // 140..143
    FShaderMat4 ViewProjUnjit;         // 144..207
    FShaderMat4 PrevViewProjUnjit;     // 208..271
    FShaderMat4 InvViewProjUnjit;      // 272..335
    FShaderMat4 CurrView;              // 336..399
    FShaderMat4 PrevView;              // 400..463
    float CurrProjP00;                 // 464..467
    float CurrProjP11;                 // 468..471
    float CurrNearZ;                   // 472..475
    float Pad1;                        // 476..479
    float PrevProjP00;                 // 480..483
    float PrevProjP11;                 // 484..487
    float PrevNearZ;                   // 488..491
    float Pad2;                        // 492..495
    UNICORN_FLOAT4 FrustumPlanes[6];   // 496..591 (normalized Reverse-Z planes: L, R, B, T, Far, Near)
    UNICORN_UINT   MaterialBufferIdx;  // 592..595
    UNICORN_UINT   OverrideBufferIdx;  // 596..599
    UNICORN_UINT   Pad3;               // 600..603
    UNICORN_UINT   Pad4;               // 604..607
};
#ifdef __cplusplus
static_assert(sizeof(FVisCullCameraGPU) == 608, "FVisCullCameraGPU must be 608 bytes");
#endif

// 192 bytes per-shadow-view GPU culling descriptor (shared across CSM cascades and point-light cube faces)
struct FShadowCullViewGPU
{
    FShaderMat4 ViewProj;                  //   0..63
    UNICORN_FLOAT4 FrustumPlanes[6];       //  64..159 (normalized Reverse-Z planes: L, R, B, T, Far, Near)
    UNICORN_FLOAT4 SphereCullCenterRadius; // 160..175 (xyz=light pos, w=light radius; w<=0 disables sphere cull)
    UNICORN_FLOAT4 ViewOriginAndFlags;     // 176..191 (xyz=view origin, w=flags)
};

// 16 bytes per-shadow-view aligned MeshTask indirect dispatch slot
struct FShadowTaskArgsSlotGPU
{
    UNICORN_UINT GroupCountX;
    UNICORN_UINT GroupCountY;
    UNICORN_UINT GroupCountZ;
    UNICORN_UINT Pad0;
};

// 48 bytes per-instance dynamic material override (M30-3 / GAP-07)
struct FInstanceMaterialOverrideGPU
{
    float HitFlashColorAndStrength[4];
    float RimColorAndStrength[4];
    float EffectParams[4]; // x=DissolveAmount, y=OcclusionFade, z=FogBias, w=0
};

// 8 bytes per-vertex sparse morph delta range (M30-4 / GAP-09)
struct FMorphRangeGPU
{
    UNICORN_UINT Offset;
    UNICORN_UINT Count;
};

// 4 bytes typed float element (M30-4 / GAP-09)
struct FFloatElemGPU
{
    float Value;
};

// 32 bytes sparse GPU morph target vertex delta (M30-4 / GAP-09)
struct FMorphDeltaGPU
{
    UNICORN_UINT TargetIndex;
    float PosDelta[3];
    float NormDelta[3];
    UNICORN_UINT Pad0;
};

// ----------------------------------------------------------------------------
// ReSTIR PT (GRIS Reconnection Shift Mapping) Structures
// ----------------------------------------------------------------------------

// 80 bytes per-pixel primary surface snapshot (full-res ping-pong [2])
// 96 bytes per-pixel ReSTIR PT primary surface snapshot (including Substrate ClearCoat)
struct FReSTIRPTPrimarySurfaceGPU
{
    UNICORN_FLOAT3 WorldPos;      //  0..11
    float LinearDepth;            // 12..15 (0 = sky/miss)
    UNICORN_FLOAT3 Normal;        // 16..27
    float Roughness;              // 28..31
    UNICORN_FLOAT3 BaseColor;     // 32..43 (uncorrupted physical albedo)
    float Metallic;               // 44..47
    UNICORN_FLOAT3 DirectRad;     // 48..59
    UNICORN_UINT Flags;           // 60..63 (bit0=bValidSurface, bit1=bHasPackedPrevUV, bits2..31=PrevUV)
    UNICORN_FLOAT3 PsrThroughput; // 64..75 (1.0 primary, or mirror Fresnel chain throughput)
    UNICORN_UINT PackedViewOct;   // 76..79 (16+16-bit octahedral incident view vector V)
    float ClearCoat;              // 80..83
    float ClearCoatRoughness;     // 84..87
    UNICORN_UINT PadCoat0;        // 88..91
    UNICORN_UINT PadCoat1;        // 92..95
};

// 64 bytes per-pixel ReSTIR PT reconnection reservoir
struct FReSTIRPTReservoirGPU
{
    UNICORN_FLOAT3 RcPos;       //  0..11 (reconnection vertex x_rc, or unit sky dir when Flags & 2)
    float WeightSum;            // 12..15
    UNICORN_FLOAT3 RcNormal;    // 16..27
    UNICORN_UINT M;             // 28..31
    UNICORN_FLOAT3 RcRadiance;  // 32..43 (full suffix outgoing radiance L_rc)
    float W;                    // 44..47 (unbiased contribution weight UCW)
    UNICORN_FLOAT3 VisiblePos;  // 48..59 (x_1 world pos where x_rc was sampled)
    UNICORN_UINT Flags;         // 60..63 (bit0=bValid, bit1=bIsSky, bit2=bIsGlossyOrDelta)
};

// 384 bytes ReSTIR PT uniform buffer
struct FReSTIRPTUniformGPU
{
    FShaderMat4 InvViewProj;               //   0..63
    FShaderMat4 ViewProjUnjit;             //  64..127
    FShaderMat4 PrevViewProjUnjit;         // 128..191
    UNICORN_FLOAT3 CameraPos;              // 192..203
    float NearZ;                           // 204..207
    UNICORN_FLOAT3 PrevCameraPos;          // 208..219
    float PadCam;                          // 220..223
    UNICORN_FLOAT3 DirLightDir;            // 224..235
    float DirLightIntensity;               // 236..239
    UNICORN_FLOAT3 DirLightColor;          // 240..251
    UNICORN_UINT PointLightBufIdx;         // 252..255
    UNICORN_UINT PointLightCount;          // 256..259
    UNICORN_UINT ViewportW;                // 260..263
    UNICORN_UINT ViewportH;                // 264..267
    UNICORN_UINT FrameIndex;               // 268..271
    UNICORN_UINT SamplesPerPixel;          // 272..275
    UNICORN_UINT MaxBounces;               // 276..279
    UNICORN_UINT RRStartBounce;            // 280..283
    UNICORN_UINT ModeFlags;                // 284..287 (bit1=EmissiveNEE, bit2=EnableSky, high16=RisM)
    UNICORN_UINT TLASSlot;                 // 288..291
    UNICORN_UINT LinearRepeatSamplerIdx;   // 292..295
    UNICORN_UINT LinearClampSamplerIdx;    // 296..299
    UNICORN_UINT GPUSceneInstanceBufIdx;   // 300..303
    UNICORN_UINT GPUSceneVertexBufIdx;     // 304..307
    UNICORN_UINT GPUSceneRTIndexBufIdx;    // 308..311
    UNICORN_UINT GPUSceneRTTriMatBufIdx;   // 312..315
    UNICORN_UINT GPUSceneMaterialBufIdx;   // 316..319
    UNICORN_UINT GPUSceneRTInstInfoBufIdx; // 320..323
    UNICORN_UINT EmissiveTriBufIdx;        // 324..327
    UNICORN_UINT EmissiveTriCount;         // 328..331
    UNICORN_UINT EmissiveTriLookupBufIdx;  // 332..335
    UNICORN_UINT SkinnedRTInstBufIdx;      // 336..339
    UNICORN_UINT SkinnedRTInstCount;       // 340..343
    UNICORN_UINT DecalBufIdx;              // 344..347
    UNICORN_UINT DecalCount;               // 348..351
    UNICORN_UINT MaxTemporalM;             // 352..355
    UNICORN_UINT SpatialNeighbors;         // 356..359
    UNICORN_UINT SpatialRadiusPx;          // 360..363
    UNICORN_UINT ReuseFlags;               // 364..367 (bit0=Temporal, bit1=Spatial, bit2=HasHistory)
    UNICORN_FLOAT3 SkyTint;                // 368..379
    float TimeSec;                         // 380..383
};

// 64 bytes full-resolution Ray Tracing SVGF Denoiser uniform buffer
struct FRTDenoiserUniformGPU
{
    UNICORN_UINT ViewportW;        //  0..3
    UNICORN_UINT ViewportH;        //  4..7
    UNICORN_UINT AccumFrameCount;  //  8..11 (0=无累积/动态, >=2=静态无偏累积帧数 N)
    UNICORN_UINT Flags;            // 12..15 (bit0=bHasHistory, bit1=bEnableTemporal, bit2=bDemodulateAlbedo, bit3=bAccumFrozen, bit4=bFireflySuppress)
    float PhiColor;                // 16..19
    float PhiNormal;               // 20..23
    float PhiDepth;                // 24..27
    float MinPhiLum;               // 28..31
    float RoughnessWeight;         // 32..35
    float MaxHistLen;              // 36..39
    float Pad0;                    // 40..43
    float Pad1;                    // 44..47
    float Pad2;                    // 48..51
    float Pad3;                    // 52..55
    float Pad4;                    // 56..59
    float Pad5;                    // 60..63
};

// 64 bytes native HLSL NRD-ReBLUR algorithm uniform buffer
struct FReBLURUniformGPU
{
    UNICORN_UINT ViewportW;         //  0..3
    UNICORN_UINT ViewportH;         //  4..7
    UNICORN_UINT AccumFrameCount;   //  8..11 (0=dynamic, >=2=static unbiased accum N)
    UNICORN_UINT FrameIndex;        // 12..15
    UNICORN_UINT Flags;             // 16..19 (bit0=HasHist, bit1=Temporal, bit2=Demod, bit3=Frozen, bit4=PrePass, bit5=HistFix)
    UNICORN_UINT MaxAccumFrames;    // 20..23
    UNICORN_UINT MaxFastAccumFrames;// 24..27
    UNICORN_UINT HistoryFixFrames;  // 28..31
    float MaxBlurRadius;            // 32..35
    float AntiLagStrength;          // 36..39
    float PlaneDistSensitivity;     // 40..43
    float NormalPower;              // 44..47
    float HitDistScale;             // 48..51
    float RoughnessSensitivity;     // 52..55
    float NearZ;                    // 56..59
    float Pad0;                     // 60..63
};

// 176-byte incremental GPU Scene scatter upload record (16B target header + 160B FGPUSceneInstance)
struct FGPUSceneDirtyInstanceGPU
{
    UNICORN_UINT       TargetInstanceSlot; //  0..3
    UNICORN_UINT       DirtyFlags;         //  4..7
    UNICORN_UINT       Pad0;               //  8..11
    UNICORN_UINT       Pad1;               // 12..15
    FGPUSceneInstance  Payload;            // 16..175
};

// 256-byte UE 5.9 Virtual Shadow Map (VSM) clipmap & page-pool uniform
struct FVSMUniformGPU
{
    FShaderMat4       InvViewProj;          //   0..63
    FShaderMat4       LightViewProj0;       //  64..127
    UNICORN_FLOAT3 CameraPos;               // 128..139
    float          NearZ;                   // 140..143
    UNICORN_FLOAT3 SunDirToLight;           // 144..155
    float          ContactShadowLengthCm;   // 156..159
    UNICORN_UINT   ViewportW;               // 160..163
    UNICORN_UINT   ViewportH;               // 164..167
    UNICORN_UINT   VirtualPageDim;          // 168..171 (e.g. 128 -> 16K virtual shadow map @ 128px pages)
    UNICORN_UINT   PhysicalPoolPagesX;      // 172..175 (e.g. 32 -> 4096x4096 physical page pool)
    UNICORN_UINT   MaxPhysicalPages;        // 176..179
    UNICORN_UINT   FrameIndex;              // 180..183
    UNICORN_UINT   DirtyPageListBufIdx;     // 184..187
    UNICORN_UINT   DirtyPageCountBufIdx;    // 188..191
    FShaderMat4       ViewProj;             // 192..255 (jittered camera ViewProj matching SceneDepth for ContactShadow)
};

// 4-byte VSM virtual page table entry (bit0=bRequested, bit1=bMapped, bits 16..31=PhysicalPageIdx)
struct FVSMVirtualPageEntryGPU
{
    UNICORN_UINT PackedEntry;
};

#ifdef __cplusplus
static_assert(sizeof(FVSMUniformGPU) == 256, "FVSMUniformGPU must be 256 bytes");
static_assert(sizeof(FVSMVirtualPageEntryGPU) == 4, "FVSMVirtualPageEntryGPU must be 4 bytes");
static_assert(sizeof(FGPUSceneDirtyInstanceGPU) == 176, "FGPUSceneDirtyInstanceGPU must be 176 bytes");
static_assert(sizeof(FPackedMaterialClosestHitPayload) == 32, "FPackedMaterialClosestHitPayload must be 32 bytes");
static_assert(sizeof(FGPUEmissiveSourceTriangle) == 64, "FGPUEmissiveSourceTriangle must be 64 bytes");
static_assert(sizeof(FSkinnedRTInstanceGPU) == 112, "FSkinnedRTInstanceGPU must be 112 bytes");
static_assert(sizeof(FReBLURUniformGPU) == 64, "FReBLURUniformGPU must be 64 bytes");
static_assert(sizeof(FRTDenoiserUniformGPU) == 64, "FRTDenoiserUniformGPU must be 64 bytes");
static_assert(sizeof(FReSTIRPTPrimarySurfaceGPU) == 96, "FReSTIRPTPrimarySurfaceGPU must be 96 bytes");
static_assert(sizeof(FReSTIRPTReservoirGPU) == 64, "FReSTIRPTReservoirGPU must be 64 bytes");
static_assert(sizeof(FReSTIRPTUniformGPU) == 384, "FReSTIRPTUniformGPU must be 384 bytes");
static_assert(sizeof(FGPUMeshlet) == 64, "FGPUMeshlet must be 64 bytes");
static_assert(sizeof(FGPUSceneInstance) == 160, "FGPUSceneInstance must be 160 bytes");
static_assert(sizeof(FGPUMeshletInstance) == 8, "FGPUMeshletInstance must be 8 bytes");
static_assert(sizeof(FGPUMaterialData) == 64, "FGPUMaterialData must be 64 bytes");
static_assert(sizeof(FGPUDrawIndexedIndirectCommand) == 20, "FGPUDrawIndexedIndirectCommand must be 20 bytes");
static_assert(sizeof(FGPUDrawMeshTasksIndirectCommand) == 12, "FGPUDrawMeshTasksIndirectCommand must be 12 bytes");
static_assert(sizeof(FCompactedTriMetaGPU) == 8, "FCompactedTriMetaGPU must be 8 bytes");
static_assert(sizeof(FLightingCompositeUniformGPU) == 288, "FLightingCompositeUniformGPU must be 288 bytes");
static_assert(sizeof(FPathTracingUniformGPU) == 368, "FPathTracingUniformGPU must be 368 bytes");
static_assert(sizeof(FRTInstanceInfo) == 16, "FRTInstanceInfo must be 16 bytes");
static_assert(sizeof(FDDGIPointLightGPU) == 32, "FDDGIPointLightGPU must be 32 bytes");
static_assert(sizeof(FDDGIVolumeUniformGPU) == 320, "FDDGIVolumeUniformGPU must be 320 bytes");
static_assert(sizeof(FPointShadowFaceGPU) == 80, "FPointShadowFaceGPU must be 80 bytes");
static_assert(sizeof(FCSMShadowHeaderGPU) == 448, "FCSMShadowHeaderGPU must be 448 bytes");
static_assert(sizeof(FCSMShadowDataGPU) == 4288, "FCSMShadowDataGPU must be 4288 bytes");
static_assert(sizeof(FReSTIRViewUniformGPU) == 352, "FReSTIRViewUniformGPU must be 352 bytes");
static_assert(sizeof(FGPUEmissiveTriangle) == 64, "FGPUEmissiveTriangle must be 64 bytes");
static_assert(sizeof(FStaticMeshVertexGPU) == 48, "FStaticMeshVertexGPU must be 48 bytes");
static_assert(sizeof(FClusterViewUniformGPU) == 256, "FClusterViewUniformGPU must be 256 bytes");
static_assert(sizeof(FClusterLightGPU) == 48, "FClusterLightGPU must be 48 bytes");
static_assert(sizeof(FClusterAABBGPU) == 32, "FClusterAABBGPU must be 32 bytes");
static_assert(sizeof(FDenoiseViewUniformGPU) == 16, "FDenoiseViewUniformGPU must be 16 bytes");
static_assert(sizeof(FDecalViewUniformGPU) == 80, "FDecalViewUniformGPU must be 80 bytes");
static_assert(sizeof(FDecalEntryGPU) == 128, "FDecalEntryGPU must be 128 bytes");
static_assert(sizeof(FSkyCloudUniformGPU) == 128, "FSkyCloudUniformGPU must be 128 bytes");
static_assert(sizeof(FReSTIRReservoirGPU) == 64, "FReSTIRReservoirGPU must be 64 bytes");
static_assert(sizeof(FParticleGPU) == 64, "FParticleGPU must be 64 bytes");
static_assert(sizeof(FParticleEmitterGPU) == 80, "FParticleEmitterGPU must be 80 bytes");
static_assert(sizeof(FStandaloneBillboardGPU) == 64, "FStandaloneBillboardGPU must be 64 bytes");
static_assert(sizeof(FParticleViewUniformGPU) == 240, "FParticleViewUniformGPU must be 240 bytes");
static_assert(sizeof(FTranslucentViewUniformGPU) == 112, "FTranslucentViewUniformGPU must be 112 bytes");
static_assert(sizeof(FTranslucentAssetGPU) == 128, "FTranslucentAssetGPU must be 128 bytes");
static_assert(sizeof(FTranslucentProcGPU) == 96, "FTranslucentProcGPU must be 96 bytes");
static_assert(sizeof(FSkinRestVertexGPU) == 64, "FSkinRestVertexGPU must be 64 bytes");
static_assert(sizeof(FVisCullCameraGPU) == 608, "FVisCullCameraGPU must be 608 bytes");
static_assert(sizeof(FShadowCullViewGPU) == 192, "FShadowCullViewGPU must be 192 bytes");
static_assert(sizeof(FShadowTaskArgsSlotGPU) == 16, "FShadowTaskArgsSlotGPU must be 16 bytes");
static_assert(sizeof(FClusterGridEntryGPU) == 8, "FClusterGridEntryGPU must be 8 bytes");
static_assert(sizeof(FUIntElemGPU) == 4, "FUIntElemGPU must be 4 bytes");
static_assert(sizeof(FTriangleIndicesGPU) == 12, "FTriangleIndicesGPU must be 12 bytes");
static_assert(sizeof(FDDGIRayPayloadGPU) == 16, "FDDGIRayPayloadGPU must be 16 bytes");
static_assert(sizeof(FDDGIVoxelCellGPU) == 16, "FDDGIVoxelCellGPU must be 16 bytes");
static_assert(sizeof(FVisResolveCameraGPU) == 336, "FVisResolveCameraGPU must be 336 bytes");
static_assert(sizeof(FTAAViewUniformGPU) == 128, "FTAAViewUniformGPU must be 128 bytes");
static_assert(sizeof(FForwardDrawMatricesGPU) == 144, "FForwardDrawMatricesGPU must be 144 bytes");
static_assert(sizeof(FSkeletalDrawMatricesGPU) == 160, "FSkeletalDrawMatricesGPU must be 160 bytes");
static_assert(sizeof(FVegetationDrawMatricesGPU) == 192, "FVegetationDrawMatricesGPU must be 192 bytes");
static_assert(sizeof(FSkinnedOutVertexGPU) == 32, "FSkinnedOutVertexGPU must be 32 bytes");
static_assert(sizeof(FInstanceMaterialOverrideGPU) == 48, "FInstanceMaterialOverrideGPU must be 48 bytes");
static_assert(sizeof(FMorphRangeGPU) == 8, "FMorphRangeGPU must be 8 bytes");
static_assert(sizeof(FFloatElemGPU) == 4, "FFloatElemGPU must be 4 bytes");
static_assert(sizeof(FMorphDeltaGPU) == 32, "FMorphDeltaGPU must be 32 bytes");
static_assert(sizeof(FTranslucentViewFullGPU) == 368, "FTranslucentViewFullGPU must be 368 bytes");
#endif

// ----------------------------------------------------------------------------
// Cluster DAG & 4-ary BVH Hierarchy Structures (GPU-Driven Hierarchical Culling)
// ----------------------------------------------------------------------------

// 64-byte BVH node for HierarchyCullCS (Root at index 0 per model, rebased in GPUScene)
struct FGPUBVHNode
{
    float BoundsCenter[3];
    float BoundsRadius;
    float MaxParentLODError;
    float MinLODError;
    UNICORN_UINT ChildOffset;      // Global BVH node offset (internal) or global meshlet offset (leaf)
    UNICORN_UINT ChildCount;       // bit31 = bIsLeaf, bits 0..30 = child/cluster count
    UNICORN_UINT Level;
    UNICORN_UINT Pad0;
    UNICORN_UINT Pad1;
    UNICORN_UINT Pad2;
    float LODBoundsCenter[3];
    float LODBoundsRadius;
};

// 48-byte per-cluster LOD cut descriptor (1:1 parallel with MeshletBuffer)
struct FGPUClusterLODInfo
{
    float SelfLODBoundsCenter[3];   // Creation group sphere (immutable after creation, used for SelfErrPx)
    float SelfLODBoundsRadius;
    float ParentLODBoundsCenter[3]; // Parent group sphere (set when grouped into parent, used for ParentErrPx)
    float ParentLODBoundsRadius;
    float LODError;                 // 0.0 for Level 0; creation GroupError for Level >= 1
    float ParentLODError;           // Parent GroupError; 1e30f for DAG roots
    UNICORN_UINT LODLevel;
    UNICORN_UINT GroupID;
};

// 8-byte candidate BVH node queue entry emitted by InstanceCullCS / HierarchyCullCS
struct FGPUCandidateNode
{
    UNICORN_UINT InstanceID;
    UNICORN_UINT NodeIndex;
};

#ifdef __cplusplus
static_assert(sizeof(FGPUBVHNode) == 64, "FGPUBVHNode must be 64 bytes");
static_assert(sizeof(FGPUClusterLODInfo) == 48, "FGPUClusterLODInfo must be 48 bytes");
static_assert(sizeof(FGPUCandidateNode) == 8, "FGPUCandidateNode must be 8 bytes");
#endif

#endif // UNICORN_SHARED_GPU_TYPES_H
