#pragma once

#include "resource.h"

void AssetLoaderInit();
void AssetLoaderDestroy();

struct MeshLoadInfo
{
    const char *filename;
    const char *texturePath;
    uint32_t flags;
    MeshID *pLods = NULL;
    uint16_t numLods = 0;
};
MeshID LoadMesh(MeshLoadInfo *loadInfo);
void LoadMeshList(MeshLoadInfo *loadInfo, MeshList * list);
Mesh *GetMesh(MeshID id);
const Mesh *GetMeshRegistry();
uint32_t GetNumMeshes();

enum TextureLoadFlags
{
    TEXTURE_LOAD_FLAG_DEFAULT = 0,
    TEXTURE_LOAD_FLAG_SRGB    = 1 << 0,
    TEXTURE_LOAD_FLAG_LINEAR  = 1 << 1,
};

struct TextureLoadInfo
{
    const char *filename;
    uint32_t flags;
};
TextureID LoadTexture(TextureLoadInfo *loadInfo);
Texture *GetTexture(TextureID id);
VkImageView GetTextureViewVK(TextureID id);
TextureID RegisterExternalTexture(VkImage image, VkImageView view, VkFormat format, bool isColorAttachment, bool isDepthAttachment, const char * name);
void ClearTextureRegistry();

struct RenderTargetCreateInfo
{
    const char *name;
    uint32_t width;
    uint32_t height;
    uint32_t format;
    bool isDepth;
};
TextureID CreateRenderTarget(RenderTargetCreateInfo *createInfo);
void RecreateRenderTarget(TextureID texture, RenderTargetCreateInfo *createInfo);


struct BufferCreateInfo
{
    const char * debugName;
    uint64_t size;
    uint64_t flags;
};
BufferID CreateBuffer(BufferCreateInfo * pCreateInfo);
void UploadBufferData(BufferID dstBuffer, uint32_t frameIndex, const void *data, uint64_t size, uint64_t dstOffset = 0);
VkDeviceAddress GetBufferDeviceAddress(BufferID bufferID, uint32_t frameIndex = 0);
void * GetBufferMappedAddress(BufferID bufferID, uint32_t frameIndex = 0);
VkBuffer GetBufferVK(BufferID bufferID, uint32_t frameIndex = 0);
void ClearBufferRegistry();

enum PipelineFlags
{
    PIPELINE_FLAG_NONE = 0,
    PIPELINE_FLAG_GRAPHICS = 1,
    PIPELINE_FLAG_COMPUTE = 2,
    PIPELINE_FLAG_DEPTH_ONLY = 4,
};

struct PipelineLoadInfo
{
    const char *shaderFile;
    VkDescriptorSetLayout *descSetLayouts;
    uint32_t numLayouts;
    PipelineFlags flags;
    uint32_t pushConstantSize;
    // Graphics only. If numColorAttachments is 0, a single swapchain-format attachment is used.
    const VkFormat *colorAttachmentFormats;
    uint32_t numColorAttachments;
};

PipelineID LoadPipeline(PipelineLoadInfo *pipelineInfo);
Pipeline *GetPipeline(PipelineID id);
void ClearPipelineRegistry();

VkBuffer GetMeshVertexBuffer();
VkBuffer GetMeshIndexBuffer();

const char *GetTextureDebugName(TextureID id);
void SetTextureDebugName(TextureID id, const char *name);