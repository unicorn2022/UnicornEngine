// ============================================================================
// UE 5.9 Extended Shared C++/HLSL GPU Contracts (Zero Raw Byte Offsets)
// Kept modular so pass-local GPU struct additions compile incrementally in <5s
// without forcing full-engine StaticMesh.h rebuilds.
// ============================================================================
#ifndef UNICORN_UE59_EXTENDED_GPU_TYPES_H
#define UNICORN_UE59_EXTENDED_GPU_TYPES_H

#ifdef __cplusplus
#include "SharedGpuTypes.h"
#else
#include "/RenderCore/Common/SharedGpuTypes.h"
#endif

// 16-byte UE 5.9 Half-Edge 1-ring tangent recompute adjacency entry (zero atomics)
struct FHalfEdgeTangentAdjGPU
{
    UNICORN_UINT NeighborVertA;
    UNICORN_UINT NeighborVertB;
    float        UVDeltaU;
    float        UVDeltaV;
};

// 32-byte UE 5.9 analytical damped-harmonic wind field parameters
struct FDynamicWindFieldGPU
{
    UNICORN_FLOAT4 WindDirAndSpeed;    // xyz = normalized dir, w = wind speed (m/s)
    UNICORN_FLOAT4 GustFreqAndDamping; // x = gust freq, y = damping ratio zeta, z = angular freq omega0, w = dt
};

// 32-byte per-node/branch wind spring state (Tier-1 AsyncCompute DynamicWind)
struct FWindSpringStateGPU
{
    UNICORN_FLOAT4 DisplacementAndPhase; // xyz = world offset cm, w = phase seed
    UNICORN_FLOAT4 VelocityAndStiffness; // xyz = velocity cm/s, w = stiffness scale
};

// 32-byte Next-Gen ReSTIR GI Hot Reservoir (50% smaller than legacy 64B FReSTIRReservoirGPU!)
struct FReSTIRGIHotReservoirGPU
{
    float          WeightSum;              //  0..3  (UCW or RIS weight sum)
    float          TargetPdf;              //  4..7  (target integrand p_hat at canonical pixel)
    UNICORN_UINT   PackedMAndAge;          //  8..11 (low16=M confidence cap, high16=SampleAge)
    UNICORN_UINT   PackedRadianceRGB9E5;   // 12..15 (HDR indirect radiance L_o(x2 -> x1))
    UNICORN_FLOAT3 SamplePos;              // 16..27 (secondary hit world position x2)
    UNICORN_UINT   PackedSampleNormalOct16;// 28..31 (Oct16x2 secondary surface normal n2)
};

// 16-byte Next-Gen ReSTIR GI Cold Sample Payload (fetched only on accepted spatial/shift candidates)
struct FReSTIRGIColdSampleGPU
{
    UNICORN_FLOAT3 VisiblePos;             //  0..11 (primary creation point x1 for exact Jacobian)
    UNICORN_UINT   PackedVisNormalAndFlags;// 12..15 (low24=Oct12x2 n1, high8=PathFlags/Cascade)
};

// 16-byte 3-Cascade SHARC (Spatial Hash Radiance Cache) world-space cell entry
struct FSHARCCellGPU
{
    UNICORN_UINT HashKeyLow;               //  0..3  (open-addressed 64-bit spatial-directional key)
    UNICORN_UINT HashKeyHigh;              //  4..7
    UNICORN_UINT PackedRadianceRGB9E5;     //  8..11 (temporally filtered multi-bounce radiance)
    UNICORN_UINT SampleCountAndAge;        // 12..15 (low16=SampleCount, high16=StaleFrames)
};

// 64-byte SHARC 3-Cascade World-Space Radiance Cache uniform header
struct FSHARCUniformGPU
{
    UNICORN_FLOAT3 CameraCenter;           //  0..11
    float          BaseVoxelSizeCm;        // 12..15 (16.0 cm cascade 0; 64 cm cascade 1; 256 cm cascade 2)
    UNICORN_UINT   TableCapacity;          // 16..19 (power-of-two open-addressed hash capacity)
    UNICORN_UINT   FrameIndex;             // 20..23
    float          TemporalHysteresis;     // 24..27
    UNICORN_UINT   MaxStaleFrames;         // 28..31
    UNICORN_FLOAT4 SkyFallbackRadiance;    // 32..47
    UNICORN_UINT   bEnableSH1Directional;  // 48..51 (1 = optional 32B SH1 L1 directional gradient mode active)
    UNICORN_UINT   SH1PayloadBufIdx;       // 52..55 (Bindless index of companion 16B FSHARCSH1PayloadGPU table)
    UNICORN_UINT   Reserved[2];            // 56..63
};

