#include "GUI/window.h"

#include "spdlog/spdlog.h"
#define VULKAN_HPP_DISPATCH_LOADER_DYNAMIC 1

#include <imgui.h>
#include <imgui_internal.h>

#include <RHI/rhi.hpp>
#include <RHI/interaction_trace.hpp>
#include <any>
#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <utility>

#include "GUI/ImGuiFileDialog.h"
#include "RHI/DeviceManager/DeviceManager.h"
#include "RHI/ShaderFactory/shader.hpp"
#include "imgui_renderer.h"

RUZINO_NAMESPACE_OPEN_SCOPE

namespace {

// Only editor commands, never characters from the text input callback.
void trace_key(int key, int action, int mods, bool captured)
{
    if (!ui_trace::enabled() || action == GLFW_REPEAT ||
        ImGui::GetIO().WantTextInput)
        return;
    const char* name = nullptr;
    switch (key) {
        case GLFW_KEY_ENTER: name = "Enter"; break;
        case GLFW_KEY_ESCAPE: name = "Escape"; break;
        case GLFW_KEY_DELETE: name = "Delete"; break;
        case GLFW_KEY_SPACE: name = "Space"; break;
        case GLFW_KEY_TAB: name = "Tab"; break;
        case GLFW_KEY_LEFT: name = "Left"; break;
        case GLFW_KEY_RIGHT: name = "Right"; break;
        case GLFW_KEY_UP: name = "Up"; break;
        case GLFW_KEY_DOWN: name = "Down"; break;
    }
    if (!name && !((mods & (GLFW_MOD_CONTROL | GLFW_MOD_ALT)) &&
                   key >= GLFW_KEY_A && key <= GLFW_KEY_Z) &&
        !(key >= GLFW_KEY_A && key <= GLFW_KEY_Z &&
          std::string_view("WASDQEBRFGT").find(char(key)) !=
              std::string_view::npos))
        return;
    RZ_UI_EVENT("input.key", "{} key={} ctrl={} shift={} alt={} captured={}",
                action == GLFW_PRESS ? "down" : "up",
                name ? std::string(name) : std::string(1, char(key)),
                bool(mods & GLFW_MOD_CONTROL), bool(mods & GLFW_MOD_SHIFT),
                bool(mods & GLFW_MOD_ALT), captured);
}

const char* hovered_panel()
{
    auto* hovered = ImGui::GetCurrentContext()->HoveredWindow;
    return hovered ? hovered->Name : "-";
}

void BuildDefaultDockLayout(
    ImGuiID dockspace_id,
    const ImVec2& size,
    const std::vector<PanelDescriptor>& panels)
{
    for (const auto& panel : panels) {
        if (panel.dock != PanelDock::Floating) {
            ImGui::ClearWindowSettings(panel.window_name.c_str());
        }
    }

    ImGui::DockBuilderRemoveNode(dockspace_id);
    ImGui::DockBuilderAddNode(
        dockspace_id,
        ImGuiDockNodeFlags_DockSpace | ImGuiDockNodeFlags_PassthruCentralNode);
    ImGui::DockBuilderSetNodeSize(dockspace_id, size);

    const auto has_panel = [&](PanelDock dock) {
        return std::any_of(
            panels.begin(), panels.end(), [dock](const auto& panel) {
                return panel.dock == dock;
            });
    };
    const bool left_top = has_panel(PanelDock::LeftTop);
    const bool left_bottom = has_panel(PanelDock::LeftBottom);
    ImGuiID center = dockspace_id;
    ImGuiID left = 0;
    ImGuiID bottom = 0;
    if (left_top || left_bottom) {
        left = ImGui::DockBuilderSplitNode(
            center, ImGuiDir_Left, 0.20f, nullptr, &center);
    }
    if (has_panel(PanelDock::Bottom)) {
        bottom = ImGui::DockBuilderSplitNode(
            center, ImGuiDir_Down, 0.32f, nullptr, &center);
    }
    const ImGuiID upper_left =
        left_top && left_bottom ? ImGui::DockBuilderSplitNode(
                                      left, ImGuiDir_Up, 0.55f, nullptr, &left)
                                : left;

    for (const auto& panel : panels) {
        ImGuiID target = 0;
        switch (panel.dock) {
            case PanelDock::Floating: break;
            case PanelDock::Center: target = center; break;
            case PanelDock::LeftTop: target = upper_left; break;
            case PanelDock::LeftBottom: target = left; break;
            case PanelDock::Bottom: target = bottom; break;
        }
        if (target) {
            ImGui::DockBuilderDockWindow(panel.window_name.c_str(), target);
        }
    }
    ImGui::DockBuilderFinish(dockspace_id);
}

// Fonts and theme. Runs before ImGui_Renderer::Init(); with the
// RendererHasTextures backend (see imgui_nvrhi) glyphs rasterize on demand,
// so fonts can be added freely — including a merged CJK fallback with no
// glyph-range limits. dpi_scale sizes the font and metrics; it is 1.0 while
// the process is DPI-unaware (RHI default) and becomes meaningful whenever
// DeviceCreationParameters::enablePerMonitorDPI is turned on.
void SetupImGuiFontsAndStyle(float dpi_scale)
{
    ImGui::StyleColorsDark();
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowPadding = ImVec2(8.0f, 8.0f);
    style.FramePadding = ImVec2(7.0f, 4.0f);
    style.ItemSpacing = ImVec2(8.0f, 5.0f);
    style.CellPadding = ImVec2(6.0f, 4.0f);
    style.WindowRounding = 6.0f;
    style.ChildRounding = 6.0f;
    style.FrameRounding = 4.0f;
    style.PopupRounding = 6.0f;
    style.GrabRounding = 4.0f;
    style.TabRounding = 6.0f;
    style.ScrollbarRounding = 8.0f;

    auto* colors = style.Colors;
    const ImVec4 panel(0.10f, 0.11f, 0.13f, 1.0f);
    const ImVec4 control(0.16f, 0.18f, 0.21f, 1.0f);
    const ImVec4 hover(0.23f, 0.28f, 0.34f, 1.0f);
    const ImVec4 focused(0.23f, 0.34f, 0.47f, 1.0f);
    colors[ImGuiCol_WindowBg] = colors[ImGuiCol_ChildBg] = panel;
    colors[ImGuiCol_PopupBg] = control;
    colors[ImGuiCol_MenuBarBg] = colors[ImGuiCol_TitleBg] =
        colors[ImGuiCol_TitleBgActive] = panel;
    colors[ImGuiCol_FrameBg] = colors[ImGuiCol_Button] =
        colors[ImGuiCol_Header] = control;
    colors[ImGuiCol_FrameBgHovered] = colors[ImGuiCol_ButtonHovered] =
        colors[ImGuiCol_HeaderHovered] = hover;
    colors[ImGuiCol_FrameBgActive] = colors[ImGuiCol_ButtonActive] =
        colors[ImGuiCol_HeaderActive] = focused;
    colors[ImGuiCol_Tab] = colors[ImGuiCol_TabDimmed] = panel;
    colors[ImGuiCol_TabDimmedSelected] = control;
    colors[ImGuiCol_TabHovered] = hover;
    colors[ImGuiCol_TabSelected] = focused;
    colors[ImGuiCol_Border] = colors[ImGuiCol_Separator] =
        ImVec4(0.29f, 0.32f, 0.37f, 0.45f);
    colors[ImGuiCol_TableRowBgAlt] = ImVec4(1.0f, 1.0f, 1.0f, 0.025f);
    style.ScaleAllSizes(dpi_scale);

    // Prefer a real UI font over the 13px built-in bitmap; falls back to the
    // default wherever these files don't exist.
    ImGuiIO& io = ImGui::GetIO();
    const float font_size = 16.0f * dpi_scale;
    bool have_main_font = false;
    for (const char* candidates :
         { "C:/Windows/Fonts/segoeui.ttf", "/System/Library/Fonts/SFNS.ttf" }) {
        if (std::filesystem::exists(candidates) &&
            io.Fonts->AddFontFromFileTTF(candidates, font_size)) {
            have_main_font = true;
            break;
        }
    }
    if (!have_main_font) {
        io.Fonts->AddFontDefault();
    }

    // Merged CJK fallback so Chinese/Japanese/Korean text (e.g. console and
    // log output) renders instead of showing '?'.
    ImFontConfig merge_config;
    merge_config.MergeMode = true;
    for (const char* candidates : { "C:/Windows/Fonts/msyh.ttc",
                                    "/System/Library/Fonts/PingFang.ttc" }) {
        if (std::filesystem::exists(candidates) &&
            io.Fonts->AddFontFromFileTTF(
                candidates, font_size, &merge_config)) {
            break;
        }
    }
}

// Keep the layout file independent of the working directory (running from
// Binaries/Release vs elsewhere used to silently lose the layout), and out of
// the way of test executables that used to pollute a shared cwd-level ini.
std::string MakeIniFilename()
{
    if (const char* override_path = std::getenv("RZ_IMGUI_INI")) {
        return override_path;
    }
    namespace fs = std::filesystem;
    std::string base;
    if (const char* local_appdata = std::getenv("LOCALAPPDATA")) {
        base = local_appdata;
    }
    else if (const char* home = std::getenv("HOME")) {
        base = home;
    }
    if (base.empty()) {
        return "imgui.ini";
    }
    fs::path dir =
        fs::path(base) / (std::getenv("LOCALAPPDATA") ? "Ruzino" : ".ruzino");
    std::error_code ec;
    fs::create_directories(dir, ec);
    return (dir / "imgui.ini").string();
}

}  // namespace

