#include "render_graph.h"
#include "asset_loader.h"
#include <cassert>
#include <cstring>
#include <spdlog/spdlog.h>

RGRenderPassID RGAddRenderPass(RGRenderGraph &renderGraph, RGRenderPass &renderPass)
{
    renderGraph.pRenderPasses[renderGraph.numRenderPasses] = renderPass;
    return (RGRenderPassID)renderGraph.numRenderPasses++;
}

RGRenderPassID RGGetRenderPass(RGRenderGraph &renderGraph, const char *name)
{
    for (RGRenderPassID i = 0; i < renderGraph.numRenderPasses; ++i)
    {
        if (strcmp(renderGraph.pRenderPasses[i].name, name) == 0)
        {
            return i;
        }
    }
    return RG_INVALID_RENDER_PASS;
}

void checkTexBarrier(const RGResourceState *texStates, RGTextureResource res, RGResourceUsage newUsage, RGCompiledBarrier *barriers, uint32_t &numBarriers)
{
    RGResourceState s = texStates[res.texture];
    if ((newUsage != RG_USAGE_SHADER_READ || s.usage != newUsage) && numBarriers < RG_MAX_COMPILED_BARRIERS)
        barriers[numBarriers++] = {0, res.texture, RG_RESOURCE_IMAGE, s.stage, res.stage, s.usage, newUsage};
}

static bool findBufferInList(const RGBufferResource *list, uint16_t count, BufferID id, RGResourceStage &outStage)
{
    for (uint16_t i = 0; i < count; ++i)
    {
        if (list[i].buffer == id)
        {
            outStage = list[i].stage;
            return true;
        }
    }
    return false;
}

void checkBufBarrier(const RGResourceState *bufStates, RGBufferResource res, RGResourceUsage newUsage, RGCompiledBarrier *barriers, uint32_t &numBarriers)
{
    RGResourceState s = bufStates[res.buffer];
    if (s.usage != RG_USAGE_UNKNOWN && ((newUsage & RG_USAGE_SHADER_WRITE) || s.usage != newUsage) && numBarriers < RG_MAX_COMPILED_BARRIERS)
        barriers[numBarriers++] = {res.buffer, 0, RG_RESOURCE_BUFFER, s.stage, res.stage, s.usage, newUsage};
}

void collectBarriers(const RGRenderPass *pass, const RGResourceState *texStates, const RGResourceState *bufStates, RGCompiledBarrier *barriers, uint32_t &numBarriers)
{
    numBarriers = 0;
    RGResourceStage unusedStage;
    for (uint32_t j = 0; j < pass->numColorAttachments; ++j)
        checkTexBarrier(texStates, pass->pColorAttachments[j], RG_USAGE_COLOR_ATTACHMENT, barriers, numBarriers);
    for (uint32_t j = 0; j < pass->numTextureReads; ++j)
        checkTexBarrier(texStates, pass->pTextureReads[j], RG_USAGE_SHADER_READ, barriers, numBarriers);
    for (uint32_t j = 0; j < pass->numReadBuffers; ++j)
    {
        if (!findBufferInList(pass->pWriteBuffers, pass->numWriteBuffers, pass->pReadBuffers[j].buffer, unusedStage))
            checkBufBarrier(bufStates, pass->pReadBuffers[j], RG_USAGE_SHADER_READ, barriers, numBarriers);
    }
    for (uint32_t j = 0; j < pass->numWriteBuffers; ++j)
    {
        RGBufferResource res = pass->pWriteBuffers[j];
        RGResourceStage readStage;
        RGResourceUsage usage = RG_USAGE_SHADER_WRITE;
        if (findBufferInList(pass->pReadBuffers, pass->numReadBuffers, res.buffer, readStage))
        {
            usage = (RGResourceUsage)(RG_USAGE_SHADER_READ | RG_USAGE_SHADER_WRITE);
            res.stage = (RGResourceStage)(res.stage | readStage);
        }
        checkBufBarrier(bufStates, res, usage, barriers, numBarriers);
    }
    if (pass->depthStencilAttachment.texture != INVALID_TEXTURE)
        checkTexBarrier(texStates, pass->depthStencilAttachment, RG_USAGE_DEPTH_STENCIL_ATTACHMENT, barriers, numBarriers);
}

