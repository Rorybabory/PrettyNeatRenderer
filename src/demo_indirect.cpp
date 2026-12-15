#include "demo_indirect.h"
#include "vulkan_renderer.h"
#include "resource.h"
#include "asset_loader.h"
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <spdlog/spdlog.h>
#include <imgui.h>
#include <imgui_impl_vulkan.h>
#include <string.h>
#ifdef USE_OPENXR
#include <openxr/openxr.h>
#include <cmath>
#endif

struct GlobalData
{
    glm::mat4 proj;
    glm::mat4 view;
    glm::mat4 invProj;
    glm::vec4 lightPos{0.0f, -1000.0f, 1000.0f, 1.0f};
    glm::vec4 frustumPlanes[6];
    glm::vec4 cameraPos{0.0f, 0.0f, 0.0f, 1.0f};
    TextureID skybox;
    TextureID specular;
    TextureID irradiance;
    TextureID brdfLut;
};

static glm::vec4 frustumPlanes[6];

static RGCompiledRenderGraph compiledBaseRenderGraph;
static RGCompiledRenderGraph compiledIndirectRenderGraph;

bool useIndirectRenderGraph = false;

static Scene currentScene;

static BufferID indirectDataBuffer;
static BufferID globalDataBuffer;
static BufferID renderableDataBuffer;
static BufferID renderableIndexBuffer;
static TextureID depthTargetTexture = INVALID_TEXTURE;

static TextureID gBufferAlbedo = INVALID_TEXTURE;
static TextureID gBufferNormal = INVALID_TEXTURE;
static TextureID gBufferMaterial = INVALID_TEXTURE;

static TextureID cubemapSkyboxTexture = INVALID_TEXTURE;
static TextureID cubemapSpecularTexture = INVALID_TEXTURE;
static TextureID cubemapIrradianceTexture = INVALID_TEXTURE;
static TextureID brdfLutTexture = INVALID_TEXTURE;

#ifdef USE_OPENXR
static BufferID globalDataXRBuffer[2];
#endif

struct MeshOffsetsPushConstants
{
    VkDeviceAddress indirectAddress;
    uint32_t numMeshes;
};

struct IncrementIndirectPushConstants
{
    VkDeviceAddress globalDataAddress;
    VkDeviceAddress indirectAddress;
    VkDeviceAddress renderableDataAddress;
    uint32_t numRenderables;
};

struct CalculateIndicesPushConstants
{
    VkDeviceAddress indirectAddress;
    VkDeviceAddress renderableDataAddress;
    VkDeviceAddress renderableIndexAddress;
    uint32_t numRenderables;
};

struct MatGenericPushConstants
{
    VkDeviceAddress globalDataAddress;
    VkDeviceAddress renderableDataAddress;
    VkDeviceAddress renderableIndexAddress;
    uint32_t useIndices;
};

struct GBufferLightingPushConstants
{
    VkDeviceAddress globalDataAddress;
    TextureID gBufferAlbedo;
    TextureID gBufferNormal;
    TextureID gBufferMaterial;
    TextureID gBufferDepth;
};

static PipelineID pipelineClearIndirectCS;
static PipelineID pipelineIncrementIndirectCS;
static PipelineID pipelineMeshOffsetsIndirectCS;
static PipelineID pipelineIndicesIndirectCS;
static PipelineID pipelineDefaultScene;

static PipelineID pipelineGBufferLighting;

void GfxRenderPassClearIndirect(VkCommandBuffer cmd, RGRenderPass *pRenderPass)
{
    VkDeviceAddress indirectDataAddress = GetBufferDeviceAddress(indirectDataBuffer, GfxGetFrameIndex());
    vkCmdPushConstants(cmd, GetPipeline(pipelineClearIndirectCS)->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(VkDeviceAddress), &indirectDataAddress);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, GetPipeline(pipelineClearIndirectCS)->pipeline);
    vkCmdDispatch(cmd, GetNumMeshes(), 1, 1);
}
void GfxRenderPassIncrementIndirect(VkCommandBuffer cmd, RGRenderPass *pRenderPass)
{
    uint32_t frameIndex = GfxGetFrameIndex();

    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, GetPipeline(pipelineIncrementIndirectCS)->pipeline);

    VkDeviceAddress globalAddress = GetBufferDeviceAddress(globalDataBuffer, frameIndex);
    #ifdef USE_OPENXR
        globalAddress = GetBufferDeviceAddress(globalDataXRBuffer[GfxGetXRViewID()], frameIndex);
    #endif

    IncrementIndirectPushConstants incrementIndirectPushConstants =
    {
        .globalDataAddress = globalAddress,
        .indirectAddress = GetBufferDeviceAddress(indirectDataBuffer, frameIndex),
        .renderableDataAddress = GetBufferDeviceAddress(renderableDataBuffer, frameIndex),
        .numRenderables = currentScene.numRenderables
    };
    vkCmdPushConstants(cmd, GetPipeline(pipelineIncrementIndirectCS)->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(IncrementIndirectPushConstants), &incrementIndirectPushConstants);
    vkCmdDispatch(cmd, (currentScene.numRenderables + 63) / 64, 1, 1);

}
void GfxRenderPassMeshOffsets(VkCommandBuffer cmd, RGRenderPass *pRenderPass)
{
    VkDeviceAddress indirectDataAddress = GetBufferDeviceAddress(indirectDataBuffer, GfxGetFrameIndex());
    uint32_t numMeshes = GetNumMeshes();
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, GetPipeline(pipelineMeshOffsetsIndirectCS)->pipeline);
    MeshOffsetsPushConstants meshOffsetsPushConstants = 
    {
        .indirectAddress = indirectDataAddress,
        .numMeshes = numMeshes
    };
    vkCmdPushConstants(cmd, GetPipeline(pipelineMeshOffsetsIndirectCS)->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(MeshOffsetsPushConstants), &meshOffsetsPushConstants);
    vkCmdDispatch(cmd, 1, 1, 1);

}
void GfxRenderPassRenderableIndices(VkCommandBuffer cmd, RGRenderPass *pRenderPass)
{
    uint32_t frameIndex = GfxGetFrameIndex();

    VkDeviceAddress indirectDataAddress = GetBufferDeviceAddress(indirectDataBuffer, frameIndex);
    VkDeviceAddress renderableDataAddress = GetBufferDeviceAddress(renderableDataBuffer, frameIndex);
    VkDeviceAddress renderableIndexAddress = GetBufferDeviceAddress(renderableIndexBuffer, frameIndex);

    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, GetPipeline(pipelineIndicesIndirectCS)->pipeline);
    CalculateIndicesPushConstants calculateIndicesPushConstants =
    {
        .indirectAddress = indirectDataAddress,
        .renderableDataAddress = renderableDataAddress,
        .renderableIndexAddress = renderableIndexAddress,
        .numRenderables = currentScene.numRenderables
    };
    vkCmdPushConstants(cmd, GetPipeline(pipelineIndicesIndirectCS)->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(CalculateIndicesPushConstants), &calculateIndicesPushConstants);
    vkCmdDispatch(cmd, (currentScene.numRenderables + 63) / 64, 1, 1);
}
static void GfxRenderScene(VkCommandBuffer &cmd, bool useIndices
#ifdef USE_OPENXR
    , uint32_t viewID = 0
#endif
);

