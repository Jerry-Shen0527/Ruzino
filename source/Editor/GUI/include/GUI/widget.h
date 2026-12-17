#pragma once

#include <functional>
#include <memory>
#include <string>

#include "GUI/api.h"
#include "imgui.h"

RUZINO_NAMESPACE_OPEN_SCOPE
class Window;

class GUI_API IWidget {
   public:
    IWidget();
    virtual ~IWidget();
    virtual bool BuildUI() = 0;
    virtual bool borderless()
    {
        return false;
    }

    // Content-based stable window id (e.g. a file or prim path). Widgets that
    // can have several simultaneous instances should set this so the window
    // name stays identical across sessions — that is what makes imgui.ini
    // restore their docking layout and what register_widget dedups on.
    // Without it the name falls back to a per-run instance serial.
    void set_unique_id(const std::string& id)
    {
        unique_id_ = id;
    }

    // Close the widget on the next frame (equivalent to clicking the X).
    void RequestClose()
    {
        is_open = false;
    }

    virtual void SetCallBack(const std::function<void(Window*, IWidget*)>&);

    void CallBack();

    // Editor metadata for session restoration
    virtual std::string get_associated_prim_path() const
    {
        return editor_prim_path_;
    }
    virtual std::string get_editor_type() const
    {
        return editor_type_;
    }
    void set_editor_info(const std::string& path, const std::string& type)
    {
        editor_prim_path_ = path;
        editor_type_ = type;
    }

    [[nodiscard]] unsigned Width() const;
    [[nodiscard]] unsigned Height() const;

   protected:
    /**
     * End() is called after every Begin(), including collapsed windows.
     */
    virtual void End();

    virtual bool IsOpen();

    virtual void
    BackBufferResized(unsigned width, unsigned height, unsigned sampleCount);
    virtual bool JoystickButtonUpdate(int button, bool pressed);
    virtual bool JoystickAxisUpdate(int axis, float value);
    virtual bool KeyboardUpdate(int key, int scancode, int action, int mods);
    virtual bool KeyboardCharInput(unsigned unicode, int mods);
    virtual bool MousePosUpdate(double xpos, double ypos);
    virtual bool MouseScrollUpdate(double xoffset, double yoffset);
    virtual bool MouseButtonUpdate(int button, int action, int mods);
    virtual void Animate(float elapsed_time_seconds);

    // Give a widget ability to create another widget.
    Window* window;
    std::function<void(Window*, IWidget*)> call_back_;
    ImDrawList* draw_list;
    ImVec2 window_pos;
    bool is_focused = false;

    // Stable window identity: unique_id_ when the widget has content to key
    // on, otherwise the construction serial (deterministic within a run, so
    // register_widget dedup keeps working; see GetWindowUniqueName).
    std::string unique_id_;
    unsigned instance_serial_ = 0;

    virtual void FirstUseEver() const;

    virtual const char* GetWindowName();
    virtual std::string GetWindowUniqueName();
    virtual ImGuiWindowFlags GetWindowFlag();

    unsigned width = 800;
    unsigned height = 600;

    bool size_changed = true;
    virtual bool Begin();
    virtual void SetNodeSystemDirty(bool dirty = true);

    // Menu bar support
    virtual bool HasMenuBar() const
    {
        return false;
    }
    virtual void DrawMenuBar()
    {
    }

   private:
    bool is_open = true;
    std::string panel_window_name_;
    std::string editor_prim_path_;
    std::string editor_type_;

    friend class Window;
    friend class DockingImguiRenderer;
    void SetWindow(Window* window);
    std::string WindowName();

    void SetStatus();
    bool SizeChanged();
};

class GUI_API IWidgetDrawable : public IWidget {
   public:
    void DrawCircle(
        ImVec2 center,
        float radius,
        float thickness = 3,
        ImColor color = ImColor(0.9f, 0.9f, 0.9f),
        int segments = 0);

    void DrawLine(
        ImVec2 p1,
        ImVec2 p2,
        float thickness = 3,
        ImColor color = ImColor(0.9f, 0.9f, 0.9f));

    void DrawRect(
        ImVec2 p1,
        ImVec2 p2,
        float thickness = 3,
        ImColor color = ImColor(0.9f, 0.9f, 0.9f));

    void DrawArc(
        ImVec2 center,
        float radius,
        float a_min,
        float a_max,
        float thickness = 3,
        ImColor color = ImColor(0.9f, 0.9f, 0.9f),
        int segments = 0);

    void DrawFunction(
        const std::function<float(float)>& f,
        ImVec2 range,
        ImVec2 origin_pos);
};

class IWidgetFactory {
   public:
    virtual ~IWidgetFactory() = default;

    // When the widget is created, it will be passed a list of other widgets to
    // interact with.
    virtual std::unique_ptr<IWidget> Create(
        const std::vector<std::unique_ptr<IWidget>>& others) = 0;
};

RUZINO_NAMESPACE_CLOSE_SCOPE
