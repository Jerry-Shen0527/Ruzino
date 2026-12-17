#pragma once
#include <entt/meta/meta.hpp>

#include "GCore/GOP.h"
#include "GCore/geom_payload.hpp"
#include "stage/api.h"
RUZINO_NAMESPACE_OPEN_SCOPE
namespace animation {
// Values use the same owning EnTT representation as the eager executor.
STAGE_API bool publish_output(
    const GeomPayload&,
    const std::string& port,
    entt::meta_any value);
STAGE_API entt::meta_any read_output(
    const GeomPayload&,
    const std::string& source,
    const std::string& port);
STAGE_API entt::meta_any read_usd_input(
    const GeomPayload&,
    const std::string& attribute);

STAGE_API bool
publish_geometry(const GeomPayload&, const std::string&, const Geometry&);
STAGE_API bool read_geometry_port(
    const GeomPayload&,
    const std::string&,
    const std::string&,
    Geometry&);
}  // namespace animation
RUZINO_NAMESPACE_CLOSE_SCOPE
