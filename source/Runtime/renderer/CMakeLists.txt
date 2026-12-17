add_library(shaders_interface INTERFACE)
target_include_directories(shaders_interface INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/nodes/shaders)
target_include_directories(shaders_interface INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/nodes/render_node_base)
target_include_directories(shaders_interface INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/nodes/)
target_compile_definitions(shaders_interface INTERFACE NOMINMAX)

# Skip hd_RUZINO (NVRHI backend) compilation in homework mode to avoid conflicts with GL backend
# Hydra 2.0 participation: sceneIndexPlugin.{h,cpp} + simSceneIndex.{h,cpp}
# are picked up by the GLOB_RECURSE below.
if(NOT USTC_HOMEWORK_PLUGINS)

find_package(MaterialX 1.39.5 EXACT CONFIG REQUIRED
    PATHS "${pxr_DIR}" NO_DEFAULT_PATH)
find_package(RuzinoMaterialXConvolution CONFIG REQUIRED
    PATHS "${pxr_DIR}" NO_DEFAULT_PATH)

RUZINO_ADD_LIB(
	hd_RUZINO
	SHARED
	PUBLIC_LIBS spdlog::spdlog GPUContext usd_ms MCore
	PRIVATE_LIBS RHI nodes_system shaders_interface osdCPU openvdb
		MaterialXGenSlang RuzinoDeps::MaterialXConvolution RuzinoDeps::ArHosekSkyModel
	COMPILE_DEFS
		NOMINMAX RUZINO_DIRECT_VK_DISPLAY
	USD_RESOURCE_DIRS resources nodes/shaders
	SKIP_DIRS nodes
	RESOURCE_COPY_TARGET ${OUT_BINARY_DIR}/usd/hd_RUZINO/resources
	PYTHON_WRAP_DIR python
)

if(MSVC)
	target_compile_options(hd_RUZINO PRIVATE /bigobj)
endif()
target_compile_definitions(hd_RUZINO PRIVATE HOST_CODE=1 _USE_MATH_DEFINES)
target_compile_definitions(hd_RUZINO PUBLIC RUZINO_BACKEND_NVRHI)
target_compile_definitions(hd_RUZINO_py PRIVATE NOMINMAX)
install(FILES python/ruzino_weather.py DESTINATION bin)
target_link_libraries(hd_RUZINO_py PRIVATE shaders_interface OpenGL32)
target_include_directories(hd_RUZINO PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/nodes/shaders)
target_include_directories(hd_RUZINO PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/source)

if(WIN32)
    set(nvapi_resource_dir "${OUT_BINARY_DIR}/usd/hd_RUZINO/resources/nvapi")
    add_custom_command(TARGET hd_RUZINO POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "${nvapi_resource_dir}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${NVAPI_SHADER_HEADER_FILES} "${nvapi_resource_dir}"
        VERBATIM
    )
    install(FILES ${NVAPI_SHADER_HEADER_FILES} DESTINATION bin/usd/hd_RUZINO/resources/nvapi)
endif()

# Install renderer shader files
install(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/nodes/shaders/
	DESTINATION bin/shaders/renderer
	PATTERN ".git" EXCLUDE
)
install(DIRECTORY "${RUZINO_ROOT_DIR}/SDK/ShaderHeaders/"
    DESTINATION bin/shaders/renderer
)

# Use the same Slang release as the packaged runtime to compile the shared
# material implementations independently of the scene's fetch callables.
find_program(RUZINO_SLANGC_EXECUTABLE NAMES slangc
    HINTS "${SLANG_ROOT_DIR}/bin" NO_DEFAULT_PATH)
if(RUZINO_SLANGC_EXECUTABLE)
    set(material_shader_dir "${CMAKE_CURRENT_SOURCE_DIR}/nodes/shaders")
    set(material_library_dir "${CMAKE_CURRENT_SOURCE_DIR}/resources/libraries")
    set(material_module_dir "${CMAKE_CURRENT_BINARY_DIR}/material_modules")
    foreach(material_module IN ITEMS StandardSurface UsdPreviewSurface)
        set(module_source "${material_shader_dir}/Scene/${material_module}.slang")
        set(module_binary "${material_module_dir}/${material_module}.slang-module")
        add_custom_command(OUTPUT "${module_binary}"
            COMMAND ${CMAKE_COMMAND} -E make_directory "${material_module_dir}"
            COMMAND "${RUZINO_SLANGC_EXECUTABLE}" "${module_source}"
                -I "${material_shader_dir}" -I "${material_library_dir}"
                -emit-ir -o "${module_binary}" -depfile "${module_binary}.d"
            DEPENDS "${module_source}" "${RUZINO_SLANGC_EXECUTABLE}"
            DEPFILE "${module_binary}.d"
            VERBATIM
        )
        list(APPEND material_module_binaries "${module_binary}")
    endforeach()
    add_custom_target(hd_RUZINO_material_modules DEPENDS ${material_module_binaries})
    add_dependencies(hd_RUZINO hd_RUZINO_material_modules)
    install(FILES ${material_module_binaries} DESTINATION bin/shaders/renderer/Scene)
endif()

# Install GPU assembler shader files
install(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/source/shaders/
	DESTINATION bin/shaders/gpu_assembler
	PATTERN ".git" EXCLUDE
)

add_nodes(
	TARGET_NAME render_nodes
	PCH <hd_RUZINO/render_global_payload.hpp>
	NO_PCH node_lpm node_render_ray_launch node_volumetric_fog_composite
	SRC_DIRS nodes
	CONVERSION_DIRS nodes/conversion
	DEP_LIBS usd_ms RHI hd_RUZINO shaders_interface
	COMPILE_DEFS NOMINMAX
	EXTRA_INCLUDE_DIRS ${CMAKE_CURRENT_SOURCE_DIR}/source
)

target_include_directories(node_lpm PRIVATE "${RUZINO_ROOT_DIR}/SDK/ShaderHeaders")

# CPU-only gtest for the shared tangent computation (tangents.hpp, the
# header mesh.cpp calls into). Header-only math + Gf types; no RHI.
if(TARGET gtest)
	add_executable(mesh_tangent_test tests/mesh_tangent_test.cpp)
	target_link_libraries(mesh_tangent_test PRIVATE usd_ms gtest gtest_main)
	target_include_directories(mesh_tangent_test PRIVATE
		${CMAKE_CURRENT_SOURCE_DIR}/source
	)
	set_target_properties(mesh_tangent_test PROPERTIES ${OUTPUT_DIR} FOLDER tests)
endif()

endif() # NOT USTC_HOMEWORK_PLUGINS
