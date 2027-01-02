// ============================================================================
// HDR Bloom Composite + Exact UE 5.9 ACES Filmic Tone Mapping Pass (Slang)
// Identical math to ToneMappingACES.usf (Epic ACESCommon + FilmToneMap).
// ============================================================================
[[vk::binding(0, 0)]] Texture2D<float4> BindlessTextures[];
[[vk::binding(1, 0)]] SamplerState BindlessSamplers[];
[[vk::binding(3, 0)]] ByteAddressBuffer BindlessBuffers[];

static const float UE59_PI = 3.14159265359;

struct FAutoExposureStateGPU
{
    float CurrentExposureScale;
    float TargetEV100;
    float MinLogLum;
    float InvLogLumRange;
    float AdaptationSpeedUp;
    float AdaptationSpeedDown;
    float DeltaTimeSec;
    uint  TotalWeightedPixels;
};

struct FToneMapPC
{
    uint HDRTexIdx;
    uint BloomTexIdx;
    uint SamplerIdx;
    float Exposure;
    float BloomIntensity;
    uint bUseBloom;
    uint ExposureStateBufIdx;
    uint bUseAutoExposure;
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
    Out.Position = float4(Out.UV * 2.0 - 1.0, 0.0, 1.0);
    return Out;
}

float UE59_Log10(float X)
{
    return log2(X) * 0.3010299956639812;
}

float3 UE59_Log10_3(float3 X)
{
    return log2(X) * 0.3010299956639812;
}

float UE59_RgbToSaturation(float3 RGB)
{
    float MinRGB = min(min(RGB.r, RGB.g), RGB.b);
    float MaxRGB = max(max(RGB.r, RGB.g), RGB.b);
    return (max(MaxRGB, 1e-10) - max(MinRGB, 1e-10)) / max(MaxRGB, 1e-2);
}

float UE59_RgbToHue(float3 RGB)
{
    float Hue = 0.0;
    if (!(RGB.r == RGB.g && RGB.g == RGB.b))
    {
        Hue = (180.0 / UE59_PI) * atan2(sqrt(3.0) * (RGB.g - RGB.b), 2.0 * RGB.r - RGB.g - RGB.b);
    }
    if (Hue < 0.0) Hue += 360.0;
    return clamp(Hue, 0.0, 360.0);
}

float UE59_CenterHue(float Hue, float CenterH)
{
    float H = Hue - CenterH;
    if (H < -180.0) H += 360.0;
    else if (H > 180.0) H -= 360.0;
    return H;
}

float UE59_RgbToYc(float3 RGB)
{
    float R = RGB.r, G = RGB.g, B = RGB.b;
    float Chroma = sqrt(max(B * (B - G) + G * (G - R) + R * (R - B), 0.0));
    return (B + G + R + 1.75 * Chroma) / 3.0;
}

float UE59_SigmoidShaper(float X)
{
    float T = max(1.0 - abs(0.5 * X), 0.0);
    float Y = 1.0 + sign(X) * (1.0 - T * T);
    return 0.5 * Y;
}

float UE59_GlowFwd(float YcIn, float GlowGainIn, float GlowMid)
{
    if (YcIn <= (2.0 / 3.0) * GlowMid) return GlowGainIn;
    if (YcIn >= 2.0 * GlowMid) return 0.0;
    return GlowGainIn * (GlowMid / max(YcIn, 1e-6) - 0.5);
}

float3 UE59_LinearToSRGB(float3 Lin)
{
    Lin = max(Lin, float3(0.0, 0.0, 0.0));
    float3 Lo = Lin * 12.92;
    float3 Hi = 1.055 * pow(Lin, 1.0 / 2.4) - 0.055;
    return float3(
        Lin.r <= 0.0031308 ? Lo.r : Hi.r,
        Lin.g <= 0.0031308 ? Lo.g : Hi.g,
        Lin.b <= 0.0031308 ? Lo.b : Hi.b);
}

float3 UE59_SRGBToLinear(float3 Srgb)
{
    Srgb = saturate(Srgb);
    float3 Lo = Srgb / 12.92;
    float3 Hi = pow((Srgb + 0.055) / 1.055, 2.4);
    return float3(
        Srgb.r <= 0.04045 ? Lo.r : Hi.r,
        Srgb.g <= 0.04045 ? Lo.g : Hi.g,
        Srgb.b <= 0.04045 ? Lo.b : Hi.b);
}

float UE59_IGN(float2 Px)
{
    return frac(52.9829189 * frac(dot(Px, float2(0.06711056, 0.00583715))));
}