void GfxRenderPassRenderScene(VkCommandBuffer cmd, RGRenderPass *pRenderPass)
{
#ifdef USE_OPENXR
    uint32_t xrViewID = GfxGetXRViewID();
    VkImageView depthView = GfxGetXRCurrentDepthImageView();
    VkExtent2D renderExtent = GfxGetXRViewExtent(xrViewID);
#else
    VkImageView depthView = GetTextureViewVK(depthTargetTexture);
    VkExtent2D renderExtent = GfxGetWindowExtent();
#endif
    VkImageView albedoView = GetTextureViewVK(gBufferAlbedo);
    VkImageView normalView = GetTextureViewVK(gBufferNormal);
    VkImageView materialView = GetTextureViewVK(gBufferMaterial);

    VkRenderingAttachmentInfo albedoAttachmentInfo =
    {
        .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
        .imageView = albedoView,
        .imageLayout = VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL,
        .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
        .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
        .clearValue = {.color = {0.0f, 0.0f, 0.0f, 0.0f}}
    };
    VkRenderingAttachmentInfo normalAttachmentInfo =
    {
        .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
        .imageView = normalView,
        .imageLayout = VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL,
        .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
        .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
        .clearValue = {.color = {0.0f, 0.0f, 0.0f, 0.0f}}
    };
    VkRenderingAttachmentInfo materialAttachmentInfo =
    {
        .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
        .imageView = materialView,
        .imageLayout = VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL,
        .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
        .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
        .clearValue = {.color = {0.0f, 0.0f, 0.0f, 0.0f}}
    };
    VkRenderingAttachmentInfo colorAttachments[] = {albedoAttachmentInfo, normalAttachmentInfo, materialAttachmentInfo};
    VkRenderingAttachmentInfo depthAttachmentInfo =
        {
            .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
            .imageView = depthView,
            .imageLayout = VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL,
            .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
            .storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
            .clearValue = {.depthStencil = {1.0f, 0}}};

    VkRenderingInfo renderingInfo =
        {
            .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
            .renderArea =
            {
                .extent = renderExtent
            },
            .layerCount = 1,
            .colorAttachmentCount = 3,
            .pColorAttachments = colorAttachments,
            .pDepthAttachment = &depthAttachmentInfo};
    vkCmdBeginRendering(cmd, &renderingInfo);

#ifdef USE_OPENXR
    GfxRenderScene(cmd, useIndirectRenderGraph, xrViewID);
#else
    GfxRenderScene(cmd, useIndirectRenderGraph);
#endif
    vkCmdEndRendering(cmd);

}
void GfxRenderPassGBufferLighting(VkCommandBuffer cmd, RGRenderPass *pRenderPass)
{
#ifdef USE_OPENXR
    uint32_t xrViewID = GfxGetXRViewID();
    VkImageView colorView = GfxGetXRCurrentColorImageView();
    VkImageView depthView = GfxGetXRCurrentDepthImageView();
    VkExtent2D renderExtent = GfxGetXRViewExtent(xrViewID);
#else
    VkImageView colorView = GfxGetCurrentSwapchainImageView();
    VkImageView depthView = GetTextureViewVK(depthTargetTexture);
    VkExtent2D renderExtent = GfxGetWindowExtent();
#endif

    VkRenderingAttachmentInfo colorAttachmentInfo =
    {
        .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
        .imageView = colorView,
        .imageLayout = VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL,
        .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
        .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
        .clearValue = {.color = {0.0f, 0.5f, 1.0f, 1.0f}}
    };
    VkRenderingAttachmentInfo depthAttachmentInfo =
    {
        .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
        .imageView = depthView,
        .imageLayout = VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL,
        .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
        .storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
        .clearValue = {.depthStencil = {1.0f, 0}}
    };

    VkRenderingInfo renderingInfo =
    {
        .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
        .renderArea =
            {
                .extent = renderExtent},
        .layerCount = 1,
        .colorAttachmentCount = 1,
        .pColorAttachments = &colorAttachmentInfo
    };
    vkCmdBeginRendering(cmd, &renderingInfo);

    #ifdef USE_OPENXR
        VkExtent2D extent = GfxGetXRViewExtent(viewID);
    #else
        VkExtent2D extent = GfxGetWindowExtent();
    #endif

    uint32_t frameIndex = GfxGetFrameIndex();
    VkDeviceAddress globalDataAddress = GetBufferDeviceAddress(globalDataBuffer, frameIndex);
    #ifdef USE_OPENXR
        globalDataAddress = GetBufferDeviceAddress(globalDataXRBuffer[viewID], frameIndex);
    #endif

    GBufferLightingPushConstants pushConstants = {
        .globalDataAddress = globalDataAddress,
        .gBufferAlbedo = gBufferAlbedo,
        .gBufferNormal = gBufferNormal,
        .gBufferMaterial = gBufferMaterial,
        .gBufferDepth = depthTargetTexture
    };

    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, GetPipeline(pipelineGBufferLighting)->pipeline);
    VkDescriptorSet descriptorSetTex = GfxGetDescriptorSetTextures();
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, GetPipeline(pipelineGBufferLighting)->layout, 0, 1, &descriptorSetTex, 0, nullptr);
    vkCmdPushConstants(cmd, GetPipeline(pipelineGBufferLighting)->layout, VK_SHADER_STAGE_ALL, 0, sizeof(GBufferLightingPushConstants), &pushConstants);
    vkCmdDraw(cmd, 3, 1, 0, 0);

    #ifndef USE_OPENXR
        ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), cmd);
    #endif
    vkCmdEndRendering(cmd);
}
void GfxCreateRenderGraph()
{
    RGRenderGraph renderGraph = {};
    // ------------ Render G-Buffer ----------------------------------------------------------------
    RGRenderPass gBufferPass = {};
    gBufferPass.name = "G-Buffer Rendering";
    
    gBufferPass.pReadBuffers[0] = {
        .buffer = renderableDataBuffer,
        .stage = RG_STAGE_VERTEX_SHADER
    };
    gBufferPass.depthStencilAttachment = {
        .texture = depthTargetTexture,
        .stage = RG_STAGE_DEPTH_STENCIL_ATTACHMENT
    };
    gBufferPass.pColorAttachments[0] = {
        .texture = gBufferAlbedo,
        .stage = RG_STAGE_COLOR_ATTACHMENT_OUTPUT
    };
    gBufferPass.pColorAttachments[1] = {
        .texture = gBufferNormal,
        .stage = RG_STAGE_COLOR_ATTACHMENT_OUTPUT
    };
    gBufferPass.pColorAttachments[2] = {
        .texture = gBufferMaterial,
        .stage = RG_STAGE_COLOR_ATTACHMENT_OUTPUT
    };
    gBufferPass.numReadBuffers = 1;
    gBufferPass.numColorAttachments = 3;
    gBufferPass.function = GfxRenderPassRenderScene;
    gBufferPass.numDependencies = 0;
    RGRenderPassID gBufferPassID = RGAddRenderPass(renderGraph, gBufferPass);

    // ----------- G-Buffer Lighting --------------------------------------------------------------
    RGRenderPass gBufferLightingPass = {};
    gBufferLightingPass.name = "G-Buffer Lighting";
    gBufferLightingPass.pTextureReads[0] = 
    {
        .texture = gBufferAlbedo,
        .stage = RG_STAGE_FRAGMENT_SHADER
    };
    gBufferLightingPass.pTextureReads[1] = 
    {
        .texture = gBufferNormal,
        .stage = RG_STAGE_FRAGMENT_SHADER
    };
    gBufferLightingPass.pTextureReads[2] = 
    {
        .texture = gBufferMaterial,
        .stage = RG_STAGE_FRAGMENT_SHADER
    };
    gBufferLightingPass.pTextureReads[3] = 
    {
        .texture = depthTargetTexture,
        .stage = RG_STAGE_FRAGMENT_SHADER
    };
    gBufferLightingPass.numColorAttachments = 1;
    gBufferLightingPass.pColorAttachments[0] = {
        .texture = GfxGetSwapchainTexture(0),
        .stage = RG_STAGE_COLOR_ATTACHMENT_OUTPUT,
    };
    gBufferLightingPass.numTextureReads = 4;
    gBufferLightingPass.numDependencies = 1;
    gBufferLightingPass.pDependencies[0] = gBufferPassID;
    gBufferLightingPass.function = GfxRenderPassGBufferLighting;
    RGAddRenderPass(renderGraph, gBufferLightingPass);

    RGCompileRenderGraph(renderGraph, compiledBaseRenderGraph);

    RGDebugCompiledRenderGraph(compiledBaseRenderGraph);
}

