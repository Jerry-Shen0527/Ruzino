cmake_minimum_required(VERSION 3.28)

#
# Project details
#
project(
  "RUZINO_Framework3D"
  VERSION 1.0
  LANGUAGES C CXX
)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Set the relative path to the project root
file(RELATIVE_PATH RELATIVE_TO_PROJROOT ${CMAKE_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR})
set(RUZINO_ROOT_DIR ${CMAKE_CURRENT_SOURCE_DIR} CACHE STRING "Root directory of the project")

# Set Python variables BEFORE including any subdirectories
set(Python3_ROOT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/SDK/python")
message(STATUS "Python3_ROOT_DIR is set to ${Python3_ROOT_DIR}")
set(Python3_FIND_STRATEGY LOCATION)
set(Python3_FIND_REGISTRY NEVER)
set(Python3_FIND_FRAMEWORK NEVER)

# Find Python early to ensure it's available for all subdirectories
find_package(Python3 COMPONENTS Development Interpreter REQUIRED)
message(STATUS "Found Python3 version: ${Python3_VERSION}")
message(STATUS "Python3_EXECUTABLE: ${Python3_EXECUTABLE}")

# Set up environment for nanobind to find the same Python
# Remove the Python3 to Python mapping, let nanobind find Python itself
set(Python_ROOT_DIR "${Python3_ROOT_DIR}")
set(Python_FIND_STRATEGY LOCATION)
set(Python_FIND_REGISTRY NEVER)
set(Python_FIND_FRAMEWORK NEVER)
find_package(Python 3.8
  REQUIRED COMPONENTS Interpreter Development.Module
  OPTIONAL_COMPONENTS Development.SABIModule)

# All runtime output (DLLs/PYDs/resources) lands in OUT_BINARY_DIR. It can be
# overridden on the cmake command line (e.g. -DOUT_BINARY_DIR=Binaries/Release-2608)
# so a side-by-side SDK build (SDK_FOLDER) gets its own isolated runtime tree
# and never mixes ABI-incompatible DLLs into the default Binaries/<type>.
if(NOT DEFINED OUT_BINARY_DIR)
  set(OUT_BINARY_DIR ${CMAKE_SOURCE_DIR}/Binaries/${CMAKE_BUILD_TYPE})
endif()
get_filename_component(OUT_BINARY_DIR "${OUT_BINARY_DIR}" ABSOLUTE)

# Set RPATH so built binaries find shared libs in their own directory (like Windows DLL search)
set(CMAKE_BUILD_RPATH "$ORIGIN")
set(CMAKE_INSTALL_RPATH "$ORIGIN")

set(OUTPUT_DIR
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${OUT_BINARY_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO "${OUT_BINARY_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${OUT_BINARY_DIR}"
    RUNTIME_OUTPUT_DIRECTORY "${OUT_BINARY_DIR}"
    LIBRARY_OUTPUT_DIRECTORY_DEBUG "${OUT_BINARY_DIR}"
    LIBRARY_OUTPUT_DIRECTORY_RELWITHDEBINFO "${OUT_BINARY_DIR}"
    LIBRARY_OUTPUT_DIRECTORY_RELEASE "${OUT_BINARY_DIR}"
    LIBRARY_OUTPUT_DIRECTORY "${OUT_BINARY_DIR}"
)

# Check if this is not the root project
if(NOT CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  # This is a subdirectory, export OUTPUT_DIR to parent scope
  set(OUT_BINARY_DIR ${OUT_BINARY_DIR} PARENT_SCOPE)
  set(OUTPUT_DIR ${OUTPUT_DIR} PARENT_SCOPE)
endif()

if(NOT WIN32)
  set(RZNODE_CUDA_EXTRA_FLAGS "--forward-unknown-to-host-compiler" CACHE STRING "Extra CUDA compiler flags for Ruzino" FORCE)
else()
  set(RZNODE_CUDA_EXTRA_FLAGS "" CACHE STRING "Extra CUDA compiler flags for Ruzino" FORCE)
endif()

set(RZNODE_LINK_PYTHON_TO_NANOBIND ON CACHE BOOL "Link Python3::Python to nanobind targets" FORCE)

include(cmake/AddLibrary.cmake)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE "Debug")
endif()

# For testing
enable_testing()
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/external/googletest)
set_target_properties(gtest PROPERTIES FOLDER "ThirdParty")
set_target_properties(gtest_main PROPERTIES FOLDER "ThirdParty")
set_target_properties(gmock PROPERTIES FOLDER "ThirdParty")
set_target_properties(gmock_main PROPERTIES FOLDER "ThirdParty")

set_target_properties(gtest PROPERTIES ${OUTPUT_DIR})
set_target_properties(gtest_main PROPERTIES ${OUTPUT_DIR})

option(RUZINO_WITH_CUDA OFF)
option(RUZINO_WITH_TORCH OFF)

if(RUZINO_WITH_CUDA)
    set(CMAKE_CUDA_ARCHITECTURES 86)
    set(CMAKE_CUDA_FLAGS "${CMAKE_CUDA_FLAGS} -allow-unsupported-compiler")
    enable_language(CUDA)
    set(CMAKE_CUDA_STANDARD 20)
    add_compile_definitions(RUZINO_WITH_CUDA=1)
else()
  add_compile_definitions(RUZINO_WITH_CUDA=0)
endif()

add_compile_definitions(BOOST_PYTHON_NO_LIB=1)

message(STATUS "Started CMake for ${PROJECT_NAME} v${PROJECT_VERSION}...\n")
set(BUILD_SHARED_LIBS ON)

# On mac, the cpp standard should >= 20
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(MSVC)
  add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:-utf-8>)
