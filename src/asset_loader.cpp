#include "asset_loader.h"
#include "resource.h"

#include <assimp/cimport.h>
#include <assimp/postprocess.h>
#include <assimp/scene.h>

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <string>
#include <unordered_map>
#include <ktx.h>
#include <vk_mem_alloc.h>
#include "volk.h"

#include <spdlog/spdlog.h>
#include "volk.h"
#include "vkutils.h"

#include <ktxvulkan.h>
#include <vulkan/vulkan_core.h>

#include "vulkan_renderer.h"

const uint32_t SCRATCH_BUFFER_SIZE = 1 << 28;
const uint32_t MESH_BUFFER_SIZE = 1 << 26;

extern VmaAllocator allocator;
extern VkDevice device;
extern VkCommandPool commandPool;
extern VkQueue graphicsQueue;

BufferID scratchBuffer;
BufferID vertexBuffer;
BufferID indexBuffer;
uint32_t meshVertexBufferSize = 0;
uint32_t meshIndexBufferSize = 0;

Pipeline pipelineRegistry[MAX_PIPELINES];
uint32_t pipelineRegistryCount = 0;
Mesh meshRegistry[MAX_MESHES];
uint32_t meshRegistryCount = 0;

Texture textureRegistry[MAX_TEXTURES];
uint32_t textureRegistryCount = 0;
static std::unordered_map<std::string, TextureID> textureCache;

Buffer bufferRegistry[MAX_BUFFERS];
uint32_t bufferRegistryCount = 0;

const uint32_t MAX_VERTICES = 1 << 18;
const uint32_t MAX_INDICES = 1 << 18;
const uint64_t MAX_SHADER_SIZE = 1 << 20;

Vertex *cpuScratchVertices = NULL;
uint32_t *cpuScratchIndices = NULL;

char *scratchShaderSrc = NULL;

const char *textureDebugNames[UINT16_MAX];

Texture *GetTexture(TextureID id)
{
    return &textureRegistry[id];
}
VkImageView GetTextureViewVK(TextureID id)
{
    return textureRegistry[id].imageView;
}

const char *GetTextureDebugName(TextureID id)
{
    return textureDebugNames[id];
}
void SetTextureDebugName(TextureID id, const char *name)
{
    textureDebugNames[id] = name;
}

VkBuffer GetMeshVertexBuffer()
{
    return GetBufferVK(vertexBuffer);
}

VkBuffer GetMeshIndexBuffer()
{
    return GetBufferVK(indexBuffer);
}

const Mesh *GetMeshRegistry()
{
    return meshRegistry;
}

uint32_t GetNumMeshes()
{
    return meshRegistryCount;
}

void AssetLoaderInit()
{
    BufferCreateInfo scratchCreateInfo = {
        .debugName = "GPU Scratch Buffer",
        .size = SCRATCH_BUFFER_SIZE,
        .flags = BUFFER_FLAG_MAPPED | BUFFER_FLAG_TRANSFER_SRC | BUFFER_FLAG_TRANSFER_DST
    };
    scratchBuffer = CreateBuffer(&scratchCreateInfo);

    cpuScratchVertices = (Vertex *)malloc(sizeof(Vertex) * MAX_VERTICES);
    cpuScratchIndices = (uint32_t *)malloc(sizeof(uint32_t) * MAX_INDICES);
    scratchShaderSrc = (char *)malloc(sizeof(char) * MAX_SHADER_SIZE);

    BufferCreateInfo vertexBufferCreateInfo =
    {
        .debugName = "GPU Vertex Buffer",
        .size = MESH_BUFFER_SIZE,
        .flags = BUFFER_FLAG_VERTEX_BUFFER | BUFFER_FLAG_TRANSFER_DST
    };
    vertexBuffer = CreateBuffer(&vertexBufferCreateInfo);

    BufferCreateInfo indexBufferCreateInfo =
    {
        .debugName = "GPU Index Buffer",
        .size = MESH_BUFFER_SIZE,
        .flags = BUFFER_FLAG_INDEX_BUFFER | BUFFER_FLAG_TRANSFER_DST
    };
    indexBuffer = CreateBuffer(&indexBufferCreateInfo);
}

