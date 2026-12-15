#include "resource.h"
#include "vulkan_renderer.h"
#include "asset_loader.h"
#include "render_graph.h"
#include "demo_indirect.h"
#define GLM_ENABLE_EXPERIMENTAL
#include "glm/ext/matrix_clip_space.hpp"
#include "glm/ext/matrix_transform.hpp"
#include <glm/gtx/euler_angles.hpp>

#include <GLFW/glfw3.h>
#include <imgui_impl_glfw.h>
#include <imgui.h>

struct FlyCamera
{
    glm::vec3 pos;
    glm::vec3 rotation;
    glm::vec3 forward;
};

FlyCamera mCamera;
glm::vec2 mLastMouse;
bool mFirstMouse = true;

bool mouseLocked = true;

bool escapePressed = false;

float deltaTime = 0.0f;

const float cameraSpeed = 5.0f;
const float mouseSensitivity = 0.1f;
void MouseCallback(GLFWwindow *window, double xpos, double ypos)
{
    ImGui_ImplGlfw_CursorPosCallback(window, xpos, ypos);
    glm::vec2 mousePos = glm::vec2((float)xpos, (float)ypos);

    if (!mouseLocked) {
        mLastMouse = mousePos;
        return;
    }
    if (mFirstMouse)
    {
        mLastMouse = mousePos;
        mFirstMouse = false;
        return;
    }
    glm::vec2 delta = mLastMouse - mousePos;

    mCamera.rotation.y -= delta.x * mouseSensitivity;
    mCamera.rotation.x += delta.y * mouseSensitivity;

    if (mCamera.rotation.x > 89.0f)
        mCamera.rotation.x = 89.0f;
    if (mCamera.rotation.x < -89.0f)
        mCamera.rotation.x = -89.0f;

    mCamera.forward.x = cos(glm::radians(mCamera.rotation.y)) * cos(glm::radians(mCamera.rotation.x));
    mCamera.forward.y = sin(glm::radians(mCamera.rotation.x));
    mCamera.forward.z = sin(glm::radians(mCamera.rotation.y)) * cos(glm::radians(mCamera.rotation.x));
    mLastMouse = mousePos;

}

void KeyCallback(GLFWwindow* window, int key, int scancode, int action, int mods) 
{
    ImGui_ImplGlfw_KeyCallback(window, key, scancode, action, mods);
}

int main()
{
    RGTestRenderGraph();
    GfxInit();


    mCamera = {
        .pos = glm::vec3(0.0f, 0.0f, 0.0f),
        .rotation = glm::vec3(0.0f, 0.0f, 0.0f),
        .forward = glm::vec3(1.0f, 0.0f, 0.0f)};

    glfwSetCursorPosCallback(GfxGetWindow(), MouseCallback);
    glfwSetKeyCallback(GfxGetWindow(), KeyCallback);

    float lastTime = 0.0f;
    while (GfxUpdate())
    {
        deltaTime = glfwGetTime() - lastTime;
        lastTime = glfwGetTime();

        GLFWwindow *window = GfxGetWindow();
        glm::vec3 right = glm::normalize(glm::cross(mCamera.forward, glm::vec3(0.0f, 1.0f, 0.0f)));
        if (glfwGetKey(window, GLFW_KEY_W) == GLFW_PRESS)
        {
            mCamera.pos += mCamera.forward * deltaTime * cameraSpeed;
        }
        else if (glfwGetKey(window, GLFW_KEY_S) == GLFW_PRESS)
        {
            mCamera.pos -= mCamera.forward * deltaTime * cameraSpeed;
        }

        if (glfwGetKey(window, GLFW_KEY_A) == GLFW_PRESS)
        {
            mCamera.pos -= right * deltaTime * cameraSpeed;
        }
        else if (glfwGetKey(window, GLFW_KEY_D) == GLFW_PRESS)
        {
            mCamera.pos += right * deltaTime * cameraSpeed;
        }
        if (glfwGetKey(window, GLFW_KEY_ESCAPE) == GLFW_PRESS && !escapePressed)
        {
            mouseLocked = !mouseLocked;
            if (mouseLocked) {
                glfwSetInputMode(window, GLFW_CURSOR, GLFW_CURSOR_DISABLED);
            }else {
                glfwSetInputMode(window, GLFW_CURSOR, GLFW_CURSOR_NORMAL);
            }
            escapePressed = true;
        }else if (glfwGetKey(window, GLFW_KEY_ESCAPE) == GLFW_RELEASE)
        {
            escapePressed = false;
        }

        bool updateFrustum = !(glfwGetKey(window, GLFW_KEY_SPACE) == GLFW_PRESS);

        glm::mat4 cameraView = glm::lookAt(mCamera.pos, mCamera.pos + mCamera.forward, glm::vec3(0.0f, 1.0f, 0.0f));
        #ifndef USE_OPENXR
        GfxImguiNewFrame();
        DemoIndirect_ImGui();
        
        #endif
        GfxWaitForFrame();
        DemoIndirect_SetCameraData(cameraView, mCamera.pos, 80.0f, 0.002f, 64.0f, updateFrustum);

        GfxRender();
    }
    GfxPreDestroy();
    AssetLoaderDestroy();
    ClearTextureRegistry();
    ClearPipelineRegistry();
    ClearBufferRegistry();
    GfxDestroy();
    return 0;
}