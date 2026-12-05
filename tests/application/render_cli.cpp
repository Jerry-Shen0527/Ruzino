#define _SILENCE_CXX20_OLD_SHARED_PTR_ATOMIC_SUPPORT_DEPRECATION_WARNING
#define STB_IMAGE_WRITE_IMPLEMENTATION

#include "render_cli.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <future>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// Framework includes
#include <spdlog/spdlog.h>

#include "GCore/algorithms/intersection.h"
#include "RHI/rhi.hpp"
#include "cmdparser.hpp"
#include "nodes/system/node_system.hpp"
#include "render_util.hpp"
#include "stage/stage.hpp"

// USD includes
#include <rzpython/rzpython.hpp>

#include "pxr/base/tf/setenv.h"
#include "pxr/usd/usd/stage.h"
#include "pxr/usd/usdGeom/camera.h"

// Hydra includes
#include "pxr/base/gf/camera.h"
#include "pxr/base/gf/frustum.h"
#include "pxr/imaging/hd/driver.h"
#include "pxr/imaging/hd/tokens.h"
#include "pxr/imaging/hdx/tokens.h"
#include "pxr/imaging/hgi/tokens.h"
#include "pxr/usdImaging/usdImagingGL/engine.h"

// NVRHI includes
#include "nvrhi/nvrhi.h"
#include "pxr/imaging/garch/glApi.h"

#ifdef _WIN32
#include <stdlib.h>
#endif

using namespace Ruzino;
using namespace pxr;
using namespace RenderUtil;

