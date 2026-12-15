# Replaces glTF-IBL-Sampler's bundled KTX-Software ExternalProject with the
# KTX::ktx package already installed by the parent project (e.g. vcpkg).
# Avoids rebuilding an old KTX-Software submodule and its unix2dos space-in-path bug.
find_package(Ktx CONFIG REQUIRED)
add_library(Ktx::ktx ALIAS KTX::ktx)

if(WIN32)
    set(_IBL_RUNTIME_DLLS $<TARGET_RUNTIME_DLLS:GltfIblSampler>)
    if(TARGET zstd::libzstd_shared)
        list(APPEND _IBL_RUNTIME_DLLS $<TARGET_FILE:zstd::libzstd_shared>)
    endif()
    add_custom_command(TARGET GltfIblSampler POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            ${_IBL_RUNTIME_DLLS}
            $<TARGET_FILE_DIR:GltfIblSampler>
        COMMAND_EXPAND_LISTS
    )
endif()