void RGCompileRenderGraph(RGRenderGraph &renderGraph, RGCompiledRenderGraph &compiledRenderGraph)
{
    compiledRenderGraph.numSteps = 0;
    uint32_t remainingPasses = renderGraph.numRenderPasses;

    RGResourceState texResourceStates[MAX_TEXTURES];
    RGResourceState bufferResourceStates[MAX_BUFFERS];
    bool renderPassesRun[RG_MAX_RENDER_PASSES];

    for (uint32_t i = 0; i < RG_MAX_RENDER_PASSES; ++i)
        renderPassesRun[i] = false;
    for (uint32_t i = 0; i < MAX_TEXTURES; ++i)
        texResourceStates[i] = {.usage = RG_USAGE_UNKNOWN, .stage = RG_STAGE_UNKNOWN};
    for (uint32_t i = 0; i < MAX_BUFFERS; ++i)
        bufferResourceStates[i] = {.usage = RG_USAGE_UNKNOWN, .stage = RG_STAGE_UNKNOWN};

    while (remainingPasses)
    {
        int32_t bestPass = -1;
        uint32_t bestNumBarriers = UINT32_MAX;
        RGCompiledBarrier bestBarriers[RG_MAX_COMPILED_BARRIERS];

        for (uint32_t i = 0; i < renderGraph.numRenderPasses; ++i)
        {
            if (renderPassesRun[i])
                continue;

            RGRenderPass *pass = &renderGraph.pRenderPasses[i];
            bool ranDependencies = true;
            for (uint32_t j = 0; j < pass->numDependencies; ++j)
            {
                if (!renderPassesRun[pass->pDependencies[j]])
                {
                    ranDependencies = false;
                    break;
                }
            }
            if (!ranDependencies)
                continue;

            RGCompiledBarrier barriers[RG_MAX_COMPILED_BARRIERS];
            uint32_t numBarriers = 0;
            collectBarriers(pass, texResourceStates, bufferResourceStates, barriers, numBarriers);

            if (numBarriers < bestNumBarriers)
            {
                bestPass = (int32_t)i;
                bestNumBarriers = numBarriers;
                memcpy(bestBarriers, barriers, numBarriers * sizeof(RGCompiledBarrier));
                if (bestNumBarriers == 0)
                    break;
            }
        }

        if (bestPass == -1)
        {
            spdlog::error("RGCompileRenderGraph: Dependency cycle or invalid dependency detected.");
            break;
        }

        renderPassesRun[bestPass] = true;
        RGRenderPass *chosen = &renderGraph.pRenderPasses[bestPass];

        RGCompiledStep &step = compiledRenderGraph.steps[compiledRenderGraph.numSteps++];
        step.renderPass = *chosen;
        step.numBarriers = bestNumBarriers;
        memcpy(step.pBarriers, bestBarriers, bestNumBarriers * sizeof(RGCompiledBarrier));

        for (uint32_t j = 0; j < chosen->numColorAttachments; ++j)
            texResourceStates[chosen->pColorAttachments[j].texture] = {RG_USAGE_COLOR_ATTACHMENT, chosen->pColorAttachments[j].stage};
        for (uint32_t j = 0; j < chosen->numTextureReads; ++j)
            texResourceStates[chosen->pTextureReads[j].texture] = {RG_USAGE_SHADER_READ, chosen->pTextureReads[j].stage};
        for (uint32_t j = 0; j < chosen->numReadBuffers; ++j)
            bufferResourceStates[chosen->pReadBuffers[j].buffer] = {RG_USAGE_SHADER_READ, chosen->pReadBuffers[j].stage};
        for (uint32_t j = 0; j < chosen->numWriteBuffers; ++j)
        {
            BufferID buf = chosen->pWriteBuffers[j].buffer;
            RGResourceStage stage = chosen->pWriteBuffers[j].stage;
            RGResourceStage readStage;
            if (findBufferInList(chosen->pReadBuffers, chosen->numReadBuffers, buf, readStage))
                bufferResourceStates[buf] = {(RGResourceUsage)(RG_USAGE_SHADER_READ | RG_USAGE_SHADER_WRITE), (RGResourceStage)(stage | readStage)};
            else
                bufferResourceStates[buf] = {RG_USAGE_SHADER_WRITE, stage};
        }
        if (chosen->depthStencilAttachment.texture != INVALID_TEXTURE)
            texResourceStates[chosen->depthStencilAttachment.texture] = {RG_USAGE_DEPTH_STENCIL_ATTACHMENT, chosen->depthStencilAttachment.stage};

        remainingPasses--;
    }
}

