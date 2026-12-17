cmake_minimum_required(VERSION 3.20)
project(Renderer)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Handle single-config generators (like Make/Ninja) vs multi-config (like Visual Studio)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    message(STATUS "Setting build type to 'Debug' as none was specified.")
    set(CMAKE_BUILD_TYPE "Debug" CACHE STRING "Choose the type of build." FORCE)
endif()

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# 1. Find Dependencies
include(FetchContent)

find_package(Vulkan REQUIRED)
find_package(glfw3 3.3 REQUIRED)
find_package(VulkanMemoryAllocator CONFIG REQUIRED)
find_package(assimp CONFIG REQUIRED)
find_package(ktx CONFIG REQUIRED)

# Fetch OpenXR
set(BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(BUILD_CONFORMANCE_TESTS OFF CACHE BOOL "" FORCE)
set(BUILD_API_LAYERS OFF CACHE BOOL "" FORCE)

FetchContent_Declare(
    OpenXR
    GIT_REPOSITORY https://github.com/KhronosGroup/OpenXR-SDK.git
    GIT_TAG        release-1.1.65 # Check GitHub for the latest release tag
    GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(OpenXR)
if(NOT TARGET OpenXR::openxr_loader AND TARGET openxr_loader)
    add_library(OpenXR::openxr_loader ALIAS openxr_loader)
endif()



# Fetch Dear ImGui (newest release)
FetchContent_Declare(
    imgui
    GIT_REPOSITORY https://github.com/ocornut/imgui.git
    GIT_TAG        v1.93.0
    GIT_SHALLOW    TRUE
)
FetchContent_MakeAvailable(imgui)

add_library(imgui STATIC
    ${imgui_SOURCE_DIR}/imgui.cpp
    ${imgui_SOURCE_DIR}/imgui_demo.cpp
    ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_glfw.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_vulkan.cpp
)

target_include_directories(imgui PUBLIC
    ${imgui_SOURCE_DIR}
    ${imgui_SOURCE_DIR}/backends
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_compile_definitions(imgui PUBLIC
    IMGUI_IMPL_VULKAN_USE_VOLK
)

target_link_libraries(imgui PUBLIC
    Vulkan::Vulkan
    glfw
)

# Find the tools required for custom commands
find_program(SLANGC_EXECUTABLE NAMES slangc REQUIRED)
find_program(KTX_CLI 
    NAMES ktx 
    HINTS "C:/Program Files/KTX-Software/bin"
    REQUIRED
)
# Khronos glTF-IBL-Sampler: built from source as a separate ExternalProject (kept out of
# this build's target namespace so its bundled KTX-Software doesn't clash with vcpkg's ktx).
# Only fetched/built if there are HDRIs to bake.
include(ExternalProject)
file(GLOB HDRIS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/textures/hdris/*.hdr")
if(HDRIS)
    set(IBLSAMPLER_BIN "${CMAKE_BINARY_DIR}/_deps/iblsampler-build")
    if(CMAKE_CONFIGURATION_TYPES)
        set(IBLSAMPLER_CLI "${IBLSAMPLER_BIN}/Release/cli${CMAKE_EXECUTABLE_SUFFIX}")
    else()
        set(IBLSAMPLER_CLI "${IBLSAMPLER_BIN}/cli${CMAKE_EXECUTABLE_SUFFIX}")
    endif()
    set(_IBL_PREFIX_PATH "${CMAKE_PREFIX_PATH}")
    if(ktx_DIR)
        get_filename_component(_KTX_ROOT "${ktx_DIR}/../.." ABSOLUTE)
        list(APPEND _IBL_PREFIX_PATH "${_KTX_ROOT}")
    endif()
    string(REPLACE ";" "|" _IBL_PREFIX_PATH "${_IBL_PREFIX_PATH}")

    ExternalProject_Add(iblsampler_ext
        GIT_REPOSITORY https://github.com/KhronosGroup/glTF-IBL-Sampler.git
        GIT_TAG        main
        GIT_SHALLOW    TRUE
        GIT_SUBMODULES_RECURSE TRUE
        PREFIX         "${CMAKE_BINARY_DIR}/_deps/iblsampler"
        BINARY_DIR     "${IBLSAMPLER_BIN}"
        LIST_SEPARATOR |
        PATCH_COMMAND  ${CMAKE_COMMAND} -E copy
                       "${CMAKE_CURRENT_SOURCE_DIR}/cmake/iblsampler_use_system_ktx.cmake"
                       "<SOURCE_DIR>/thirdparty/KTX-Software.cmake"
        CMAKE_ARGS
            -DCMAKE_BUILD_TYPE=Release
            -DCMAKE_POLICY_VERSION_MINIMUM=3.5
            -DIBLSAMPLER_EXPORT_SHADERS=OFF
            -DCMAKE_PREFIX_PATH=${_IBL_PREFIX_PATH}
        BUILD_COMMAND  ${CMAKE_COMMAND} -E env CMAKE_POLICY_VERSION_MINIMUM=3.5
                       ${CMAKE_COMMAND} --build <BINARY_DIR> --config Release --target cli
        INSTALL_COMMAND ""
        UPDATE_COMMAND  ""
        BUILD_BYPRODUCTS "${IBLSAMPLER_CLI}"
    )
endif()
# 2. Setup the Executable
add_executable(Renderer 
    src/main.cpp 
    src/vulkan_renderer.cpp 
    src/vma_impl.cpp 
    src/asset_loader.cpp
    src/render_graph.cpp
    src/demo_indirect.cpp
    src/vkutils.c 
    src/volk.c 
    src/spirv_reflect.c
)

target_compile_definitions(Renderer PRIVATE 
    VMA_STATIC_VULKAN_FUNCTIONS=0 
    VMA_DYNAMIC_VULKAN_FUNCTIONS=1
)
target_compile_definitions(Renderer PRIVATE XR_USE_GRAPHICS_API_VULKAN)

if(WIN32)
    target_compile_definitions(${PROJECT_NAME} PRIVATE
        XR_USE_PLATFORM_WIN32
    )
elseif(UNIX AND NOT APPLE)
    # Enable one or more display platform macros matching your window system
    target_compile_definitions(${PROJECT_NAME} PRIVATE
        XR_USE_PLATFORM_XLIB
        # XR_USE_PLATFORM_XCB
        # XR_USE_PLATFORM_WAYLAND
    )
endif()

include_directories(include)

target_link_libraries(Renderer PRIVATE 
    Vulkan::Vulkan
    glfw
    GPUOpen::VulkanMemoryAllocator
    assimp::assimp
    KTX::ktx
    imgui
    OpenXR::openxr_loader
)

if(MSVC)
    target_compile_options(Renderer PRIVATE /utf-8)
endif()

# 3. Cross-Platform Shader Compilation (Replaces bash script)
file(GLOB SHADER_SOURCES CONFIGURE_DEPENDS "shaders/*.vert" "shaders/*.frag" "shaders/*.comp" "shaders/*.slang")
file(GLOB SHADER_MODULES CONFIGURE_DEPENDS "shaders/modules/*.slang")

set(SHADER_PRODUCTS "")
set(SHADER_OUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/shaders/$<CONFIG>")

foreach(SHADER IN LISTS SHADER_SOURCES)
    get_filename_component(SHADER_NAME ${SHADER} NAME_WE) 
    
    set(SPV_OUT "${SHADER_OUT_DIR}/${SHADER_NAME}.spv")
    
    add_custom_command(
        OUTPUT ${SPV_OUT}
        COMMAND ${CMAKE_COMMAND} -E make_directory "${SHADER_OUT_DIR}"
        COMMAND ${SLANGC_EXECUTABLE} ${SHADER} 
            -I "${CMAKE_CURRENT_SOURCE_DIR}/shaders/modules"
            -target spirv 
            -profile glsl_460
            -emit-spirv-directly 
            -fvk-use-entrypoint-name 
            -fvk-use-scalar-layout
            $<$<CONFIG:Debug>:-g2>
            -o ${SPV_OUT}
        DEPENDS ${SHADER} ${SHADER_MODULES}
        COMMAND_EXPAND_LISTS
        COMMENT "Compiling ${SHADER_NAME} to SPIR-V with Slang..."
    )
    list(APPEND SHADER_PRODUCTS ${SPV_OUT})
endforeach()

add_custom_target(Shaders ALL
    DEPENDS ${SHADER_PRODUCTS}
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        "${SHADER_OUT_DIR}"
        "$<TARGET_FILE_DIR:Renderer>/shaders"
)
add_dependencies(Renderer Shaders)

# 4. Texture Conversion
file(GLOB_RECURSE TEXTURES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/textures/*.png" "${CMAKE_CURRENT_SOURCE_DIR}/textures/*.jpg")
file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/textures")
set(KTX_OUT "")

foreach(IMG IN LISTS TEXTURES)
    file(RELATIVE_PATH REL_PATH "${CMAKE_CURRENT_SOURCE_DIR}/textures" "${IMG}")
    get_filename_component(REL_DIR "${REL_PATH}" DIRECTORY)
    get_filename_component(NAME "${IMG}" NAME_WE)

    if(REL_DIR)
        set(OUT_DIR "${CMAKE_BINARY_DIR}/textures/${REL_DIR}")
    else()
        set(OUT_DIR "${CMAKE_BINARY_DIR}/textures")
    endif()

    file(MAKE_DIRECTORY "${OUT_DIR}")
    set(OUT "${OUT_DIR}/${NAME}.ktx2")

    # Data textures (normals, roughness/metal, AO, masks, etc.) must be linear (UNORM).
    # Only color textures (base color / diffuse / emissive) are sRGB.
    string(TOLOWER "${NAME}" NAME_LOWER)
    if(NAME_LOWER MATCHES "normal|metallic|roughness|occlusion|_ao$|bump|spec|gloss|mask|height|displace")
        set(KTX_FORMAT_ARGS --format VK_FORMAT_R8G8B8A8_UNORM --assign-tf linear)
    else()
        set(KTX_FORMAT_ARGS --format VK_FORMAT_R8G8B8A8_SRGB --assign-tf srgb)
    endif()

    add_custom_command(
        OUTPUT ${OUT} 
        COMMAND ${KTX_CLI} create ${KTX_FORMAT_ARGS} --encode uastc --zstd 3 --generate-mipmap "${IMG}" "${OUT}"
        DEPENDS ${IMG}
        COMMENT "Converting ${REL_PATH} to KTX2 (UASTC)..."
    )
    list(APPEND KTX_OUT ${OUT})
endforeach()

# 4b. HDRI -> IBL cubemaps via glTF-IBL-Sampler
#   textures/hdris/<name>.hdr -> build/textures/hdris/<name>_{skybox,specular,irradiance}.ktx2
#   plus build/textures/hdris/brdf_lut.ktx2
# Shader conventions (Khronos sample viewer):
#   specular = prefiltered.SampleLevel(R, roughness * (mipCount - 1)) * (F0 * lut.x + lut.y)
set(HDRI_CUBEMAP_SIZE 256  CACHE STRING "Face size of baked IBL specular cubemaps")
set(HDRI_SPECULAR_MIPS 6   CACHE STRING "Mip (roughness) levels in the specular cubemap")
set(HDRI_SKYBOX_SIZE  1024 CACHE STRING "Face size of the baked skybox cubemap")
set(HDRI_SAMPLE_COUNT 1024 CACHE STRING "Importance samples per texel when filtering")
if(HDRIS)
    set(HDRI_OUT_DIR "${CMAKE_BINARY_DIR}/textures/hdris")
    file(MAKE_DIRECTORY "${HDRI_OUT_DIR}")
    set(IBL_FMT -targetFormat R16G16B16A16_SFLOAT)
    get_filename_component(IBL_CWD "${IBLSAMPLER_CLI}" DIRECTORY)

    foreach(HDR IN LISTS HDRIS)
        get_filename_component(NAME "${HDR}" NAME_WE)
        set(SKY  "${HDRI_OUT_DIR}/${NAME}_skybox.ktx2")
        set(SPEC "${HDRI_OUT_DIR}/${NAME}_specular.ktx2")
        set(IRR  "${HDRI_OUT_DIR}/${NAME}_irradiance.ktx2")
        add_custom_command(
            OUTPUT ${SKY} ${SPEC} ${IRR}
            # Skybox: mip 0 is roughness-0 GGX with 1 sample (plain equirect -> cube resample).
            # mipLevelCount must be >= 2; iblsampler divides by (mipLevelCount - 1), causing 0/0 NaN at 1.
            COMMAND "${IBLSAMPLER_CLI}" -inputPath "${HDR}" -outCubeMap "${SKY}"
                -distribution GGX -sampleCount 1 -mipLevelCount 2
                -cubeMapResolution ${HDRI_SKYBOX_SIZE} ${IBL_FMT}
            COMMAND "${IBLSAMPLER_CLI}" -inputPath "${HDR}" -outCubeMap "${SPEC}"
                -distribution GGX -sampleCount ${HDRI_SAMPLE_COUNT} -mipLevelCount ${HDRI_SPECULAR_MIPS}
                -cubeMapResolution ${HDRI_CUBEMAP_SIZE} ${IBL_FMT}
            COMMAND "${IBLSAMPLER_CLI}" -inputPath "${HDR}" -outCubeMap "${IRR}"
                -distribution Lambertian -sampleCount ${HDRI_SAMPLE_COUNT} -mipLevelCount 1
                -cubeMapResolution 32 ${IBL_FMT}
            DEPENDS ${HDR} iblsampler_ext
            WORKING_DIRECTORY "${IBL_CWD}"
            COMMENT "Baking IBL cubemaps for hdris/${NAME}.hdr..."
        )
        list(APPEND KTX_OUT ${SKY} ${SPEC} ${IRR})
    endforeach()

    # BRDF LUT is HDRI-independent, but the sampler needs an input image; use the first one.
    list(GET HDRIS 0 FIRST_HDR)
    set(LUT_PNG "${HDRI_OUT_DIR}/.work/brdf_lut.png")
    set(LUT_OUT "${HDRI_OUT_DIR}/brdf_lut.ktx2")
    add_custom_command(
        OUTPUT ${LUT_OUT}
        COMMAND ${CMAKE_COMMAND} -E make_directory "${HDRI_OUT_DIR}/.work"
        COMMAND "${IBLSAMPLER_CLI}" -inputPath "${FIRST_HDR}"
            -outCubeMap "${HDRI_OUT_DIR}/.work/lut_dummy.ktx2"
            -distribution GGX -sampleCount ${HDRI_SAMPLE_COUNT} -mipLevelCount 1
            -cubeMapResolution 16 -outLUT "${LUT_PNG}" ${IBL_FMT}
        COMMAND ${KTX_CLI} create --format R8G8B8A8_UNORM --assign-tf linear "${LUT_PNG}" "${LUT_OUT}"
        COMMAND ${CMAKE_COMMAND} -E rm -rf "${HDRI_OUT_DIR}/.work"
        DEPENDS ${FIRST_HDR} iblsampler_ext
        WORKING_DIRECTORY "${IBL_CWD}"
        COMMENT "Generating BRDF LUT..."
    )
    list(APPEND KTX_OUT ${LUT_OUT})
endif()

add_custom_target(Textures ALL DEPENDS ${KTX_OUT})
add_dependencies(Renderer Textures)

# 5. Copying All Assets to the Executable Directory
add_custom_command(TARGET Renderer POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        "${CMAKE_CURRENT_SOURCE_DIR}/meshes"
        "$<TARGET_FILE_DIR:Renderer>/meshes"
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        "${SHADER_OUT_DIR}"
        "$<TARGET_FILE_DIR:Renderer>/shaders"
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        "${CMAKE_CURRENT_BINARY_DIR}/textures"
        "$<TARGET_FILE_DIR:Renderer>/textures"
    COMMENT "Copying all assets (meshes, shaders, textures) to build directory..."
)