class DockingImguiRenderer final : public ImGui_Renderer {
    friend class Window;

   public:
    explicit DockingImguiRenderer(Window* window, DeviceManager* devManager)
        : window_(window),
          ImGui_Renderer(devManager)
    {
    }

    ~DockingImguiRenderer() override;

    bool JoystickButtonUpdate(int button, bool pressed) override;
    bool JoystickAxisUpdate(int axis, float value) override;
    bool KeyboardUpdate(int key, int scancode, int action, int mods) override;
    bool KeyboardCharInput(unsigned unicode, int mods) override;
    bool MousePosUpdate(double xpos, double ypos) override;
    bool MouseScrollUpdate(double xoffset, double yoffset) override;
    bool MouseButtonUpdate(int button, int action, int mods) override;
    void Animate(float elapsedTimeSeconds) override;
    void register_function_before_frame(
        const std::function<void(Window*)>& callback);
    void register_function_after_frame(
        const std::function<void(Window*)>& callback);
    void register_openable_widget(
        std::unique_ptr<IWidgetFactory>& widget_factory,
        const std::vector<std::string>& menu_item);

   private:
    void register_widget(std::unique_ptr<IWidget> widget);
    void register_panel(PanelDescriptor panel);
    void reload_panels();
    void queue_panel(const std::string& window_name);
    void process_pending_widgets();
    void drawMenuBar();
    void buildUI() override;

