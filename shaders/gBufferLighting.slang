import Common;

struct VSOutput
{
    float4 Pos : SV_POSITION;
    float2 Uv : TEXCOORD0;
};

struct GBufferLightingPushConstants
{
    GlobalData * pGlobalData;
    TextureID gBufferAlbedo;
    TextureID gBufferNormal;
    TextureID gBufferMaterial;
    TextureID gBufferDepth;
};

[[vk::binding(0, 0)]]
Sampler2D g_textures[4096];

[[vk::binding(0, 0)]]
SamplerCube g_texturesCube[4096];

[shader("vertex")]
VSOutput main(uint vertexId : SV_VertexID)
{
    VSOutput output;
    uint id = (3 - vertexId) % 3;
    float2 uv = float2((id << 1) & 2, id & 2);
    output.Uv = uv;
    output.Pos = float4(uv * 2.0 - 1.0, 0.0, 1.0);
    return output;
}

float D_GGX(float NdotH, float a)
{
    float a2 = a * a;
    float d = NdotH * NdotH * (a2 - 1.0) + 1.0;
    return a2 / (3.1415 * d * d);
}
float V_SmithGGXCorrelated(float NdotV, float NdotL, float a)
{
    float a2 = a * a;
    float gv = NdotL * sqrt(NdotV * NdotV * (1.0 - a2) + a2);
    float gl = NdotV * sqrt(NdotL * NdotL * (1.0 - a2) + a2);
    return 0.5 / (gv + gl);
}
float3 F_Schlick(float VdotH, float3 F0)
{
    return F0 + (1.0 - F0) * pow(1.0 - VdotH, 5.0);
}
float3 F_SchlickRoughness(float3 F0, float cosTheta, float roughness)
{
    return F0 + (max(float3(1.0 - roughness), F0) - F0) * pow(clamp(1.0 - cosTheta, 0.0, 1.0), 5.0);
}

// tonemapper copied from khronos group's tonemapping repo: https://github.com/KhronosGroup/ToneMapping/blob/main/PBR_Neutral/pbrNeutral.glsl
float3 PBRNeutralToneMapping(float3 color) {
    const float startCompression = 0.8 - 0.04;
    const float desaturation = 0.15;

    float x = min(color.r, min(color.g, color.b));
    float offset = x < 0.08 ? x - 6.25 * x * x : 0.04;
    color -= offset;

    float peak = max(color.r, max(color.g, color.b));
    if (peak < startCompression) return color;

    const float d = 1. - startCompression;
    float newPeak = 1. - d * d / (peak + d - startCompression);
    color *= newPeak / peak;

    float g = 1. - 1. / (desaturation * (peak - newPeak) + 1.);
    return lerp(color, newPeak * float3(1, 1, 1), g);
}

[vk::push_constant]
GBufferLightingPushConstants pushConstants;

#define PI 3.14159f

