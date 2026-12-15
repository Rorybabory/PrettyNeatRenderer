#pragma once

#include "resource.h"
#include "volk.h"
#include <glm/mat4x4.hpp>
#include <glm/vec3.hpp>

struct XrView;

void DemoIndirect_Init();
void DemoIndirect_Render(VkCommandBuffer cmd);
void DemoIndirect_OnResize(uint32_t width, uint32_t height);
void DemoIndirect_SetCameraData(glm::mat4 &cameraView, glm::vec3 cameraPos, float fov, float nearPlane, float farPlane, bool updateFrustum);
void DemoIndirect_SetCameraDataXR(XrView *view, uint32_t index, bool updateFrustum);
void DemoIndirect_MonkeyCubeScene();
void DemoIndirect_ImGui();
void DemoIndirect_SponzaScene();