endif()

if(NOT MSVC)
  set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -fms-extensions")
endif()


# SDK_FOLDER selects the bundled SDK variant directory (SDK/OpenUSD/<folder>,
# etc.). It can be overridden on the cmake command line (e.g.
# -DSDK_FOLDER=26.08-Release) to build against a side-by-side SDK prefix.
if(NOT DEFINED SDK_FOLDER)
  if(${CMAKE_BUILD_TYPE} MATCHES "Debug")
    set(SDK_FOLDER ${CMAKE_BUILD_TYPE})
  elseif(${CMAKE_BUILD_TYPE} MATCHES "RelWithDebInfo")
    set(SDK_FOLDER "Release")
  else()
    set(SDK_FOLDER "Release")
  endif()
endif()

message("CMAKE_BUILD_TYPE is ${CMAKE_BUILD_TYPE}. Selecting SDK from ${SDK_FOLDER}")

if(CMAKE_BUILD_TYPE STREQUAL "Debug")
  set(_prebuilt_sdk_variant Debug)
else()
  set(_prebuilt_sdk_variant Release)
endif()
set(RUZINO_MESH_SDK_DIR "${CMAKE_CURRENT_SOURCE_DIR}/SDK/Geometry/${_prebuilt_sdk_variant}")
set(RUZINO_THIRD_PARTY_SDK_DIR "${CMAKE_CURRENT_SOURCE_DIR}/SDK/ThirdParty/${_prebuilt_sdk_variant}")
if(NOT EXISTS "${RUZINO_MESH_SDK_DIR}/share/OpenMesh/cmake/OpenMeshConfig.cmake"
   OR NOT EXISTS "${RUZINO_MESH_SDK_DIR}/lib/cmake/OpenVolumeMesh/OpenVolumeMeshConfig.cmake"
   OR NOT EXISTS "${RUZINO_MESH_SDK_DIR}/lib/cmake/tetgen/TetGenConfig.cmake")
  message(FATAL_ERROR
    "Mesh libraries are missing from ${RUZINO_MESH_SDK_DIR}. "
    "Deploy a current SDK archive with configure.py --extract-sdk, "
    "or build the mesh SDK with configure.py --library mesh --build_variant ${_prebuilt_sdk_variant}.")