void GfxCreateIndirectRenderGraph()
{
    RGRenderGraph renderGraph = {};
    compiledIndirectRenderGraph = {};


    // ------------ Clear Pass (Clears the contents of the Indirect Buffer) -----------------------
    RGRenderPass clearPass = {};
    clearPass.name = "Clear Pass";
    clearPass.function = GfxRenderPassClearIndirect;
    clearPass.pReadBuffers[0] = {
        .buffer = indirectDataBuffer,
        .stage = RG_STAGE_COMPUTE_SHADER
    };
    clearPass.pWriteBuffers[0] = {
        .buffer = indirectDataBuffer,
        .stage = RG_STAGE_COMPUTE_SHADER
    };
    clearPass.numReadBuffers = 1;
    clearPass.numWriteBuffers = 1;
    clearPass.numDependencies = 0;
    RGRenderPassID clearPassID = RGAddRenderPass(renderGraph, clearPass);

    // ------------ Increment Indirect (Increments the number of instances based on visibility) ---
    #ifdef USE_OPENXR
        BufferID globalBuffer = globalDataXRBuffer[GfxGetXRViewID()];
    #else
        BufferID globalBuffer = globalDataBuffer;
    #endif
    RGRenderPass incrementIndirectPass = {};
    incrementIndirectPass.name = "Increment Indirect Pass";
    incrementIndirectPass.pReadBuffers[0] = {
        .buffer = globalBuffer,
        .stage = RG_STAGE_COMPUTE_SHADER
    };
    incrementIndirectPass.pReadBuffers[1] = {
        .buffer = indirectDataBuffer,
        .stage = RG_STAGE_COMPUTE_SHADER
    };
    incrementIndirectPass.pReadBuffers[2] = {
        .buffer = renderableDataBuffer,
        .stage = RG_STAGE_COMPUTE_SHADER
    };
    incrementIndirectPass.pWriteBuffers[0] = {
        .buffer = indirectDataBuffer,
        .stage = RG_STAGE_COMPUTE_SHADER
    };
    incrementIndirectPass.pWriteBuffers[1] = {
        .buffer = renderableDataBuffer,
        .stage = RG_STAGE_COMPUTE_SHADER
    };
    incrementIndirectPass.numReadBuffers = 3;
    incrementIndirectPass.numWriteBuffers = 2;
    incrementIndirectPass.numDependencies = 1;
    incrementIndirectPass.pDependencies[0] = clearPassID;
    incrementIndirectPass.function = GfxRenderPassIncrementIndirect;
    RGRenderPassID incrementIndirectID = RGAddRenderPass(renderGraph, incrementIndirectPass);

    // ------------ Mesh Offsets (Sets the Offset of each mesh in the indirect data) -------------
    RGRenderPass meshOffsetsPass = {};
    meshOffsetsPass.name = "Mesh Offsets Pass";
    meshOffsetsPass.pReadBuffers[0] = {
        .buffer = indirectDataBuffer,
        .stage = RG_STAGE_COMPUTE_SHADER
    };
    meshOffsetsPass.pWriteBuffers[0] = {
        .buffer = indirectDataBuffer,
        .stage = RG_STAGE_COMPUTE_SHADER
    };
    meshOffsetsPass.numReadBuffers = 1;
    meshOffsetsPass.numWriteBuffers = 1;
    meshOffsetsPass.numDependencies = 1;
    meshOffsetsPass.pDependencies[0] = incrementIndirectID;
    meshOffsetsPass.function = GfxRenderPassMeshOffsets;
    RGRenderPassID meshOffsetsID = RGAddRenderPass(renderGraph, meshOffsetsPass);

    // ------------ Renderable Indices (Sets the indirect indices for each renderable) -----------
    RGRenderPass renderableIndicesPass = {};
    renderableIndicesPass.name = "Renderable Indices Pass";
    renderableIndicesPass.pReadBuffers[0] = {
        .buffer = indirectDataBuffer,
        .stage = RG_STAGE_COMPUTE_SHADER
    };
    renderableIndicesPass.pReadBuffers[1] = {
        .buffer = renderableDataBuffer,
        .stage = RG_STAGE_COMPUTE_SHADER
    };
    renderableIndicesPass.pWriteBuffers[0] = {
        .buffer = indirectDataBuffer,
        .stage = RG_STAGE_COMPUTE_SHADER
    };
    renderableIndicesPass.pWriteBuffers[1] = {
        .buffer = renderableIndexBuffer,
        .stage = RG_STAGE_COMPUTE_SHADER
    };
    renderableIndicesPass.numReadBuffers = 2;
    renderableIndicesPass.numWriteBuffers = 2;
    renderableIndicesPass.numDependencies = 1;
    renderableIndicesPass.pDependencies[0] = meshOffsetsID;
    renderableIndicesPass.function = GfxRenderPassRenderableIndices;
    RGRenderPassID renderableIndicesID = RGAddRenderPass(renderGraph, renderableIndicesPass);

    // ------------ Render G-Buffer ----------------------------------------------------------------
    RGRenderPass gBufferPass = {};
    gBufferPass.name = "Scene Rendering";
    gBufferPass.pReadBuffers[0] = {
        .buffer = indirectDataBuffer,
        .stage = RG_STAGE_DRAW_INDIRECT
    };
    gBufferPass.pReadBuffers[1] = {
        .buffer = renderableDataBuffer,
        .stage = RG_STAGE_VERTEX_SHADER
    };
    gBufferPass.pReadBuffers[2] = {
        .buffer = renderableIndexBuffer,
        .stage = RG_STAGE_VERTEX_SHADER
    };
    gBufferPass.depthStencilAttachment = {
        .texture = depthTargetTexture,
        .stage = RG_STAGE_DEPTH_STENCIL_ATTACHMENT
    };
    gBufferPass.pColorAttachments[0] = {
        .texture = gBufferAlbedo,
        .stage = RG_STAGE_COLOR_ATTACHMENT_OUTPUT
    };
    gBufferPass.pColorAttachments[1] = {
        .texture = gBufferNormal,
        .stage = RG_STAGE_COLOR_ATTACHMENT_OUTPUT
    };
    gBufferPass.pColorAttachments[2] = {
        .texture = gBufferMaterial,
        .stage = RG_STAGE_COLOR_ATTACHMENT_OUTPUT
    };

    gBufferPass.numReadBuffers = 3;
    gBufferPass.numColorAttachments = 3;
    gBufferPass.function = GfxRenderPassRenderScene;
    gBufferPass.numDependencies = 1;
    gBufferPass.pDependencies[0] = renderableIndicesID;
    RGRenderPassID gBufferPassID = RGAddRenderPass(renderGraph, gBufferPass);

    // ----------- G-Buffer Lighting --------------------------------------------------------------
    RGRenderPass gBufferLightingPass = {};
    gBufferLightingPass.name = "G-Buffer Lighting";
    gBufferLightingPass.pTextureReads[0] = 
    {
        .texture = gBufferAlbedo,
        .stage = RG_STAGE_FRAGMENT_SHADER
    };
    gBufferLightingPass.pTextureReads[1] = 
    {
        .texture = gBufferNormal,
        .stage = RG_STAGE_FRAGMENT_SHADER
    };
    gBufferLightingPass.pTextureReads[2] = 
    {
        .texture = gBufferMaterial,
        .stage = RG_STAGE_FRAGMENT_SHADER
    };
    gBufferLightingPass.pTextureReads[3] = 
    {
        .texture = depthTargetTexture,
        .stage = RG_STAGE_FRAGMENT_SHADER
    };
    gBufferLightingPass.numColorAttachments = 1;
    gBufferLightingPass.pColorAttachments[0] = {
        .texture = GfxGetSwapchainTexture(0),
        .stage = RG_STAGE_COLOR_ATTACHMENT_OUTPUT,
    };
    gBufferLightingPass.numTextureReads = 4;
    gBufferLightingPass.numDependencies = 1;
    gBufferLightingPass.pDependencies[0] = gBufferPassID;
    gBufferLightingPass.function = GfxRenderPassGBufferLighting;
    RGAddRenderPass(renderGraph, gBufferLightingPass);

    RGCompileRenderGraph(renderGraph, compiledIndirectRenderGraph);

    RGDebugCompiledRenderGraph(compiledIndirectRenderGraph);
}
static void GfxExecuteRenderGraph(VkCommandBuffer cmd, uint32_t frameIndex, const RGTextureOverride *overrides = nullptr, uint32_t numOverrides = 0)
{
    if (useIndirectRenderGraph)
    {
        RGExecuteCompiledRenderGraph(&compiledIndirectRenderGraph, cmd, frameIndex, overrides, numOverrides);
    }else {
        RGExecuteCompiledRenderGraph(&compiledBaseRenderGraph, cmd, frameIndex, overrides, numOverrides);
    }
}

