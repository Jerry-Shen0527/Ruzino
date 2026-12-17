#define IMGUI_DEFINE_MATH_OPERATORS

#include "GUI/widget.h"

#include <atomic>

#include "RHI/DeviceManager/DeviceManager.h"
#include "imgui.h"
#include "imgui_internal.h"

RUZINO_NAMESPACE_OPEN_SCOPE

namespace {
// Construction-order serial, used as the window-id fallback for widgets
// without content to key on. Deterministic within a run (unlike a pointer),
// so names stay valid for register_widget dedup and don't pile up one new
// imgui.ini entry per session.
std::atomic<unsigned>& NextWidgetSerial()
{
    static std::atomic<unsigned> counter = 0;
    return counter;
}
}  // namespace

IWidget::IWidget()
{
    instance_serial_ = NextWidgetSerial()++;
    // window is assigned by register_widget; initialize it so a widget that
    // somehow misses that path reads nullptr instead of a garbage pointer
    // (widgets reopened from the Window menu used to hit this).
    window = nullptr;
    draw_list = nullptr;
}

bool IWidget::Begin()
{
    FirstUseEver();
    if (borderless()) {
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    }
    auto ret = ImGui::Begin(WindowName().c_str(), &is_open, GetWindowFlag());
    draw_list = ImGui::GetWindowDrawList();
    window_pos = ImGui::GetWindowPos();
    return ret;
}

void IWidget::End()
{
    ImGui::End();
    if (borderless()) {
        ImGui::PopStyleVar();
    }
}

bool IWidget::IsOpen()
{
    return is_open;
}

void IWidget::BackBufferResized(
    unsigned width,
    unsigned height,
    unsigned sampleCount)
{
}

bool IWidget::JoystickButtonUpdate(int button, bool pressed)
{
    return false;
}

bool IWidget::JoystickAxisUpdate(int axis, float value)
{
    return false;
}

bool IWidget::KeyboardUpdate(int key, int scancode, int action, int mods)
{
    return false;
}

bool IWidget::KeyboardCharInput(unsigned unicode, int mods)
{
    return false;
}

bool IWidget::MousePosUpdate(double xpos, double ypos)
{
    return false;
}

bool IWidget::MouseScrollUpdate(double xoffset, double yoffset)
{
    return false;
}

bool IWidget::MouseButtonUpdate(int button, int action, int mods)
{
    return false;
}

void IWidget::Animate(float elapsed_time_seconds)
{
}

IWidget::~IWidget()
{
    call_back_ = nullptr;
}

void IWidget::SetCallBack(
    const std::function<void(Window*, IWidget*)>& call_back)
{
    this->call_back_ = call_back;
}

void IWidget::CallBack()
{
    if (call_back_) {
        call_back_(window, this);
    }
}

unsigned IWidget::Width() const
{
    return width;
}

unsigned IWidget::Height() const
{
    return height;
}

void IWidget::FirstUseEver() const
{
    ImGui::SetNextWindowSize(ImVec2(width, height), ImGuiCond_FirstUseEver);
    // Cascade new windows instead of stacking them all on the same spot; the
    // serial is fixed per instance so the offset is stable from frame to
    // frame (FirstUseEver makes the call a no-op after the first one).
    const float offset = 40.0f + 28.0f * float(instance_serial_ % 12);
    ImGui::SetNextWindowPos(ImVec2(offset, offset), ImGuiCond_FirstUseEver);
}

const char* IWidget::GetWindowName()
{
    return "Widget";
}

std::string IWidget::GetWindowUniqueName()
{
    if (!unique_id_.empty()) {
        return std::string(GetWindowName()) + "##" + unique_id_;
    }
    return std::string(GetWindowName()) + "##" +
           std::to_string(instance_serial_);
}

std::string IWidget::WindowName()
{
    return panel_window_name_.empty() ? GetWindowUniqueName()
                                      : panel_window_name_;
}

ImGuiWindowFlags IWidget::GetWindowFlag()
{
    return ImGuiWindowFlags_None;
}

void IWidget::SetWindow(Window* window)
{
    this->window = window;
}

void IWidget::SetStatus()
{
    size_changed = false;
    is_focused = ImGui::IsWindowFocused(
        ImGuiFocusedFlags_ChildWindows | ImGuiFocusedFlags_NoPopupHierarchy);
    if (width != static_cast<unsigned>(ImGui::GetWindowWidth()) ||
        height != static_cast<unsigned>(ImGui::GetWindowHeight())) {
        size_changed = true;
        width = static_cast<unsigned>(ImGui::GetWindowWidth());
        height = static_cast<unsigned>(ImGui::GetWindowHeight());
    }
}

bool IWidget::SizeChanged()
{
    return size_changed;
}

void IWidget::SetNodeSystemDirty(bool dirty)
{
}

void IWidgetDrawable::DrawCircle(
    ImVec2 center,
    float radius,
    float thickness,
    ImColor color,
    int segments)
{
    // draw a circle in the window
    draw_list->AddCircle(
        center + window_pos, radius, color, segments, thickness);
}

void IWidgetDrawable::DrawLine(
    ImVec2 p1,
    ImVec2 p2,
    float thickness,
    ImColor color)
{
    // draw a line in the window
    draw_list->AddLine(p1 + window_pos, p2 + window_pos, color, thickness);
}

void IWidgetDrawable::DrawRect(
    ImVec2 p1,
    ImVec2 p2,
    float thickness,
    ImColor color)
{
    // draw a rectangle in the window
    draw_list->AddRect(
        p1 + window_pos, p2 + window_pos, color, 0, 0, thickness);
}

void IWidgetDrawable::DrawArc(
    ImVec2 center,
    float radius,
    float a_min,
    float a_max,
    float thickness,
    ImColor color,
    int segments)
{
    draw_list->PathArcTo(center + window_pos, radius, a_min, a_max, segments);
    draw_list->PathStroke(color, false, thickness);
}

void IWidgetDrawable::DrawFunction(
    const std::function<float(float)>& f,
    ImVec2 range,
    ImVec2 origin_pos)
{
    // draw a function in the window
    const float step = 2.f;
    ImVec2 p1 = ImVec2(range.x, -f(range.x)) + origin_pos;
    for (float x = range.x + step; x <= range.y; x += step) {
        ImVec2 p2 = ImVec2(x, -f(x)) + origin_pos;

        DrawLine(p1, p2);
        p1 = p2;
    }
}

RUZINO_NAMESPACE_CLOSE_SCOPE
