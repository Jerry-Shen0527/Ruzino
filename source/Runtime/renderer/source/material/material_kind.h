#pragma once

#include <cstdint>
#include <string_view>

#include "api.h"

RUZINO_NAMESPACE_OPEN_SCOPE

// Matches the built-in eval callable slots and Scene.MaterialEvaluation.
enum class MaterialKind : uint32_t {
    StandardSurface = 0,
    UsdPreviewSurface = 1,
    Fallback = 2,
};

inline MaterialKind material_kind_from_category(std::string_view category)
{
    if (category == "standard_surface") {
        return MaterialKind::StandardSurface;
    }
    if (category == "UsdPreviewSurface") {
        return MaterialKind::UsdPreviewSurface;
    }
    return MaterialKind::Fallback;
}

RUZINO_NAMESPACE_CLOSE_SCOPE