void GfxCreateComputePipelines()
{
    spdlog::log(spdlog::level::info, "Began Creating Compute Pipelines");

    PipelineLoadInfo pipelineInfo =
    {
        .shaderFile = "shaders/clearIndirectCS.spv",
        .descSetLayouts = nullptr,
        .numLayouts = 0,
        .flags = PIPELINE_FLAG_COMPUTE,
        .pushConstantSize = sizeof(VkDeviceAddress)
    };
    pipelineClearIndirectCS = LoadPipeline(&pipelineInfo);

    pipelineInfo.shaderFile = "shaders/incrementIndirectCS.spv";
    pipelineInfo.descSetLayouts = nullptr;
    pipelineInfo.numLayouts = 0;
    pipelineInfo.pushConstantSize = sizeof(IncrementIndirectPushConstants);
    pipelineIncrementIndirectCS = LoadPipeline(&pipelineInfo);

    pipelineInfo.shaderFile = "shaders/meshOffsetsIndirectCS.spv";
    pipelineInfo.descSetLayouts = nullptr;
    pipelineInfo.numLayouts = 0;
    pipelineInfo.pushConstantSize = sizeof(MeshOffsetsPushConstants);
    pipelineMeshOffsetsIndirectCS = LoadPipeline(&pipelineInfo);

    pipelineInfo.shaderFile = "shaders/calculateIndicesIndirectCS.spv";
    pipelineInfo.descSetLayouts = nullptr;
    pipelineInfo.numLayouts = 0;
    pipelineInfo.pushConstantSize = sizeof(CalculateIndicesPushConstants);
    pipelineIndicesIndirectCS = LoadPipeline(&pipelineInfo);
    spdlog::log(spdlog::level::info, "Created Compute Pipelines");
}

