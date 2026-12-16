import Common;

struct CullAndScatterPushConstants
{
    GlobalData *g_GlobalData;
    Mesh *g_indirectData;
    RenderableData *renderableData;
    uint32_t *renderableIndices;
    CullView * cullView;
    uint32_t numRenderables;
};

[shader("compute")]
[numthreads(64, 1, 1)]
void main(uniform CullAndScatterPushConstants pushConstants, uint3 threadId: SV_DispatchThreadID)
{
    if (threadId.x >= pushConstants.numRenderables)
        return;

    RenderableData renderable = pushConstants.renderableData[threadId.x];
    uint16_t meshID = renderable.mesh;
    if (isInsideFrustum(
            pushConstants.g_GlobalData,
            pushConstants.cullView,
            renderable.transformRow0,
            renderable.transformRow1,
            renderable.transformRow2,
            pushConstants.g_indirectData[meshID].bbMin,
            pushConstants.g_indirectData[meshID].bbMax))
    {
        uint16_t numLODs = pushConstants.g_indirectData[meshID].numLods;
        if (numLODs > 0)
        {
            float4 renderablePos = float4(renderable.transformRow0.w,
                                          renderable.transformRow1.w,
                                          renderable.transformRow2.w,
                                          1.0f);

            float distance = length(renderablePos - pushConstants.cullView->cameraPos) * 0.2f;

            uint index = clamp(uint(floor(distance + 1.0f)), 0u, uint(numLODs));
            if (distance > 1.0f)
            {
                meshID = pushConstants.g_indirectData[meshID].lodMeshes[index - 1];
            }
        }

        uint32_t localIdx = pushConstants.g_indirectData[meshID].instanceCount++;
        uint32_t writeIndex = pushConstants.g_indirectData[meshID].firstInstance + localIdx;
        pushConstants.renderableIndices[writeIndex] = threadId.x;
    }
}
