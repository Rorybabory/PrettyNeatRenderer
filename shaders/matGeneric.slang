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
    output.color = float4(g_textures[input.baseTextureID].Sample(input.UV).rgb * input.Factor, 1.0f);
    float3 sampledNormal = g_textures[input.normalTextureID].Sample(input.UV).rgb;
    float3 normal = normalize(mul(sampledNormal * 2 - 1, float3x3(input.T, input.B, input.N)));
    output.normal = OctahedralEncode(normal);
    output.material = float4(g_textures[input.MRTextureID].Sample(input.UV).rg, g_textures[input.AOTextureID].Sample(input.UV).b, 0.0f);
    // if (input.alphaTextureID != 0)
    // {
    //     float alpha = g_textures[input.alphaTextureID].Sample(input.UV).r;
    //     if (alpha < 0.5f)
    //     {
    //         discard;
    //     }
    // }
    return output;
}