MeshID LoadMeshHelper(aiMesh *assimpMesh, MeshLoadInfo * loadInfo)
{
    if (meshRegistryCount >= MAX_MESHES)
    {
        spdlog::error("AssetLoader: Exceeded MAX_MESHES ({})", MAX_MESHES);
        return -1;
    }
    if (assimpMesh->mNumVertices == 0 || assimpMesh->mNumFaces == 0)
    {
        spdlog::error("AssetLoader: Mesh has no vertices or faces");
        return -1;
    }
    if (assimpMesh->mNumVertices > MAX_VERTICES || assimpMesh->mNumFaces * 3 > MAX_INDICES)
    {
        spdlog::error("AssetLoader: Mesh exceeds MAX_VERTICES/MAX_INDICES");
        return -1;
    }

    Mesh mesh = {};
    mesh.bbMin = glm::vec3(10000000.0f, 10000000.0f, 100000000.0f);
    mesh.bbMax = glm::vec3(-10000000.0f, -10000000.0f, -100000000.0f);

    bool hasNormals = assimpMesh->HasNormals();
    bool hasUVs = assimpMesh->HasTextureCoords(0);
    bool hasTangents = assimpMesh->HasTangentsAndBitangents();
    for (uint32_t i = 0; i < assimpMesh->mNumVertices; ++i)
    {
        cpuScratchVertices[i].mPos = {assimpMesh->mVertices[i].x, assimpMesh->mVertices[i].y, assimpMesh->mVertices[i].z};
        cpuScratchVertices[i].mNormal = hasNormals
            ? glm::vec3{assimpMesh->mNormals[i].x, assimpMesh->mNormals[i].y, assimpMesh->mNormals[i].z}
            : glm::vec3{0.0f, 1.0f, 0.0f};
        cpuScratchVertices[i].mUv = hasUVs
            ? glm::vec2{assimpMesh->mTextureCoords[0][i].x, assimpMesh->mTextureCoords[0][i].y}
            : glm::vec2{0.0f, 0.0f};
        if (hasTangents)
        {
            glm::vec3 t = {assimpMesh->mTangents[i].x,   assimpMesh->mTangents[i].y,   assimpMesh->mTangents[i].z};
            glm::vec3 b = {assimpMesh->mBitangents[i].x, assimpMesh->mBitangents[i].y, assimpMesh->mBitangents[i].z};
            t = glm::normalize(t - cpuScratchVertices[i].mNormal * glm::dot(cpuScratchVertices[i].mNormal, t));
            float w = glm::dot(glm::cross(cpuScratchVertices[i].mNormal, t), b) < 0.0f ? -1.0f : 1.0f;
            cpuScratchVertices[i].mTangent = glm::vec4(t, w);
        }
        else
        {
            cpuScratchVertices[i].mTangent = glm::vec4(1.0f, 0.0f, 0.0f, 1.0f);
        }
        mesh.bbMin = glm::min(cpuScratchVertices[i].mPos, mesh.bbMin);
        mesh.bbMax = glm::max(cpuScratchVertices[i].mPos, mesh.bbMax);
    }
    for (uint32_t i = 0; i < assimpMesh->mNumFaces; i++)
    {
        cpuScratchIndices[i * 3 + 0] = assimpMesh->mFaces[i].mIndices[0];
        cpuScratchIndices[i * 3 + 1] = assimpMesh->mFaces[i].mIndices[1];
        cpuScratchIndices[i * 3 + 2] = assimpMesh->mFaces[i].mIndices[2];
    }
    mesh.indexCount = assimpMesh->mNumFaces * 3;

    VkDeviceSize vertexSize = assimpMesh->mNumVertices * sizeof(Vertex);
    VkDeviceSize indexSize = mesh.indexCount * sizeof(uint32_t);
    if (vertexSize + indexSize > SCRATCH_BUFFER_SIZE)
    {
        spdlog::error("AssetLoader: Mesh exceeds SCRATCH_BUFFER_SIZE ({} > {})", vertexSize + indexSize, SCRATCH_BUFFER_SIZE);
        return -1;
    }
    if (meshVertexBufferSize + vertexSize > MESH_BUFFER_SIZE || meshIndexBufferSize + indexSize > MESH_BUFFER_SIZE)
    {
        spdlog::error("AssetLoader: Mesh exceeds MESH_BUFFER_SIZE");
        return -1;
    }

    // Copy CPU Scratch Vertex and Index buffers to Mapped GPU Memory
    memcpy(((char *)GetBufferMappedAddress(scratchBuffer)), cpuScratchVertices, vertexSize);
    memcpy(((char *)GetBufferMappedAddress(scratchBuffer)) + vertexSize, cpuScratchIndices, indexSize);
    mesh.vertexOffset = meshVertexBufferSize / sizeof(Vertex);
    mesh.firstIndex = meshIndexBufferSize / sizeof(uint32_t);

    // Allocate a transfer command buffer
    VkCommandBuffer copyCmdBuffer = GfxCreateOneTimeCmdBuffer();

    // Record Buffer Transfer Command
    VkCommandBufferBeginInfo beginInfo =
        {
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
            .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    VK_CHECK(vkBeginCommandBuffer(copyCmdBuffer, &beginInfo));

    VkBufferCopy vertexBufferCopy = {
        .srcOffset = 0,
        .dstOffset = meshVertexBufferSize,
        .size = vertexSize};
    VkBufferCopy indexBufferCopy = {
        .srcOffset = vertexSize,
        .dstOffset = meshIndexBufferSize,
        .size = indexSize};
    vkCmdCopyBuffer(copyCmdBuffer, GetBufferVK(scratchBuffer), GetBufferVK(vertexBuffer), 1, &vertexBufferCopy);
    vkCmdCopyBuffer(copyCmdBuffer, GetBufferVK(scratchBuffer), GetBufferVK(indexBuffer), 1, &indexBufferCopy);
    vkEndCommandBuffer(copyCmdBuffer);

    // Submit to our graphics queue and wait for the copy to complete before reusing scratchBuffer
    VkFenceCreateInfo fenceInfo = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence copyFence = VK_NULL_HANDLE;
    VK_CHECK(vkCreateFence(device, &fenceInfo, nullptr, &copyFence));

    VkQueue queue = GfxGetQueue();
    VkSubmitInfo submitInfo =
        {
            .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
            .commandBufferCount = 1,
            .pCommandBuffers = &copyCmdBuffer};

    VK_CHECK(vkQueueSubmit(queue, 1, &submitInfo, copyFence));
    VK_CHECK(vkWaitForFences(device, 1, &copyFence, VK_TRUE, UINT64_MAX));
    vkDestroyFence(device, copyFence, nullptr);
    vkFreeCommandBuffers(device, GfxGetCommandPool(), 1, &copyCmdBuffer);

    // Add the LODs
    for (uint32_t i = 0; i < loadInfo->numLods; ++i)
    {
        mesh.lodMeshes[i] = loadInfo->pLods[i];
    }
    mesh.numLods = loadInfo->numLods;

    meshVertexBufferSize += vertexSize;
    meshIndexBufferSize += indexSize;
    meshRegistry[meshRegistryCount++] = mesh;
    return (MeshID)(meshRegistryCount - 1);
}

MeshID LoadMesh(MeshLoadInfo *loadInfo)
{
    const aiScene *scene = aiImportFile(loadInfo->filename,
                                        aiProcess_CalcTangentSpace |
                                            aiProcess_Triangulate |
                                            aiProcess_SortByPType);
    if (!scene)
    {
        spdlog::error("AssetLoader: {}", aiGetErrorString());
        return -1;
    }
    if (!scene->HasMeshes())
    {
        spdlog::error("AssetLoader: {} does not contain any meshes!", loadInfo->filename);
        return -1;
    }

    aiMesh *assimpMesh = scene->mMeshes[0];
    MeshID mesh = LoadMeshHelper(assimpMesh, loadInfo);
    aiReleaseImport(scene);
    return mesh;
}

void BuildTexturePath(char *out, size_t outSize,
                             const char *texturePath, const char *rawPath)
{
    const char *base = rawPath;
    for (const char *p = rawPath; *p; ++p)
        if (*p == '/' || *p == '\\') base = p + 1;
    const char *dot = strrchr(base, '.');
    int baseLen = dot ? (int)(dot - base) : (int)strlen(base);
    snprintf(out, outSize, "%s%.*s.ktx2", texturePath, baseLen, base);
}

void LoadMeshList(MeshLoadInfo *loadInfo, MeshList * list)
{
    const aiScene *scene = aiImportFile(loadInfo->filename,
                                        aiProcess_CalcTangentSpace |
                                            aiProcess_Triangulate |
                                            aiProcess_SortByPType | 
                                            aiProcess_FlipUVs);
    list->size = 0;
    if (!scene)
    {
        spdlog::error("AssetLoader: {}", aiGetErrorString());
        return;
    }
    if (!scene->HasMeshes())
    {
        spdlog::error("AssetLoader: {} does not contain any meshes!", loadInfo->filename);
        return;
    }

    list->size = scene->mNumMeshes;
    for (uint32_t i = 0; i < scene->mNumMeshes; ++i)
    {
        aiMesh *assimpMesh = scene->mMeshes[i];
        MeshID mesh = LoadMeshHelper(assimpMesh, loadInfo);
        list->meshes[i] = mesh;
        if (assimpMesh->mMaterialIndex >= 0)
        {
            aiMaterial * material = scene->mMaterials[assimpMesh->mMaterialIndex];
            aiString path;
            char fullPath[512];
            const char * path_cstr = path.C_Str();
            TextureLoadInfo texLoadInfo{};
            if (material->GetTexture(aiTextureType_BASE_COLOR, 0, &path) == aiReturn_SUCCESS)
            {
                BuildTexturePath(fullPath, sizeof(fullPath), loadInfo->texturePath, path_cstr);
                texLoadInfo = {.filename = fullPath, .flags = TEXTURE_LOAD_FLAG_SRGB};
                
                TextureID tex = LoadTexture(&texLoadInfo);
                list->textures[5 * i + 0] = tex;
            }else {
                list->textures[5 * i + 0] = INVALID_TEXTURE;
            }
            if (material->GetTexture(aiTextureType_NORMALS, 0, &path) == aiReturn_SUCCESS)
            {
                BuildTexturePath(fullPath, sizeof(fullPath), loadInfo->texturePath, path_cstr);
                texLoadInfo = {.filename = fullPath, .flags = TEXTURE_LOAD_FLAG_LINEAR};

                TextureID tex = LoadTexture(&texLoadInfo);
                list->textures[5 * i + 1] = tex;
            }else {
                list->textures[5 * i + 1] = INVALID_TEXTURE;
            }
            if (material->GetTexture(aiTextureType_GLTF_METALLIC_ROUGHNESS, 0, &path) == aiReturn_SUCCESS)
            {
                BuildTexturePath(fullPath, sizeof(fullPath), loadInfo->texturePath, path_cstr);
                texLoadInfo = {.filename = fullPath, .flags = TEXTURE_LOAD_FLAG_LINEAR};

                TextureID tex = LoadTexture(&texLoadInfo);
                list->textures[5 * i + 2] = tex;
            }else {
                list->textures[5 * i + 2] = INVALID_TEXTURE;
            }
            if (material->GetTexture(aiTextureType_LIGHTMAP, 0, &path) == aiReturn_SUCCESS)
            {
                BuildTexturePath(fullPath, sizeof(fullPath), loadInfo->texturePath, path_cstr);
                texLoadInfo = {.filename = fullPath, .flags = TEXTURE_LOAD_FLAG_LINEAR};

                TextureID tex = LoadTexture(&texLoadInfo);
                list->textures[5 * i + 3] = tex;
            }else {
                list->textures[5 * i + 3] = INVALID_TEXTURE;
            }
            if (material->GetTexture(aiTextureType_OPACITY, 0, &path) == aiReturn_SUCCESS)
            {
                BuildTexturePath(fullPath, sizeof(fullPath), loadInfo->texturePath, path_cstr);
                texLoadInfo = {.filename = fullPath, .flags = TEXTURE_LOAD_FLAG_LINEAR};

                TextureID tex = LoadTexture(&texLoadInfo);
                list->textures[5 * i + 4] = tex;
            }else {
                list->textures[5 * i + 4] = INVALID_TEXTURE;
            }
        }
    }
    aiReleaseImport(scene);
}
Mesh *GetMesh(MeshID id)
{
    return &meshRegistry[id];
}
Texture CreateRenderTargetHelper(RenderTargetCreateInfo *createInfo)
{
    Texture texture;
    // Create Image
    VkImageCreateInfo texImgInfo =
    {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = (VkFormat)createInfo->format,
        .extent = {.width = createInfo->width, .height = createInfo->height, .depth = 1},
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = static_cast<VkImageUsageFlags>(
            VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
            (createInfo->isDepth ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)),
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED
    };
    VmaAllocationCreateInfo allocCreateInfo =
    {
        .usage = VMA_MEMORY_USAGE_AUTO
    };
    VK_CHECK(vmaCreateImage(allocator, &texImgInfo, &allocCreateInfo, &texture.image, &texture.allocation, nullptr));
    vmaSetAllocationName(allocator, texture.allocation, createInfo->name);

    VkSamplerCreateInfo samplerCreateInfo =
    {
        .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .magFilter = VK_FILTER_NEAREST,
        .minFilter = VK_FILTER_NEAREST,
        .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
        .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .anisotropyEnable = VK_FALSE,
        .maxAnisotropy = 1.0f,
        .maxLod = 1.0f
    };
    VK_CHECK(vkCreateSampler(device, &samplerCreateInfo, nullptr, &texture.sampler));

    VkImageViewCreateInfo viewInfo =
    {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .image = texture.image,
        .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = texImgInfo.format,
        .subresourceRange =
            {
                .aspectMask = static_cast<VkImageAspectFlags>(createInfo->isDepth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT),
                .levelCount = 1,
                .layerCount = 1
            }
    };
    VK_CHECK(vkCreateImageView(device, &viewInfo, nullptr, &texture.imageView));

    texture.imageLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    texture.format = texImgInfo.format;
    texture.layerCount = 1;
    texture.flags = createInfo->isDepth ? TEXTURE_FLAG_DEPTH_STENCIL_ATTACHMENT : TEXTURE_FLAG_COLOR_ATTACHMENT;
    texture.debug_name = createInfo->name;
    return texture;
}
TextureID CreateRenderTarget(RenderTargetCreateInfo *createInfo)
{
    Texture texture = CreateRenderTargetHelper(createInfo);
    textureRegistry[textureRegistryCount] = texture;
    GfxUpdateTextures(&texture, 1, textureRegistryCount);
    return (TextureID)textureRegistryCount++;
}

void RecreateRenderTarget(TextureID texture, RenderTargetCreateInfo *createInfo)
{
    Texture * originalTexture = &textureRegistry[texture];
    vmaDestroyImage(allocator, originalTexture->image, originalTexture->allocation);
    vkDestroySampler(device, originalTexture->sampler, nullptr);
    vkDestroyImageView(device, originalTexture->imageView, nullptr);
    textureRegistry[texture] = CreateRenderTargetHelper(createInfo);
    GfxUpdateTextures(&textureRegistry[texture], 1, texture);
}

TextureID LoadTexture(TextureLoadInfo *loadInfo)
{
    if (!loadInfo || !loadInfo->filename)
    {
        return INVALID_TEXTURE;
    }

    auto cached = textureCache.find(loadInfo->filename);
    if (cached != textureCache.end())
    {
        return cached->second;
    }

    if (textureRegistryCount >= MAX_TEXTURES)
    {
        spdlog::error("AssetLoader: Exceeded MAX_TEXTURES ({}) while loading {}", MAX_TEXTURES, loadInfo->filename);
        return INVALID_TEXTURE;
    }

    Texture texture;
    // Load Texture
    ktxTexture *ktxTexture{nullptr};
    ktxTexture_CreateFromNamedFile(loadInfo->filename, KTX_TEXTURE_CREATE_LOAD_IMAGE_DATA_BIT, &ktxTexture);

    if (ktxTexture == NULL)
    {
        spdlog::error("AssetLoader: Failed to load: {}", loadInfo->filename);
        return INVALID_TEXTURE;
    }

    if (ktxTexture->classId == ktxTexture2_c)
    {
        ktxTexture2 *ktxTex2 = (ktxTexture2 *)ktxTexture;
        if (ktxTexture2_NeedsTranscoding(ktxTex2))
        {
            KTX_error_code transcodeRes = ktxTexture2_TranscodeBasis(ktxTex2, KTX_TTF_BC7_RGBA, 0);
            if (transcodeRes != KTX_SUCCESS)
            {
                spdlog::error("AssetLoader: Failed to transcode {} to BC7 ({})", loadInfo->filename, (int)transcodeRes);
                ktxTexture_Destroy(ktxTexture);
                return INVALID_TEXTURE;
            }
        }
    }

    if (ktxTexture->dataSize > SCRATCH_BUFFER_SIZE)
    {
        spdlog::error("AssetLoader: Texture {} exceeds SCRATCH_BUFFER_SIZE ({} > {})", loadInfo->filename, ktxTexture->dataSize, SCRATCH_BUFFER_SIZE);
        ktxTexture_Destroy(ktxTexture);
        return INVALID_TEXTURE;
    }

    bool isCubemap = ktxTexture->isCubemap;
    uint32_t totalLayers = ktxTexture->numLayers * ktxTexture->numFaces;
    VkFormat texFormat = ktxTexture_GetVkFormat(ktxTexture);
    if (texFormat == VK_FORMAT_R8G8B8A8_SRGB || texFormat == VK_FORMAT_R8G8B8A8_UNORM)
    {
        if (loadInfo->flags & TEXTURE_LOAD_FLAG_LINEAR)
            texFormat = VK_FORMAT_R8G8B8A8_UNORM;
        else if (loadInfo->flags & TEXTURE_LOAD_FLAG_SRGB)
            texFormat = VK_FORMAT_R8G8B8A8_SRGB;
    }
    else if (texFormat == VK_FORMAT_BC7_SRGB_BLOCK || texFormat == VK_FORMAT_BC7_UNORM_BLOCK)
    {
        if (loadInfo->flags & TEXTURE_LOAD_FLAG_LINEAR)
            texFormat = VK_FORMAT_BC7_UNORM_BLOCK;
        else if (loadInfo->flags & TEXTURE_LOAD_FLAG_SRGB)
            texFormat = VK_FORMAT_BC7_SRGB_BLOCK;
    }

    // Create Image
    VkImageCreateInfo texImgInfo =
    {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .flags = isCubemap ? (VkImageCreateFlags)VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = texFormat,
        .extent = {.width = ktxTexture->baseWidth, .height = ktxTexture->baseHeight, .depth = 1},
        .mipLevels = ktxTexture->numLevels,
        .arrayLayers = totalLayers,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED
    };
    VmaAllocationCreateInfo allocCreateInfo =
    {
        .usage = VMA_MEMORY_USAGE_AUTO
    };
    VK_CHECK(vmaCreateImage(allocator, &texImgInfo, &allocCreateInfo, &texture.image, &texture.allocation, nullptr));
    vmaSetAllocationName(allocator, texture.allocation, loadInfo->filename);

    // Load Image Data to Buffer
    memcpy(GetBufferMappedAddress(scratchBuffer), ktxTexture->pData, ktxTexture->dataSize);

    // Create Fence and Command Buffer for copying data from the buffer to the image
    VkFenceCreateInfo fenceOneTimeInfo = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence fenceOneTime = NULL;
    VK_CHECK(vkCreateFence(device, &fenceOneTimeInfo, nullptr, &fenceOneTime));
    VkCommandBuffer cbOneTime = {};
    VkCommandBufferAllocateInfo cbOneTimeAllocInfo = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = commandPool,
        .commandBufferCount = 1};
    VK_CHECK(vkAllocateCommandBuffers(device, &cbOneTimeAllocInfo, &cbOneTime));

    // Copy buffer to image with proper barriers
    VkCommandBufferBeginInfo cbOneTimeBeginInfo = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    VK_CHECK(vkBeginCommandBuffer(cbOneTime, &cbOneTimeBeginInfo));
    VkImageMemoryBarrier2 barrierTexImage =
        {
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
            .srcStageMask = VK_PIPELINE_STAGE_2_NONE,
            .srcAccessMask = VK_ACCESS_2_NONE,
            .dstStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT,
            .dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
            .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            .image = texture.image,
            .subresourceRange = {
                .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                .levelCount = ktxTexture->numLevels,
                .layerCount = totalLayers}};
    VkDependencyInfo barrierTexInfo = {
        .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .imageMemoryBarrierCount = 1,
        .pImageMemoryBarriers = &barrierTexImage};
    vkCmdPipelineBarrier2(cbOneTime, &barrierTexInfo);
    uint32_t regionCount = ktxTexture->numLevels * totalLayers;
    VkBufferImageCopy *copyRegions = (VkBufferImageCopy *)malloc(sizeof(VkBufferImageCopy) * regionCount);
    uint32_t regionIdx = 0;

    for (uint32_t level = 0; level < ktxTexture->numLevels; ++level)
    {
        for (uint32_t layer = 0; layer < ktxTexture->numLayers; ++layer)
        {
            for (uint32_t face = 0; face < ktxTexture->numFaces; ++face)
            {
                ktx_size_t mipOffset = 0;
                ktxTexture_GetImageOffset(ktxTexture, level, layer, face, &mipOffset);
                copyRegions[regionIdx++] = {
                    .bufferOffset = mipOffset,
                    .imageSubresource = {
                        .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                        .mipLevel = level,
                        .baseArrayLayer = layer * ktxTexture->numFaces + face,
                        .layerCount = 1},
                    .imageExtent = {
                        .width = std::max(1u, ktxTexture->baseWidth >> level),
                        .height = std::max(1u, ktxTexture->baseHeight >> level),
                        .depth = 1
                    }
                };
            }
        }
    }
    vkCmdCopyBufferToImage(
        cbOneTime,
        GetBufferVK(scratchBuffer),
        texture.image,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        regionCount,
        copyRegions);

    VkImageMemoryBarrier2 barrierTexRead =
    {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
        .srcStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT,
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
        .dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
        .dstAccessMask = VK_ACCESS_SHADER_READ_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        .newLayout = VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL,
        .image = texture.image,
        .subresourceRange = {
            .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
            .levelCount = ktxTexture->numLevels,
            .layerCount = totalLayers
        }
    };
    barrierTexInfo.pImageMemoryBarriers = &barrierTexRead;
    vkCmdPipelineBarrier2(cbOneTime, &barrierTexInfo);
    VK_CHECK(vkEndCommandBuffer(cbOneTime));

    VkSubmitInfo oneTimeSubmitInfo = {
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .commandBufferCount = 1,
        .pCommandBuffers = &cbOneTime};
    VK_CHECK(vkQueueSubmit(graphicsQueue, 1, &oneTimeSubmitInfo, fenceOneTime));
    VK_CHECK(vkWaitForFences(device, 1, &fenceOneTime, VK_TRUE, UINT64_MAX));
    free(copyRegions);
    vkFreeCommandBuffers(device, commandPool, 1, &cbOneTime);

    VkSamplerAddressMode addressMode = isCubemap ? VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE : VK_SAMPLER_ADDRESS_MODE_REPEAT;
    VkSamplerCreateInfo samplerCreateInfo =
    {
        .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .magFilter = VK_FILTER_LINEAR,
        .minFilter = VK_FILTER_LINEAR,
        .mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR,
        .addressModeU = addressMode,
        .addressModeV = addressMode,
        .addressModeW = addressMode,
        .anisotropyEnable = VK_TRUE,
        .maxAnisotropy = 1.0f,
        .maxLod = (float)ktxTexture->numLevels
    };
    VK_CHECK(vkCreateSampler(device, &samplerCreateInfo, nullptr, &texture.sampler));

    VkImageViewType viewType = isCubemap
        ? (ktxTexture->numLayers > 1 ? VK_IMAGE_VIEW_TYPE_CUBE_ARRAY : VK_IMAGE_VIEW_TYPE_CUBE)
        : (totalLayers > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D);
    VkImageViewCreateInfo viewInfo =
    {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .image = texture.image,
        .viewType = viewType,
        .format = texImgInfo.format,
        .subresourceRange =
        {
            .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
            .levelCount = ktxTexture->numLevels,
            .layerCount = totalLayers
        }
    };
    VK_CHECK(vkCreateImageView(device, &viewInfo, nullptr, &texture.imageView));
    
    texture.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    texture.format = texImgInfo.format;
    texture.layerCount = totalLayers;
    texture.flags = TEXTURE_FLAG_NONE;
    auto [it, _] = textureCache.emplace(loadInfo->filename, (TextureID)textureRegistryCount);
    texture.debug_name = it->first.c_str();
    ktxTexture_Destroy(ktxTexture);
    vkDestroyFence(device, fenceOneTime, nullptr);

    textureRegistry[textureRegistryCount] = texture;
    GfxUpdateTextures(&texture, 1, textureRegistryCount);

    return (TextureID)textureRegistryCount++;
}