    std::vector<std::unique_ptr<IWidget>> widgets_;
    std::vector<std::unique_ptr<IWidget>> pending_widgets_;
    std::vector<PanelDescriptor> panels_;
    std::vector<std::string> pending_panels_;
    Window* window_;
    ImVec2 cursor_{};
    std::vector<std::function<void(Window*)>> callbacks_before_frame_;
    std::vector<std::function<void(Window*)>> callbacks_after_frame_;
    bool layout_reset_requested_ = false;

    struct MenuNode {
        std::unordered_map<std::string, std::unique_ptr<MenuNode>> children;
        std::unique_ptr<IWidgetFactory> widget_factory;

        void register_node(
            const std::vector<std::string>& path,
            std::unique_ptr<IWidgetFactory>& factory)
        {
            if (path.empty()) {
                widget_factory = std::move(factory);
                return;
            }

            auto& child = children[path.front()];
            if (!child) {
                child = std::make_unique<MenuNode>();
            }

            child->register_node(
                std::vector(path.begin() + 1, path.end()), factory);
        }
    };

    MenuNode menu_tree;

    void recursive_draw(MenuNode& node);
};

DockingImguiRenderer::~DockingImguiRenderer()
{
    callbacks_after_frame_.clear();

    // widgets_ should be cleared from the last to the first instead of using
    // widgets_.clear();

    for (auto it = widgets_.rbegin(); it != widgets_.rend(); ++it) {
        it->reset();
    }
}

