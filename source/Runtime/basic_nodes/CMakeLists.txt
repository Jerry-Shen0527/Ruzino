add_nodes(
	TARGET_NAME basic_nodes
	PCH <nodes/core/def/node_def.hpp>
	CONVERSION_DIRS conversion/
	DEP_LIBS stage nodes_system usd_ms
	COMPILE_DEFS NOMINMAX
)
