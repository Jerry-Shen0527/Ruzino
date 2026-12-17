add_nodes(
	TARGET_NAME TerrainGen_geometry_nodes
	PCH <geom_node_base.h>
	NO_PCH node_terrain_population node_terrain_texture_bake
	JSON_DIR Plugins
	DEP_LIBS TerrainGen geometry usd_ms
	COMPILE_DEFS NOMINMAX
	EXTRA_INCLUDE_DIRS ${CMAKE_SOURCE_DIR}/source/Editor/geometry_nodes
	# SRC_DIRS default (CMAKE_CURRENT_SOURCE_DIR): terrain family nodes
	# (terrain_heightfield / terrain_erode_hydraulic / terrain_erode_thermal /
	# terrain_texture_bake) are globbed from this directory.
)
target_link_libraries(node_terrain_texture_bake PRIVATE stb_image)
target_link_libraries(node_terrain_population PRIVATE exprtk)
if(MSVC)
    target_compile_options(node_terrain_population PRIVATE /bigobj)
endif()