endif()
find_package(OpenMesh CONFIG REQUIRED PATHS "${RUZINO_MESH_SDK_DIR}" NO_DEFAULT_PATH)
find_package(OpenVolumeMesh CONFIG REQUIRED PATHS "${RUZINO_MESH_SDK_DIR}" NO_DEFAULT_PATH)
find_package(TetGen 1.6.1 EXACT CONFIG REQUIRED PATHS "${RUZINO_MESH_SDK_DIR}" NO_DEFAULT_PATH)
if(NOT EXISTS "${RUZINO_THIRD_PARTY_SDK_DIR}/lib/cmake/glfw3/glfw3Config.cmake"
   OR NOT EXISTS "${RUZINO_THIRD_PARTY_SDK_DIR}/lib/cmake/spdlog/spdlogConfig.cmake"
   OR NOT EXISTS "${RUZINO_THIRD_PARTY_SDK_DIR}/include/exprtk/exprtk.hpp"
   OR NOT EXISTS "${RUZINO_THIRD_PARTY_SDK_DIR}/share/cmake/nlohmann_json/nlohmann_jsonConfig.cmake"
   OR NOT EXISTS "${RUZINO_THIRD_PARTY_SDK_DIR}/lib/cmake/stb/stbConfig.cmake"
   OR NOT EXISTS "${RUZINO_THIRD_PARTY_SDK_DIR}/lib/cmake/ImGuiFileDialog/ImGuiFileDialogConfig.cmake"
   OR NOT EXISTS "${RUZINO_THIRD_PARTY_SDK_DIR}/lib/cmake/RuzinoRenderAddons/RuzinoRenderAddonsConfig.cmake"
   OR NOT EXISTS "${RUZINO_THIRD_PARTY_SDK_DIR}/include/ImGuiNodeEditor/imgui_node_editor.h"
   OR NOT EXISTS "${RUZINO_ROOT_DIR}/SDK/ShaderHeaders/FidelityFX/gpu/lpm/ffx_lpm.h"
   OR NOT EXISTS "${RUZINO_ROOT_DIR}/SDK/ShaderHeaders/nanovdb/PNanoVDB.h")
  message(FATAL_ERROR
    "Third-party packages are missing from ${RUZINO_THIRD_PARTY_SDK_DIR}. "
    "Deploy a current SDK archive with configure.py --extract-sdk, "
    "or build these libraries with configure.py --library thirdparty --build_variant ${_prebuilt_sdk_variant}.")
endif()
find_package(glfw3 CONFIG REQUIRED PATHS "${RUZINO_THIRD_PARTY_SDK_DIR}" NO_DEFAULT_PATH)
find_package(spdlog CONFIG REQUIRED PATHS "${RUZINO_THIRD_PARTY_SDK_DIR}" NO_DEFAULT_PATH)
find_package(nlohmann_json 3.12.0 EXACT CONFIG REQUIRED PATHS "${RUZINO_THIRD_PARTY_SDK_DIR}" NO_DEFAULT_PATH)
find_package(stb CONFIG REQUIRED PATHS "${RUZINO_THIRD_PARTY_SDK_DIR}" NO_DEFAULT_PATH)
find_package(ImGuiFileDialog CONFIG REQUIRED PATHS "${RUZINO_THIRD_PARTY_SDK_DIR}" NO_DEFAULT_PATH)
find_package(RuzinoRenderAddons CONFIG REQUIRED PATHS "${RUZINO_THIRD_PARTY_SDK_DIR}" NO_DEFAULT_PATH)
add_library(stb_image ALIAS stb::stb_image)

foreach(_sdk_prefix IN ITEMS "${RUZINO_MESH_SDK_DIR}" "${RUZINO_THIRD_PARTY_SDK_DIR}")
  install(DIRECTORY "${_sdk_prefix}/" DESTINATION .)
  # Installed Ruzino executables and libraries resolve sibling shared libraries.
  if(UNIX)
    install(DIRECTORY "${_sdk_prefix}/lib/" DESTINATION bin
            FILES_MATCHING PATTERN "*.so*" PATTERN "*.dylib")
  endif()
