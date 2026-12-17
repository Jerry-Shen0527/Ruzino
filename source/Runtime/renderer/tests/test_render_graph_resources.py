"""Exercise real transient and persistent resources across frames and edits."""
import json

from renderer_test_support import _build_render_graph, _find_test_scene, _prepare_env


def _check_rhi_messages(capfd):
    out, err = capfd.readouterr()
    for message in ("[error] nvrhi:", "Resource leak detected", "D3D12 ERROR"):
        assert message not in out + err


def test_gamma_parameter_updates_preserve_bindings_and_alpha(capfd):
    import numpy as np

    root, binary_dir = _prepare_env()
    from hd_RUZINO_py import HydraRenderer
    import nodes_core_py as core

    # Both axes have a partial workgroup. Check the edge pixels too.
    renderer = HydraRenderer(str(_find_test_scene(root)), 33, 19)
    system = renderer.get_node_system()
    system.load_configuration(str(binary_dir / "render_nodes.json"))
    system.init()
    tree = system.get_node_tree()
    executor = system.get_node_tree_executor()
    source = tree.add_node("solid_color")
    rgba = (0.25, 0.5, 0.125, 0.75)
    for channel, value in zip("RGBA", rgba):
        source.get_input_socket(channel).set_default_value(value)
    gamma = tree.add_node("gamma_correction")
    present = tree.add_node("present_color")
    tree.add_link(source.get_output_socket("Color"), gamma.get_input_socket("Texture"))
    tree.add_link(gamma.get_output_socket("Corrected"), present.get_input_socket("Color"))
    executor.prepare_tree(tree, present)

    def render(value):
        executor.sync_node_from_external_storage(
            gamma.get_input_socket("Gamma"), core.to_meta_any(value)
        )
        renderer.render()

    def check(value, second_gamma=1.0):
        render(value)
        assert not gamma.execution_failed
        assert not present.execution_failed
        result = np.asarray(renderer.get_output_texture()).reshape(19, 33, 4)
        expected = np.power(rgba[:3], 1.0 / (value * second_gamma))
        np.testing.assert_allclose(
            result[..., :3], np.broadcast_to(expected, (19, 33, 3)), atol=2e-6
        )
        assert np.all(result[..., 3] == rgba[3])

    # On frame one Gamma leases the list just returned by solid_color.
    # Frame two establishes the separate scratch list used by the producer.
    check(1.0)
    check(1.0)
    before = renderer.get_resource_stats()
    for value in (2.0, 2.2, 0.5, 1.0):
        check(value)
    after = renderer.get_resource_stats()
    for key in ("bindings", "textures", "commands"):
        assert after[key]["misses"] == before[key]["misses"], (key, before[key], after[key])

    for invalid in (0.0, -1.0, float("nan"), float("inf")):
        render(invalid)
        assert gamma.execution_failed
        assert present.execution_failed
    check(2.0)

    # Two instances share the filter description but never their constants.
    tree.delete_link(next(e for e in tree.links if e.to_node.node_id == present.node_id))
    second = tree.add_node("gamma_correction")
    second.get_input_socket("Gamma").set_default_value(0.5)
    tree.add_link(gamma.get_output_socket("Corrected"), second.get_input_socket("Texture"))
    tree.add_link(second.get_output_socket("Corrected"), present.get_input_socket("Color"))
    executor.prepare_tree(tree, present)
    for value in (2.0, 1.0, 2.2):
        check(value, second_gamma=0.5)
        assert not second.execution_failed
    renderer.stop()
    del renderer
    _check_rhi_messages(capfd)