// 112-byte UE 5.9 Hillaire Physical Sky Atmosphere Multi-LUT parameters
struct FSkyAtmosphereLUTUniformGPU
{
    UNICORN_FLOAT3 SunDir;                 //   0..11
    float          BottomRadiusKm;         //  12..15 (6360.0 km)
    UNICORN_FLOAT3 RayleighScattering;     //  16..27 (5.802e-3, 13.558e-3, 33.1e-3 /km)
    float          TopRadiusKm;            //  28..31 (6460.0 km)
    UNICORN_FLOAT3 MieScattering;          //  32..43 (3.996e-3 /km)
    float          MieAnisotropyG;         //  44..47 (0.80)
    UNICORN_FLOAT3 OzoneAbsorption;        //  48..59 (0.650e-3, 1.881e-3, 0.085e-3 /km)
    float          CameraAltitudeKm;       //  60..63 (0.05 km)
    UNICORN_FLOAT3 SunColor;               //  64..75
    float          SunIntensity;           //  76..79
    UNICORN_FLOAT3 GroundAlbedo;           //  80..91 (0.3, 0.3, 0.3)
    float          MieExtinctionRatio;     //  92..95 (1.11)
    UNICORN_UINT   TransmittanceWidth;     //  96..99 (256)
    UNICORN_UINT   TransmittanceHeight;    // 100..103 (64)
    UNICORN_UINT   SkyViewWidth;           // 104..107 (192)
    UNICORN_UINT   SkyViewHeight;          // 108..111 (108)
};

// 160-byte UE 5.9 Temporal Super Resolution (TSR) uniform buffer
struct FTSRUniformGPU
{
    FShaderMat4    InvViewProj;              //   0..63
    FShaderMat4    PrevViewProj;             //  64..127
    UNICORN_FLOAT2 JitterOffsetPixels;       // 128..135 (sub-pixel Halton jitter in [-0.5, 0.5])
    UNICORN_UINT   InputWidth;               // 136..139
    UNICORN_UINT   InputHeight;              // 140..143
    UNICORN_UINT   OutputWidth;              // 144..147
    UNICORN_UINT   OutputHeight;             // 148..151
    float          HistorySharpness;         // 152..155
    UNICORN_UINT   bHasHistory;              // 156..159
};

// 32-byte UE 5.9 256-Bin EV100 Luminance Histogram Auto-Exposure state
struct FAutoExposureStateGPU
{
    float        CurrentExposureScale;       //  0..3
    float        TargetEV100;                //  4..7
    float        MinLogLum;                  //  8..11
    float        InvLogLumRange;             // 12..15
    float        AdaptationSpeedUp;          // 16..19
    float        AdaptationSpeedDown;        // 20..23
    float        DeltaTimeSec;               // 24..27
    UNICORN_UINT TotalWeightedPixels;        // 28..31
};

// 80-byte ReSTIR GI previous-frame inverse camera matrix contract for 0-Cold-Buffer x1 reconstruction
struct FReSTIRPrevCameraGPU
{
    FShaderMat4 PrevInvViewProj; //  0..63
    float       PrevNearZ;       // 64..67
    UNICORN_UINT PrevFullW;      // 68..71
    UNICORN_UINT PrevFullH;      // 72..75
    UNICORN_UINT PrevFrameIdx;   // 76..79
};

// 16-byte UE5 Nanite-style Persistent Threads MPMP Hierarchy Work-Stealing Queue State
struct FPersistentHierarchyQueueStateGPU
{
    UNICORN_UINT Head;         //  0..3  (monotonic pop cursor)
    UNICORN_UINT Tail;         //  4..7  (monotonic push cursor)
    UNICORN_UINT ActiveItems;  //  8..11 (in-flight + queued BVH nodes; 0 = tree fully drained)
    UNICORN_UINT ReadyTail;    // 12..15 (committed written tail visible to poppers)
};

// 16-byte Race-Free Fixed-Point Atomic Radiance Accumulator Cell for 3-Cascade SHARC
struct FSHARCAccumCellGPU
{
    UNICORN_UINT RadFixedR;   //  0..3  (quantized fixed-point radiance * 1024)
    UNICORN_UINT RadFixedG;   //  4..7
    UNICORN_UINT RadFixedB;   //  8..11
    UNICORN_UINT SampleCount; // 12..15 (atomic concurrent hit counter)
};

// 16-byte VisibilityResolve 8x8 Tile Substrate 3-bit Topology Material Binning Counters
struct FVisTileBinCountersGPU
{
    UNICORN_UINT SimpleTileCount;  //  0..3  (pure single-slab standard PBR opaque tiles)
    UNICORN_UINT ComplexTileCount; //  4..7  (multi-slab ClearCoat/Sheen/Subsurface/Overrides tiles)
    UNICORN_UINT SkyTileCount;     //  8..11 (100% sky/empty tiles fast-cleared with analytic far MV)
    UNICORN_UINT TotalTiles;       // 12..15
};

