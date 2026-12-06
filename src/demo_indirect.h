#pragma once

#include "resource.h"
#include "volk.h"

void DemoIndirect_Init();
void DemoIndirect_Render(VkCommandBuffer cmd);
void DemoIndirect_OnResize(uint32_t width, uint32_t height);
void DemoIndirect_SetGlobalData(const GlobalData *pGlobalData, uint32_t viewIndex = 0);
void DemoIndirect_MonkeyCubeScene();
void DemoIndirect_ImGui();
void DemoIndirect_SponzaScene();