def test_history_commits_all_writers_together(capfd):
    import pytest

    root, binary_dir = _prepare_env()
    from hd_RUZINO_py import HydraRenderer

    renderer = HydraRenderer(str(_find_test_scene(root)), 33, 19)
    system = renderer.get_node_system()
    system.load_configuration(str(binary_dir / "render_nodes.json"))
    system.load_configuration(str(binary_dir / "basic_nodes.json"))
    system.init()
    tree = system.get_node_tree()
    current = tree.add_node("solid_color")
    red = current.get_input_socket("R")
    red.set_default_value(0.25)
    output = current.get_output_socket("Color")
    writer = tree.add_node("storage_in")
    tree.add_link(output, writer.get_input_socket("storage"))
    present = tree.add_node("present_color")
    color = present.get_input_socket("Color")
    tree.add_link(output, color)

    def frame():
        renderer.render()
        assert not present.execution_failed
        return renderer.get_output_texture()[0]

    assert frame() == 0.25
    tree.delete_link(next(e for e in tree.links if e.to_node.node_id == present.node_id))
    previous = tree.add_node("storage_out")
    tree.add_link(previous.get_output_socket("storage"), color)
    # A second writer with an unavailable source must also block the valid
    # writer. The original history must remain readable across retries.
    missing = tree.add_node("storage_out")
    missing.get_input_socket("Name").set_default_value("missing")
    other = tree.add_node("storage_in")
    other.get_input_socket("Name").set_default_value("other")
    tree.add_link(missing.get_output_socket("storage"), other.get_input_socket("storage"))
    red.set_default_value(0.5)
    for _ in range(3):
        assert frame() == 0.25
        assert other.execution_failed
        assert not previous.execution_failed
    tree.delete_node(other)
    tree.delete_node(missing)

    # Interrupt a valid frame after its new output has been produced. Only
    # the committed texture may remain checked out, even on repeated aborts.
    executor = system.get_node_tree_executor()
    executor.prepare_tree(tree, present)

    def interrupt(node, success, cached, elapsed_ms):
        if node.node_id == writer.node_id:
            assert success
            raise RuntimeError("interrupted before commit")

    for _ in range(2):
        with pytest.raises(RuntimeError, match="interrupted before commit"):
            executor.execute_observed(tree, interrupt)
        assert renderer.get_resource_stats()["textures"]["active"] == 1
    assert frame() == 0.25
    assert frame() == 0.5
    renderer.stop()
    del renderer
    _check_rhi_messages(capfd)