static void GfxSetViewportAndScissors(VkCommandBuffer &cmd, uint32_t width, uint32_t height)
{
    VkViewport viewport =
        {
            .width = (float)width,
            .height = (float)height,
            .minDepth = 0.0f,
            .maxDepth = 1.0f};
    VkRect2D scissor =
        {
            .offset = {0, 0},
            .extent = {
                width,
                height}};
    vkCmdSetViewport(cmd, 0, 1, &viewport);
    vkCmdSetScissor(cmd, 0, 1, &scissor);
}

static void GfxRenderScene(VkCommandBuffer &cmd, bool useIndices
#ifdef USE_OPENXR
    , uint32_t viewID
#endif
)
{
#ifdef USE_OPENXR
    VkExtent2D extent = GfxGetXRViewExtent(viewID);
#else
    VkExtent2D extent = GfxGetWindowExtent();
#endif
    GfxSetViewportAndScissors(cmd, extent.width, extent.height);

    uint32_t frameIndex = GfxGetFrameIndex();
    Pipeline *pipeline = GetPipeline(pipelineDefaultScene);


    VkDescriptorSet descriptorSetTex = GfxGetDescriptorSetTextures();
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline->layout, 0, 1, &descriptorSetTex, 0, nullptr);

    VkDeviceAddress globalDataAddress = GetBufferDeviceAddress(globalDataBuffer, frameIndex);

    #ifdef USE_OPENXR
        globalDataAddress = GetBufferDeviceAddress(globalDataXRBuffer[viewID], frameIndex);
    #endif

    MatGenericPushConstants matPushConstants =
    {
        .globalDataAddress = globalDataAddress,
        .renderableDataAddress = GetBufferDeviceAddress(renderableDataBuffer, frameIndex),
        .renderableIndexAddress = GetBufferDeviceAddress(renderableIndexBuffer, frameIndex),
        .useIndices = useIndices ? 1u : 0u
    };
    vkCmdPushConstants(cmd, pipeline->layout, VK_SHADER_STAGE_ALL, 0, sizeof(MatGenericPushConstants), &matPushConstants);

    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline->pipeline);
    VkDeviceSize vOffset{0};
    VkBuffer vertBuffer = GetMeshVertexBuffer();
    vkCmdBindVertexBuffers(cmd, 0, 1, &vertBuffer, &vOffset);
    vkCmdBindIndexBuffer(cmd, GetMeshIndexBuffer(), 0, VK_INDEX_TYPE_UINT32);

    if (useIndices)
    {
        vkCmdDrawIndexedIndirect(cmd, GetBufferVK(indirectDataBuffer, frameIndex), 0, (uint32_t)GetNumMeshes(), sizeof(Mesh));
    }else {
        for (uint32_t i = 0; i < currentScene.numRenderables; ++i)
        {
            const Mesh mesh = GetMeshRegistry()[currentScene.pRenderableData[i].mesh];
            vkCmdDrawIndexed(cmd, mesh.indexCount, 1, mesh.firstIndex, mesh.vertexOffset, i);
        }
    }
}

static void DemoIndirect_CreateBuffers()
{
    BufferCreateInfo globalBufferInfo = {
        .debugName = "Global Data Buffer",
        .size = sizeof(GlobalData),
        .flags = BUFFER_FLAG_PER_FRAME | BUFFER_FLAG_MAPPED
    };
    globalDataBuffer = CreateBuffer(&globalBufferInfo);

#ifdef USE_OPENXR
    for (uint32_t i = 0; i < 2; ++i)
    {
        globalDataXRBuffer[i] = CreateBuffer(&globalBufferInfo);
    }
#endif

    BufferCreateInfo renderableBufferInfo = {
        .debugName = "Renderable Data Buffer",
        .size = sizeof(RenderableData) * MAX_RENDERABLES,
        .flags = BUFFER_FLAG_PER_FRAME | BUFFER_FLAG_MAPPED
    };
    renderableDataBuffer = CreateBuffer(&renderableBufferInfo);

    BufferCreateInfo indexBufferInfo = {
        .debugName = "Renderable Index Buffer",
        .size = sizeof(uint32_t) * MAX_RENDERABLES,
        .flags = BUFFER_FLAG_PER_FRAME
    };
    renderableIndexBuffer = CreateBuffer(&indexBufferInfo);

    BufferCreateInfo indirectBufferInfo = {
        .debugName = "Indirect Buffer",
        .size = sizeof(Mesh) * MAX_MESHES,
        .flags = BUFFER_FLAG_INDIRECT_BUFFER | BUFFER_FLAG_PER_FRAME | BUFFER_FLAG_MAPPED
    };
    indirectDataBuffer = CreateBuffer(&indirectBufferInfo);
}

static void DemoIndirect_SetGlobalData(GlobalData *pGlobalData, uint32_t viewIndex = 0)
{
    uint32_t frameIndex = GfxGetFrameIndex();
    pGlobalData->skybox = cubemapSkyboxTexture;
    pGlobalData->specular = cubemapSpecularTexture;
    pGlobalData->irradiance = cubemapIrradianceTexture;
    pGlobalData->brdfLut = brdfLutTexture;

#ifdef USE_OPENXR
    memcpy(GetBufferMappedAddress(globalDataXRBuffer[viewIndex], frameIndex), pGlobalData, sizeof(GlobalData));
#else
    memcpy(GetBufferMappedAddress(globalDataBuffer, frameIndex), pGlobalData, sizeof(GlobalData));
#endif
}

