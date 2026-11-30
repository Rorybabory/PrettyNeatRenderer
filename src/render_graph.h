#pragma once
#include "resource.h"

#define RG_MAX_RENDER_PASSES 128
#define RG_MAX_DEPENDENCIES 16
#define RG_INVALID_RENDER_PASS -1
#define RG_MAX_COMPILED_BARRIERS 64
#define RG_MAX_SHADER_READS 16
#define RG_MAX_COLOR_ATTACHMENTS 8
#define RG_MAX_RW_BUFFERS 8
#define RG_MAX_READ_BUFFERS 16

typedef uint32_t RGRenderPassID;
typedef uint64_t RGRenderPassFlags;

enum RGResourceStage
{
    RG_STAGE_UNKNOWN = 0,
    RG_STAGE_VERTEX_SHADER = 1 << 0,
    RG_STAGE_VERTEX_INPUT = 1 << 1,
    RG_STAGE_FRAGMENT_SHADER = 1 << 2,
    RG_STAGE_COMPUTE_SHADER = 1 << 3,
    RG_STAGE_COLOR_ATTACHMENT_OUTPUT = 1 << 4,
    RG_STAGE_DRAW_INDIRECT = 1 << 5,
    RG_STAGE_DEPTH_STENCIL_ATTACHMENT = 1 << 6
};
enum RGResourceUsage
{
    RG_USAGE_UNKNOWN = 0,
    RG_USAGE_SHADER_READ = 1 << 0,
    RG_USAGE_SHADER_WRITE = 1 << 1,
    RG_USAGE_DEPTH_STENCIL_ATTACHMENT = 1 << 2,
    RG_USAGE_COLOR_ATTACHMENT = (1 << 3)
};
enum RGResourceType
{
    RG_RESOURCE_BUFFER,
    RG_RESOURCE_IMAGE
};
struct RGRenderPass;

struct RGTextureResource
{
    TextureID texture;
    RGResourceStage stage;
};

struct RGBufferResource
{
    BufferID buffer;
    RGResourceStage stage;
};

struct RGResourceState
{
    RGResourceUsage usage;
    RGResourceStage stage;
};

struct RGRenderPass
{
    const char *name;
    void (*function)(VkCommandBuffer cmd, RGRenderPass *pRenderPass);
    RGRenderPassFlags flags;

    RGTextureResource pColorAttachments[RG_MAX_COLOR_ATTACHMENTS];
    RGTextureResource pTextureReads[RG_MAX_SHADER_READS];
    RGBufferResource pWriteBuffers[RG_MAX_RW_BUFFERS];
    RGBufferResource pReadBuffers[RG_MAX_READ_BUFFERS];
    RGRenderPassID pDependencies[RG_MAX_DEPENDENCIES];

    RGTextureResource depthStencilAttachment = {.texture = INVALID_TEXTURE, .stage = RG_STAGE_UNKNOWN};
    uint16_t numColorAttachments = 0;
    uint16_t numTextureReads = 0;
    uint16_t numWriteBuffers = 0;
    uint16_t numReadBuffers = 0;
    uint16_t numDependencies = 0;

    uint8_t padding[22]; // Padded to 512 bytes for convenience, as more things will be added later
};

struct RGRenderGraph
{
    RGRenderPass pRenderPasses[RG_MAX_RENDER_PASSES];
    uint32_t numRenderPasses = 0;
};

struct RGCompiledBarrier
{
    BufferID buffer;
    TextureID texture;
    RGResourceType resourceType;
    RGResourceStage previousStage;
    RGResourceStage newStage;
    RGResourceUsage previousUsage;
    RGResourceUsage newUsage;
};

struct RGCompiledStep
{
    RGRenderPass renderPass;
    RGCompiledBarrier pBarriers[RG_MAX_COMPILED_BARRIERS];
    uint32_t numBarriers;
};

struct RGCompiledRenderGraph
{
    RGCompiledStep steps[RG_MAX_RENDER_PASSES];
    uint32_t numSteps = 0;
};

RGRenderPassID RGGetRenderPass(RGRenderGraph &renderGraph, const char *name);
RGRenderPassID RGAddRenderPass(RGRenderGraph &renderGraph, RGRenderPass &renderPass);
void RGCompileRenderGraph(RGRenderGraph &renderGraph, RGCompiledRenderGraph &compiledRenderGraph);
void RGDebugCompiledRenderGraph(RGCompiledRenderGraph &compiledRenderGraph);

struct RGTextureOverride
{
    TextureID logicalTexture;
    TextureID actualTexture;
};

void RGExecuteCompiledRenderGraph(RGCompiledRenderGraph * compiledRenderGraph, VkCommandBuffer cmd, uint32_t frameIndex = 0, const RGTextureOverride *overrides = nullptr, uint32_t numOverrides = 0);

void RGTestRenderGraph();