bool DockingImguiRenderer::JoystickButtonUpdate(int button, bool pressed)
{
    for (auto&& widget : widgets_) {
        if (widget->JoystickButtonUpdate(button, pressed)) {
            return true;
        }
    }
    return ImGui_Renderer::JoystickButtonUpdate(button, pressed);
}

bool DockingImguiRenderer::JoystickAxisUpdate(int axis, float value)
{
    for (auto&& widget : widgets_) {
        if (widget->JoystickAxisUpdate(axis, value)) {
            return true;
        }
    }
    return ImGui_Renderer::JoystickAxisUpdate(axis, value);
}

bool DockingImguiRenderer::KeyboardUpdate(
    int key,
    int scancode,
    int action,
    int mods)
{
    const bool captured =
        ImGui_Renderer::KeyboardUpdate(key, scancode, action, mods);
    trace_key(key, action, mods, captured);
    auto* input = window_->get_input_state();
    const bool released = action == GLFW_RELEASE;
    if (input && released) {
        input->set_key(key, action);
    }

    bool handled = false;
    for (auto&& widget : widgets_) {
        if (widget->KeyboardUpdate(key, scancode, action, mods)) {
            handled = true;
            if (!released) {
                return true;
            }
        }
    }
    if (input && !captured && !released) {
        input->set_key(key, action);
    }
    return handled || captured;
}

bool DockingImguiRenderer::KeyboardCharInput(unsigned unicode, int mods)
{
    const bool captured = ImGui_Renderer::KeyboardCharInput(unicode, mods);
    for (auto&& widget : widgets_) {
        if (widget->KeyboardCharInput(unicode, mods)) {
            return true;
        }
    }
    return captured;
}

bool DockingImguiRenderer::MousePosUpdate(double xpos, double ypos)
{
    cursor_ = ImVec2(float(xpos), float(ypos));
    const bool captured = ImGui_Renderer::MousePosUpdate(xpos, ypos);
    for (auto&& widget : widgets_) {
        if (widget->MousePosUpdate(xpos, ypos)) {
            return true;
        }
    }
    return captured;
}

bool DockingImguiRenderer::MouseScrollUpdate(double xoffset, double yoffset)
{
    RZ_UI_EVENT("input.wheel", "dx={:.2f} dy={:.2f} panel={}",
                xoffset, yoffset, hovered_panel());
    const bool captured = ImGui_Renderer::MouseScrollUpdate(xoffset, yoffset);
    for (auto&& widget : widgets_) {
        if (widget->MouseScrollUpdate(xoffset, yoffset)) {
            return true;
        }
    }
    return captured;
}

bool DockingImguiRenderer::MouseButtonUpdate(int button, int action, int mods)
{
    const bool captured =
        ImGui_Renderer::MouseButtonUpdate(button, action, mods);
    RZ_UI_EVENT("input.mouse",
                "{} button={} x={:.0f} y={:.0f} mods={} hover_id={} panel={}",
                action == GLFW_PRESS ? "down" : "up", button, cursor_.x,
                cursor_.y, mods, ImGui::GetCurrentContext()->HoveredId,
                hovered_panel());
    auto* input = window_->get_input_state();
    const bool released = action == GLFW_RELEASE;
    if (input && released) {
        input->set_mouse_button(button, action);
    }

    bool handled = false;
    for (auto&& widget : widgets_) {
        if (widget->MouseButtonUpdate(button, action, mods)) {
            handled = true;
            if (!released) {
                return true;
            }
        }
    }
    if (input && !captured && !released) {
        input->set_mouse_button(button, action);
    }
    return handled || captured;
}