[shader("fragment")]
float4 main(VSOutput input)
{
    int3 pixelCoord = int3(int2(input.Pos.xy), 0);
    float depth = g_textures[pushConstants.gBufferDepth].Load(pixelCoord).x;
    float4 albedo = g_textures[pushConstants.gBufferAlbedo].Load(pixelCoord);
    float2 encodedNormal = g_textures[pushConstants.gBufferNormal].Load(pixelCoord).xy;
    float4 material = g_textures[pushConstants.gBufferMaterial].Load(pixelCoord);

    float3 viewPos = ReconstructViewPosition(input.Uv, depth, pushConstants.pGlobalData->invProj);
    float4 lightViewPos = mul(pushConstants.pGlobalData->view, float4(pushConstants.pGlobalData->lightPos.xyz, 1.0f));
    float3 LightVec = lightViewPos.xyz - viewPos.xyz;
    material.b = pow(material.b, 4.0f);

    if (albedo.w < 0.5f)
    {
        float3 viewDir = normalize(ReconstructViewPosition(input.Uv, 1.0f, pushConstants.pGlobalData->invProj));
        float3 worldDir = mul(viewDir, (float3x3)pushConstants.pGlobalData->view);
        float3 sky = g_texturesCube[pushConstants.pGlobalData->skybox].SampleLevel(worldDir, 0.0f).rgb;
        return float4(PBRNeutralToneMapping(sky), 1.0f);
    }


    float3 N = OctahedralDecode(encodedNormal);
    float3 L = normalize(LightVec);
    float3 V = normalize(-viewPos.xyz);

    // Prevent normal-mapped normals from tilting away from the camera
    float rawNdotV = dot(N, V);
    if (rawNdotV < 0.0f)
    {
        N = normalize(N - V * (rawNdotV - 1e-4f));
    }

    float3 H = normalize(V + L);

    float NdotV = abs(dot(N, V)) + 1e-5;
    float NdotL = saturate(dot(N, L));
    float NdotH = saturate(dot(N, H));
    float VdotH = saturate(dot(V, H));
    float metallic = material.r;
    float perceptualRoughness = clamp(material.g, 0.045f, 1.0f);
    float a = perceptualRoughness * perceptualRoughness;
    float3 F0 = lerp(0.04f.xxx, albedo.rgb, metallic);
    float3 F = F_Schlick(VdotH, F0);
    float3 specular = D_GGX(NdotH, a) * V_SmithGGXCorrelated(NdotV, NdotL, a) * F;
    float3 kD = (1.0f - F) * (1.0f - metallic);

    static const float3 SUN_RADIANCE = float3(1.0f, 0.92f, 0.80f) * 10.0f;
    static const float AMBIENT_RADIANCE = 0.75f;
    float3 Lo = (kD * albedo.rgb / PI + specular) * SUN_RADIANCE * NdotL;

    float3 a_F = F_SchlickRoughness(F0, max(dot(N, V), 0.0f), perceptualRoughness);
    float3 a_kD = (1.0f - a_F) * (1.0f - metallic);

    float3 worldN = mul(N, (float3x3)pushConstants.pGlobalData->view);
    float3 worldR = mul(reflect(-V, N), (float3x3)pushConstants.pGlobalData->view);

    float3 a_irradiance = g_texturesCube[pushConstants.pGlobalData->irradiance].SampleLevel(worldN, 0).rgb;
    float3 a_diffuse = a_irradiance * albedo.rgb;
    float3 a_prefilteredColor = g_texturesCube[pushConstants.pGlobalData->specular].SampleLevel(worldR, perceptualRoughness * 5.0f).rgb;
    float2 lutUv = clamp(float2(max(dot(N, V), 0.0f), perceptualRoughness), 0.01f, 0.99f);
    float2 brdf = g_textures[pushConstants.pGlobalData->brdfLut].Sample(lutUv).rg;
    float3 a_specular = a_prefilteredColor * (F0 * brdf.x + brdf.y);
    float3 ambient = (a_kD * a_diffuse + a_specular) * material.b * AMBIENT_RADIANCE;

    float4 shadowClip = mul(pushConstants.pGlobalData->viewToShadow, float4(viewPos + N * 0.03f, 1.0f));
    float3 shadowNDC = shadowClip.xyz / shadowClip.w;
    float2 shadowUV = shadowNDC.xy * 0.5f + 0.5f;
    float curDepth = shadowNDC.z;

    float shadow = 1.0f;
    if (shadowUV.x >= 0.0f && shadowUV.x <= 1.0f &&
        shadowUV.y >= 0.0f && shadowUV.y <= 1.0f &&
        curDepth >= 0.0f && curDepth <= 1.0f)
    {
        uint shadowW, shadowH;
        g_textures[pushConstants.pGlobalData->shadowMap].GetDimensions(shadowW, shadowH);
        float2 texelSize = 1.0f / float2(shadowW, shadowH);

        float lit = 0.0f;
        [unroll]
        for (int x = -1; x <= 1; ++x)
        {
            [unroll]
            for (int y = -1; y <= 1; ++y)
            {
                float mapDepth = g_textures[pushConstants.pGlobalData->shadowMap].Sample(shadowUV + float2(x, y) * texelSize).x;
                lit += (curDepth <= mapDepth) ? 1.0f : 0.0f;
            }
        }
        shadow = lit / 9.0f;
    }

    return float4(PBRNeutralToneMapping(ambient + Lo * shadow), 1.0f);
    // float3 R = reflect(-L, N);
    // float3 diffuse = max(dot(N, L), 0.0025);
    // float3 specular = pow(max(dot(R, V), 0.0), 16.0) * 0.75;
    // float3 ambient = float3(0.0f, 0.0f, 0.0f);
    // Sample from texture
    // float3 color = albedo.rgb;

    // float3 I = normalize(viewPos);
    // float3 reflectionUV = reflect(I, normalize(N));
    // float3 worldR = mul(reflectionUV, (float3x3)pushConstants.pGlobalData->view);
    // float3 reflection = g_texturesCube[pushConstants.pGlobalData->skybox].SampleLevel(worldR, 0).rgb;
    // return float4(N, 1.0f);
    // return float4((diffuse + specular + ambient) * color.rgb * material.b, 1.0);
    // return float4(material.bbb, 1.0f);
    // return float4(reflection.xyz, 1.0f);
}
