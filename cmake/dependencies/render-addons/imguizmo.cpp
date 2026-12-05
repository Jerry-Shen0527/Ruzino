#define IMGUI_DEFINE_MATH_OPERATORS
#include "imgui.h"
#include "imgui_internal.h"

// ImGui imports still come from imgui.dll. Export the gizmo through GUI.dll.
#include "GUI/api.h"
#undef IMGUI_API
#define IMGUI_API GUI_API
#include <ImGuizmo.cpp>
