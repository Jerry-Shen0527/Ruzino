#pragma once

#include "GUI/api.h"
#include "imgui.h"

// ImGuizmo uses IMGUI_API for its own declarations. ImGui declarations above
// retain their original import/export annotations.
#pragma push_macro("IMGUI_API")
#undef IMGUI_API
#define IMGUI_API GUI_API
#include <ImGuizmo/ImGuizmo.h>
#pragma pop_macro("IMGUI_API")
