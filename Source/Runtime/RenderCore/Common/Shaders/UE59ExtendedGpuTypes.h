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

// __UE59_STRUCT_ANCHOR__

#ifdef __cplusplus
static_assert(sizeof(FHalfEdgeTangentAdjGPU) == 16, "FHalfEdgeTangentAdjGPU must be 16 bytes");
static_assert(sizeof(FDynamicWindFieldGPU) == 32, "FDynamicWindFieldGPU must be 32 bytes");
static_assert(sizeof(FWindSpringStateGPU) == 32, "FWindSpringStateGPU must be 32 bytes");
// __UE59_ASSERT_ANCHOR__
#endif

#endif
