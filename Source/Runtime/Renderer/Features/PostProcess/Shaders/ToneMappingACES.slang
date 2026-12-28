// ============================================================================
// HDR Bloom Composite + ACES Filmic Tone Mapping Pass (Slang First-Class Backend)
// ============================================================================
[[vk::binding(0, 0)]] Texture2D<float4> BindlessTextures[];
[[vk::binding(1, 0)]] SamplerState BindlessSamplers[];

struct FToneMapPC
{
    uint HDRTexIdx;
    uint BloomTexIdx;
    uint SamplerIdx;
    float Exposure;
    float BloomIntensity;
    uint bUseBloom;
    uint Pad0;
    uint Pad1;
};

[[vk::push_constant]]
ConstantBuffer<FToneMapPC> PC;

struct FVSOutput
{
    float4 Position : SV_Position;
    [[vk::location(0)]] float2 UV : TEXCOORD0;
};

[shader("vertex")]
FVSOutput MainVS(uint VertexID : SV_VertexID)
{
    FVSOutput Out;
    Out.UV = float2((VertexID << 1) & 2, VertexID & 2);
    Out.Position = float4(Out.UV * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    return Out;
}

// Narkowicz 2015 ACES Filmic Tone Mapping curve
float3 ACESFilm(float3 X)
{
    const float A = 2.51;
    const float B = 0.03;
    const float C = 2.43;
    const float D = 0.59;
    const float E = 0.14;
    return saturate((X * (A * X + B)) / (X * (C * X + D) + E));
}

[shader("fragment")]
float4 MainPS(FVSOutput Input) : SV_Target
{
    SamplerState S = BindlessSamplers[NonUniformResourceIndex(PC.SamplerIdx)];
    float3 HDR = BindlessTextures[NonUniformResourceIndex(PC.HDRTexIdx)].Sample(S, Input.UV).rgb;
    if (PC.bUseBloom != 0u)
    {
        float3 Bloom = BindlessTextures[NonUniformResourceIndex(PC.BloomTexIdx)].Sample(S, Input.UV).rgb;
        HDR += Bloom * PC.BloomIntensity;
    }
    if (any(isnan(HDR)) || any(isinf(HDR)))
    {
        return float4(1.0, 0.0, 1.0, 0.0);
    }
    return float4(ACESFilm(HDR * PC.Exposure), 1.0);
}