void DemoIndirect_SetCameraData(glm::mat4 &cameraView, glm::vec3 cameraPos, float fov, float nearPlane, float farPlane, bool updateFrustum)
{
    GlobalData globalData;
    globalData.proj = glm::perspective(glm::radians(fov), GfxGetAspectRatio(), nearPlane, farPlane);
    globalData.proj[1][1] *= -1;
    globalData.view = cameraView;
    globalData.invProj = glm::inverse(globalData.proj);
    globalData.cameraPos = glm::vec4(cameraPos.x, cameraPos.y, cameraPos.z, 1.0f);

    // Calculate frustum planes
    glm::mat4 vpt = glm::transpose(globalData.proj * globalData.view);
    if (updateFrustum)
    {
        frustumPlanes[0] = (vpt[3] + vpt[0]); // left
        frustumPlanes[1] = (vpt[3] - vpt[0]); // right
        frustumPlanes[2] = (vpt[3] + vpt[1]); // bottom
        frustumPlanes[3] = (vpt[3] - vpt[1]); // top
        frustumPlanes[4] = vpt[2];           // near (Vulkan [0, 1] depth)
        frustumPlanes[5] = (vpt[3] - vpt[2]); // far
    }

    memcpy(globalData.frustumPlanes, frustumPlanes, sizeof(glm::vec4) * 6);

    DemoIndirect_SetGlobalData(&globalData);
}

#ifdef USE_OPENXR
void DemoIndirect_SetCameraDataXR(XrView *view, uint32_t index, bool updateFrustum)
{
    const float nearPlane = 0.01f;
    const float farPlane = 128.0f;
    const XrFovf fov = view->fov;
    const float tanLeft  = std::tan(fov.angleLeft);
    const float tanRight = std::tan(fov.angleRight);
    const float tanDown  = std::tan(fov.angleDown);
    const float tanUp    = std::tan(fov.angleUp);

    const float tanWidth  = tanRight - tanLeft;
    const float tanHeight = tanDown - tanUp;

    glm::mat4 proj(0.0f);
    proj[0][0] = 2.0f / tanWidth;
    proj[1][1] = 2.0f / tanHeight;
    proj[2][0] = (tanRight + tanLeft) / tanWidth;
    proj[2][1] = (tanUp + tanDown) / tanHeight;
    proj[2][2] = -farPlane / (farPlane - nearPlane);
    proj[2][3] = -1.0f;
    proj[3][2] = -(farPlane * nearPlane) / (farPlane - nearPlane);
    XrPosef pose = view->pose;
    glm::quat orientation(
        pose.orientation.w,
        pose.orientation.x,
        pose.orientation.y,
        pose.orientation.z
    );
    glm::vec3 position(
        pose.position.x,
        pose.position.y,
        pose.position.z
    );
    glm::mat4 cameraToWorld = glm::translate(glm::mat4(1.0f), position) * glm::mat4_cast(orientation);

    GlobalData globalData = {};
    globalData.proj = proj;
    globalData.view = glm::inverse(cameraToWorld);
    globalData.cameraPos = glm::vec4(position.x, position.y, position.z, 1.0f);
    globalData.invProj = glm::inverse(globalData.proj);
    // Calculate frustum planes
    glm::mat4 vpt = glm::transpose(globalData.proj * globalData.view);
    if (updateFrustum)
    {
        frustumPlanes[0] = (vpt[3] + vpt[0]); // left
        frustumPlanes[1] = (vpt[3] - vpt[0]); // right
        frustumPlanes[2] = (vpt[3] + vpt[1]); // bottom
        frustumPlanes[3] = (vpt[3] - vpt[1]); // top
        frustumPlanes[4] = vpt[2];           // near (Vulkan [0, 1] depth)
        frustumPlanes[5] = (vpt[3] - vpt[2]); // far
    }

    memcpy(globalData.frustumPlanes, frustumPlanes, sizeof(glm::vec4) * 6);

    DemoIndirect_SetGlobalData(&globalData, index);
}
#endif

static void DemoIndirect_CreateScene(Scene *pScene)
{
    pScene->pRenderableData = (RenderableData *)malloc(sizeof(RenderableData) * MAX_RENDERABLES);
    pScene->numRenderables = 0;
}

static void DemoIndirect_SceneAddRenderable(Scene &scene, RenderableCreateInfo *createInfo)
{
    if (scene.numRenderables >= MAX_RENDERABLES - 1)
    {
        return;
    }
    uint32_t index = scene.numRenderables;
    RenderableData data = {};

    for (uint32_t i = 0; i < 6; ++i)
    {
        data.textureIDs[i] = createInfo->textureIDs[i];
    }

    glm::mat4 transposed = glm::transpose(createInfo->transform);

    data.transformRow0 = transposed[0];
    data.transformRow1 = transposed[1];
    data.transformRow2 = transposed[2];

    data.mesh = createInfo->meshID;
    memcpy(&scene.pRenderableData[index], &data, sizeof(RenderableData));
    scene.numRenderables++;
}

static void DemoIndirect_SetRenderableData(Scene *pScene)
{
    for (uint32_t i = 0; i < FRAMES_IN_FLIGHT; ++i)
    {
        memcpy(GetBufferMappedAddress(renderableDataBuffer, i), pScene->pRenderableData, sizeof(RenderableData) * pScene->numRenderables);
    }
}

void DemoIndirect_GenerateCubemaps()
{
    TextureLoadInfo cubemapLoadInfo =
    {
        .filename = "textures/hdris/belfast_sunset_puresky_1k_skybox.ktx2",
    };
    cubemapSkyboxTexture = LoadTexture(&cubemapLoadInfo);
    cubemapLoadInfo.filename = "textures/hdris/belfast_sunset_puresky_1k_specular.ktx2";
    cubemapSpecularTexture = LoadTexture(&cubemapLoadInfo);
    cubemapLoadInfo.filename = "textures/hdris/belfast_sunset_puresky_1k_irradiance.ktx2";
    cubemapIrradianceTexture = LoadTexture(&cubemapLoadInfo);
    cubemapLoadInfo.filename = "textures/hdris/brdf_lut.ktx2";
    brdfLutTexture = LoadTexture(&cubemapLoadInfo);
}

