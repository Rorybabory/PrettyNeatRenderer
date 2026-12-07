#pragma once

#include "glm/ext/vector_float3.hpp"
#include "volk.h"
#include <glm/mat4x4.hpp>
#include <glm/vec4.hpp>

#define GLFW_INCLUDE_VULKAN
#include <GLFW/glfw3.h>
#include <vulkan/vulkan_core.h>
#include "resource.h"
#include "render_graph.h"

// #define DESCRIPTOR_HEAP_EXPERIMENTS

// #define USE_OPENXR


struct GfxInstance;

void GfxInit();

glm::mat4 GfxGenerateModelMatrix(glm::vec3 position, glm::vec3 scale, glm::vec3 rotationEular);

int GfxUpdate();
int GfxRender();
void GfxPreDestroy();
void GfxDestroy();

GLFWwindow * GfxGetWindow();
void GfxWaitForFrame();

#ifdef DESCRIPTOR_HEAP_EXPERIMENTS
void GfxCreateDescriptorHeap();
#endif
void GfxCreateBindlessDesc();
void GfxCreateImGui();
void GfxImguiNewFrame();

#ifdef USE_OPENXR
struct XrView;
void GfxCreateOpenXRInstance();
void GfxCreateOpenXRSession();
void GfxHandleOpenXREvents();
void GfxGetViewConfigurationViews();
void GfxCreateXRSwapchain();
int GfxRenderXR();
void GfxSetCameraDataXR(XrView * view, uint32_t index, bool updateFrustum);
uint32_t GfxGetXRViewID();
VkExtent2D GfxGetXRViewExtent(uint32_t viewID);
VkImageView GfxGetXRCurrentColorImageView();
VkImageView GfxGetXRCurrentDepthImageView();
#endif
void GfxUpdateTextures(Texture *textures, uint32_t count, uint32_t offset);

void GfxSetCameraData(glm::mat4 & cameraView, glm::vec3 cameraPos, float fov, float nearPlane, float farPlane, bool updateFrustum);

VkCommandBuffer GfxCreateOneTimeCmdBuffer();

float GfxGetAspectRatio();

void GfxGetBindingMappings(VkDescriptorSetAndBindingMappingEXT **bindingMappings, uint32_t *bindingCount);
VkFormat GfxGetDepthFormat();
VkDescriptorSetLayout GfxGetDescriptorSetLayoutTextures();
VkDescriptorSet GfxGetDescriptorSetTextures();

uint32_t GfxGetFrameIndex();
VkImageView GfxGetCurrentSwapchainImageView();
TextureID GfxGetCurrentSwapchainTexture();
TextureID GfxGetSwapchainTexture(uint32_t index);
VkExtent2D GfxGetWindowExtent();
float GfxGetGPUFrameTimeMs();

VkCommandPool GfxGetCommandPool();

VkQueue GfxGetQueue();