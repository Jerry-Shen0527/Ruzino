
RUZINO_ADD_LIB(
	GUI
	SHARED
	PUBLIC_LIBS imgui RHI rz_input ruzino_events
	PRIVATE_LIBS spdlog::spdlog ImGuiFileDialog::ImGuiFileDialog stb_image
		RuzinoDeps::ImGuiColorTextEdit
	COMPILE_DEFS
	NOMINMAX
	VULKAN_HPP_STORAGE_SHARED
	VULKAN_HPP_STORAGE_SHARED_IMPORT
	RUZINO_BACKEND_NVRHI
	PYTHON_WRAP_DIR python
)

target_include_directories(GUI PUBLIC "${RUZINO_THIRD_PARTY_SDK_DIR}/include")
# The entry points are called by viewport plugins through GUI's import library.
target_link_libraries(GUI PRIVATE "$<LINK_LIBRARY:WHOLE_ARCHIVE,RuzinoDeps::ImGuizmo>")
install(FILES "${RUZINO_THIRD_PARTY_SDK_DIR}/include/ImGuizmo/ImGuizmo.h"
    DESTINATION include/ImGuizmo)

# target_compile_definitions(GUI PRIVATE IGFD_API=__declspec\(dllexport\))
# target_compile_definitions(GUI INTERFACE IGFD_API=__declspec\(dllimport\))
if(MSVC)
	target_compile_definitions(GUI PRIVATE IGFD_API=__declspec\(dllexport\))
	target_compile_definitions(GUI INTERFACE IGFD_API=__declspec\(dllimport\))
else()
	target_compile_definitions(imgui PRIVATE IGFD_API=__attribute__\(\(visibility\(\"default\"\)\)\))
	target_compile_options(imgui PRIVATE -fvisibility=hidden)
	target_compile_definitions(imgui INTERFACE IGFD_API=__attribute__\(\(visibility\(\"default\"\)\)\))
	target_compile_options(imgui INTERFACE -fvisibility=hidden)
endif()