float3 UE59_ACESFilmicToneMap(float3 LinearSRGB)
{
    const float3x3 sRGB_2_XYZ = float3x3(
        0.4123907993, 0.3575843394, 0.1804807884,
        0.2126390059, 0.7151686788, 0.0721923154,
        0.0193308187, 0.1191947798, 0.9505321522);
    const float3x3 XYZ_2_sRGB = float3x3(
         3.2409699419, -1.5373831776, -0.4986107603,
        -0.9692436363,  1.8759675015,  0.0415550574,
         0.0556300797, -0.2039769589,  1.0569715142);
    const float3x3 D65_2_D60 = float3x3(
         1.0130349146, 0.0061052578, -0.0149709436,
         0.0076982301, 0.9981633521, -0.0050320385,
        -0.0028413174, 0.0046851567,  0.9245061375);
    const float3x3 D60_2_D65 = float3x3(
         0.9872240087, -0.0061132286, 0.0159532883,
        -0.0075983718,  1.0018614847, 0.0053300358,
         0.0030725771, -0.0050959615, 1.0816806031);
    const float3x3 XYZ_2_AP1 = float3x3(
         1.6410233797, -0.3248032942, -0.2364246952,
        -0.6636628587,  1.6153315917,  0.0167563477,
         0.0117218943, -0.0082844420,  0.9883948585);
    const float3x3 AP1_2_XYZ = float3x3(
         0.6624541811, 0.1340042065, 0.1561876870,
         0.2722287168, 0.6740817658, 0.0536895174,
        -0.0055746495, 0.0040607335, 1.0103391003);
    const float3x3 AP0_2_AP1 = float3x3(
         1.4514393161, -0.2365107469, -0.2149285693,
        -0.0765537734,  1.1762296998, -0.0996759264,
         0.0083161484, -0.0060324498,  0.9977163014);
    const float3x3 AP1_2_AP0 = float3x3(
         0.6954522414, 0.1406786965, 0.1638690622,
         0.0447945634, 0.8596711185, 0.0955343182,
        -0.0055258826, 0.0040252103, 1.0015006723);
    const float3 AP1_RGB2Y = float3(0.2722287168, 0.6740817658, 0.0536895174);
    const float3x3 BlueCorrect = float3x3(
        0.9404372683, -0.0183068787, 0.0778696104,
        0.0083786969,  0.8286599939, 0.1629613092,
        0.0005471261, -0.0008833746, 1.0003362486);
    const float3x3 BlueCorrectInv = float3x3(
         1.06318,     0.0233956, -0.0865726,
        -0.0106337,   1.20632,   -0.19569,
        -0.000590887, 0.00105248, 0.999538);

    const float3x3 sRGB_2_AP1 = mul(XYZ_2_AP1, mul(D65_2_D60, sRGB_2_XYZ));
    const float3x3 AP1_2_sRGB = mul(XYZ_2_sRGB, mul(D60_2_D65, AP1_2_XYZ));
    const float3x3 BlueCorrectAP1    = mul(AP0_2_AP1, mul(BlueCorrect,    AP1_2_AP0));
    const float3x3 BlueCorrectInvAP1 = mul(AP0_2_AP1, mul(BlueCorrectInv, AP1_2_AP0));

    float3 ColorAP1 = mul(sRGB_2_AP1, max(LinearSRGB, float3(0.0, 0.0, 0.0)));
    const float BlueCorrection = 0.6;
    ColorAP1 = lerp(ColorAP1, mul(BlueCorrectAP1, ColorAP1), BlueCorrection);

    float3 ColorAP0 = mul(AP1_2_AP0, ColorAP1);

    // UE 5.9 RRT Glow module
    const float RRT_GLOW_GAIN = 0.05;
    const float RRT_GLOW_MID  = 0.08;
    float Sat = UE59_RgbToSaturation(ColorAP0);
    float YcIn = UE59_RgbToYc(ColorAP0);
    float GlowS = UE59_SigmoidShaper((Sat - 0.4) / 0.2);
    ColorAP0 *= (1.0 + UE59_GlowFwd(YcIn, RRT_GLOW_GAIN * GlowS, RRT_GLOW_MID));

    // UE 5.9 RRT Red modifier
    const float RRT_RED_SCALE = 0.82;
    const float RRT_RED_PIVOT = 0.03;
    const float RRT_RED_WIDTH = 135.0;
    float CenteredHue = UE59_CenterHue(UE59_RgbToHue(ColorAP0), 0.0);
    float HueT = smoothstep(0.0, 1.0, 1.0 - abs(2.0 * CenteredHue / RRT_RED_WIDTH));
    ColorAP0.r += (HueT * HueT) * Sat * (RRT_RED_PIVOT - ColorAP0.r) * (1.0 - RRT_RED_SCALE);

    float3 WorkingColor = max(mul(AP0_2_AP1, ColorAP0), float3(0.0, 0.0, 0.0));
    WorkingColor = lerp(dot(WorkingColor, AP1_RGB2Y).xxx, WorkingColor, 0.96);

    // UE 5.9 FilmToneMap default project curve
    const float FilmSlope     = 0.88;
    const float FilmToe       = 0.55;
    const float FilmShoulder  = 0.26;
    const float FilmBlackClip = 0.0;
    const float FilmWhiteClip = 0.04;
    const float ToeScale      = 1.0 + FilmBlackClip - FilmToe;
    const float ShoulderScale = 1.0 + FilmWhiteClip - FilmShoulder;
    const float InMatch       = 0.18;
    const float OutMatch      = 0.18;
    const float Bt            = (OutMatch + FilmBlackClip) / ToeScale - 1.0;
    const float ToeMatch      = UE59_Log10(InMatch) - 0.5 * log((1.0 + Bt) / (1.0 - Bt)) * (ToeScale / FilmSlope);
    const float StraightMatch = (1.0 - FilmToe) / FilmSlope - ToeMatch;
    const float ShoulderMatch = FilmShoulder / FilmSlope - StraightMatch;

    float3 LogColor      = UE59_Log10_3(max(WorkingColor, float3(1e-6, 1e-6, 1e-6)));
    float3 StraightColor = FilmSlope * (LogColor + StraightMatch);
    float3 ToeCurve      = (-FilmBlackClip) + (2.0 * ToeScale) / (1.0 + exp((-2.0 * FilmSlope / ToeScale) * (LogColor - ToeMatch)));
    float3 ShoulderCurve = (1.0 + FilmWhiteClip) - (2.0 * ShoulderScale) / (1.0 + exp((2.0 * FilmSlope / ShoulderScale) * (LogColor - ShoulderMatch)));

    float3 ToeColor = float3(
        LogColor.r < ToeMatch ? ToeCurve.r : StraightColor.r,
        LogColor.g < ToeMatch ? ToeCurve.g : StraightColor.g,
        LogColor.b < ToeMatch ? ToeCurve.b : StraightColor.b);
    float3 ShoulderColor = float3(
        LogColor.r > ShoulderMatch ? ShoulderCurve.r : StraightColor.r,
        LogColor.g > ShoulderMatch ? ShoulderCurve.g : StraightColor.g,
        LogColor.b > ShoulderMatch ? ShoulderCurve.b : StraightColor.b);

    float3 T = saturate((LogColor - ToeMatch) / (ShoulderMatch - ToeMatch));
    if (ShoulderMatch < ToeMatch) T = 1.0 - T;
    T = (3.0 - 2.0 * T) * T * T;
    float3 ToneColor = lerp(ToeColor, ShoulderColor, T);

    // Post-desat & inverse blue correct
    ToneColor = max(lerp(dot(ToneColor, AP1_RGB2Y).xxx, ToneColor, 0.93), float3(0.0, 0.0, 0.0));
    ToneColor = lerp(ToneColor, mul(BlueCorrectInvAP1, ToneColor), BlueCorrection);
    return saturate(mul(AP1_2_sRGB, ToneColor));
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
    float EffectiveExposure = PC.Exposure;
    if (PC.bUseAutoExposure != 0u)
    {
        ByteAddressBuffer ExpBuf = BindlessBuffers[NonUniformResourceIndex(PC.ExposureStateBufIdx)];
        FAutoExposureStateGPU ExpState = ExpBuf.Load<FAutoExposureStateGPU>(0u);
        float AutoScale = (ExpState.CurrentExposureScale >= 0.05 && ExpState.CurrentExposureScale <= 16.0)
            ? ExpState.CurrentExposureScale : 1.0;
        EffectiveExposure *= AutoScale;
    }
    float3 Mapped = UE59_ACESFilmicToneMap(max(HDR * EffectiveExposure, float3(0.0, 0.0, 0.0)));
    float Dither = (UE59_IGN(Input.Position.xy) + UE59_IGN(Input.Position.xy + float2(17.3, 31.7)) - 1.0) * (0.5 / 255.0);
    float3 OutLinear = UE59_SRGBToLinear(saturate(UE59_LinearToSRGB(Mapped) + Dither));
    return float4(OutLinear, 1.0);
}
