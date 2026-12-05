cmake_minimum_required(VERSION 3.31.5)
project(RuzinoMaterialXConvolution LANGUAGES CXX)

find_package(MaterialX 1.39.5 EXACT CONFIG REQUIRED)

# MaterialX 1.39.5 replaced the UV-resampling nodes with implementations
# intended for rasterization. Build the last upstream implementation against
# the current SDK so ray callables can retain explicit texture sampling.
set(legacy_include "${CMAKE_CURRENT_BINARY_DIR}/include")
set(legacy_nodes "${legacy_include}/MaterialXGenShader/Nodes")
foreach(node IN ITEMS ConvolutionNode BlurNode HwBlurNode HwHeightToNormalNode)
    foreach(extension IN ITEMS h cpp)
        set(file "${node}.${extension}")
        file(READ "${MATERIALX_CONVOLUTION_SOURCE_DIR}/${file}" contents)
        string(REPLACE "MaterialXGenShader/HwShaderGenerator.h"
            "MaterialXGenHw/HwShaderGenerator.h" contents "${contents}")
        string(REPLACE "MX_GENSHADER_API " "" contents "${contents}")
        if(extension STREQUAL "cpp")
            set(output "${CMAKE_CURRENT_BINARY_DIR}/${file}")
            list(APPEND legacy_sources "${output}")
        else()
            set(output "${legacy_nodes}/${file}")
        endif()
        file(CONFIGURE OUTPUT "${output}" CONTENT "${contents}" @ONLY)
    endforeach()
endforeach()

add_library(MaterialXConvolution STATIC ${legacy_sources})
target_compile_features(MaterialXConvolution PRIVATE cxx_std_17)
set_target_properties(MaterialXConvolution PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_link_libraries(MaterialXConvolution PUBLIC MaterialXGenHw MaterialXGenShader)
target_include_directories(MaterialXConvolution PUBLIC
    "$<BUILD_INTERFACE:${legacy_include}>"
    "$<INSTALL_INTERFACE:include/ruzino/materialx_convolution>"
)

install(DIRECTORY "${legacy_include}/" DESTINATION include/ruzino/materialx_convolution)
install(TARGETS MaterialXConvolution EXPORT RuzinoMaterialXConvolution
    ARCHIVE DESTINATION lib)
install(EXPORT RuzinoMaterialXConvolution NAMESPACE RuzinoDeps::
    FILE RuzinoMaterialXConvolutionConfig.cmake
    DESTINATION lib/cmake/RuzinoMaterialXConvolution)