TextureID RegisterExternalTexture(VkImage image, VkImageView view, VkFormat format, bool isColorAttachment, bool isDepthAttachment, const char * name)
{
    Texture texture = {};
    texture.image = image;
    texture.imageView = view;
    texture.format = format;
    texture.layerCount = 1;
    texture.flags = (TextureFlags)TEXTURE_FLAG_EXTERNAL;
    if (isColorAttachment)
    {
        texture.flags = (TextureFlags)(texture.flags | TEXTURE_FLAG_COLOR_ATTACHMENT);
    }
    if (isDepthAttachment)
    {
        texture.flags = (TextureFlags)(texture.flags | TEXTURE_FLAG_DEPTH_STENCIL_ATTACHMENT);
    }
    texture.debug_name = name;
    textureRegistry[textureRegistryCount] = texture;
    return (TextureID)textureRegistryCount++;
}

void ClearTextureRegistry()
{
    for (uint32_t i = 0; i < textureRegistryCount; ++i)
    {
        if (!(textureRegistry[i].flags & TEXTURE_FLAG_EXTERNAL))
        {
            vmaDestroyImage(allocator, textureRegistry[i].image, textureRegistry[i].allocation);
            vkDestroySampler(device, textureRegistry[i].sampler, nullptr);
            vkDestroyImageView(device, textureRegistry[i].imageView, nullptr);
        }
        
    }
}
Pipeline LoadComputePipeline(PipelineLoadInfo *pipelineInfo, VkShaderModule shaderModule)
{
    Pipeline pipeline;

    VkPipelineLayoutCreateInfo pipelineLayoutInfo =
        {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
            .setLayoutCount = pipelineInfo->numLayouts,
            .pSetLayouts = pipelineInfo->descSetLayouts};
    VkPushConstantRange range = {};
    if (pipelineInfo->pushConstantSize > 0)
    {
        range = {
            .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
            .offset = 0,
            .size = pipelineInfo->pushConstantSize,
        };
        pipelineLayoutInfo.pPushConstantRanges = &range;
        pipelineLayoutInfo.pushConstantRangeCount = 1;
    }
    VK_CHECK(vkCreatePipelineLayout(device, &pipelineLayoutInfo, nullptr, &pipeline.layout));

    VkComputePipelineCreateInfo pipelineCreateInfo = {
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_COMPUTE_BIT,
            .module = shaderModule,
            .pName = "main",
        },
        .layout = pipeline.layout};
    vkCreateComputePipelines(device, nullptr, 1, &pipelineCreateInfo, nullptr, &pipeline.pipeline);
    return pipeline;
}
Pipeline LoadGraphicsPipeline(PipelineLoadInfo *pipelineInfo, VkShaderModule shaderModule)
{
    Pipeline pipeline;
    VkPushConstantRange pushConstantRange =
        {
            .stageFlags = VK_SHADER_STAGE_ALL,
            .offset = 0,
            .size = pipelineInfo->pushConstantSize};

    VkPipelineLayoutCreateInfo pipelineLayoutInfo =
        {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
            .setLayoutCount = pipelineInfo->numLayouts,
            .pSetLayouts = pipelineInfo->descSetLayouts,
            .pushConstantRangeCount = pipelineInfo->pushConstantSize > 0 ? 1u : 0u,
            .pPushConstantRanges = pipelineInfo->pushConstantSize > 0 ? &pushConstantRange : nullptr

    };
    VK_CHECK(vkCreatePipelineLayout(device, &pipelineLayoutInfo, nullptr, &pipeline.layout));

    VkVertexInputBindingDescription vertexBinding =
        {
            .binding = 0,
            .stride = sizeof(Vertex),
            .inputRate = VK_VERTEX_INPUT_RATE_VERTEX};

    VkVertexInputAttributeDescription vertexAttributes[4] =
    {
        {.location = 0, .binding = 0, .format = VK_FORMAT_R32G32B32_SFLOAT},
        {.location = 1, .binding = 0, .format = VK_FORMAT_R32G32B32_SFLOAT, .offset = offsetof(Vertex, mNormal)},
        {.location = 2, .binding = 0, .format = VK_FORMAT_R32G32_SFLOAT, .offset = offsetof(Vertex, mUv)},
        {.location = 3, .binding = 0, .format = VK_FORMAT_R32G32B32A32_SFLOAT, .offset = offsetof(Vertex, mTangent)}
    };

    VkPipelineVertexInputStateCreateInfo vertexInputState =
    {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
        .vertexBindingDescriptionCount = 1,
        .pVertexBindingDescriptions = &vertexBinding,
        .vertexAttributeDescriptionCount = 4,
        .pVertexAttributeDescriptions = vertexAttributes
    };
    VkPipelineInputAssemblyStateCreateInfo inputAssemblyState =
        {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
            .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
#ifdef DESCRIPTOR_HEAP_EXPERIMENTS
    VkDescriptorSetAndBindingMappingEXT *bindingMappings = NULL;
    uint32_t numBindings = 0;
    GfxGetBindingMappings(&bindingMappings, &numBindings);

    VkShaderDescriptorSetAndBindingMappingInfoEXT mappingInfo =
        {
            .sType = VK_STRUCTURE_TYPE_SHADER_DESCRIPTOR_SET_AND_BINDING_MAPPING_INFO_EXT,
            .mappingCount = numBindings,
            .pMappings = bindingMappings,
    };
#endif

    VkPipelineShaderStageCreateInfo shaderStages[] =
        {
            {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
#ifdef DESCRIPTOR_HEAP_EXPERIMENTS
             .pNext = &mappingInfo,
#endif
             .stage = VK_SHADER_STAGE_VERTEX_BIT,
             .module = shaderModule,
             .pName = "main"},
            {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
#ifdef DESCRIPTOR_HEAP_EXPERIMENTS
             .pNext = &mappingInfo,
#endif
             .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
             .module = shaderModule,
             .pName = "main"}};

    VkPipelineViewportStateCreateInfo viewportState =
        {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
            .viewportCount = 1,
            .scissorCount = 1};
    VkDynamicState dynamicStates[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamicState =
        {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
            .dynamicStateCount = 2,
            .pDynamicStates = dynamicStates};
    VkPipelineDepthStencilStateCreateInfo depthStencilState =
        {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
            .depthTestEnable = VK_TRUE,
            .depthWriteEnable = VK_TRUE,
            .depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL};
    VkFormat defaultColorFormat = VK_FORMAT_B8G8R8A8_SRGB;
    const VkFormat *colorFormats = &defaultColorFormat;
    uint32_t numColorAttachments = 1;
    if (pipelineInfo->flags & PIPELINE_FLAG_DEPTH_ONLY)
    {
        colorFormats = nullptr;
        numColorAttachments = 0;
    }
    else if (pipelineInfo->numColorAttachments > 0)
    {
        colorFormats = pipelineInfo->colorAttachmentFormats;
        numColorAttachments = pipelineInfo->numColorAttachments;
    }
    VkPipelineRenderingCreateInfo renderingCreateInfo =
        {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
            .colorAttachmentCount = numColorAttachments,
            .pColorAttachmentFormats = colorFormats,
            .depthAttachmentFormat = GfxGetDepthFormat()};
    // One blend state per color attachment
    VkPipelineColorBlendAttachmentState blendAttachments[8];
    for (uint32_t i = 0; i < numColorAttachments; ++i)
    {
        blendAttachments[i] = {.colorWriteMask = 0xF};
    }
    VkPipelineColorBlendStateCreateInfo colorBlendState{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .attachmentCount = numColorAttachments,
        .pAttachments = numColorAttachments > 0 ? blendAttachments : nullptr};
    VkPipelineRasterizationStateCreateInfo rasterizationState{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
        .cullMode = VK_CULL_MODE_BACK_BIT,
        .depthBiasEnable = (pipelineInfo->flags & PIPELINE_FLAG_DEPTH_ONLY) ? VK_TRUE : VK_FALSE,
        .depthBiasConstantFactor = 1.25f,
        .depthBiasSlopeFactor = 1.75f,
        .lineWidth = 1.0f,
    };
    VkPipelineMultisampleStateCreateInfo multisampleState{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
    VkPipelineCreateFlags2CreateInfo pipelineCreateFlagsInfo = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_CREATE_FLAGS_2_CREATE_INFO,
        .pNext = &renderingCreateInfo,
#ifdef DESCRIPTOR_HEAP_EXPERIMENTS
        .flags = VK_PIPELINE_CREATE_2_DESCRIPTOR_HEAP_BIT_EXT
#endif
    };
    VkGraphicsPipelineCreateInfo pipelineCreateInfo{
        .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
#ifdef DESCRIPTOR_HEAP_EXPERIMENTS
        .pNext = &pipelineCreateFlagsInfo,
#else
        .pNext = &renderingCreateInfo,
#endif
        .stageCount = 2,
        .pStages = shaderStages,
        .pVertexInputState = &vertexInputState,
        .pInputAssemblyState = &inputAssemblyState,
        .pViewportState = &viewportState,
        .pRasterizationState = &rasterizationState,
        .pMultisampleState = &multisampleState,
        .pDepthStencilState = &depthStencilState,
        .pColorBlendState = &colorBlendState,
        .pDynamicState = &dynamicState,
#ifndef DESCRIPTOR_HEAP_EXPERIMENTS
        .layout = pipeline.layout
#endif
    };
    VK_CHECK(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &pipelineCreateInfo, nullptr, &pipeline.pipeline));
    return pipeline;
}

PipelineID LoadPipeline(PipelineLoadInfo *pipelineInfo)
{
    Pipeline pipeline;

    FILE *spvFile = fopen(pipelineInfo->shaderFile, "rb");
    if (!spvFile)
    {
        spdlog::error("Failed to load shader: {}", pipelineInfo->shaderFile);
        return -1;
    }
    fseek(spvFile, 0, SEEK_END);
    size_t fileLength = ftell(spvFile);
    rewind(spvFile);
    if (fileLength > MAX_SHADER_SIZE)
    {
        spdlog::error("Shader is to large, increase max shader size: {}", pipelineInfo->shaderFile);
        return -1;
    }
    fread(scratchShaderSrc, 1, fileLength, spvFile);
    fclose(spvFile);

    VkShaderModuleCreateInfo smInfo =
        {
            .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
            .codeSize = fileLength,
            .pCode = (const uint32_t *)scratchShaderSrc};
    VkShaderModule shaderModule = {};
    VK_CHECK(vkCreateShaderModule(device, &smInfo, nullptr, &shaderModule));

    if (pipelineInfo->flags & PIPELINE_FLAG_GRAPHICS)
    {
        pipeline = LoadGraphicsPipeline(pipelineInfo, shaderModule);
    }
    else if (pipelineInfo->flags & PIPELINE_FLAG_COMPUTE)
    {
        pipeline = LoadComputePipeline(pipelineInfo, shaderModule);
    }
    else
    {
    }

    vkDestroyShaderModule(device, shaderModule, nullptr);

    pipelineRegistry[pipelineRegistryCount++] = pipeline;
    return (PipelineID)(pipelineRegistryCount - 1);
}

Pipeline *GetPipeline(PipelineID id)
{
    return &pipelineRegistry[id];
}

void ClearPipelineRegistry()
{
    for (uint32_t i = 0; i < pipelineRegistryCount; ++i)
    {
        vkDestroyPipeline(device, pipelineRegistry[i].pipeline, nullptr);
        vkDestroyPipelineLayout(device, pipelineRegistry[i].layout, nullptr);
    }
}

BufferID CreateBuffer(BufferCreateInfo * pCreateInfo)
{
    Buffer buffer = {};
    VkBufferCreateInfo bufferInfo =
    {
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = pCreateInfo->size,
        .usage = VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT
    };
    if (pCreateInfo->flags & BUFFER_FLAG_VERTEX_BUFFER) bufferInfo.usage |= VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;    
    if (pCreateInfo->flags & BUFFER_FLAG_INDEX_BUFFER) bufferInfo.usage |= VK_BUFFER_USAGE_INDEX_BUFFER_BIT;    
    if (pCreateInfo->flags & BUFFER_FLAG_INDIRECT_BUFFER) bufferInfo.usage |= VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;    
    if (pCreateInfo->flags & BUFFER_FLAG_TRANSFER_SRC) bufferInfo.usage |= VK_BUFFER_USAGE_TRANSFER_SRC_BIT;    
    if (pCreateInfo->flags & BUFFER_FLAG_TRANSFER_DST) bufferInfo.usage |= VK_BUFFER_USAGE_TRANSFER_DST_BIT;    

            
    VmaAllocationCreateInfo allocCreateInfo =
    {
        .flags = 0,

        .usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE
    };
    if (pCreateInfo->flags & BUFFER_FLAG_MAPPED)
    {
        allocCreateInfo.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
                                VMA_ALLOCATION_CREATE_MAPPED_BIT;
        // Prefer DEVICE_LOCAL | HOST_VISIBLE (ReBAR VRAM) for GPU-read mapped buffers;
        // keep staging/transfer-source buffers (like scratchBuffer) in system RAM.
        allocCreateInfo.usage = (pCreateInfo->flags & BUFFER_FLAG_TRANSFER_SRC)
            ? VMA_MEMORY_USAGE_AUTO_PREFER_HOST
            : VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    }    
    
    uint32_t numBuffers = pCreateInfo->flags & BUFFER_FLAG_PER_FRAME ? FRAMES_IN_FLIGHT : 1;

    for (uint32_t i = 0; i < numBuffers; ++i)
    {
        VK_CHECK(
            vmaCreateBuffer(
                allocator,
                &bufferInfo,
                &allocCreateInfo,
                &buffer.buffer[i],
                &buffer.allocation[i],
                &buffer.allocationInfo[i]));
        VkBufferDeviceAddressInfo bdaInfo = {
            .sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO,
            .buffer = buffer.buffer[i]
        };

        buffer.deviceAddress[i] = vkGetBufferDeviceAddress(device, &bdaInfo);

        char allocName[128];
        if (numBuffers == 1)
        {
            sprintf(allocName, "%s", pCreateInfo->debugName);
        }
        else
        {
            sprintf(allocName, "%s : %i", pCreateInfo->debugName, i);
        }
        vmaSetAllocationName(allocator, buffer.allocation[i], allocName);
    }
    buffer.flags = pCreateInfo->flags;
    bufferRegistry[bufferRegistryCount] = buffer;
    return (BufferID) bufferRegistryCount++;
}

void UploadBufferData(BufferID dstBuffer, uint32_t frameIndex, const void *data, uint64_t size, uint64_t dstOffset)
{
    if (!data || size == 0)
        return;

    if (size > SCRATCH_BUFFER_SIZE)
    {
        spdlog::error("AssetLoader: UploadBufferData exceeds SCRATCH_BUFFER_SIZE ({} > {})", size, SCRATCH_BUFFER_SIZE);
        return;
    }

    memcpy(GetBufferMappedAddress(scratchBuffer), data, size);

    VkFenceCreateInfo fenceInfo = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence fence = VK_NULL_HANDLE;
    VK_CHECK(vkCreateFence(device, &fenceInfo, nullptr, &fence));

    VkCommandBufferAllocateInfo allocInfo = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = commandPool,
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
        .commandBufferCount = 1};
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VK_CHECK(vkAllocateCommandBuffers(device, &allocInfo, &cmd));

    VkCommandBufferBeginInfo beginInfo = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    VK_CHECK(vkBeginCommandBuffer(cmd, &beginInfo));

    VkBufferCopy copyRegion = {
        .srcOffset = 0,
        .dstOffset = dstOffset,
        .size = size};
    vkCmdCopyBuffer(cmd, GetBufferVK(scratchBuffer), GetBufferVK(dstBuffer, frameIndex), 1, &copyRegion);

    VK_CHECK(vkEndCommandBuffer(cmd));

    VkSubmitInfo submitInfo = {
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .commandBufferCount = 1,
        .pCommandBuffers = &cmd};
    VK_CHECK(vkQueueSubmit(graphicsQueue, 1, &submitInfo, fence));
    VK_CHECK(vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_MAX));

    vkFreeCommandBuffers(device, commandPool, 1, &cmd);
    vkDestroyFence(device, fence, nullptr);
}

