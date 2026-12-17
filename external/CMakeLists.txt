set(EIGEN_BUILD_DOC OFF CACHE BOOL "" FORCE)
add_subdirectory(eigen)
set_target_properties(demos PROPERTIES FOLDER "ThirdParty/Eigen")

if(WIN32)
    target_compile_options(eigen INTERFACE /wd5054)
endif()

# nvrhi (with vulkan headers)
if(WIN32)
    set(NVRHI_WITH_NVAPI ON)
    set(NVRHI_WITH_VULKAN OFF CACHE BOOL "" FORCE)
    add_library(nvapi ALIAS NVAPI::NVAPI)
endif()

set(NVRHI_BUILD_SHARED ON CACHE INTERNAL "Override default shared build of nvrhi")
# Upstream removed D3D11. Migrate build trees that cached the old default.
set(NVRHI_WITH_DX11 OFF CACHE BOOL "Legacy D3D11 backend" FORCE)
add_subdirectory(nvrhi)
set_target_properties(nvrhi PROPERTIES ${OUTPUT_DIR})

if(WIN32)
    target_link_libraries(nvrhi PUBLIC NVAPI::NVAPI agility_sdk)
    # NVRHI 648f745 omits Callable from the NVAPI shader switch. Apply
    # our compatibility fix to a build-tree copy on clean checkouts too.
    set(_dx12_dir "${CMAKE_CURRENT_SOURCE_DIR}/nvrhi/src/d3d12")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        "${_dx12_dir}/d3d12-shader.cpp")
    file(READ "${_dx12_dir}/d3d12-shader.cpp" _dx12_shader)
    if(NOT _dx12_shader MATCHES "case ShaderType::Callable:")
        string(REPLACE "case ShaderType::Intersection:"
            "case ShaderType::Intersection:\n        case ShaderType::Callable:"
            _dx12_shader "${_dx12_shader}")
        if(NOT _dx12_shader MATCHES "case ShaderType::Callable:")
            message(FATAL_ERROR "Review NVRHI D3D12 callable shader support")
        endif()
        set(_compat_shader "${CMAKE_CURRENT_BINARY_DIR}/nvrhi/ruzino-d3d12-shader.cpp")
        file(CONFIGURE OUTPUT "${_compat_shader}" CONTENT "${_dx12_shader}" @ONLY)
        get_target_property(_rhi_sources nvrhi SOURCES)
        list(TRANSFORM _rhi_sources REPLACE "^(.*/)?d3d12-shader[.]cpp$" "${_compat_shader}")
        set_property(TARGET nvrhi PROPERTY SOURCES "${_rhi_sources}")
        target_include_directories(nvrhi PRIVATE "${_dx12_dir}")
    endif()
    unset(_dx12_shader)
endif()

# imgui
set(imgui_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/imgui" CACHE STRING "")
file(GLOB source
    "${imgui_SOURCE_DIR}/*.h"
    "${imgui_SOURCE_DIR}/*.cpp"
    "${imgui_SOURCE_DIR}/backends/imgui_impl_glfw.*"
    "${imgui_SOURCE_DIR}/backends/imgui_impl_opengl3.*"
    "${imgui_SOURCE_DIR}/misc/cpp/imgui_stdlib.*"
)
add_library(imgui SHARED ${source})
target_include_directories(imgui
    PUBLIC "${imgui_SOURCE_DIR}"
    PUBLIC "${imgui_SOURCE_DIR}/backends"
    PUBLIC "${imgui_SOURCE_DIR}/misc/cpp"
)
target_include_directories(imgui PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/user_imgui")
target_compile_definitions(imgui PUBLIC IMGUI_USER_CONFIG="imgui_user_config.h")

# target_compile_definitions(imgui PRIVATE IMGUI_API=__declspec\(dllexport\))
if(MSVC)
    target_compile_definitions(imgui PRIVATE IMGUI_API=__declspec\(dllexport\))
else()
    target_compile_definitions(imgui PRIVATE IMGUI_API=__attribute__\(\(visibility\(\"default\"\)\)\))
    target_compile_options(imgui PRIVATE -fvisibility=hidden)
endif()

if(WIN32)
else()
    target_link_libraries(imgui PUBLIC Vulkan::Headers)
endif()

target_link_libraries(imgui PUBLIC glfw)
target_compile_definitions(imgui PUBLIC IMGUI_IMPL_VULKAN_NO_PROTOTYPES=1)
set_target_properties(imgui PROPERTIES FOLDER "external" ${OUTPUT_DIR})

# Set all third-party targets to ThirdParty folder
set_target_properties(nvrhi PROPERTIES FOLDER "ThirdParty")
set_target_properties(imgui PROPERTIES FOLDER "ThirdParty")



add_library(exprtk INTERFACE)
target_include_directories(exprtk INTERFACE "${RUZINO_THIRD_PARTY_SDK_DIR}/include")

set(NB_CREATE_INSTALL_RULES OFF CACHE BOOL "Disable nanobind install rules" FORCE)
add_subdirectory(nanobind)

# ========== Install external dependencies ==========
# These external libraries are built as shared libraries but may not have install rules.
# We need to install them so that the install directory is self-contained.

# Install imgui
install(TARGETS imgui
    RUNTIME DESTINATION bin
    LIBRARY DESTINATION bin
    ARCHIVE DESTINATION lib
)
# Install imgui headers
install(DIRECTORY ${imgui_SOURCE_DIR}/
    DESTINATION include/imgui
    FILES_MATCHING PATTERN "*.h"
)
install(DIRECTORY ${imgui_SOURCE_DIR}/backends/
    DESTINATION include/imgui/backends
    FILES_MATCHING PATTERN "*.h"
)
install(DIRECTORY ${imgui_SOURCE_DIR}/misc/cpp/
    DESTINATION include/imgui/misc/cpp
    FILES_MATCHING PATTERN "*.h"
)
install(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/user_imgui/
    DESTINATION include/user_imgui
    FILES_MATCHING PATTERN "*.h"
)

# Install nanobind (conditional - target may not exist)
if(TARGET nanobind)
    install(TARGETS nanobind
        RUNTIME DESTINATION bin
        LIBRARY DESTINATION bin
        ARCHIVE DESTINATION lib
    )
endif()

# Install nvrhi
if(TARGET nvrhi)
    install(TARGETS nvrhi
        RUNTIME DESTINATION bin
        LIBRARY DESTINATION bin
        ARCHIVE DESTINATION lib
    )
endif()
