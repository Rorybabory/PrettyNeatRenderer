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
};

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
    output.Pos = mul(pushConstants.globalData->shadowViewProj, worldPos);
    return output;
}


[shader("fragment")]
void main(VSOutput input)
{
    return;
}
