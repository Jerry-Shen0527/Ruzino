file(GLOB test_sources ${CMAKE_CURRENT_SOURCE_DIR}/*.cpp)
list(REMOVE_ITEM test_sources "${CMAKE_CURRENT_SOURCE_DIR}/render_cli.cpp")

add_library(render_cli STATIC render_cli.cpp)
target_compile_definitions(render_cli PRIVATE NOMINMAX=1)
target_link_libraries(render_cli PRIVATE
    RHI geometry nodes_system rzpython stage stb_image usd_ms spdlog::spdlog
)

foreach(source ${test_sources})
    UCG_ADD_APP(
        SRC ${source}
        LIBS usdview_widget nodes_system GUI usd_ms nodes_ui_imgui geometry MCore stb_image OpenGL32
    )
endforeach()

foreach(cli IN ITEMS headless_render rz_render)
    target_link_libraries(${cli} PRIVATE render_cli)
    if(TARGET render_nodes)
        add_dependencies(${cli} render_nodes)
    endif()
endforeach()

if(pxr_FOUND)
    add_dependencies(Ruzino geometry_nodes)
endif()
add_dependencies(Ruzino basic_nodes)
# add back the renderer

# add_dependencies(Ruzino gl_based_render_nodes)
if(pxr_FOUND)
    add_dependencies(Ruzino RZFemBemNodes)
endif()
target_link_libraries(Ruzino PUBLIC rzpython)
target_link_libraries(rz_simulate PUBLIC rzpython)
target_link_libraries(py_importer PUBLIC rzpython)