def test_gamma_pass_rebinds_after_graph_edits(capfd):
    root, binary_dir = _prepare_env()
    from hd_RUZINO_py import HydraRenderer
    import nodes_core_py as core

    renderer = HydraRenderer(str(_find_test_scene(root)), 64, 64)
    _build_render_graph(renderer, binary_dir)
    system = renderer.get_node_system()
    tree = system.get_node_tree()
    executor = system.get_node_tree_executor()
    present = next(n for n in tree.nodes if n.type_id == "present_color")
    link = next(edge for edge in tree.links if edge.to_node.node_id == present.node_id)
    source = link.from_node
    tree.delete_link(link)
    gamma = tree.add_node("gamma_correction")
    color = present.get_input_socket("Color")
    corrected = gamma.get_output_socket("Corrected")
    accumulated = source.get_output_socket("Accumulated")
    tree.add_link(accumulated, gamma.get_input_socket("Texture"))
    tree.add_link(corrected, color)

    def change_gamma(value):
        executor.prepare_tree(tree, present)
        executor.sync_node_from_external_storage(
            gamma.get_input_socket("Gamma"), core.to_meta_any(value)
        )

    for value in (1.0, 2.2, 1.0):
        change_gamma(value)
        for _ in range(2):
            renderer.render()
            assert not gamma.execution_failed
            assert not present.execution_failed
            assert max(renderer.get_output_texture()[0::4]) > 0.001

    # LPM and Gamma request identical transient textures. Swapping them each
    # frame still hits the texture pool, but rebuilds both sets of bindings.
    gamma_input = gamma.get_input_socket("Texture")
    tree.delete_link(next(e for e in tree.links if e.to_node.node_id == gamma.node_id))
    lpm = tree.add_node("lpm")
    tree.add_link(accumulated, lpm.get_input_socket("Input Color"))
    tree.add_link(lpm.get_output_socket("Output Color"), gamma_input)
    change_gamma(2.2)
    for _ in range(3):
        renderer.render()
    before = renderer.get_resource_stats()
    for _ in range(6):
        renderer.render()
        assert not lpm.execution_failed
        assert not gamma.execution_failed
        assert not present.execution_failed
    after = renderer.get_resource_stats()
    assert after["textures"]["hits"] >= before["textures"]["hits"] + 12
    assert after["textures"]["misses"] == before["textures"]["misses"]
    assert after["bindings"]["misses"] == before["bindings"]["misses"], (before, after)
    tree.delete_node(lpm)
    tree.add_link(accumulated, gamma_input)
    change_gamma(1.0)

    system.load_configuration(str(binary_dir / "basic_nodes.json"))

    raygen = next(n for n in tree.nodes if n.type_id == "node_render_ray_generation")
    buffer_writer = tree.add_node("storage_in")
    buffer_writer.get_input_socket("Name").set_default_value("ray_history")
    tree.add_link(raygen.get_output_socket("Rays"), buffer_writer.get_input_socket("storage"))

    def verify_history(output, change_parameter=False):
        import numpy as np

        writer = tree.add_node("storage_in")
        reader = tree.add_node("storage_out")
        tree.add_link(output, writer.get_input_socket("storage"))
        renderer.render()
        assert not writer.execution_failed
        assert not buffer_writer.execution_failed
        previous = np.asarray(renderer.get_output_texture())
        edge = next(e for e in tree.links if e.to_node.node_id == present.node_id)
        tree.delete_link(edge)
        tree.add_link(reader.get_output_socket("storage"), color)
        if change_parameter:
            change_gamma(2.2)
        renderer.render()
        assert not reader.execution_failed
        assert not present.execution_failed
        history = np.asarray(renderer.get_output_texture())
        np.testing.assert_array_equal(history, previous)
        renderer.render()
        if change_parameter:
            assert not np.array_equal(renderer.get_output_texture(), history)
        tree.delete_node(reader)
        tree.delete_node(writer)

    # The graph can transfer a transient output to history without a copy.
    verify_history(corrected, change_parameter=True)
    tree.delete_node(gamma)
    tree.add_link(accumulated, color)
    # Accumulate overwrites the same device texture on each dispatch.
    verify_history(accumulated)
    tree.delete_node(buffer_writer)

    # First-frame TAA has no previous texture. Seed it with a uniform color
    # and then change the input so the 15/16 history weight is observable.
    current = tree.add_node("solid_color")
    motion = tree.add_node("solid_color")
    for channel in ("R", "G", "B"):
        motion.get_input_socket(channel).set_default_value(0.0)
    current.get_input_socket("R").set_default_value(0.8)
    taa = tree.add_node("taa")
    reader = tree.add_node("storage_out")
    writer = tree.add_node("storage_in")
    tree.add_link(current.get_output_socket("Color"), taa.get_input_socket("Current Frame"))
    tree.add_link(motion.get_output_socket("Color"), taa.get_input_socket("Motion Vector"))
    tree.add_link(reader.get_output_socket("storage"), taa.get_input_socket("Previous Frame"))
    tree.add_link(taa.get_output_socket("Output Frame"), writer.get_input_socket("storage"))
    tree.add_link(taa.get_output_socket("Output Frame"), color)
    for value, expected in ((0.8, 0.8), (0.0, 0.75)):
        current.get_input_socket("R").set_default_value(value)
        renderer.render()
        assert not taa.execution_failed
        assert not writer.execution_failed
        assert not present.execution_failed
        assert abs(renderer.get_output_texture()[0] - expected) < 1e-5
    # With alternating history targets and identical passes, pool occupancy
    # must stabilize and the actual renderer must hit the binding cache.
    for _ in range(4):
        renderer.render()
    before = renderer.get_resource_stats()
    for _ in range(6):
        renderer.render()
        assert not taa.execution_failed
        assert not present.execution_failed
    after = renderer.get_resource_stats()
    report = binary_dir / "test_output" / "render_graph_resources" / "taa.json"
    report.parent.mkdir(exist_ok=True, parents=True)
    report.write_text(
        json.dumps({"frames": 6, "before": before, "after": after}, indent=2),
        encoding="utf-8",
    )
    for pool in ("textures", "buffers", "commands"):
        assert after[pool]["active"] == before[pool]["active"], (before, after)
        assert after[pool]["misses"] == before[pool]["misses"], (before, after)
        assert after[pool]["hits"] > before[pool]["hits"], (before, after)
    assert after["bindings"]["hits"] > before["bindings"]["hits"], (before, after)
    assert after["bindings"]["entries"] == before["bindings"]["entries"], (before, after)
    renderer.stop()
    del renderer
    _check_rhi_messages(capfd)