void DockingImguiRenderer::Animate(float elapsedTimeSeconds)
{
    for (auto&& widget : widgets_) {
        widget->Animate(elapsedTimeSeconds);
    }
    ImGui_Renderer::Animate(elapsedTimeSeconds);
    window_->elapsedTimeSeconds = elapsedTimeSeconds;
}

void DockingImguiRenderer::register_function_before_frame(
    const std::function<void(Window*)>& callback)
{
    callbacks_before_frame_.push_back(callback);
}

void DockingImguiRenderer::register_function_after_frame(
    const std::function<void(Window*)>& callback)
{
    callbacks_after_frame_.push_back(callback);
}

void DockingImguiRenderer::register_openable_widget(
    std::unique_ptr<IWidgetFactory>& widget_factory,
    const std::vector<std::string>& menu_item)
{
    menu_tree.register_node(menu_item, widget_factory);
}

void DockingImguiRenderer::register_widget(std::unique_ptr<IWidget> widget)
{
    if (!widget) {
        return;
    }

    widget->SetWindow(window_);

    // Queue everything. Replacing a same-name slot in place would run the
    // old widget's destructor re-entrantly inside another widget's BuildUI
    // (the material_editor_requested event registers from mid-draw); the
    // swap is applied at frame start instead, where pending widgets are
    // promoted.
    pending_widgets_.push_back(std::move(widget));
}

void DockingImguiRenderer::register_panel(PanelDescriptor panel)
{
    if (panel.window_name.empty() || !panel.create ||
        std::any_of(panels_.begin(), panels_.end(), [&](const auto& existing) {
            return existing.window_name == panel.window_name;
        })) {
        spdlog::warn(
            "Invalid or duplicate panel registration: {}", panel.window_name);
        return;
    }
    if (panel.open_by_default) {
        queue_panel(panel.window_name);
    }
    panels_.push_back(std::move(panel));
}

void DockingImguiRenderer::reload_panels()
{
    for (const auto& panel : panels_) {
        if (panel.recreate_on_reload) {
            auto* widget = window_->get_widget(panel.window_name);
            if (widget && widget->IsOpen()) {
                queue_panel(panel.window_name);
            }
        }
    }
}

void DockingImguiRenderer::queue_panel(const std::string& window_name)
{
    if (std::find(
            pending_panels_.begin(), pending_panels_.end(), window_name) ==
        pending_panels_.end()) {
        pending_panels_.push_back(window_name);
    }
}