void DemoIndirect_SponzaScene()
{
    DemoIndirect_CreateScene(&currentScene);
    MeshLoadInfo meshLoadInfo = 
    {
        .filename = "meshes/sponza.obj"
    };
    MeshList meshList = {};
    LoadMeshList(&meshLoadInfo, &meshList);
    for (uint32_t i = 0; i < meshList.size; ++i)
    {
        RenderableCreateInfo renderableInfo =
        {
            .textureIDs = {
                meshList.textures[4 * i + 0],
                meshList.textures[4 * i + 1],
                meshList.textures[4 * i + 2],
            },
            .transform = GfxGenerateModelMatrix(glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(0.01f, 0.01f, 0.01f), glm::vec3(0.0f, 0.0f, 0.0f)),
            .tint = glm::vec4(1.0f, 1.0f, 1.0f, 1.0f),
            .meshID = meshList.meshes[i],
        };
        DemoIndirect_SceneAddRenderable(currentScene, &renderableInfo);
    }
    DemoIndirect_SetRenderableData(&currentScene);
}
void DemoIndirect_NewSponzaScene()
{
    DemoIndirect_CreateScene(&currentScene);
    MeshLoadInfo meshLoadInfo = 
    {
        .filename = "meshes/Sponza.gltf",
        .texturePath = "textures/pbr_sponza/"
    };
    MeshList meshList = {};
    LoadMeshList(&meshLoadInfo, &meshList);
    for (uint32_t i = 0; i < meshList.size; ++i)
    {
        RenderableCreateInfo renderableInfo =
        {
            .textureIDs = {
                meshList.textures[5 * i + 0],
                meshList.textures[5 * i + 1],
                meshList.textures[5 * i + 2],
                meshList.textures[5 * i + 3],
                meshList.textures[5 * i + 4]
            },
            .transform = GfxGenerateModelMatrix(glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(0.01f, 0.01f, 0.01f), glm::vec3(0.0f, 0.0f, 0.0f)),
            .tint = glm::vec4(1.0f, 1.0f, 1.0f, 1.0f),
            .meshID = meshList.meshes[i],
        };
        DemoIndirect_SceneAddRenderable(currentScene, &renderableInfo);
    }
    DemoIndirect_SetRenderableData(&currentScene);

    DemoIndirect_GenerateCubemaps();
}
void DemoIndirect_PBRHelmet()
{
    DemoIndirect_CreateScene(&currentScene);
    MeshLoadInfo meshLoadInfo = 
    {
        .filename = "meshes/SciFiHelmet.gltf",
        .texturePath = "textures/scifi_helmet/"
    };

    MeshList meshList = {};
    LoadMeshList(&meshLoadInfo, &meshList);
    for (uint32_t i = 0; i < meshList.size; ++i)
    {
        RenderableCreateInfo renderableInfo =
        {
            .textureIDs = {
                meshList.textures[5 * i + 0],
                meshList.textures[5 * i + 1],
                meshList.textures[5 * i + 2],
                meshList.textures[5 * i + 3],
                meshList.textures[5 * i + 4],
            },
            .transform = GfxGenerateModelMatrix(glm::vec3(5.0f, 0.0f, 0.0f), glm::vec3(1.0f, 1.0f, 1.0f), glm::vec3(0.0f, 0.0f, 0.0f)),
            .tint = glm::vec4(1.0f, 1.0f, 1.0f, 1.0f),
            .meshID = meshList.meshes[i],
        };
        DemoIndirect_SceneAddRenderable(currentScene, &renderableInfo);
    }
    DemoIndirect_SetRenderableData(&currentScene);
    
    DemoIndirect_GenerateCubemaps();
}
void DemoIndirect_MonkeyCubeScene()
{
    DemoIndirect_CreateScene(&currentScene);
    MeshLoadInfo meshLoadInfo = {};
    TextureLoadInfo texLoadInfo =
        {
            .filename = "textures/bricks.ktx2"
        };

    TextureID tex1 = LoadTexture(&texLoadInfo);
    texLoadInfo.filename = "textures/bricks2.ktx2";
    TextureID tex2 = LoadTexture(&texLoadInfo);
    texLoadInfo.filename = "textures/bricks3.ktx2";
    TextureID tex3 = LoadTexture(&texLoadInfo);

    meshLoadInfo.filename = "meshes/monkey_lod_1.obj";
    MeshID monkeyMeshLod1 = LoadMesh(&meshLoadInfo);
    meshLoadInfo.filename = "meshes/monkey_lod_2.obj";
    MeshID monkeyMeshLod2 = LoadMesh(&meshLoadInfo);
    meshLoadInfo.filename = "meshes/monkey_lod_3.obj";
    MeshID monkeyMeshLod3 = LoadMesh(&meshLoadInfo);
    meshLoadInfo.filename = "meshes/monkey_lod_4.obj";
    MeshID monkeyMeshLod4 = LoadMesh(&meshLoadInfo);
    MeshID monkeyLods[] = {monkeyMeshLod1, monkeyMeshLod2, monkeyMeshLod3, monkeyMeshLod4};

    meshLoadInfo.filename = "meshes/monkey.obj";
    meshLoadInfo.numLods = 4;
    meshLoadInfo.pLods = monkeyLods;
    MeshID monkeyMesh = LoadMesh(&meshLoadInfo);
    meshLoadInfo.numLods = 0;

    meshLoadInfo.filename = "meshes/cube.obj";
    MeshID cubeMesh = LoadMesh(&meshLoadInfo);

    meshLoadInfo.filename = "meshes/sphere_lod_1.obj";
    MeshID sphereMeshLod1 = LoadMesh(&meshLoadInfo);
    meshLoadInfo.filename = "meshes/sphere_lod_2.obj";
    MeshID sphereMeshLod2 = LoadMesh(&meshLoadInfo);
    meshLoadInfo.filename = "meshes/sphere_lod_3.obj";
    MeshID sphereMeshLod3 = LoadMesh(&meshLoadInfo);
    meshLoadInfo.filename = "meshes/sphere_lod_4.obj";
    MeshID sphereMeshLod4 = LoadMesh(&meshLoadInfo);

    MeshID sphereLods[] = {sphereMeshLod1, sphereMeshLod2, sphereMeshLod3, sphereMeshLod4};
    meshLoadInfo.filename = "meshes/sphere.obj";
    meshLoadInfo.numLods = 4;
    meshLoadInfo.pLods = sphereLods;
    MeshID sphereMesh = LoadMesh(&meshLoadInfo);

    const int monkeysPerAxis = 96;
    const float size = 0.1f;
    for (uint32_t i = 0; i < monkeysPerAxis; ++i)
    {
        for (uint32_t j = 0; j < monkeysPerAxis; ++j)
        {
            for (uint32_t k = 0; k < monkeysPerAxis; ++k)
            {
                float divisor = (float)monkeysPerAxis / 32.0f;
                MeshID mesh = cubeMesh;
                uint16_t texture = 0;
                uint32_t checkerboard = (i + j + k) % 3;
                if (checkerboard == 0)
                {
                    mesh = sphereMesh;
                    texture = tex1;
                }
                else if (checkerboard == 1)
                {
                    mesh = cubeMesh;
                    texture = tex2;
                }
                else if (checkerboard == 2)
                {
                    mesh = monkeyMesh;
                    texture = tex3;
                }
                // Adds a pretty cool monkey to the scene
                RenderableCreateInfo renderableMonkeyInfo =
                    {
                        .textureIDs = {
                            texture,
                        },
                        .transform = GfxGenerateModelMatrix(glm::vec3(-2.0f + ((float)i / divisor), -2.0f + ((float)j / divisor), -2.0f + ((float)k / divisor)), glm::vec3(size, size, size), glm::vec3(0.0f, 0.0f, 0.0f)),
                        .tint = glm::vec4(1.0f, 1.0f, 1.0f, 1.0f),
                        .meshID = mesh,
                };
                DemoIndirect_SceneAddRenderable(currentScene, &renderableMonkeyInfo);
            }
        }
    }

    DemoIndirect_SetRenderableData(&currentScene);
}

