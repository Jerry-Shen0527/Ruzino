#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <type_traits>

#include "api.h"

RUZINO_NAMESPACE_OPEN_SCOPE
struct ExeParams;

// A single same-size 2D compute filter per node. The shader takes a source
// SRV, a destination UAV, int2 dimensions and one parameter constant buffer.
// Only the description is shared. Each node owns its runtime state.
struct ImageFilter {
    std::string shader;
    std::string parameter;
    uint32_t group_x = 0, group_y = 0;
    std::string input = "InputTexture";
    std::string output = "OutputTexture";
    std::string size = "ImageSize";

    bool operator==(const ImageFilter&) const = default;

    // T must match the shader's constant buffer layout, including padding.
    template<class T>
    bool run(
        ExeParams& params,
        const char* input_socket,
        const char* output_socket,
        const T& value) const
    {
        static_assert(std::is_trivially_copyable_v<T> && !std::is_pointer_v<T>);
        static_assert(sizeof(T) % 4 == 0);
        return dispatch(
            params,
            input_socket,
            output_socket,
            std::as_bytes(std::span{ std::addressof(value), 1 }));
    }

   private:
    HD_RUZINO_API bool dispatch(
        ExeParams& params,
        const char* input_socket,
        const char* output_socket,
        std::span<const std::byte> value) const;
};
RUZINO_NAMESPACE_CLOSE_SCOPE