VkDeviceAddress GetBufferDeviceAddress(BufferID bufferID, uint32_t frameIndex)
{
    return bufferRegistry[bufferID].deviceAddress[frameIndex];
}
void * GetBufferMappedAddress(BufferID bufferID, uint32_t frameIndex)
{
    return bufferRegistry[bufferID].allocationInfo[frameIndex].pMappedData;
}
VkBuffer GetBufferVK(BufferID bufferID, uint32_t frameIndex)
{
    if (!(bufferRegistry[bufferID].flags & BUFFER_FLAG_PER_FRAME))
    {
        frameIndex = 0;
    }
    return bufferRegistry[bufferID].buffer[frameIndex];
}
void ClearBufferRegistry()
{
    for (uint32_t i = 0; i < bufferRegistryCount; ++i)
    {
        uint32_t numBuffers = bufferRegistry[i].flags & BUFFER_FLAG_PER_FRAME ? FRAMES_IN_FLIGHT : 1;
        for (uint32_t j = 0; j < numBuffers; ++j)
        {
            vmaDestroyBuffer(allocator, bufferRegistry[i].buffer[j], bufferRegistry[i].allocation[j]);
        }
    }
    bufferRegistryCount = 0;
}

void AssetLoaderDestroy()
{
    free(scratchShaderSrc);
    free(cpuScratchVertices);
    free(cpuScratchIndices);
}