#pragma once

#include <any>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

#include "GUI/api.h"
#include "events/event_bus.h"
#include "input/input_state.h"
#include "widget.h"
struct GLFWwindow;

RUZINO_NAMESPACE_OPEN_SCOPE

class DockingImguiRenderer;

// The window's event bus. The implementation moved to the module-independent
// events/event_bus.h so Stage and headless tools can own their own buses;
// this alias keeps every existing emit/subscribe call site unchanged.
using WindowEventSystem = EventBus;

enum class PanelDock { Floating, Center, LeftTop, LeftBottom, Bottom };

struct PanelDescriptor {
    // ImGui window name used for both lookup and layout persistence. New
    // panels may use "Display Title###stable_id".
    std::string window_name;
    std::function<std::unique_ptr<IWidget>()> create;
    PanelDock dock = PanelDock::Floating;
    bool open_by_default = true;
    bool recreate_on_reload = false;
};

// Represents a window in a GUI application, providing basic functionalities
// such as initialization and rendering.
class GUI_API Window {
   public:
    // Constructor that sets the window's title.
    explicit Window();

    virtual ~Window();

    // Enters the main rendering loop.
    float get_elapsed_time();
    void run();
    void register_widget(std::unique_ptr<IWidget> unique);
    void register_panel(PanelDescriptor panel);
    void reload_panels();

    void register_function_before_frame(
        const std::function<void(Window*)>& callback);
    void register_function_after_frame(
        const std::function<void(Window*)>& callback);

    void register_openable_widget(
        std::unique_ptr<IWidgetFactory> window_factory,
        const std::vector<std::string>& menu_item);
    IWidget* get_widget(const std::string& unique_name) const;
    std::vector<IWidget*> get_widgets() const;

    // Event system access
    WindowEventSystem& events()
    {
        return event_system_;
    }

    // Menu action callbacks
    void register_menu_action(
        const std::string& action_name,
        std::function<void()> callback);
    void trigger_menu_action(const std::string& action_name);

    // Rebuild the default dock layout on the next frame (Window menu →
    // Reset Layout).
    void request_layout_reset();

    void close();

    // Stage-owned gameplay snapshot. The window sends unconsumed presses
    // and always clears released keys and buttons.
    void set_input_state(input::InputState* state)
    {
        input_state_ = state;
    }
    input::InputState* get_input_state()
    {
        return input_state_;
    }

    int get_size_x() const;
    int get_size_y() const;

    virtual void SetFullscreen(bool enabled);
    [[nodiscard]] bool IsFullscreen() const;

    virtual void SetMaximized(bool enabled);
    [[nodiscard]] bool IsMaximized() const;

   protected:
    std::unique_ptr<DockingImguiRenderer> imguiRenderPass;
    float elapsedTimeSeconds = 0.0f;
    WindowEventSystem event_system_;
    std::unordered_map<std::string, std::function<void()>> menu_actions_;
    input::InputState* input_state_ = nullptr;
    friend class DockingImguiRenderer;
};

RUZINO_NAMESPACE_CLOSE_SCOPE
