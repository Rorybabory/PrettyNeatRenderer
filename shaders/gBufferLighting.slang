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


[vk::push_constant]
GBufferLightingPushConstants pushConstants;

[shader("fragment")]
float4 main(VSOutput input)
{
    float depth = g_textures[pushConstants.gBufferDepth].Sample(input.Uv).x;
    float3 viewPos = ReconstructViewPosition(input.Uv, depth, pushConstants.pGlobalData->invProj);
    float4 lightViewPos = mul(pushConstants.pGlobalData->view, float4(pushConstants.pGlobalData->lightPos.xyz, 1.0f));
    float3 LightVec = lightViewPos.xyz - viewPos.xyz;
    float4 albedo = g_textures[pushConstants.gBufferAlbedo].Sample(input.Uv);
    float4 material = g_textures[pushConstants.gBufferMaterial].Sample(input.Uv);
    material.b = pow(material.b, 4.0f);

    if (albedo.w < 0.5f)
    {
        discard;
    }


    float3 N = OctahedralDecode(g_textures[pushConstants.gBufferNormal].Sample(input.Uv).xy);
    float3 L = normalize(LightVec);
    float3 V = normalize(-viewPos.xyz);
    float3 R = reflect(-L, N);
    float3 diffuse = max(dot(N, L), 0.0025);
    float3 specular = pow(max(dot(R, V), 0.0), 16.0) * 0.75;
    float3 ambient = float3(0.0f, 0.0f, 0.0f);
    // Sample from texture
    float3 color = albedo.rgb;

    float3 I = normalize(viewPos);
    float3 reflectionUV = reflect(I, normalize(N));
    float3 worldR = mul(reflectionUV, (float3x3)pushConstants.pGlobalData->view);
    float3 reflection = g_texturesCube[pushConstants.pGlobalData->cubemap].SampleLevel(worldR, 0).rgb;
    // return float4(N, 1.0f);
    // return float4((diffuse + specular + ambient) * color.rgb * material.b, 1.0);
    // return float4(material.bbb, 1.0f);
    return float4(reflection.xyz, 1.0f);
}
