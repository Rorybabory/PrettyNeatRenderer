import Common;

struct ClearIndirectPushConstants
{
    Mesh *g_indirectData;
    uint32_t numMeshes;
};

[shader("compute")]
[numthreads(64, 1, 1)]
void main(uniform ClearIndirectPushConstants pushConstants, uint3 threadId: SV_DispatchThreadID)
{
    if (threadId.x >= pushConstants.numMeshes)
        return;

    pushConstants.g_indirectData[threadId.x].instanceCount.store(0);
}
