#pragma once

enum class RenderCliMode { Headless, PreSimulated };

int run_render_cli(int argc, char* argv[], RenderCliMode mode);
