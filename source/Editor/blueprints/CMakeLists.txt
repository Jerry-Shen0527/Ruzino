
# SHARED is deliberate: the node-editor keeps process-wide "current editor"
# state (s_Editor) like imgui's current context. A static build gives every
# module its own copy of that pointer, so cross-module ed:: calls resolve
# against the wrong (often null) editor — see AGENTS.md "Editor UI".
RUZINO_ADD_LIB(
	blueprints
	SHARED
	PUBLIC_LIBS GUI nodes_core RHI
	PRIVATE_LIBS glfw spdlog::spdlog stb_image nodes_system test_nodes
)

set_target_properties(blueprints PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(nodes_ui_imgui PUBLIC ${CMAKE_CURRENT_LIST_DIR}/imgui/imgui-node-editor)