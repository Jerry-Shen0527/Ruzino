#include "render_cli.hpp"

int main(int argc, char* argv[])
{
    return run_render_cli(argc, argv, RenderCliMode::PreSimulated);
}