static VkPipelineStageFlags2 toVkStage(RGResourceStage stage, RGResourceUsage usage)
{
    if (usage == RG_USAGE_UNKNOWN)
        return VK_PIPELINE_STAGE_2_NONE;
    if (usage == RG_USAGE_DEPTH_STENCIL_ATTACHMENT)
        return VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;

    VkPipelineStageFlags2 flags = VK_PIPELINE_STAGE_2_NONE;
    if (stage & RG_STAGE_VERTEX_SHADER)          flags |= VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT;
    if (stage & RG_STAGE_VERTEX_INPUT)           flags |= VK_PIPELINE_STAGE_2_VERTEX_INPUT_BIT;
    if (stage & RG_STAGE_FRAGMENT_SHADER)        flags |= VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
    if (stage & RG_STAGE_COMPUTE_SHADER)         flags |= VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    if (stage & RG_STAGE_COLOR_ATTACHMENT_OUTPUT) flags |= VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
    if (stage & RG_STAGE_DRAW_INDIRECT)          flags |= VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT;
    if (stage & RG_STAGE_DEPTH_STENCIL_ATTACHMENT) flags |= VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
    return flags;
}

static VkAccessFlags2 toVkAccess(RGResourceUsage usage, RGResourceStage stage)
{
    VkAccessFlags2 flags = VK_ACCESS_2_NONE;
    if (usage & RG_USAGE_SHADER_READ)
        flags |= (stage & RG_STAGE_DRAW_INDIRECT) ? VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT : VK_ACCESS_2_SHADER_READ_BIT;
    if (usage & RG_USAGE_SHADER_WRITE)
        flags |= VK_ACCESS_2_SHADER_WRITE_BIT;
    if (usage & RG_USAGE_COLOR_ATTACHMENT)
        flags |= VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
    if (usage & RG_USAGE_DEPTH_STENCIL_ATTACHMENT)
        flags |= VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    return flags;
}

static VkImageLayout toVkLayout(RGResourceUsage usage)
{
    switch (usage)
    {
    case RG_USAGE_SHADER_READ:             return VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    case RG_USAGE_SHADER_WRITE:            return VK_IMAGE_LAYOUT_GENERAL;
    case RG_USAGE_COLOR_ATTACHMENT:        return VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    case RG_USAGE_DEPTH_STENCIL_ATTACHMENT: return VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    default:                               return VK_IMAGE_LAYOUT_UNDEFINED;
    }
}

static TextureID RGResolveTexture(TextureID id, const RGTextureOverride *overrides, uint32_t numOverrides)
{
    for (uint32_t i = 0; i < numOverrides; ++i)
    {
        if (overrides[i].logicalTexture == id)
            return overrides[i].actualTexture;
    }
    return id;
}