static void DemoIndirect_CreateDefaultPipeline()
{
    VkDescriptorSetLayout layouts[] =
        {
            GfxGetDescriptorSetLayoutTextures(),
        };

    // Must match the G-Buffer formats in DemoIndirect_CreateGBuffer
    VkFormat gBufferFormats[] = {VK_FORMAT_B8G8R8A8_SRGB, VK_FORMAT_R16G16_SFLOAT, VK_FORMAT_R8G8B8A8_UNORM};
    PipelineLoadInfo pipelineInfo =
        {
            .shaderFile = "shaders/matGeneric.spv",
            .descSetLayouts = layouts,
            .numLayouts = 1,
            .flags = PIPELINE_FLAG_GRAPHICS,
            .pushConstantSize = sizeof(MatGenericPushConstants),
            .colorAttachmentFormats = gBufferFormats,
            .numColorAttachments = 3
        };
    pipelineDefaultScene = LoadPipeline(&pipelineInfo);

    pipelineInfo =
    {
        .shaderFile = "shaders/gBufferLighting.spv",
        .descSetLayouts = layouts,
        .numLayouts = 1,
        .flags = PIPELINE_FLAG_GRAPHICS,
        .pushConstantSize = sizeof(GBufferLightingPushConstants)
    };
    pipelineGBufferLighting = LoadPipeline(&pipelineInfo);
}

static void DemoIndirect_CreateDepthTarget(uint32_t width, uint32_t height)
{
    RenderTargetCreateInfo depthRenderTargetInfo =
    {
        .name = "Depth Render Target",
        .width = width,
        .height = height,
        .format = (uint32_t)GfxGetDepthFormat(),
        .isDepth = true
    };
    if (depthTargetTexture == INVALID_TEXTURE)
    {
        depthTargetTexture = CreateRenderTarget(&depthRenderTargetInfo);
    }
    else
    {
        RecreateRenderTarget(depthTargetTexture, &depthRenderTargetInfo);
    }
}
void DemoIndirect_CreateGBuffer(uint32_t width, uint32_t height)
{
    RenderTargetCreateInfo gBufferRenderTargetInfo =
    {
        .name = "G-Buffer Albedo",
        .width = width,
        .height = height,
        .format = VK_FORMAT_B8G8R8A8_SRGB,
        .isDepth = false
    };
    if (gBufferAlbedo == INVALID_TEXTURE) gBufferAlbedo = CreateRenderTarget(&gBufferRenderTargetInfo);
    else RecreateRenderTarget(gBufferAlbedo, &gBufferRenderTargetInfo);

    gBufferRenderTargetInfo.name = "G-Buffer Normal";
    gBufferRenderTargetInfo.format = VK_FORMAT_R16G16_SFLOAT;
    if (gBufferNormal == INVALID_TEXTURE) gBufferNormal = CreateRenderTarget(&gBufferRenderTargetInfo);
    else RecreateRenderTarget(gBufferNormal, &gBufferRenderTargetInfo);

    gBufferRenderTargetInfo.name = "G-Buffer Material";
    gBufferRenderTargetInfo.format = VK_FORMAT_R8G8B8A8_UNORM;
    if (gBufferMaterial == INVALID_TEXTURE) gBufferMaterial = CreateRenderTarget(&gBufferRenderTargetInfo);
    else RecreateRenderTarget(gBufferMaterial, &gBufferRenderTargetInfo);
}

void DemoIndirect_OnResize(uint32_t width, uint32_t height)
{
    DemoIndirect_CreateDepthTarget(width, height);
    DemoIndirect_CreateGBuffer(width, height);
}

void DemoIndirect_Init()
{
    VkExtent2D extent = GfxGetWindowExtent();
    DemoIndirect_CreateGBuffer(extent.width, extent.height);
    DemoIndirect_CreateDepthTarget(extent.width, extent.height);
    DemoIndirect_CreateBuffers();
    GfxCreateComputePipelines();
    DemoIndirect_CreateDefaultPipeline();
    
    GfxCreateRenderGraph();
    GfxCreateIndirectRenderGraph();
    // DemoIndirect_MonkeyCubeScene();
    // DemoIndirect_SponzaScene();
    DemoIndirect_NewSponzaScene();
    // DemoIndirect_PBRHelmet();
}
void DemoIndirect_ImGui()
{
    ImGui::Begin("Indirect Rendering Demo");
    ImGui::Text("GPU Frame Time: %.3f ms", GfxGetGPUFrameTimeMs());
    ImGui::Checkbox("Use Indirect Rendering", &useIndirectRenderGraph);
    ImGui::End();
    ImGui::Render();
}
void DemoIndirect_Render(VkCommandBuffer cmd)
{
    uint32_t frameIndex = GfxGetFrameIndex();
#ifdef USE_OPENXR
    if (GfxGetXRViewID() == 0)
    {
        memcpy(GetBufferMappedAddress(indirectDataBuffer, frameIndex), GetMeshRegistry(), GetNumMeshes() * sizeof(Mesh));
    }
    GfxExecuteRenderGraph(cmd, frameIndex);
#else
    memcpy(GetBufferMappedAddress(indirectDataBuffer, frameIndex), GetMeshRegistry(), GetNumMeshes() * sizeof(Mesh));
    RGTextureOverride swapchainOverride = {GfxGetSwapchainTexture(0), GfxGetCurrentSwapchainTexture()};
    GfxExecuteRenderGraph(cmd, frameIndex, &swapchainOverride, 1);
#endif
}