// 16-byte Nanite 128 KB Virtual Geometry Cluster Page Table Entry
struct FNanitePageTableEntryGPU
{
    UNICORN_UINT PhysicalPageIndex;    //  0..3  (0xFFFFFFFF = paged out / non-resident)
    UNICORN_UINT FlagsAndHierarchyLvl; //  4..7  (bit0=bResident, bit1=bRootPinned, bits8..15=HierarchyDepth)
    UNICORN_UINT ClusterOffset;        //  8..11 (first global meshlet in this 128 KB virtual page)
    UNICORN_UINT ClusterCount;         // 12..15 (clusters packed into this 128 KB virtual page)
};

// 16-byte GPU -> Host Nanite Streaming Page-Fault Priority Queue Request
struct FNanitePageFaultRequestGPU
{
    UNICORN_UINT VirtualPageIndex;     //  0..3
    UNICORN_UINT PriorityKey;          //  4..7  (quantized projected screen error * 1024 for max-priority streaming)
    UNICORN_UINT FrameIndex;           //  8..11
    UNICORN_UINT InstanceHint;         // 12..15
};

// 32-byte Next-Gen Glossy Specular ReSTIR Hot Reservoir (GGX Half-Vector Jacobian Spatial Reuse)
struct FSpecReSTIRHotReservoirGPU
{
    float          WeightSum;              //  0..3  (unbiased contribution weight UCW)
    float          TargetPdf;              //  4..7  (GGX NDF * L_lum * NdotL integrand at canonical pixel)
    UNICORN_UINT   PackedMAndRough;        //  8..11 (low16=M, bit16=Valid, bits17..31=Roughness*32767)
    UNICORN_UINT   PackedRadianceRGB9E5;   // 12..15 (incident glossy radiance L_i(x2 -> x1))
    UNICORN_FLOAT3 SamplePos;              // 16..27 (secondary reflection hit world position x2)
    UNICORN_UINT   PackedSampleNormalOct16;// 28..31 (Oct16x2 secondary surface normal n2)
};

// 96-byte Multi-View Persistent Hierarchy Cull VSM Dirty Shadow Frustum Contract
struct FMultiViewShadowCullUniformGPU
{
    FShaderMat4  LightViewProj0;           //  0..63  (Directional VSM 16K virtual shadow projection)
    UNICORN_UINT VSMPageTableBufIdx;       // 64..67  (FVSMVirtualPageEntryGPU 128x128 page table)
    UNICORN_UINT ShadowClusterOutBufIdx;   // 68..71  (Output FGPUMeshletInstance shadow clusters hitting dirty VSM pages)
    UNICORN_UINT ShadowClusterCountBufIdx; // 72..75  (Atomic surviving VSM shadow cluster counter)
    UNICORN_UINT VirtualPageDim;           // 76..79  (128 -> 16,384^2 virtual shadow map)
    float        ShadowErrorScalePx;       // 80..83  (Texels per clip unit for shadow LOD cut)
    float        ShadowMaxPixelError;      // 84..87  (Shadow cluster LOD error threshold, e.g. 2.0 px)
    UNICORN_UINT MaxShadowClusters;        // 88..91  (Buffer capacity)
    UNICORN_UINT bHasActiveVSMView;        // 92..95  (1 = Multi-View VSM dirty page culling enabled)
};

// 96-byte VSM Physical Page Indirect/SW Shadow Cluster Rasterizer Contract
struct FVSMPhysicalPageRasterUniformGPU
{
    FShaderMat4  LightViewProj0;           //  0..63  (16K Virtual Shadow projection)
    UNICORN_UINT VirtualPageDim;           // 64..67  (128 -> 16,384^2 virtual texels)
    UNICORN_UINT PhysicalPoolPagesX;       // 68..71  (32 -> 4096^2 physical page pool)
    UNICORN_UINT PageTexelSize;            // 72..75  (128 texels per physical page)
    float        MicroClusterThresholdPx;  // 76..79  (e.g. 32.0 virtual shadow texels -> SW 32-bit atomic max-depth)
    UNICORN_UINT MaxShadowClusters;        // 80..83
    UNICORN_UINT MaxLargeDrawClusters;     // 84..87
    UNICORN_UINT FrameIndex;               // 88..91
    UNICORN_UINT Pad0;                     // 92..95
};