int run_render_cli(int argc, char* argv[], RenderCliMode mode)
{
    const bool pre_simulated = mode == RenderCliMode::PreSimulated;
    if (!pre_simulated) {
        python::initialize();
    }
#ifdef _WIN32
    if (pre_simulated) {
        _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
        _set_error_mode(_OUT_TO_STDERR);
    }
#endif

    std::ios_base::sync_with_stdio(false);

    // Parse command line using cmdparser
    cmdline::parser parser;
    parser.add<std::string>("usd", 'u', "USD file to render", true);
    parser.add<std::string>(
        "json",
        'j',
        pre_simulated ? "JSON rendering script"
                      : "JSON rendering script (required for Ruzino renderer)",
        pre_simulated,
        "");
    parser.add<std::string>(
        "output", 'o', "Output image filename (PNG/HDR/EXR)", true);
    parser.add<int>("width", 'w', "Image width", false, 1920);
    parser.add<int>("height", 'h', "Image height", false, 1080);
    parser.add<int>("spp", 's', "Samples per pixel", false, 16);
    parser.add<std::string>(
        "camera", 'c', "Camera prim path (e.g., /Camera)", false, "");
    if (!pre_simulated) {
        parser.add<int>(
            "renderer",
            'd',
            "Renderer index (0=Storm/first available, 1=Ruzino). Default: "
            "auto-select Ruzino if available",
            false,
            -1);
    }
    parser.add("verbose", 'v', "Enable verbose logging");
    parser.add<int>(
        "frames",
        'f',
        "Number of frames to render (for animation sequences)",
        false,
        0);
    parser.add<float>(
        "fps",
        'r',
        "Frames per second (for animation delta time)",
        false,
        60.0f);
    parser.add("no-save", 'n', "Skip saving images (for profiling)");
    if (!pre_simulated) {
        parser.add("no-progress", 'p', "Disable progress bar display");
    }

    parser.parse_check(argc, argv);

    // Set MaterialX standard library path using USD's TfSetenv (preferred
    // method)
    std::string mtlx_stdlib = "libraries";
    if (std::filesystem::exists(mtlx_stdlib)) {
        pxr::TfSetenv("PXR_MTLX_STDLIB_SEARCH_PATHS", mtlx_stdlib.c_str());
        spdlog::info("Set PXR_MTLX_STDLIB_SEARCH_PATHS={}", mtlx_stdlib);
    }
    else {
        spdlog::warn("MaterialX stdlib not found at {}", mtlx_stdlib);
    }

    // Extract settings
    std::string usd_file = parser.get<std::string>("usd");
    std::string json_script = parser.get<std::string>("json");
    std::string output_image = parser.get<std::string>("output");
    int width = parser.get<int>("width");
    int height = parser.get<int>("height");
    int spp = parser.get<int>("spp");
    std::string camera_path = parser.get<std::string>("camera");
    bool verbose = parser.exist("verbose");
    bool skip_save = parser.exist("no-save");
    bool show_progress = pre_simulated || !parser.exist("no-progress");
    int num_frames = parser.get<int>("frames");
    float fps = parser.get<float>("fps");
    float delta_time = 1.0f / fps;

    // Validate input files
    if (!std::filesystem::exists(usd_file)) {
        std::cerr << "Error: USD file not found: " << usd_file << std::endl;
        return 1;
    }
    if (pre_simulated && !std::filesystem::exists(json_script)) {
        std::cerr << "Error: JSON script not found: " << json_script
                  << std::endl;
        return 1;
    }

    // Initialize logging
    spdlog::set_level(verbose ? spdlog::level::info : spdlog::level::warn);
    spdlog::set_pattern("%^[%T] %n: %v%$");

    spdlog::info(
        "{}",
        pre_simulated ? "Starting render (pre-simulated scene)..."
                      : "Starting headless render...");
    spdlog::info("USD file: {}", usd_file);
    spdlog::info("JSON script: {}", json_script);
    spdlog::info("Output image: {}", output_image);
    spdlog::info("Resolution: {}x{}", width, height);
    spdlog::info("SPP: {}", spp);

    try {
        // Initialize RHI first (headless mode, with DX12 backend)
        // This must happen before any USD rendering operations
        RHI::init(false, true);  // with_window=false (headless), use_dx12=true

        // Initialize OpenGL context
        CreateGLContext();
        GarchGLApiLoad();

        std::unique_ptr<Stage> stage;
        UsdStageRefPtr usd_stage;
        if (pre_simulated) {
            stage = create_custom_global_stage(usd_file);
            if (stage) {
                usd_stage = stage->get_usd_stage();
            }
        }
        else {
            // Open the authored USD directly so session-layer opinions
            // cannot override camera transforms in headless_render.
            usd_stage = UsdStage::Open(usd_file);
        }
        if (!usd_stage) {
            throw std::runtime_error(
                "Failed to load USD stage from " + usd_file);
        }

        // Find camera
        auto camera = GetCamera(usd_stage, camera_path);
        if (!camera) {
            throw std::runtime_error("No camera found in USD file");
        }

        // Setup rendering engine
        auto hgi = Hgi::CreateNamedHgi(HgiTokens->OpenGL);
        HdDriver hd_driver;
        hd_driver.name = HgiTokens->renderDriver;
        hd_driver.driver = VtValue(hgi.get());

        UsdImagingGLEngine::Parameters params;
        params.allowAsynchronousSceneProcessing = false;
        params.driver = hd_driver;

        auto renderer = std::make_unique<UsdImagingGLEngine>(params);

        const TfToken ruzino_renderer("Hd_RUZINO_RendererPlugin");
        TfToken renderer_id = ruzino_renderer;
        int selected_renderer = -1;
        if (!pre_simulated) {
            auto available_renderers = renderer->GetRendererPlugins();
            spdlog::info("Available renderers:");
            for (size_t i = 0; i < available_renderers.size(); ++i) {
                spdlog::info(
                    "  [{}] {}", i, available_renderers[i].GetString());
            }

            selected_renderer = parser.get<int>("renderer");
            if (selected_renderer < 0) {
                auto preferred = std::find(
                    available_renderers.begin(),
                    available_renderers.end(),
                    ruzino_renderer);
                selected_renderer =
                    preferred == available_renderers.end()
                        ? 0
                        : static_cast<int>(
                              preferred - available_renderers.begin());
            }
            if (selected_renderer >=
                static_cast<int>(available_renderers.size())) {
                std::cerr << "Error: Renderer index " << selected_renderer
                          << " out of range" << std::endl;
                return 1;
            }
            renderer_id = available_renderers[selected_renderer];
            spdlog::info(
                "Selected renderer: [{}] {}",
                selected_renderer,
                renderer_id.GetString());
        }
        renderer->SetRendererPlugin(renderer_id);
        const bool is_ruzino_renderer = renderer_id == ruzino_renderer;
        const bool is_storm_renderer =
            selected_renderer == 0 && !is_ruzino_renderer;

        renderer->SetEnablePresentation(false);

        // Configure render settings
        GfVec2i render_size(width, height);
        renderer->SetRenderBufferSize(render_size);
        renderer->SetRenderViewport(GfVec4d(0.0, 0.0, width, height));

        // headless_render reprojects for the output aspect ratio.
        // rz_render uses the projection authored in the USD.
        auto gf_camera = camera.GetCamera(UsdTimeCode::Default());
        auto frustum = gf_camera.GetFrustum();
        if (!pre_simulated) {
            double fov, aspect_ratio, near_distance, far_distance;
            frustum.GetPerspective(
                &fov, &aspect_ratio, &near_distance, &far_distance);
            spdlog::info(
                "Camera original: fov={:.2f} deg, aspect={:.4f}, near={:.4f}, "
                "far={:.4f}",
                fov,
                aspect_ratio,
                near_distance,
                far_distance);
            spdlog::info(
                "Render resolution: {}x{}, render aspect={:.4f}",
                width,
                height,
                float(width) / float(height));
            spdlog::info(
                "Camera path: {}, focalLength={:.4f}, "
                "horizontalAperture={:.4f}, "
                "verticalAperture={:.4f}",
                camera.GetPrim().GetPath().GetString(),
                gf_camera.GetFocalLength(),
                gf_camera.GetHorizontalAperture(),
                gf_camera.GetVerticalAperture());

            frustum.SetPerspective(
                fov, float(width) / float(height), near_distance, far_distance);

            // Log post-adjustment
            double fov2, aspect2, near2, far2;
            frustum.GetPerspective(&fov2, &aspect2, &near2, &far2);
            spdlog::info(
                "Camera adjusted: fov={:.2f} deg, aspect={:.4f}",
                fov2,
                aspect2);

            auto proj = frustum.ComputeProjectionMatrix();
            spdlog::info(
                "Projection matrix:\n"
                "  [{:.6f}, {:.6f}, {:.6f}, {:.6f}]\n"
                "  [{:.6f}, {:.6f}, {:.6f}, {:.6f}]\n"
                "  [{:.6f}, {:.6f}, {:.6f}, {:.6f}]\n"
                "  [{:.6f}, {:.6f}, {:.6f}, {:.6f}]",
                proj[0][0],
                proj[0][1],
                proj[0][2],
                proj[0][3],
                proj[1][0],
                proj[1][1],
                proj[1][2],
                proj[1][3],
                proj[2][0],
                proj[2][1],
                proj[2][2],
                proj[2][3],
                proj[3][0],
                proj[3][1],
                proj[3][2],
                proj[3][3]);

            auto pos = frustum.GetPosition();
            spdlog::info(
                "Camera position: ({:.4f}, {:.4f}, {:.4f})",
                pos[0],
                pos[1],
                pos[2]);
        }
        renderer->SetCameraState(
            frustum.ComputeViewMatrix(), frustum.ComputeProjectionMatrix());

        // Configure render parameters
        UsdImagingGLRenderParams render_params;
        render_params.enableLighting = true;
        render_params.enableSceneMaterials = true;
        render_params.showRender = true;
        render_params.frame = UsdTimeCode(0);
        render_params.drawMode =
            pre_simulated ? UsdImagingGLDrawMode::DRAW_SHADED_SMOOTH
                          : UsdImagingGLDrawMode::DRAW_WIREFRAME_ON_SURFACE;
        render_params.colorCorrectionMode = HdxColorCorrectionTokens->disabled;
        render_params.clearColor = pre_simulated
                                       ? GfVec4f(0.2f, 0.2f, 0.2f, 1.0f)
                                       : GfVec4f(1.f, 1.f, 1.f, 0.0f);
        renderer->SetRendererAov(HdAovTokens->color);

        // Load and apply JSON script (only for Ruzino renderer)
        if (is_ruzino_renderer) {
            if (!pre_simulated && (json_script.empty() ||
                                   !std::filesystem::exists(json_script))) {
                std::cerr << "Error: JSON script required for Ruzino renderer "
                             "but not found: "
                          << json_script << std::endl;
                return 1;
            }

            auto node_system = static_cast<const std::shared_ptr<NodeSystem>*>(
                renderer->GetRendererSetting(pxr::TfToken("RenderNodeSystem"))
                    .Get<const void*>());

            if (node_system && *node_system) {
                auto tree = (*node_system)->get_node_tree();
                tree->deserialize(LoadJSONScript(json_script));

                if (!pre_simulated) {
                    Node* required_node = nullptr;
                    for (const auto& node : tree->nodes) {
                        if (node && node->getName() == "present_color") {
                            required_node = node.get();
                            break;
                        }
                    }

                    auto executor = (*node_system)->get_node_tree_executor();
                    executor->reset_allocator();
                    executor->prepare_tree(tree, required_node);
                    spdlog::info(
                        "Loaded JSON script: {} ({} nodes, required={})",
                        json_script,
                        tree->nodes.size(),
                        required_node ? required_node->ui_name : "none");
                }
            }
            else if (pre_simulated) {
                throw std::runtime_error(
                    "Ruzino render node system is unavailable");
            }
        }

        if (!pre_simulated) {
            GlfSimpleLightVector lights;
            if (is_storm_renderer) {
                auto& light = lights.emplace_back();
                auto cam_pos = frustum.GetPosition();
                light.SetPosition(
                    GfVec4f{ float(cam_pos[0]),
                             float(cam_pos[1]),
                             float(cam_pos[2]),
                             1.0f });
                light.SetAmbient(GfVec4f(0.8f, 0.8f, 0.8f, 1));
                light.SetDiffuse(GfVec4f(1.0f));
                light.SetSpecular(GfVec4f(0.0f));
            }
            GlfSimpleMaterial material;
            material.SetDiffuse(GfVec4f(6.8f, 6.8f, 6.8f, 1.0f));
            material.SetSpecular(GfVec4f(0.4f, 0.4f, 0.4f, 1.0f));
            material.SetShininess(0.8f);
            renderer->SetLightingState(lights, material, GfVec4f(1.0f));
        }

        // Determine if we're rendering a sequence or single frame
        bool is_sequence = (num_frames > 0);
        int frames_to_render = is_sequence ? num_frames : 1;

        printf(
            "Starting %s render%s...\n",
            is_sequence ? "sequence" : "single frame",
            pre_simulated ? " (pre-simulated scene)" : "");
        if (is_sequence) {
            printf(
                "Total frames: %d, %s: %.4fs (%.0f fps)\n",
                frames_to_render,
                pre_simulated ? "Time step" : "Delta time",
                delta_time,
                fps);
        }
        printf("Samples per pixel: %d\n", spp);
        fflush(stdout);

        // Track async save operations
        std::future<void> previous_save_task;

        // Track total time for multi-frame rendering
        auto total_start_time = std::chrono::high_resolution_clock::now();

        // Render loop for each frame
        for (int frame = 0; frame < frames_to_render; ++frame) {
            const UsdTimeCode time_code(frame * delta_time);
            if (stage) {
                stage->set_render_time(time_code);
            }
            else if (is_sequence) {
                spdlog::warn(
                    "Sequence rendering with animation requires Stage wrapper; "
                    "animation tick skipped");
            }
            render_params.frame = time_code;

            // Render the scene with multiple samples
            UsdPrim root = usd_stage->GetPseudoRoot();

            // Start timing (will be set after first sample)
            auto render_start = std::chrono::high_resolution_clock::now();
            long long total_sample_time = 0;
            int timed_samples = 0;

            // Storm renderer: single render pass, Ruzino: use spp
            int samples_to_render = is_storm_renderer ? 1 : spp;

            for (int sample = 0; sample < samples_to_render; ++sample) {
                auto sample_start = std::chrono::high_resolution_clock::now();

                renderer->Render(root, render_params);

                // Wait for idle and cleanup only for Ruzino renderer
                if (is_ruzino_renderer) {
                    RHI::get_device()->waitForIdle();
                    RHI::get_device()->runGarbageCollection();
                }

                renderer->StopRenderer();

                auto sample_end = std::chrono::high_resolution_clock::now();
                auto sample_duration =
                    std::chrono::duration_cast<std::chrono::milliseconds>(
                        sample_end - sample_start)
                        .count();

                // Skip first sample for timing (shader compilation, etc.) -
                // only for Ruzino
                if (sample == 0 && frame == 0 && is_ruzino_renderer) {
                    render_start = std::chrono::high_resolution_clock::now();
                    if (show_progress) {
                        printf(
                            "Sample 1/%d completed in %.2fs (warmup)\n",
                            spp,
                            sample_duration / 1000.0);
                        fflush(stdout);
                    }
                    continue;
                }

                total_sample_time += sample_duration;
                timed_samples++;

                if (show_progress && is_ruzino_renderer) {
                    // Calculate progress and ETA (based on samples after
                    // warmup)
                    int progress_percent = ((sample + 1) * 100) / spp;
                    double avg_time_per_sample =
                        (double)total_sample_time / timed_samples;
                    int remaining_samples = spp - (sample + 1);
                    double eta_seconds =
                        (avg_time_per_sample * remaining_samples) / 1000.0;

                    // Create progress bar
                    const int bar_width = 40;
                    int filled = (bar_width * (sample + 1)) / spp;
                    char bar[bar_width + 1];
                    memset(bar, ' ', bar_width);
                    for (int i = 0; i < filled; ++i) {
                        bar[i] = '=';
                    }
                    if (filled < bar_width) {
                        bar[filled] = '>';
                    }
                    bar[bar_width] = '\0';

                    // Format ETA
                    int eta_minutes = (int)(eta_seconds / 60);
                    int eta_secs = (int)(eta_seconds) % 60;

                    printf("\r");
                    if (is_sequence) {
                        printf("[Frame %d/%d] ", frame + 1, frames_to_render);
                    }
                    printf(
                        pre_simulated
                            ? "[%s] %3d%% (%d/%d) Sample: %.4fs Avg: %.4fs "
                            : "[%s] %d%% (%d/%d) Sample: %.4fs Avg: %.4fs ",
                        bar,
                        progress_percent,
                        sample + 1,
                        spp,
                        sample_duration / 1000.0,
                        avg_time_per_sample / 1000.0);

                    if (pre_simulated) {
                        printf("ETA: %dm%02ds", eta_minutes, eta_secs);
                    }
                    else if (remaining_samples > 0) {
                        if (eta_minutes > 0) {
                            printf("ETA: %dm %ds", eta_minutes, eta_secs);
                        }
                        else {
                            printf("ETA: %ds", eta_secs);
                        }
                    }
                    else {
                        printf("Complete!");
                    }

                    fflush(stdout);
                }
            }
            if (show_progress && is_ruzino_renderer) {
                printf("\n");
            }

            auto render_end = std::chrono::high_resolution_clock::now();
            auto total_duration =
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    render_end - render_start)
                    .count();

            if (!is_sequence) {
                if (is_storm_renderer) {
                    printf(
                        "Render complete. Total time: %.2fs\n",
                        total_duration / 1000.0);
                }
                else {
                    printf(
                        pre_simulated ? "Rendering completed in %.2fs"
                                      : "Render complete. Total time: %.2fs "
                                        "(excluding warmup)",
                        total_duration / 1000.0);
                    if (timed_samples > 0) {
                        printf(
                            ", Avg per sample: %.2fs",
                            total_sample_time / (double)timed_samples / 1000.0);
                    }
                    printf("\n");
                }
                fflush(stdout);
            }

            // Read back texture data
            std::vector<uint8_t> texture_data;
            HgiFormat texture_format = HgiFormatFloat32Vec4;
            if (!pre_simulated) {
                auto texture = renderer->GetAovTexture(HdAovTokens->color);
                if (texture) {
                    texture_format = texture->GetDescriptor().format;
                }
            }
            bool success = ReadTextureDirectly(
                renderer.get(), width, height, texture_data);
            if (!success) {
                success = ReadTextureCPU(
                    renderer.get(),
                    hgi,
                    width,
                    height,
                    texture_data,
                    texture_format);
            }

            if (!success) {
                throw std::runtime_error(
                    pre_simulated ? "Failed to read rendered texture"
                                  : "Failed to read back rendered texture");
            }

            // Generate output filename for this frame
            std::string frame_output =
                GenerateSequenceFilename(output_image, frame, frames_to_render);

            // Launch async save task (capture by value to avoid data races)
            previous_save_task = std::async(
                std::launch::async,
                [frame_output,
                 width,
                 height,
                 texture_data = std::move(texture_data),
                 texture_format,
                 skip_save,
                 pre_simulated]() {
                    auto save_start = std::chrono::high_resolution_clock::now();
                    const bool saved = SaveImageToFile(
                        frame_output,
                        width,
                        height,
                        texture_data,
                        texture_format,
                        skip_save);
                    if (!saved) {
                        if (pre_simulated) {
                            spdlog::error(
                                "Failed to save image to {}", frame_output);
                        }
                        else {
                            fprintf(
                                stderr,
                                "Error: Failed to save image to %s\n",
                                frame_output.c_str());
                        }
                    }
                    else if (pre_simulated && !skip_save) {
                        auto save_duration = std::chrono::duration<double>(
                            std::chrono::high_resolution_clock::now() -
                            save_start);
                        spdlog::info(
                            "Saved image to {} ({:.2f}s)",
                            frame_output,
                            save_duration.count());
                    }
                    fflush(stdout);
                });
        }

        // Wait for the last save task to complete
        if (previous_save_task.valid()) {
            printf("\nWaiting for final image save to complete...\n");
            fflush(stdout);
            previous_save_task.wait();
        }

        auto total_end_time = std::chrono::high_resolution_clock::now();
        auto total_duration =
            std::chrono::duration_cast<std::chrono::milliseconds>(
                total_end_time - total_start_time)
                .count();

        if (is_sequence) {
            printf("\n========================================\n");
            printf("Sequence render completed successfully!\n");
            printf("Total frames rendered: %d\n", frames_to_render);
            printf(
                "Total time: %.2fs (%.2fs per frame)\n",
                total_duration / 1000.0,
                total_duration / 1000.0 / frames_to_render);
            printf("========================================\n");
        }
        else {
            puts(
                pre_simulated ? "Render completed successfully!"
                              : "Headless render completed successfully!");
        }
        fflush(stdout);

        // Cleanup
        renderer.reset();
        hgi.reset();
        if (stage) {
            usd_stage.Reset();
            stage.reset();
        }
        unregister_cpp_type();
#ifdef GPU_GEOM_ALGORITHM
        if (!pre_simulated) {
            deinit_gpu_geometry_algorithms();
        }
#endif
        // Shutdown RHI at the end
        printf("Successfully finished all operations.\n");
        return 0;
    }
    catch (const std::exception& e) {
        std::cerr << "Error: " << e.what() << std::endl;
        return 1;
    }
}