endforeach()

if(RUZINO_WITH_TORCH)
  set(Torch_DIR SDK/${SDK_FOLDER}/libtorch/share/cmake/Torch)
  find_package(Torch REQUIRED)
  add_compile_definitions(RUZINO_WITH_TORCH=1)
else()
  add_compile_definitions(RUZINO_WITH_TORCH=0)
endif()


set(pxr_DIR ${CMAKE_CURRENT_SOURCE_DIR}/SDK/OpenUSD/${SDK_FOLDER})
set(FRAMEWORK3D_DIR ${RUZINO_ROOT_DIR})
message("Looking for OpenUSD in ${pxr_DIR}")
set(PYTHON_DIR "${CMAKE_CURRENT_SOURCE_DIR}/SDK/python")
set(OpenSubdiv_DIR ${CMAKE_CURRENT_SOURCE_DIR}/SDK/OpenUSD/${SDK_FOLDER}/lib/cmake/OpenSubdiv)
set(TBB_DIR ${CMAKE_CURRENT_SOURCE_DIR}/SDK/OpenUSD/${SDK_FOLDER}/lib/cmake/TBB)
list(APPEND CMAKE_PREFIX_PATH ${CMAKE_CURRENT_SOURCE_DIR}/SDK/OpenUSD/${SDK_FOLDER}/lib/cmake)
find_package(pxr)

if(pxr_FOUND)
  message("Found OpenUSD version ${pxr_VERSION}")
  find_package(OpenGL REQUIRED)
  set(RUZINO_WITH_OPENUSD ON)
  include_directories(${pxr_DIR}/include)
  file(GLOB _boost_inc "${pxr_DIR}/include/boost-*")
  if(_boost_inc)
    list(GET _boost_inc 0 _boost_inc_dir)
    include_directories(${_boost_inc_dir})
  endif()
  include_directories(${Python3_ROOT_DIR}/include)
  link_directories(${pxr_DIR}/lib)
  link_directories(${Python3_LIBRARY_DIRS})
  add_compile_definitions(
    TBB_SUPPRESS_DEPRECATED_MESSAGES=1
    NANOVDB_USE_OPENVDB
    $<$<CONFIG:Debug>:TBB_USE_DEBUG=1>)
else()
  message(WARNING "OpenUSD not found")
  set(RUZINO_WITH_OPENUSD OFF)
endif()

# Include Slang
list(APPEND CMAKE_MODULE_PATH ${CMAKE_CURRENT_SOURCE_DIR}/cmake)

if(WIN32)
  set(NVAPI_ROOT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/SDK/NVAPI")
  find_package(NVAPI REQUIRED)
  set(NVAPI_SHADER_HEADER_FILES
    "${NVAPI_INCLUDE_DIR}/nvHLSLExtns.h"
    "${NVAPI_INCLUDE_DIR}/nvHLSLExtnsInternal.h"
    "${NVAPI_INCLUDE_DIR}/nvShaderExtnEnums.h"
  )
  install(DIRECTORY "${NVAPI_ROOT_DIR}/" DESTINATION .)
  set(AgilitySDK_ROOT_DIR SDK/d3d12)
  find_package(AgilitySDK REQUIRED)
endif()

if(UNIX AND NOT APPLE)
  find_package(X11 REQUIRED)
  find_package(Boost QUIET)
  if(RUZINO_WITH_OPENUSD)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(EGL REQUIRED IMPORTED_TARGET egl)
  endif()
endif()

set(SLANG_ROOT_DIR ${CMAKE_CURRENT_SOURCE_DIR}/SDK/slang)
find_package(Slang REQUIRED COMPONENTS slang slang-rt gfx)

# No C++20 module units in the framework. Avoid a separate compiler scan
# and Ninja dyndep step per translation unit. Respect an explicit override.
if(NOT DEFINED CMAKE_CXX_SCAN_FOR_MODULES)
  set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
endif()
option(RZNODE_SHARED_PCH "Share MSVC precompiled headers within node families" ON)
add_subdirectory(external)

option(USTC_HOMEWORK_PLUGINS "Enable USTC Homework Plugins" OFF)
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/source/Core)

