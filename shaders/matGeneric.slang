import Common;

struct VSInput
{
    float3 Pos;
    float3 Normal;
    float2 UV;
};


struct VSOutput
{
    float4 Pos : SV_POSITION;
    float3 Normal;
    float2 UV;
    float3 Factor;
    float3 LightVec;
    float3 ViewVec;
    uint32_t baseTextureID;
    uint32_t bumpTextureID;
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

[shader("vertex")]
VSOutput main(VSInput input, uniform MatGenericPushConstants pushConstants, uint instanceIndex: SV_VulkanInstanceID)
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

    output.Normal = mul((float3x3)mul(pushConstants.globalData->view, modelMat4), input.Normal);
    output.UV = input.UV;
    output.Pos = mul(pushConstants.globalData->projection, mul(pushConstants.globalData->view, worldPos));
    output.Factor = 1.0f;
    // Calculate view vectors required for lighting
    float4 fragPos = mul(pushConstants.globalData->view, worldPos);
    float4 lightViewPos = mul(pushConstants.globalData->view, float4(pushConstants.globalData->lightPos.xyz, 1.0f));
    output.LightVec = lightViewPos.xyz - fragPos.xyz;
    output.ViewVec = -fragPos.xyz;
    output.baseTextureID = renderData.textureIDs_0_3.x;
    output.bumpTextureID = renderData.textureIDs_0_3.y;
    output.alphaTextureID = renderData.textureIDs_0_3.z;
    return output;
}

[shader("fragment")]
float4 main(VSOutput input)
{
    // Phong lighting
    float3 N = normalize(input.Normal);
    float3 L = normalize(input.LightVec);
    float3 V = normalize(input.ViewVec);
    float3 R = reflect(-L, N);
    float3 diffuse = max(dot(N, L), 0.0025);
    float3 specular = pow(max(dot(R, V), 0.0), 16.0) * 0.75;
    float3 ambient = float3(0.2f, 0.2f, 0.2f);
    // Sample from texture
    float3 color = g_textures[input.baseTextureID].Sample(input.UV).rgb * input.Factor;
    if (input.alphaTextureID != 0)
    {
        float alpha = g_textures[input.alphaTextureID].Sample(input.UV).r;
        if (alpha < 0.5f)
        {
            discard;
        }
    }
    
    return float4((diffuse + specular + ambient) * color.rgb, 1.0);
}