void DockingImguiRenderer::drawMenuBar()
{
    if (ImGui::BeginMenuBar()) {
        // Route file commands throughout the editor, with focused tools
        // (such as the code editor's Save) taking priority.
        if (!ImGui::GetIO().WantTextInput) {
            if (ImGui::Shortcut(
                    ImGuiMod_Ctrl | ImGuiKey_O, ImGuiInputFlags_RouteGlobal)) {
                window_->trigger_menu_action("file_open");
            }
            if (ImGui::Shortcut(
                    ImGuiMod_Ctrl | ImGuiKey_S, ImGuiInputFlags_RouteGlobal)) {
                window_->trigger_menu_action("file_save");
            }
            if (ImGui::Shortcut(
                    ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_S,
                    ImGuiInputFlags_RouteGlobal)) {
                window_->trigger_menu_action("file_save_as");
            }
        }
        if (ImGui::BeginMenu("File")) {
            if (ImGui::MenuItem("Open", "Ctrl+O")) {
                window_->trigger_menu_action("file_open");
            }
            if (ImGui::MenuItem("Save", "Ctrl+S")) {
                window_->trigger_menu_action("file_save");
            }
            if (ImGui::MenuItem("Save As", "Ctrl+Shift+S")) {
                window_->trigger_menu_action("file_save_as");
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Exit", "Alt+F4")) {
                window_->close();
            }
            ImGui::EndMenu();
        }

        // Window menu: reset the layout, close alive panels, and open the
        // panels registered as factories under {"Window", ...}.
        if (ImGui::BeginMenu("Window")) {
            if (ImGui::MenuItem("Reset Layout")) {
                ui_trace::emit("ui.reset_layout");
                window_->request_layout_reset();
            }
            if (!panels_.empty()) {
                ImGui::Separator();
            }
            for (const auto& panel : panels_) {
                auto* widget = window_->get_widget(panel.window_name);
                const bool open = widget && widget->IsOpen();
                if (ImGui::MenuItem(panel.window_name.c_str(), nullptr, open)) {
                    RZ_UI_EVENT("ui.panel", "{} {}", open ? "close" : "open",
                                panel.window_name);
                    if (open) {
                        widget->RequestClose();
                    }
                    else {
                        queue_panel(panel.window_name);
                    }
                }
            }
            for (auto& widget : widgets_) {
                if (!widget || !widget->panel_window_name_.empty()) {
                    continue;
                }
                if (ImGui::MenuItem(
                        widget->WindowName().c_str(),
                        nullptr,
                        widget->IsOpen())) {
                    RZ_UI_EVENT("ui.panel", "close {}", widget->WindowName());
                    widget->RequestClose();
                }
            }
            const auto window_entries = menu_tree.children.find("Window");
            if (window_entries != menu_tree.children.end()) {
                ImGui::Separator();
                recursive_draw(*window_entries->second);
            }
            ImGui::EndMenu();
        }

        // Everything else registered by the app (e.g. "Tools"); the "Window"
        // subtree was already folded into the Window menu above.
        for (auto& [name, child] : menu_tree.children) {
            if (name == "Window") {
                continue;
            }
            if (ImGui::BeginMenu(name.c_str())) {
                recursive_draw(*child);
                ImGui::EndMenu();
            }
        }

        if (ui_trace::enabled())
            ImGui::TextColored(
                ImVec4(1.f, 0.55f, 0.25f, 1.f),
                "Recording UI   F8 mark   F9 stop");
        ImGui::EndMenuBar();
    }
}

void DockingImguiRenderer::process_pending_widgets()
{
    for (const auto& name : std::exchange(pending_panels_, {})) {
        auto panel =
            std::find_if(panels_.begin(), panels_.end(), [&](const auto& p) {
                return p.window_name == name;
            });
        auto create = panel->create;
        if (auto widget = create()) {
            widget->panel_window_name_ = name;
            register_widget(std::move(widget));
        }
    }

    // Replacement can destroy a widget, so apply it outside panel drawing.
    for (auto& widget : std::exchange(pending_widgets_, {})) {
        const auto name = widget->WindowName();
        auto existing =
            std::find_if(widgets_.begin(), widgets_.end(), [&](const auto& w) {
                return w->WindowName() == name;
            });
        if (existing != widgets_.end()) {
            *existing = std::move(widget);
        }
        else {
            widgets_.push_back(std::move(widget));
        }
    }
}