void RGExecuteCompiledRenderGraph(RGCompiledRenderGraph *compiledRenderGraph, VkCommandBuffer cmd, uint32_t frameIndex, const RGTextureOverride *overrides, uint32_t numOverrides)
{
    for (uint32_t i = 0; i < compiledRenderGraph->numSteps; ++i)
    {
        RGCompiledStep &step = compiledRenderGraph->steps[i];
        if (step.numBarriers > 0)
        {
            VkBufferMemoryBarrier2 bufBarriers[RG_MAX_COMPILED_BARRIERS];
            VkImageMemoryBarrier2 imgBarriers[RG_MAX_COMPILED_BARRIERS];
            uint32_t numBufBarriers = 0;
            uint32_t numImgBarriers = 0;

            for (uint32_t j = 0; j < step.numBarriers; ++j)
            {
                RGCompiledBarrier &b = step.pBarriers[j];
                VkPipelineStageFlags2 srcStage = toVkStage(b.previousStage, b.previousUsage);
                VkPipelineStageFlags2 dstStage = toVkStage(b.newStage, b.newUsage);
                VkAccessFlags2 srcAccess = toVkAccess(b.previousUsage, b.previousStage);
                VkAccessFlags2 dstAccess = toVkAccess(b.newUsage, b.newStage);

                if (b.resourceType == RG_RESOURCE_BUFFER)
                {
                    bufBarriers[numBufBarriers++] = {
                        .sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2,
                        .srcStageMask = srcStage,
                        .srcAccessMask = srcAccess,
                        .dstStageMask = dstStage,
                        .dstAccessMask = dstAccess,
                        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                        .buffer = GetBufferVK(b.buffer, frameIndex),
                        .offset = 0,
                        .size = VK_WHOLE_SIZE,
                    };
                }
                else
                {
                    Texture *tex = GetTexture(RGResolveTexture(b.texture, overrides, numOverrides));
                    VkImageLayout oldLayout = (b.previousUsage == RG_USAGE_UNKNOWN) ? tex->imageLayout : toVkLayout(b.previousUsage);
                    VkImageLayout newLayout = toVkLayout(b.newUsage);
                    bool isDepth = (tex->flags & TEXTURE_FLAG_DEPTH_STENCIL_ATTACHMENT) ||
                                   (b.newUsage == RG_USAGE_DEPTH_STENCIL_ATTACHMENT) ||
                                   (b.previousUsage == RG_USAGE_DEPTH_STENCIL_ATTACHMENT);
                    VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT;
                    if (isDepth)
                    {
                        aspect = VK_IMAGE_ASPECT_DEPTH_BIT;
                        if (tex->format == VK_FORMAT_D32_SFLOAT_S8_UINT ||
                            tex->format == VK_FORMAT_D24_UNORM_S8_UINT ||
                            tex->format == VK_FORMAT_D16_UNORM_S8_UINT)
                        {
                            aspect |= VK_IMAGE_ASPECT_STENCIL_BIT;
                        }
                    }

                    imgBarriers[numImgBarriers++] = {
                        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                        .srcStageMask = srcStage,
                        .srcAccessMask = srcAccess,
                        .dstStageMask = dstStage,
                        .dstAccessMask = dstAccess,
                        .oldLayout = oldLayout,
                        .newLayout = newLayout,
                        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                        .image = tex->image,
                        .subresourceRange = {.aspectMask = aspect, .levelCount = 1, .layerCount = tex->layerCount > 0 ? tex->layerCount : 1},
                    };
                    tex->imageLayout = newLayout;
                }
            }

            VkDependencyInfo dependencyInfo{
                .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                .bufferMemoryBarrierCount = numBufBarriers,
                .pBufferMemoryBarriers = bufBarriers,
                .imageMemoryBarrierCount = numImgBarriers,
                .pImageMemoryBarriers = imgBarriers,
            };
            vkCmdPipelineBarrier2(cmd, &dependencyInfo);
        }

        if (step.renderPass.function)
        {
            if (numOverrides > 0)
            {
                RGRenderPass resolvedPass = step.renderPass;
                for (uint16_t k = 0; k < resolvedPass.numColorAttachments; ++k)
                    resolvedPass.pColorAttachments[k].texture = RGResolveTexture(resolvedPass.pColorAttachments[k].texture, overrides, numOverrides);
                for (uint16_t k = 0; k < resolvedPass.numTextureReads; ++k)
                    resolvedPass.pTextureReads[k].texture = RGResolveTexture(resolvedPass.pTextureReads[k].texture, overrides, numOverrides);
                if (resolvedPass.depthStencilAttachment.texture != INVALID_TEXTURE)
                    resolvedPass.depthStencilAttachment.texture = RGResolveTexture(resolvedPass.depthStencilAttachment.texture, overrides, numOverrides);
                step.renderPass.function(cmd, &resolvedPass);
            }
            else
            {
                step.renderPass.function(cmd, &step.renderPass);
            }
        }
    }
}

void RGDebugCompiledRenderGraph(RGCompiledRenderGraph &compiledRenderGraph)
{
    spdlog::info("------------------------------ Begin Debugging Render Graph ------------------------------");
    for (uint32_t i = 0; i < compiledRenderGraph.numSteps; ++i)
    {
        spdlog::info("Render Pass: {} (barriers: {})", compiledRenderGraph.steps[i].renderPass.name, compiledRenderGraph.steps[i].numBarriers);
    }
    spdlog::info("------------------------------ End Debugging Render Graph --------------------------------");
}