# Prevent MSVC-only flags from spdlog propagating into CUDA compilations
if(MSVC)
  get_target_property(_spdlog_opts spdlog::spdlog_header_only INTERFACE_COMPILE_OPTIONS)
  if(_spdlog_opts)
    list(TRANSFORM _spdlog_opts REPLACE "/Zc:__cplusplus"
         "$<$<COMPILE_LANGUAGE:C,CXX>:/Zc:__cplusplus>")
    set_target_properties(spdlog::spdlog_header_only PROPERTIES
      INTERFACE_COMPILE_OPTIONS "${_spdlog_opts}")
  endif()
endif()

add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/source/Editor)
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/source/Runtime)
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/source/Plugins)
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/source/schemas/RuzinoSky)

add_subdirectory(tests)

option(RUZINO_INSTALL_TESTS "Install test executables" OFF)
option(RUZINO_INSTALL_TESTS "Install test executables along with the project" OFF)

# ========== Package Configuration for find_package ==========
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    include(CMakePackageConfigHelpers)

    # Generate the version file
    write_basic_package_version_file(
        "${CMAKE_CURRENT_BINARY_DIR}/RuzinoConfigVersion.cmake"
        VERSION ${PROJECT_VERSION}
        COMPATIBILITY SameMajorVersion
    )

    # Set install directories
    set(CMAKE_INSTALL_INCLUDEDIR "include")
    set(CMAKE_INSTALL_LIBDIR "lib")
    set(CMAKE_INSTALL_BINDIR "bin")

    # Configure the config file
    configure_package_config_file(
        "${CMAKE_CURRENT_SOURCE_DIR}/cmake/RuzinoConfig.cmake.in"
        "${CMAKE_CURRENT_BINARY_DIR}/RuzinoConfig.cmake"
        INSTALL_DESTINATION lib/cmake/Ruzino
        PATH_VARS CMAKE_INSTALL_INCLUDEDIR CMAKE_INSTALL_LIBDIR CMAKE_INSTALL_BINDIR
    )

    # Install config files
    install(FILES
        "${CMAKE_CURRENT_BINARY_DIR}/RuzinoConfig.cmake"
        "${CMAKE_CURRENT_BINARY_DIR}/RuzinoConfigVersion.cmake"
        DESTINATION lib/cmake/Ruzino
    )
    # Install geometry_nodes headers for plugin development
    install(FILES
        "${CMAKE_CURRENT_SOURCE_DIR}/source/Editor/geometry_nodes/geom_node_base.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/source/Editor/geometry_nodes/macro_map.h"
        DESTINATION include/geometry_nodes
    )

    # Install node system build tools
    install(FILES
        "${CMAKE_CURRENT_SOURCE_DIR}/source/Core/rznode/cmake/AddLibrary.cmake"
        "${CMAKE_CURRENT_SOURCE_DIR}/source/Core/rznode/cmake/AddNodes.cmake"
        "${CMAKE_CURRENT_SOURCE_DIR}/source/Core/rznode/cmake/nodes_json.py"
        DESTINATION lib/cmake/Ruzino/rznode/cmake
    )

    # Install Find modules
    install(DIRECTORY
        "${CMAKE_CURRENT_SOURCE_DIR}/cmake/"
        DESTINATION lib/cmake/Ruzino
        FILES_MATCHING PATTERN "Find*.cmake"
    )

    # Install geometry_nodes headers for plugin development
    install(FILES
        "${CMAKE_CURRENT_SOURCE_DIR}/source/Editor/geometry_nodes/geom_node_base.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/source/Editor/geometry_nodes/macro_map.h"
        DESTINATION include/geometry_nodes
    )

    message(STATUS "Install prefix: ${CMAKE_INSTALL_PREFIX}")
    message(STATUS "Build tools will be installed for plugin development")
endif()