void DockingImguiRenderer::buildUI()
{
    process_pending_widgets();
    for (auto&& callback : callbacks_before_frame_) {
        callback(window_);
    }
    ImGuiWindowFlags window_flags = ImGuiWindowFlags_None;
    const ImGuiViewport* viewport = ImGui::GetMainViewport();

    ImGui::SetNextWindowPos(viewport->WorkPos);
    ImGui::SetNextWindowSize(viewport->WorkSize);
    ImGui::SetNextWindowViewport(viewport->ID);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    window_flags |= ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse |
                    ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove;
    window_flags |= ImGuiWindowFlags_MenuBar | ImGuiWindowFlags_NoNavFocus |
                    ImGuiWindowFlags_NoBackground;

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));

    ImGui::Begin(("DockSpace" + std::to_string(0)).c_str(), 0, window_flags);

    // Temporarily restore normal padding for menu bar
    ImGui::PopStyleVar(1);  // Pop the WindowPadding
    drawMenuBar();

    ImGui::PopStyleVar(2);
    ImGuiID dockspace_id = ImGui::GetID("MyDockSpace");

    // Apply the default layout when there is nothing saved for this dockspace
    // (fresh ini) or after an explicit reset; an existing ini layout wins.
    if (layout_reset_requested_ ||
        ImGui::DockBuilderGetNode(dockspace_id) == nullptr) {
        layout_reset_requested_ = false;
        BuildDefaultDockLayout(dockspace_id, viewport->WorkSize, panels_);
    }

    ImGui::DockSpace(
        dockspace_id,
        ImVec2(0.0f, 0.0f),
        ImGuiDockNodeFlags_PassthruCentralNode);
    for (auto& widget : widgets_) {
        if (!widget->IsOpen()) {
            continue;
        }

        if (widget->Begin()) {
            const auto panel = ui_trace::enabled() ? widget->WindowName()
                                                   : std::string{};
            ui_trace::Scope panel_time("ui.draw", 1000, panel.c_str());
            // Draw widget-specific menu bar if it has one
            if (widget->HasMenuBar()) {
                if (ImGui::BeginMenuBar()) {
                    widget->DrawMenuBar();
                    ImGui::EndMenuBar();
                }
            }

            if (widget->SizeChanged()) {
                RZ_UI_EVENT("ui.resize", "{}x{} panel={}", widget->Width(),
                            widget->Height(), panel);
                widget->BackBufferResized(widget->Width(), widget->Height(), 1);
            }

            widget->BuildUI();
            widget->SetStatus();
        }
        else {
            widget->is_focused = false;
        }

        widget->End();
    }

    std::erase_if(
        widgets_, [](const auto& widget) { return !widget->IsOpen(); });
    for (size_t i = 0; i < widgets_.size(); ++i) {
        const auto panel = ui_trace::enabled() ? widgets_[i]->WindowName()
                                               : std::string{};
        ui_trace::Scope callback_time("ui.callback", 1000, panel.c_str());
        widgets_[i]->CallBack();
    }

    ImGui::End();

    // Handle file dialogs - must be called after ImGui::End() but within the
    // frame
    auto file_dialog = IGFD::FileDialog::Instance();
    if (file_dialog->Display("OpenStageDialog")) {
        if (file_dialog->IsOk()) {
            std::string file_path = file_dialog->GetFilePathName();
            window_->events().emit("file_open_selected", file_path);
        }
        file_dialog->Close();
    }

    if (file_dialog->Display("SaveStageDialog")) {
        if (file_dialog->IsOk()) {
            std::string file_path = file_dialog->GetFilePathName();
            window_->events().emit("file_save_as_selected", file_path);
        }
        file_dialog->Close();
    }

    for (auto&& callback : callbacks_after_frame_) {
        callback(window_);
    }
}

void DockingImguiRenderer::recursive_draw(MenuNode& node)
{
    for (auto& [name, child] : node.children) {
        if (child->children.empty()) {
            if (ImGui::MenuItem(name.c_str())) {
                RZ_UI_EVENT("ui.menu", "{}", name);
                auto widget = child->widget_factory->Create(widgets_);
                register_widget(std::move(widget));
            }
        }
        else {
            if (ImGui::BeginMenu(name.c_str())) {
                recursive_draw(*child);
                ImGui::EndMenu();
            }
        }
    }
}

Window::Window()
{
    RHI::init(true);

    auto manager = RHI::internal::get_device_manager();
    imguiRenderPass = std::make_unique<DockingImguiRenderer>(this, manager);

    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
    io.ConfigWindowsMoveFromTitleBarOnly = true;

    // The ini must be pinned before the first frame, and the font must be
    // added before Init() runs.
    static std::string ini_filename = MakeIniFilename();
    io.IniFilename = ini_filename.c_str();

    float dpi_scale_x = 1.0f, dpi_scale_y = 1.0f;
    manager->GetDPIScaleInfo(dpi_scale_x, dpi_scale_y);
    SetupImGuiFontsAndStyle(dpi_scale_x);

    imguiRenderPass->Init(std::make_shared<ShaderFactory>());

    manager->AddRenderPassToBack(imguiRenderPass.get());
}

