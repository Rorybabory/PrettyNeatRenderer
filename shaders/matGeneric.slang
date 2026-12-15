import Common;

struct VSInput
{
    float3 Pos;
    float3 Normal;
    float2 UV;
    float4 tangent; //w channel is the sign of the bitangent
};


struct VSOutput
{
    float4 Pos : SV_POSITION;
    float2 UV;
    float3 Factor;
    float3 LightVec;
    float3 ViewVec;
    float3 T;
    float3 B;
    float3 N;

    uint32_t baseTextureID;
    uint32_t normalTextureID;
    uint32_t MRTextureID;
    uint32_t AOTextureID;
    uint32_t alphaTextureID;
};

[[vk::binding(0, 0)]]
Sampler2D g_textures[4096];


struct MatGenericPushConstants
{
    GlobalData *globalData;
    RenderableData *renderableData;
    uint32_t *renderableIndices;
    bool useIndices;
};

[vk::push_constant]
MatGenericPushConstants pushConstants;


[shader("vertex")]
VSOutput main(VSInput input, uint instanceIndex: SV_VulkanInstanceID)
{
    VSOutput output;
    RenderableData renderData;
    if (pushConstants.useIndices)
    {
        renderData = pushConstants.renderableData[pushConstants.renderableIndices[instanceIndex]];
    } else {
        renderData = pushConstants.renderableData[instanceIndex];
    }
    float4x4 modelMat4 = float4x4(
        renderData.transformRow0,
        renderData.transformRow1,
        renderData.transformRow2,
        float4(0.0f, 0.0f, 0.0f, 1.0f));

    float4 worldPos = mul(modelMat4, float4(input.Pos, 1.0f));
    float3x3 normalMatrix = (float3x3)mul(pushConstants.globalData->view, modelMat4);
    output.N = normalize(mul(normalMatrix, input.Normal));
    output.T = normalize(mul(normalMatrix, input.tangent.xyz));
    output.B = cross(output.N, output.T) * input.tangent.w;
    output.UV = input.UV;
    output.Pos = mul(pushConstants.globalData->projection, mul(pushConstants.globalData->view, worldPos));
    output.Factor = 1.0f;
    // Calculate view vectors required for lighting
    float4 fragPos = mul(pushConstants.globalData->view, worldPos);
    float4 lightViewPos = mul(pushConstants.globalData->view, float4(pushConstants.globalData->lightPos.xyz, 1.0f));
    output.LightVec = lightViewPos.xyz - fragPos.xyz;
    output.ViewVec = -fragPos.xyz;
    output.baseTextureID = renderData.textureIDs_0_3.x;
    output.normalTextureID = renderData.textureIDs_0_3.y;
    output.MRTextureID = renderData.textureIDs_0_3.z;
    output.AOTextureID = renderData.textureIDs_0_3.w;
    output.alphaTextureID = renderData.textureIDs_4_5.x;
    return output;
}

struct GBufferOutput {
    float4 color : SV_Target0;
    float2 normal : SV_Target1;
    float4 material : SV_Target2;
};

[shader("fragment")]
GBufferOutput main(VSOutput input)
{
    GBufferOutput output;
    float4 color = float4(1.0f, 1.0f, 1.0f, 1.0f);
    if (input.baseTextureID != 0xFFFF)
    {
        color = g_textures[input.baseTextureID].Sample(input.UV).rgba;
    }
    output.color = float4(color.rgb * input.Factor, 1.0f);

    float3 normal = normalize(input.N);
    if (input.normalTextureID != 0xFFFF)
    {
        float3 sampledNormal = g_textures[input.normalTextureID].Sample(input.UV).rgb;
        normal = normalize(mul(sampledNormal * 2.0f - 1.0f, float3x3(input.T, input.B, input.N)));
    }
    output.normal = OctahedralEncode(normal);

    float2 mr = float2(0.0f, 0.5f);
    if (input.MRTextureID != 0xFFFF)
    {
        mr = g_textures[input.MRTextureID].Sample(input.UV).bg; // x = metallic (B), y = roughness (G)
    }
    float ao = 1.0f;
    if (input.AOTextureID != 0xFFFF)
    {
        ao = g_textures[input.AOTextureID].Sample(input.UV).r;
    }

    output.material = float4(mr.x, mr.y, ao, 0.0f);
    if (color.a < 0.5f)
    {
        discard;
    }
    if (input.alphaTextureID != 0xFFFF)
    {
        float alpha = g_textures[input.alphaTextureID].Sample(input.UV).r;
        if (alpha < 0.5f)
        {
            discard;
        }
    }
    return output;
}
