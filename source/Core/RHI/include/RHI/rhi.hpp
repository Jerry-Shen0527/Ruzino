#pragma once

#include <nvrhi/nvrhi.h>

#include <map>
#include <string>

#include "RHI/api.h"

namespace vk {
class Image;
}

RUZINO_NAMESPACE_OPEN_SCOPE
class DeviceManager;

namespace RHI {
#ifdef _WIN32
RHI_API int init(bool with_window = false, bool use_dx12 = true);
#else
RHI_API int init(bool with_window = false, bool use_dx12 = false);
#endif
RHI_API int shutdown();

// Activate the GPU's OpenGL driver in the current process.
//
// Headless callers that build an OpenGL context directly on the console window
// (e.g. rz_render / headless_render) need the GPU ICD to be loaded, otherwise
// ChoosePixelFormat/wglCreateContext only get Microsoft's software GL 1.1 and
// Hydra rejects the context with "HgiGL minimum OpenGL requirements not met".
//
// RHI::init(with_window=true) does this implicitly via GLFW inside
// CreateWindowDeviceAndSwapChain, but the headless path (CreateHeadlessDevice)
// skips glfwInit. This call makes up for it: it runs glfwInit() once
// (idempotent) so the driver is associated with the process. Safe to call
// multiple times and alongside init(with_window=true) (which will have already
// done it).
RHI_API bool ensure_gl_driver_loaded();

RHI_API nvrhi::IDevice* get_device();

RHI_API nvrhi::IDevice* get_device();
RHI_API nvrhi::GraphicsAPI get_backend();
RHI_API size_t calculate_bytes_per_pixel(nvrhi::Format format);
RHI_API std::tuple<nvrhi::TextureHandle, nvrhi::StagingTextureHandle>
load_texture(
    const nvrhi::TextureDesc& desc,
    const void* data,
    nvrhi::ICommandList* command_list = nullptr);

// Allocate a texture and fill its staging resource. Queue submission is separate.
RHI_API std::tuple<nvrhi::TextureHandle, nvrhi::StagingTextureHandle>
prepare_texture_upload(const nvrhi::TextureDesc& desc, const void* data);
RHI_API void submit_texture_upload(
    nvrhi::ITexture* texture,
    nvrhi::IStagingTexture* staging,
    nvrhi::ICommandList* command_list = nullptr);

RHI_API void write_texture(
    nvrhi::ITexture* texture,
    nvrhi::IStagingTexture* staging,
    const void* data,
    nvrhi::ICommandList* command_list = nullptr);

RHI_API void copy_from_texture(
    nvrhi::TextureHandle& texture,
    nvrhi::ITexture* source,
    nvrhi::ICommandList* command_list);
struct nvrhi_image {
    nvrhi::TextureDesc nvrhi_desc = {};
    nvrhi::TextureHandle nvrhi_texture = nullptr;
    nvrhi::StagingTextureHandle nvrhi_staging = nullptr;
    nvrhi::Format present_format = nvrhi::Format::RGBA8_UNORM;
};

extern RHI_API std::map<std::string, nvrhi_image> rhi_images;

template<typename T>
auto rhi_imgui_image(
    std::string name,
    const std::vector<T>& buffer,
    int texture_width,
    int texture_height,
    int width,
    int height,
    nvrhi::Format format)
{
    if (rhi_images.find(name) == rhi_images.end()) {
        rhi_images[name] = {};
        rhi_images[name].nvrhi_desc.width = texture_width;
        rhi_images[name].nvrhi_desc.height = texture_height;
        rhi_images[name].nvrhi_desc.format = format;
        rhi_images[name].nvrhi_desc.debugName = name.c_str();
        std::tie(
            rhi_images[name].nvrhi_texture, rhi_images[name].nvrhi_staging) =
            load_texture(rhi_images[name].nvrhi_desc, buffer.data());
    }
    else {
        // Check if the texture size changed
        if (rhi_images[name].nvrhi_desc.width != texture_width ||
            rhi_images[name].nvrhi_desc.height != texture_height) {
            rhi_images[name].nvrhi_desc.width = texture_width;
            rhi_images[name].nvrhi_desc.height = texture_height;
            rhi_images[name].nvrhi_desc.format = format;
            rhi_images[name].nvrhi_desc.debugName = name.c_str();

            auto old_texture = rhi_images[name].nvrhi_texture;
            auto old_staging = rhi_images[name].nvrhi_staging;

            std::tie(
                rhi_images[name].nvrhi_texture,
                rhi_images[name].nvrhi_staging) =
                load_texture(rhi_images[name].nvrhi_desc, buffer.data());

            // old_texture = nullptr;
            // old_staging = nullptr;
        }
        else {
            write_texture(
                rhi_images[name].nvrhi_texture.Get(),
                rhi_images[name].nvrhi_staging.Get(),
                buffer.data());
        }
    }

    return rhi_images[name].nvrhi_texture.Get();
}

/**
 *
 * @param desc Not tested. Don't use!
 * @param gl_texture
 * @return
 */
RHI_API nvrhi::TextureHandle load_ogl_texture(
    const nvrhi::TextureDesc& desc,
    unsigned gl_texture);

namespace internal {
    RHI_API DeviceManager* get_device_manager();

}

}  // namespace RHI
RUZINO_NAMESPACE_CLOSE_SCOPE