// 224-byte Glossy Specular ReSTIR Dual-MV Virtual Hit-Point Temporal Reuse Uniform Contract
struct FSpecTemporalUniformGPU
{
    FShaderMat4    InvViewProj;     //   0..63
    FShaderMat4    PrevViewProj;    //  64..127
    FShaderMat4    PrevInvViewProj; // 128..191
    UNICORN_FLOAT3 CameraPos;       // 192..203
    float          NearZ;           // 204..207
    UNICORN_FLOAT3 PrevCameraPos;   // 208..219
    UNICORN_UINT   FrameIndex;      // 220..223
};

// 16-byte Companion L1 Spherical Harmonics Directional Gradient Payload (forms 32B SH1 World Cell with FSHARCCellGPU)
struct FSHARCSH1PayloadGPU
{
    UNICORN_FLOAT3 DominantDir; //  0..11 (Normalized L1 radiant hemisphere dominant axis)
    float          Anisotropy;  // 12..15 (Directional concentration in [0, 1]; 0 = isotropic, 1 = unidirectional)
};

// 16-byte Unsigned-Biased Fixed-Point Atomic L1 Direction Accumulator for Race-Free Wave-Coalesced SHARC Injection
struct FSHARCSH1AccumCellGPU
{
    UNICORN_UINT BiasedDirFixedX; //  0..3  (round((N.x * 0.5 + 0.5) * LumaWeight * 256))
    UNICORN_UINT BiasedDirFixedY; //  4..7
    UNICORN_UINT BiasedDirFixedZ; //  8..11
    UNICORN_UINT LumaWeightFixed; // 12..15 (round(LumaWeight * 256))
};

// __UE59_STRUCT_ANCHOR__

#ifdef __cplusplus
static_assert(sizeof(FHalfEdgeTangentAdjGPU) == 16, "FHalfEdgeTangentAdjGPU must be 16 bytes");
static_assert(sizeof(FDynamicWindFieldGPU) == 32, "FDynamicWindFieldGPU must be 32 bytes");
static_assert(sizeof(FWindSpringStateGPU) == 32, "FWindSpringStateGPU must be 32 bytes");
static_assert(sizeof(FReSTIRGIHotReservoirGPU) == 32, "FReSTIRGIHotReservoirGPU must be 32 bytes");
static_assert(sizeof(FReSTIRGIColdSampleGPU) == 16, "FReSTIRGIColdSampleGPU must be 16 bytes");
static_assert(sizeof(FSHARCCellGPU) == 16, "FSHARCCellGPU must be 16 bytes");
static_assert(sizeof(FSHARCUniformGPU) == 64, "FSHARCUniformGPU must be 64 bytes");
static_assert(sizeof(FSkyAtmosphereLUTUniformGPU) == 112, "FSkyAtmosphereLUTUniformGPU must be 112 bytes");
static_assert(sizeof(FTSRUniformGPU) == 160, "FTSRUniformGPU must be 160 bytes");
static_assert(sizeof(FAutoExposureStateGPU) == 32, "FAutoExposureStateGPU must be 32 bytes");
static_assert(sizeof(FReSTIRPrevCameraGPU) == 80, "FReSTIRPrevCameraGPU must be 80 bytes");
static_assert(sizeof(FPersistentHierarchyQueueStateGPU) == 16, "FPersistentHierarchyQueueStateGPU must be 16 bytes");
static_assert(sizeof(FSHARCAccumCellGPU) == 16, "FSHARCAccumCellGPU must be 16 bytes");
static_assert(sizeof(FVisTileBinCountersGPU) == 16, "FVisTileBinCountersGPU must be 16 bytes");
static_assert(sizeof(FNanitePageTableEntryGPU) == 16, "FNanitePageTableEntryGPU must be 16 bytes");
static_assert(sizeof(FNanitePageFaultRequestGPU) == 16, "FNanitePageFaultRequestGPU must be 16 bytes");
static_assert(sizeof(FSpecReSTIRHotReservoirGPU) == 32, "FSpecReSTIRHotReservoirGPU must be 32 bytes");
static_assert(sizeof(FMultiViewShadowCullUniformGPU) == 96, "FMultiViewShadowCullUniformGPU must be 96 bytes");
static_assert(sizeof(FVSMPhysicalPageRasterUniformGPU) == 96, "FVSMPhysicalPageRasterUniformGPU must be 96 bytes");
static_assert(sizeof(FSpecTemporalUniformGPU) == 224, "FSpecTemporalUniformGPU must be 224 bytes");
static_assert(sizeof(FSHARCSH1PayloadGPU) == 16, "FSHARCSH1PayloadGPU must be 16 bytes");
static_assert(sizeof(FSHARCSH1AccumCellGPU) == 16, "FSHARCSH1AccumCellGPU must be 16 bytes");
// __UE59_ASSERT_ANCHOR__
#endif

#endif
