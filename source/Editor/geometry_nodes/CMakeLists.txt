# Build compile definitions list
set(GEOMETRY_NODES_COMPILE_DEFS NOMINMAX)
if(ENABLE_GEOM_USD_EXTENSION)
	list(APPEND GEOMETRY_NODES_COMPILE_DEFS GEOM_USD_EXTENSION=1)
endif()

# Add shader directory definition
list(APPEND GEOMETRY_NODES_COMPILE_DEFS GEOM_NODES_SHADER_DIR="${CMAKE_CURRENT_SOURCE_DIR}/")

add_nodes(
	TARGET_NAME geometry_nodes
	PCH geom_node_base.h
	NO_PCH node_geometry_formula node_texture_io node_points_to_mesh node_noise_texture
	SRC_DIRS ${CMAKE_CURRENT_SOURCE_DIR}
		${CMAKE_CURRENT_SOURCE_DIR}/BrushSimulation
	DEP_LIBS stage nodes_system geometry Eigen3::Eigen igl::core igl_restricted::triangle RZFemBem usd_ms
	COMPILE_DEFS ${GEOMETRY_NODES_COMPILE_DEFS}
	EXTRA_INCLUDE_DIRS ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(node_points_to_mesh PRIVATE usd_ms)
target_link_libraries(node_texture_io PRIVATE stb_image)
target_link_libraries(node_geometry_formula PRIVATE exprtk)
if(MSVC)
    target_compile_options(node_geometry_formula PRIVATE /bigobj)
endif()

# Install geometry nodes shader files
install(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/SPH/shaders/
	DESTINATION bin/shaders/geom_nodes/SPH
	PATTERN ".git" EXCLUDE
)
install(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/BrushSimulation/shaders/
	DESTINATION bin/shaders/geom_nodes/BrushSimulation
	PATTERN ".git" EXCLUDE
)
install(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/TerrainGen/shaders/
	DESTINATION bin/shaders/geom_nodes/TerrainGen
	PATTERN ".git" EXCLUDE
)