void RGTestRenderGraph()
{
    RGRenderGraph renderGraph;
    RGCompiledRenderGraph compiledRenderGraph;

    const TextureID tex0 = 1, tex1 = 2, depth0 = 3;
    const BufferID buf0 = 1, buf1 = 2;

    RGRenderPass gbuffer = {};
    gbuffer.name = "GBuffer";
    gbuffer.numColorAttachments = 1;
    gbuffer.pColorAttachments[0] = {tex0, RG_STAGE_COLOR_ATTACHMENT_OUTPUT};
    gbuffer.depthStencilAttachment = {depth0, RG_STAGE_DEPTH_STENCIL_ATTACHMENT};
    gbuffer.numWriteBuffers = 1;
    gbuffer.pWriteBuffers[0] = {buf0, RG_STAGE_COMPUTE_SHADER};
    RGRenderPassID idGBuffer = RGAddRenderPass(renderGraph, gbuffer);

    RGRenderPass postA = {};
    postA.name = "PostA";
    postA.numDependencies = 1;
    postA.pDependencies[0] = idGBuffer;
    postA.numTextureReads = 1;
    postA.pTextureReads[0] = {tex0, RG_STAGE_FRAGMENT_SHADER};
    postA.numReadBuffers = 1;
    postA.pReadBuffers[0] = {buf0, RG_STAGE_FRAGMENT_SHADER};
    RGRenderPassID idPostA = RGAddRenderPass(renderGraph, postA);

    RGRenderPass postB = {};
    postB.name = "PostB";
    postB.numDependencies = 1;
    postB.pDependencies[0] = idGBuffer;
    postB.numTextureReads = 1;
    postB.pTextureReads[0] = {tex0, RG_STAGE_FRAGMENT_SHADER};
    postB.numColorAttachments = 1;
    postB.pColorAttachments[0] = {tex1, RG_STAGE_COLOR_ATTACHMENT_OUTPUT};
    RGRenderPassID idPostB = RGAddRenderPass(renderGraph, postB);

    RGRenderPass independent = {};
    independent.name = "Independent";
    independent.numReadBuffers = 1;
    independent.pReadBuffers[0] = {buf1, RG_STAGE_VERTEX_SHADER};
    RGAddRenderPass(renderGraph, independent);

    RGRenderPass finalPass = {};
    finalPass.name = "Final";
    finalPass.numDependencies = 2;
    finalPass.pDependencies[0] = idPostA;
    finalPass.pDependencies[1] = idPostB;
    finalPass.numWriteBuffers = 1;
    finalPass.pWriteBuffers[0] = {buf0, RG_STAGE_COMPUTE_SHADER};
    RGAddRenderPass(renderGraph, finalPass);

    RGCompileRenderGraph(renderGraph, compiledRenderGraph);
    RGDebugCompiledRenderGraph(compiledRenderGraph);

    assert(compiledRenderGraph.numSteps == 5);
    assert(strcmp(compiledRenderGraph.steps[0].renderPass.name, "Independent") == 0);
    assert(compiledRenderGraph.steps[0].numBarriers == 0);

    assert(strcmp(compiledRenderGraph.steps[1].renderPass.name, "GBuffer") == 0);
    assert(compiledRenderGraph.steps[1].numBarriers == 2); // tex0 + depth0; buf0 first write needs no barrier

    assert(strcmp(compiledRenderGraph.steps[2].renderPass.name, "PostA") == 0);
    assert(compiledRenderGraph.steps[2].numBarriers == 2); // tex0 + buf0

    assert(strcmp(compiledRenderGraph.steps[3].renderPass.name, "PostB") == 0);
    assert(compiledRenderGraph.steps[3].numBarriers == 1); // tex1 only; tex0 already in SHADER_READ

    assert(strcmp(compiledRenderGraph.steps[4].renderPass.name, "Final") == 0);
    assert(compiledRenderGraph.steps[4].numBarriers == 1); // buf0 SHADER_READ -> SHADER_WRITE
    assert(compiledRenderGraph.steps[4].pBarriers[0].resourceType == RG_RESOURCE_BUFFER);
    assert(compiledRenderGraph.steps[4].pBarriers[0].previousUsage == RG_USAGE_SHADER_READ);
    assert(compiledRenderGraph.steps[4].pBarriers[0].newUsage == RG_USAGE_SHADER_WRITE);

    spdlog::info("RGTestRenderGraph: All assertions passed!");
}