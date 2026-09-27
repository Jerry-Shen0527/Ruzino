#pragma once

// GLFW-mirroring constants so the camera module has no GLFW dependency,
// following the same convention as the input module (input/input_state.h).
// The window layer passes raw GLFW codes through unchanged.

RUZINO_NAMESPACE_OPEN_SCOPE

namespace camera_keys {

// Actions (GLFW): release / press / repeat.
inline constexpr int kRelease = 0;
inline constexpr int kPress = 1;
inline constexpr int kRepeat = 2;

// Modifier bits (GLFW): shift.
inline constexpr int kModShift = 0x0001;

// Mouse buttons (GLFW): left / right / middle.
inline constexpr int kMouseLeft = 0;
inline constexpr int kMouseRight = 1;
inline constexpr int kMouseMiddle = 2;

// Keyboard (GLFW key codes).
inline constexpr int B = 66;
inline constexpr int Q = 81;
inline constexpr int E = 69;
inline constexpr int C = 67;
inline constexpr int W = 87;
inline constexpr int A = 65;
inline constexpr int S = 83;
inline constexpr int D = 68;
inline constexpr int Z = 90;
inline constexpr int Left = 263;
inline constexpr int Right = 262;
inline constexpr int Up = 265;
inline constexpr int Down = 264;
inline constexpr int LeftShift = 340;
inline constexpr int RightShift = 344;
inline constexpr int LeftControl = 341;
inline constexpr int RightControl = 345;

// Gamepad (GLFW): right stick axes + A/B buttons.
inline constexpr int GamepadAxisRightX = 2;
inline constexpr int GamepadAxisRightY = 3;
inline constexpr int GamepadButtonA = 0;
inline constexpr int GamepadButtonB = 1;

}  // namespace camera_keys

RUZINO_NAMESPACE_CLOSE_SCOPE