Window::~Window()
{
    auto manager = RHI::internal::get_device_manager();

    manager->RemoveRenderPass(imguiRenderPass.get());

    // Destroy imguiRenderPass first to release RHI resources
    imguiRenderPass.reset();

    // Then shutdown RHI (which no longer uses spdlog)
    RHI::shutdown();
}

float Window::get_elapsed_time()
{
    return elapsedTimeSeconds;
}

void Window::run()
{
    auto manager = RHI::internal::get_device_manager();
    manager->RunMessageLoop();
}

void Window::register_widget(std::unique_ptr<IWidget> unique)
{
    imguiRenderPass->register_widget(std::move(unique));
}

void Window::register_panel(PanelDescriptor panel)
{
    imguiRenderPass->register_panel(std::move(panel));
}

void Window::reload_panels()
{
    imguiRenderPass->reload_panels();
}

void Window::register_function_before_frame(
    const std::function<void(Window*)>& callback)
{
    imguiRenderPass->register_function_before_frame(callback);
}

void Window::register_function_after_frame(
    const std::function<void(Window*)>& callback)
{
    imguiRenderPass->register_function_after_frame(callback);
}

void Window::register_openable_widget(
    std::unique_ptr<IWidgetFactory> window_factory,
    const std::vector<std::string>& menu_item)
{
    imguiRenderPass->register_openable_widget(window_factory, menu_item);
}
IWidget* Window::get_widget(const std::string& unique_name) const
{
    for (auto& widget : imguiRenderPass->widgets_) {
        if (widget->WindowName() == unique_name) {
            return widget.get();
        }
    }
    return nullptr;
}

std::vector<IWidget*> Window::get_widgets() const
{
    std::vector<IWidget*> widgets;
    for (auto& widget : imguiRenderPass->widgets_) {
        widgets.push_back(widget.get());
    }
    return widgets;
}

void Window::close()
{
    auto manager = RHI::internal::get_device_manager();
    manager->RequestWindowClose();
}
int Window::get_size_x() const
{
    int x, y;
    imguiRenderPass->GetDeviceManager()->GetWindowDimensions(x, y);
    return x;
}
int Window::get_size_y() const
{
    int x, y;
    imguiRenderPass->GetDeviceManager()->GetWindowDimensions(x, y);
    return y;
}

void Window::SetFullscreen(bool enabled)
{
    auto manager = imguiRenderPass->GetDeviceManager();
    manager->SetFullscreen(enabled);
}

bool Window::IsFullscreen() const
{
    auto manager = imguiRenderPass->GetDeviceManager();
    if (!manager)
        return false;

    return manager->IsFullscreen();
}

void Window::SetMaximized(bool enabled)
{
    auto manager = imguiRenderPass->GetDeviceManager();
    manager->SetMaximized(enabled);
}

bool Window::IsMaximized() const
{
    auto manager = imguiRenderPass->GetDeviceManager();
    if (!manager)
        return false;

    return manager->IsMaximized();
}

void Window::register_menu_action(
    const std::string& action_name,
    std::function<void()> callback)
{
    menu_actions_[action_name] = callback;
}

void Window::trigger_menu_action(const std::string& action_name)
{
    RZ_UI_EVENT("ui.command", "{}", action_name);
    ui_trace::Scope command_time("ui.command_done", 0, action_name.c_str());
    auto it = menu_actions_.find(action_name);
    if (it != menu_actions_.end()) {
        it->second();
    }
}

void Window::request_layout_reset()
{
    imguiRenderPass->layout_reset_requested_ = true;
}

RUZINO_NAMESPACE_CLOSE_SCOPE
