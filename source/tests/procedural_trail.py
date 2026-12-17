"""Build the rainy trail entirely with Ruzino geometry nodes.

From Binaries/Release, run python313 ../../source/tests/procedural_trail.py
then render the exported scene with render_weather.py --trace --scene ...
"""
import argparse
import json
from pathlib import Path

from render_clouds import BIN, _build_scene, _look_at
from pxr import Gf, Sdf, Usd, UsdGeom, UsdShade
from ruzino_graph import RuzinoGraph
from ruzino_weather import animate_cloud, set_precipitation
import stage_py

OUT = BIN / "test_output" / "procedural_trail"


def new_graph():
    g = RuzinoGraph("Rain trail")
    for cfg in ("Plugins/TerrainGen_geometry_nodes.json",
                "Plugins/TreeGen_geometry_nodes.json", "geometry_nodes.json"):
        g.loadConfiguration(str(BIN / cfg))
    return g


def build(bend=2.5, seed=71, trees=320, solid_needles=False, resolution=257,
          adaptive=False, ecology=False, rainfall=.55, water_level=-.46):
    g = new_graph()
    layout = {}

    def node(kind, name, col, row, values=None, **links):
        n = g.createNode(kind, values, name=name)
        layout[f"node:{n.node_id}"] = {"location": {"x": 380*col, "y": 490*row}}
        for socket, (source, output) in links.items():
            g.addEdge(source, output, n, socket.replace("_", " "))
        return n

    def write(name, source, pin, col, row):
        node("write_usd", name, col, row, {"Sub Path": name}, Geometry=(source, pin))

    def formula(name, row, x, y, z, count, rows=1, wrap=False, **knobs):
        return node("geometry_formula", name, 0, row, {
            "Mode": "mesh" if rows > 1 else "curve", "U Count": count,
            "V Count": rows, "Wrap U": wrap, "X": x, "Y": y, "Z": z, **knobs})

    spine = formula("Trail centreline", 0, "a*(1-cos(b*u))", "0.09*sin(9*u)",
                    "8-c*u", 193, A=bend, B=8.0, C=50.0)
    guide = (spine, "Geometry")

    def array(name, row, shape, step, side=0., **options):
        return node("curve_array", name, 1, row, {
            "Spacing": step, "Side": side, **options},
            Curve=guide, Mesh=(shape, "Geometry"))

    # Cross section of a board, with a separately controlled bevel.
    plank = formula("Bevel section", 1, "(v-0.5)*a",
                    "if(i<2,0,if(i=2 or i=7,-b,if(i=3 or i=6,b-c,-c)))",
                    "if(i=0 or i>=5,-1,1)*if(i<2 or i=4 or i=5,.088,.093)",
                    8, 2, True, A=2.44, B=.006, C=.065)
    deck = array("Boards", 1, plank, .2, Start=.1, Seed=seed,
                 **{"Height Jitter": .003, "Roll Jitter": .32})
    write("Deck", deck, "Mesh", 2, 1)

    def lathe(name, row, profile, sides=16):
        # Piecewise conical frusta. The expressions live in the graph.
        def lookup(values):
            text = str(values[-1])
            for i in reversed(range(len(values)-1)):
                text = f"if(j={i},{values[i]},{text})"
            return text
        heights, radii = zip(*profile)
        radius = lookup(radii)
        return formula(name, row, radius+"*cos(tau*u)", lookup(heights),
                       "-"+radius+"*sin(tau*u)", sides, len(profile), True)

    post = lathe("Rail post", 2, [(-1.45,.082),(.91,.066),(.945,.083),(.965,.083)], 8)
    rail = formula("Handrail section", 3, ".069*cos(tau*u)", ".05*sin(tau*u)", "0", 32, wrap=True)
    cable = formula("Cable section", 4, ".008*cos(tau*u)", ".008*sin(tau*u)", "0", 6, wrap=True)
    pole = lathe("Lamp column", 5, [(-.75,.078),(.22,.078),(.28,.046),
                                     (1.82,.037),(1.9,.067),(1.97,.16),(2.012,.16)])
    hood = lathe("Rain cap", 6, [(2.37,.16),(2.401,.24),(2.43,.24),
                                 (2.55,.086),(2.58,.09),(2.595,.055),(2.68,.003)], 24)
    trim = lathe("Lantern trim", 9, [(2.016,.141),(2.039,.141),(2.045,.110),
                                     (2.314,.11),(2.323,.143),(2.342,.143)], 16)
    stud = lathe("Peg", 10, [(-.018,.011),(.003,.011),(.005,.007),(.0055,.001)], 8)
    glow = lathe("Frosted globe", 7, [(2.01,.107),(2.054,.127),(2.33,.131),(2.38,.112)], 16)
    cage = node("geometry_formula", "Lantern ribs", 0, 8, {
        "U Count": 2, "V Count": 6, "X": ".138*cos(tau*j/6)",
        "Y": "2.01+.37*u", "Z": "-.138*sin(tau*j/6)"})
    ribs = node("curve_to_mesh", "Cage", 1, 8,
                Curve=(cage, "Geometry"), Profile_Curve=(cable, "Geometry"))

    for side, tag, column in [(-1, "L", 3), (1, "R", 6)]:
        for index, (label, height, profile) in enumerate([
                ("Rail", .99, rail), ("Cable", .38, cable), ("Wire", .69, cable)]):
            offset = node("curve_array", tag+label, column, 2+index,
                          {"Side": 1.146*side, "Lift": height}, Curve=guide)
            swept = node("curve_to_mesh", tag+label+" sweep", column+1, 2+index,
                         Curve=(offset,"Offset Curve"), Profile_Curve=(profile,"Geometry"))
            write(label+tag, swept, "Mesh", column+2, 2+index)
        posts = node("curve_array", tag+" posts", column, 1,
                     {"Spacing": 2., "Side": side*1.146}, Curve=guide, Mesh=(post,"Geometry"))
        write("Post"+tag, posts, "Mesh", column+1, 1)
        for row, (name, mesh) in enumerate([
                ("Pole",pole),("Hood",hood),("Glow",glow),("Cage",ribs),("Trim",trim)], 5):
            lamps = node("curve_array", tag+name, column, row, {
                "Start": 6.25 if side<0 else 12.5, "Spacing": 12.5,
                "Side": side*1.267}, Curve=guide,
                Mesh=(mesh,"Mesh" if mesh is ribs else "Geometry"))
            write(name+tag, lamps, "Mesh", column+1, row)
        pegs = node("curve_array", tag+" pegs", column, 10, {
            "Start": .1, "Spacing": .2, "Side": side*1.03, "Seed": seed,
            "Height Jitter": .003, "Roll Jitter": .32},
            Curve=guide, Mesh=(stud, "Geometry"))
        write("Peg"+tag, pegs, "Mesh", column+1, 10)

    terrain = node("terrain_heightfield", "Ridge", 0, -2, {
        "Resolution": resolution, "Size": 100., "Height": 9., "Base Level": -4.15,
        "Seed": seed, "Frequency": 2.2, "Warp Strength": .24, "Ridge Blend": .4})
    bank = node("terrain_grade", "Riverbed", 1, -2,
                {"Half Width": 1.95, "Offset": -.89, "Falloff": 5.5},
                Height_Field=(terrain,"Height Field"), Curve=guide)
    water = formula("Ripple surface", -1, "44*(u-.5)",
                    "a+.002*sin(91*x)*sin(79*y)+.001*r", "10-54*v", 192, 256, A=water_level)
    write("Water", water, "Geometry", 1, -1)
    ground = bank
    if ecology:
        ground = node("terrain_habitat", "Habitat", 2, -2, {
            "Bank Height": .85, "Patch Size": 4.2, "Rainfall": rainfall, "Seed": seed},
            Height_Field=(ground, "Height Field"), Water=(water, "Geometry"))
    if adaptive:
        ground = node("terrain_adaptive_mesh", "Bank detail", 3, -3, {
            "Detail": .47, "Sag Tolerance": .085, "Focus X": .31,
            "Focus Z": 6.35, "Focus Radius": 10.},
            Height_Field=(ground, "Height Field"))
    write("Ground", ground, "Height Field", 4, -3)

    # Habitat -> adult cohorts -> projected crown cover -> regeneration.
    # All dependencies are Geometry links, including the river surface.
    habitat = ground
    yaw = {"Yaw Seed": seed} if ecology else {}
    # Keep roots off triangles that straddle the edge of the water mesh.
    # Inside its footprint, clearance still follows the rippled waterline.
    stable = "(water_coverage<.00001 or water_coverage>.99999)"

    def populate(name, row, rule, distance, density, low, high, salt, align=False, col=0):
        return node("terrain_population", name, col, row, {
            "Rule": rule, "Density": density, "Min Distance": distance,
            "Scale Min": low, "Scale Max": high, "Seed": seed+salt,
            "Align to Normal": align}, Height_Field=(habitat, "Height Field"))

    for band, (count, lo, hi, spacing, h, radius, detail) in enumerate([
            (max(1,trees//4), 3.75, 7., 1.85, 15., 1.94, 2),
            (trees, 7.1, 100., 2.15, 19., 2.98, 1),
            (max(1,trees//2), 2.55, 6., .81, 1.42, .78, 1)]):
        row = -2-2*band
        if ecology:
            if band < 2:
                zone = ("path_distance>3.55 and path_distance<7" if band == 0 else
                        "path_distance>=7 and canopy<.55")
                rule = (f"if({zone} and {stable} and clearance>.08 and slope<60,"
                        "(.43+.57*patch)*(1-.5*moisture),0)")
                scatter = populate(f"Stand {band}", -2, rule, spacing,
                                   (.87 if band == 0 else .34)*trees/320, .62, 1.35, band, col=2*band)
                habitat = node("terrain_influence", f"Crown cover {band}", 1+band*2, -2,
                               {"Radius": radius*1.26, "Strength": .93},
                               Height_Field=(habitat,"Height Field"), Points=(scatter,"Points"))
            else:
                scatter = populate("Stand 2", row, f"if({stable} and path_distance>2.55 and "
                                   "path_distance<7.4 and clearance>.03 and slope<54,"
                                   "(.18+.82*patch)*(1-.92*canopy)*(.6+moisture),0)",
                                   .73, .73, .32, 1.15, band)
        else:
            scatter = node("terrain_scatter_points", f"Stand {band}", 3, row, {
                "Mask Field": "path_distance", "Mask Min": lo, "Mask Max": hi,
                "Min Distance": spacing, "Count": count, "Seed": seed+band,
                "Slope Max": 66., "Scale Min": .62, "Scale Max": 1.35},
                Height_Field=(bank,"Height Field"))
        tree = node("tree_conifer", f"Spruce {band}", 4, row, {
            "Height": h, "Crown Radius": radius, "Seed": seed+band*11,
            "Whorls": 15 if band<2 else 7, "Detail": detail,
            "Solid Needles": solid_needles and band == 0,
            "Crown Base": .103, "Droop": .46})
        for j,part in enumerate(["Branch","Leaf"]):
            instance = node("instance_on_points", part+str(band), 5, row-j, {
                "Y-up": True, "Use Width as Scale": True, **yaw},
                Geometry=(tree,part+" Mesh"), Points=(scatter,"Points"))
            write(part+str(band), instance, "Geometry", 6, row-j)
    if ecology:
        for i, (name, rule, spacing, density, height, radius, width, blades, pairs) in enumerate([
                ("Fern", "if(clearance>.01 and slope<59 and path_distance<7.4,"
                 "moisture*(.12+1.8*canopy)*(.3+patch),0)", .32, 1.6, .58, .58, .039, 9, 11),
                ("Sedge", "if(clearance>-.15 and path_distance>2 and path_distance<7.4 "
                 "and slope<62,shore*(1-.76*canopy)*(.25+1.5*patch),0)",
                 .19, 1.5, .74, .32, .022, 29, 0),
                ("Tuft", "if(clearance>-.04 and path_distance<7.4 and slope<65,"
                 "(.15+moisture)*(1-.67*canopy)*(1.2-patch),0)",
                 .16, 1.2, .23, .22, .017, 18, 0)]):
            row = -2-2*i
            points = populate(name+" sites", row, rule, spacing, density, .43, 1.39,
                              23+i, align=name=="Tuft")
            plant = node("plant_rosette", name+" shape", 0, row-1, {
                "Height": height, "Radius": radius, "Width": width, "Fronds": blades,
                "Leaflets": pairs, "Seed": seed+i})
            instances = node("instance_on_points", name+" instances", 1, row, {
                "Y-up": True, "Use Width as Scale": True, **yaw},
                Geometry=(plant, "Mesh"), Points=(points, "Points"))
            write(name, instances, "Geometry", 2, row)
    return dict(json.loads(g.serialize()), nodes=layout,
                labels={str(n.node_id): n.ui_name for n in g.nodes})


def cook(graph):
    # Rebuild from serialized defaults, so the exported JSON is always the
    # actual input to this cook. All write_usd sinks run in one graph pass.
    g = new_graph()
    g.deserialize(json.dumps(graph))
    stage = _build_scene("cumulus")
    root = UsdGeom.Xform.Define(stage, "/Trail").GetPrim()
    root.CreateAttribute("node_json", Sdf.ValueTypeNames.String).Set(json.dumps(graph))
    payload = stage_py.create_payload_from_pxr_stage(stage, "/Trail")
    payload.is_modifier_mode = True
    stage_py.set_payload_modifier_paths(payload, "/Trail", "/Trail")
    g.setGlobalParams(payload)
    g.prepare_and_execute()
    for n in g.nodes:
        if n.execution_failed or n.missing_input:
            raise RuntimeError(f"{n.type_id} #{n.node_id} failed")
    # write_usd uses the session layer. Promote the cooked specs into
    # the snapshot by copying authored data, never rebuilding vertex arrays.
    source = stage.GetSessionLayer()
    target = stage.GetRootLayer()
    sinks = [n for n in graph["nodes_info"].values() if n["id_name"] == "write_usd"]
    for sink in sinks:
        sockets = [graph["sockets_info"][str(k)] for k in sink["inputs"].values()]
        name = next(s["value"] for s in sockets if s["identifier"] == "Sub Path")
        path = root.GetPath().AppendChild(name)
        if not source.GetPrimAtPath(path) or not Sdf.CopySpec(source, path, target, path):
            raise RuntimeError(f"Missing geometry {path}")
        spec = target.GetPrimAtPath(path)
        spec.specifier = Sdf.SpecifierDef
        for child in spec.nameChildren.values():
            child.specifier = Sdf.SpecifierDef
    source.Clear()
    return stage


def partition(graph):
    """Compile the editable recipe into native per-prim graphs.

    Cut only Geometry edges. CPU-side Geometry retains arbitrary named fields,
    including the grade mask and per-spray cutout tag.
    """
    nodes, pins = graph["nodes_info"], graph["sockets_info"]
    owners = {pin: node for node, n in nodes.items()
              for direction in ("inputs", "outputs") for pin in n[direction].values()}
    links = [(e["StartPinID"], e["EndPinID"]) for e in graph["links_info"].values()]
    groups = {}
    props = {}
    for key, n in nodes.items():
        props[key] = {pins[str(k)]["identifier"]: pins[str(k)]["value"]
                      for k in n["inputs"].values() if "value" in pins[str(k)]}
        label = graph["labels"][key]
        if label == "Trail centreline":
            groups[key] = "Guide"
        elif n["id_name"] == "tree_conifer":
            groups[key] = "Trees" + label.split()[-1]
        elif label == "Ripple surface":
            groups[key] = "River"
        elif label in ("Stand 0", "Stand 1", "Crown cover 0", "Crown cover 1") and n["id_name"] in (
                "terrain_population", "terrain_influence"):
            groups[key] = "Canopy"
        elif label in ("Riverbed", "Habitat", "Bank detail"):
            groups[key] = "Terrain"
        elif label == "Cable section":
            groups[key] = "Profiles"
        elif n["id_name"] == "write_usd":
            name = props[key]["Sub Path"]
            if name.startswith(("Leaf", "Branch")):
                group = "Forest"
            elif name in ("Fern", "Sedge", "Tuft"):
                group = "Understory"
            elif name.startswith(("Pole", "Hood", "Glow", "Cage", "Trim")):
                group = "Lanterns"
            elif name.startswith(("Peg", "Deck")):
                group = "Boardwalk"
            elif name in ("Ground", "Water"):
                group = "Terrain" if name == "Ground" else "River"
            else:
                group = "Railings"
            groups[key] = group
    # Unassigned shapes belong to their first downstream consumer.
    while len(groups) < len(nodes):
        before = len(groups)
        for a, b in links:
            if owners[b] in groups:
                groups.setdefault(owners[a], groups[owners[b]])
        if len(groups) == before:
            raise ValueError("Disconnected node in the trail recipe")
    graphs = {name: new_graph() for name in sorted(set(groups.values()))}
    locations = {name: {} for name in graphs}
    handles, published, imported = {}, set(), {}

    def place(group, kind, name, values, x, y):
        n = graphs[group].createNode(kind, values, name=name)
        locations[group][f"node:{n.node_id}"] = {"location": {"x": x, "y": y}}
        return n

    for key, n in nodes.items():
        xy = graph["nodes"]["node:"+key]["location"]
        handles[key] = place(groups[key], n["id_name"], graph["labels"][key],
                             props[key], xy["x"], xy["y"])
    # Keep publication ports outside each graph's own layout. A forked
    # output can feed both a local influence and a second graph.
    right = {name: max(item["location"]["x"] for item in slots.values()) + 420
             for name,slots in locations.items()}
    published_rows = dict.fromkeys(graphs, 0)
    for a, b in links:
        src, dst = owners[a], owners[b]
        origin, target = groups[src], groups[dst]
        source, pin = handles[src], pins[str(a)]["identifier"]
        if origin != target:
            port = graph["labels"][src] + " / " + pin
            if a not in published:
                endpoint = place(origin, "publish_geometry", port, {"Port": port},
                                 right[origin], published_rows[origin]*240)
                published_rows[origin] += 1
                graphs[origin].addEdge(source, pin, endpoint, "Geometry")
                published.add(a)
            if (target, a) not in imported:
                row = sum(g == target for g, _ in imported)
                imported[target, a] = place(target, "object_info", port,
                    {"Prim Path": "/Trail/"+origin, "Port": port}, -420, row*240)
            source, pin = imported[target, a], "Geometry"
        graphs[target].addEdge(source, pin, handles[dst], pins[str(b)]["identifier"])
    return {name: dict(json.loads(g.serialize()), nodes=locations[name],
                       labels={str(n.node_id): n.ui_name for n in g.nodes})
            for name, g in graphs.items()}


def graph_stage(parts, out):
    # No baked geometry exists when the Stage is first ticked.
    scene = _build_scene("cumulus")
    UsdGeom.Xform.Define(scene, "/Trail")
    for name, graph in parts.items():
        root = UsdGeom.Xform.Define(scene, "/Trail/"+name).GetPrim()
        root.CreateAttribute("node_json", Sdf.ValueTypeNames.String).Set(json.dumps(graph))
        root.CreateAttribute("graph:static", Sdf.ValueTypeNames.Bool).Set(True)
        root.CreateAttribute("Animatable", Sdf.ValueTypeNames.Bool).Set(True)
    path = (out/"graphs.usdc").resolve()
    scene.GetRootLayer().Export(str(path))
    driver = stage_py.Stage(str(path))
    driver.save_on_destruct = False
    driver.get_pxr_stage().GetSessionLayer().Clear()
    driver.tick(1./60)
    for name in parts:
        error = driver.graph_cook_error("/Trail/"+name)
        if error or not driver.graph_cook_count("/Trail/"+name):
            raise RuntimeError(f"{name} failed to cook: {error}")
    return driver


def cook_parts(graph, out):
    parts = partition(graph)
    folder = out/"graphs"
    folder.mkdir(parents=True, exist_ok=True)
    for name, value in parts.items():
        (folder/(name+".json")).write_text(json.dumps(value, indent=2), encoding="utf8")
    driver = graph_stage(parts, out)
    live = driver.get_pxr_stage()
    scene = Usd.Stage.CreateInMemory()
    scene.GetRootLayer().TransferContent(live.GetRootLayer())
    src, dst = live.GetSessionLayer(), scene.GetRootLayer()
    for name, part in parts.items():
        for node in part["nodes_info"].values():
            if node["id_name"] != "write_usd":
                continue
            pins = (part["sockets_info"][str(k)] for k in node["inputs"].values())
            child = next(p["value"] for p in pins if p["identifier"] == "Sub Path")
            path = Sdf.Path(f"/Trail/{name}/{child}")
            if not src.GetPrimAtPath(path) or not Sdf.CopySpec(src, path, dst, path):
                raise RuntimeError(f"Graph did not produce {path}")
            spec = dst.GetPrimAtPath(path)
            spec.specifier = Sdf.SpecifierDef
            for prototype in spec.nameChildren.values():
                prototype.specifier = Sdf.SpecifierDef
    print("Static graphs", {k: len(v["nodes_info"]) for k,v in parts.items()})
    return scene


def shade(stage):
    colors = {
        "Fern": ((.076,.208,.044),.52), "Sedge": ((.217,.253,.063),.55),
        "Tuft": ((.24,.157,.049),.69),
        "Deck": ((.13,.06,.03),.22), "Rail": ((.14,.073,.044),.24),
        "Post": ((.093,.046,.023),.43), "Ground": ((.041,.064,.03),.9),
        "Branch": ((.082,.046,.027),.88), "Leaf": ((.032,.11,.064),.62),
        "Water": ((.011,.029,.038),.074), "Glow": ((.32,.22,.12),.42),
        "Trim": ((.34,.138,.035),.24), "Metal": ((.035,.033,.027),.32)}
    materials = {}
    for name, (color,rough) in colors.items():
        path = "/Looks/"+name
        mat = UsdShade.Material.Define(stage, path)
        shader = UsdShade.Shader.Define(stage, path+"/Surface")
        shader.CreateIdAttr("UsdPreviewSurface")
        shader.CreateInput("diffuseColor", Sdf.ValueTypeNames.Color3f).Set(Gf.Vec3f(*color))
        shader.CreateInput("roughness", Sdf.ValueTypeNames.Float).Set(rough)
        if name == "Glow":
            shader.CreateInput("emissiveColor", Sdf.ValueTypeNames.Color3f).Set(Gf.Vec3f(18,8.55,3.2))
        if name in ("Deck", "Leaf"):
            path = "wet_timber" if name == "Deck" else "spruce"
            mat.GetPrim().CreateAttribute("config:shader_path", Sdf.ValueTypeNames.String).Set(
                "callables/"+path+".slang")
        mat.CreateSurfaceOutput().ConnectToSource(shader.ConnectableAPI(),"surface")
        materials[name] = mat
    root = stage.GetPrimAtPath("/Trail")
    outputs = [child for group in root.GetChildren() for child in
               (group.GetChildren() if group.IsA(UsdGeom.Xform) else [group])]
    for prim in outputs:
        mesh = prim.GetChild("Prototype") if prim.IsA(UsdGeom.PointInstancer) else prim
        if not mesh.IsA(UsdGeom.Mesh):
            raise ValueError(str(prim.GetPath()))
        name = next((key for key in materials if prim.GetName().startswith(key)), "Metal")
        UsdGeom.Mesh(mesh).CreateSubdivisionSchemeAttr().Set("none")
        UsdGeom.Mesh(mesh).CreateDoubleSidedAttr().Set(True)
        UsdShade.MaterialBindingAPI.Apply(mesh).Bind(materials[name])


def environment(stage, dawn=False):
    layer = stage.GetPrimAtPath("/CloudLayer")
    animate_cloud(layer, start=0, end=10, seconds=10, wind=(1.5,0,-.1))
    set_precipitation(layer, rain=0. if dawn else .79, fog_density=.026 if dawn else .038,
                      fog_height=10, fog_albedo=.95, fog_g=.47, fog_variation=.62)
    for key,value in dict(boundsMin=Gf.Vec3f(-220,43,-220), boundsMax=Gf.Vec3f(220,88,220),
                          densityScale=.028, coverage=.15, phaseG=.65).items():
        layer.GetAttribute("primvars:"+key).Set(value)
    sky = stage.GetPrimAtPath("/Sky")
    sky.RemoveProperty("inputs:shader_path")
    sky.GetAttribute("inputs:intensity").Set(1.05 if dawn else .39)
    sky.GetAttribute("inputs:color").Set(Gf.Vec3f(.57,.71,.83) if dawn else Gf.Vec3f(.31,.52,.74))
    sun = stage.GetPrimAtPath("/Sun")
    sun.GetAttribute("inputs:intensity").Set(9.5 if dawn else .65)
    sun.GetAttribute("inputs:color").Set(Gf.Vec3f(1,.68,.36) if dawn else Gf.Vec3f(.38,.69,.88))
    sun.GetAttribute("xformOp:transform").Set(Gf.Matrix4d().SetRotate(
        Gf.Rotation(Gf.Vec3d.ZAxis(), Gf.Vec3d(.55,.49,-.92).GetNormalized())))
    cam = stage.GetPrimAtPath("/Camera")
    pose = (_look_at((-1.45,3.36,5.86),(3.48,1.22,-6.8)) if dawn else
            _look_at((.31,1.54,6.35),(3.4,1.62,-8)))
    cam.GetAttribute("xformOp:transform").Set(pose)
    for k,v in dict(horizontalAperture=.36,verticalAperture=.2025,focalLength=.30,
                    fStop=2.8,focusDistance=4.5).items():
        cam.GetAttribute(k).Set(v)


def shore_camera(stage):
    environment(stage, True)
    overlook_camera(stage)
    cam = stage.GetPrimAtPath("/Camera")
    cam.GetAttribute("xformOp:transform").Set(
        _look_at((2.21,.28,6.15), (4.2,.08,1.2)))
    for k,v in dict(focalLength=.28, fStop=3.5, focusDistance=3.85).items():
        cam.GetAttribute(k).Set(v)
    stage.GetAttributeAtPath("/Sky.inputs:intensity").Set(.85)
    stage.GetAttributeAtPath("/Sky.inputs:color").Set(Gf.Vec3f(.52,.73,1.))
    stage.GetAttributeAtPath("/Sun.inputs:intensity").Set(2.4)
    stage.GetAttributeAtPath("/Sun.xformOp:transform").Set(Gf.Matrix4d().SetRotate(
        Gf.Rotation(Gf.Vec3d.ZAxis(), Gf.Vec3d(-.62,.56,-.42).GetNormalized())))


def detail_camera(stage):
    # Close-up of the hanging branch at the left bank in the seed-71 layout.
    stage.GetAttributeAtPath("/Sky.inputs:intensity").Set(2.32)
    stage.GetAttributeAtPath("/Sky.inputs:color").Set(Gf.Vec3f(.68,.78,.94))
    stage.GetAttributeAtPath("/Sun.inputs:intensity").Set(7.2)
    stage.GetAttributeAtPath("/Sun.inputs:color").Set(Gf.Vec3f(1,.77,.49))
    cam = stage.GetPrimAtPath("/Camera")
    pose = _look_at((-1.75,1.81,3.08),(-2.21,1.58,2.38))
    cam.GetAttribute("xformOp:transform").Set(pose)
    for k,v in dict(focalLength=.41, fStop=4., focusDistance=.84).items():
        cam.GetAttribute(k).Set(v)


def macro_camera(stage):
    # Seed 71, 513 samples across the terrain. Focus on a single near spray.
    cam = stage.GetPrimAtPath("/Camera")
    cam.GetAttribute("xformOp:transform").Set(
        _look_at((-2.342,1.725,2.678), (-2.205,1.575,2.425)))
    for key, value in dict(focalLength=.71, fStop=8., focusDistance=.325).items():
        cam.GetAttribute(key).Set(value)
    stage.GetAttributeAtPath("/Sky.inputs:intensity").Set(.84)
    stage.GetAttributeAtPath("/Sun.inputs:intensity").Set(3.25)
    stage.GetAttributeAtPath("/Sun.inputs:color").Set(Gf.Vec3f(1.,.77,.47))
    set_precipitation(stage.GetPrimAtPath("/CloudLayer"), rain=0.,
                      fog_density=.009, fog_height=13, fog_albedo=.79,
                      fog_g=.28, fog_variation=.48)


def overlook_camera(stage):
    cam = stage.GetPrimAtPath("/Camera")
    cam.GetAttribute("xformOp:transform").Set(
        _look_at((-.75,7.2,9.8), (2.95,.55,-3.4)))
    for key, value in dict(focalLength=.32, fStop=8., focusDistance=13.).items():
        cam.GetAttribute(key).Set(value)
    stage.GetAttributeAtPath("/Sun.inputs:intensity").Set(2.2)
    stage.GetAttributeAtPath("/Sun.inputs:color").Set(Gf.Vec3f(1.,.77,.47))
    stage.GetAttributeAtPath("/Sky.inputs:intensity").Set(.74)
    set_precipitation(stage.GetPrimAtPath("/CloudLayer"), rain=0.,
                      fog_density=.018, fog_height=13, fog_albedo=.79,
                      fog_g=.28, fog_variation=.48)


def terrain_study(stage):
    # Isolate the same adaptive mesh for checking silhouettes and tile seams.
    view = Usd.Stage.CreateInMemory()
    for path in ("/Looks", "/Sky", "/Sun", "/Camera", "/CloudLayer"):
        Sdf.CopySpec(stage.GetRootLayer(), path, view.GetRootLayer(), path)
    for src, dst in (("/Trail/Terrain/Ground", "/Ground"), ("/Trail/River/Water", "/Water")):
        Sdf.CopySpec(stage.GetRootLayer(), src, view.GetRootLayer(), dst)
    UsdGeom.Xformable(view.GetPrimAtPath("/Ground")).AddScaleOp(opSuffix="relief").Set(
        Gf.Vec3f(1., 3.4, 1.))
    UsdGeom.Xformable(view.GetPrimAtPath("/Water")).AddScaleOp(opSuffix="extent").Set(
        Gf.Vec3f(2.4, 1., 4.))
    cam = view.GetPrimAtPath("/Camera")
    cam.GetAttribute("xformOp:transform").Set(_look_at((12.,9.8,17.), (3.,.5,-10.)))
    for key, value in dict(focalLength=.42, fStop=11., focusDistance=24.).items():
        cam.GetAttribute(key).Set(value)
    view.GetAttributeAtPath("/Sun.inputs:intensity").Set(4.8)
    view.GetAttributeAtPath("/Sun.inputs:color").Set(Gf.Vec3f(1., .66, .36))
    view.GetAttributeAtPath("/Sun.xformOp:transform").Set(Gf.Matrix4d().SetRotate(
        Gf.Rotation(Gf.Vec3d.ZAxis(), Gf.Vec3d(.49,.32,-.93).GetNormalized())))
    view.GetAttributeAtPath("/Sky.inputs:intensity").Set(.65)
    view.GetAttributeAtPath("/Looks/Ground/Surface.inputs:diffuseColor").Set(
        Gf.Vec3f(.16, .15, .105))
    set_precipitation(view.GetPrimAtPath("/CloudLayer"), rain=0.,
                      fog_density=.006, fog_height=14, fog_albedo=.8,
                      fog_g=.2, fog_variation=.54)
    return view


def dependency_diagram(parts):
    """Render links from actual Object Info inputs, with a readable trail layout."""
    coords = {"Guide": (18, 38), "Profiles": (18, 131), "River": (548, 15),
              "Boardwalk": (283, 15), "Railings": (283, 72), "Lanterns": (283, 129),
              "Terrain": (283, 186), "Trees0": (283, 243), "Trees1": (283, 300),
              "Trees2": (283, 357), "Forest": (548, 269)}
    if "Canopy" in parts:
        coords.update(River=(18,210), Canopy=(548,186), Forest=(810,294),
                      Understory=(810,144))
    if set(coords) != set(parts):
        return ""
    width = max(x for x,y in coords.values()) + 204
    lines = [f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {width} 418" '
             'role="img" aria-label="Trail graph dependencies">',
             f'<rect width="{width}" height="418" rx="8" fill="#102024"/>',
             '<defs><marker id="arr" markerWidth="5" markerHeight="5" refX="4" refY="2.5" '
             'orient="auto"><path d="M0 0L5 2.5L0 5Z" fill="#84c1bb"/></marker></defs>']
    for name, data in parts.items():
        x, y = coords[name]
        for src in data["upstream"]:
            u, v = coords[src]
            lines.append(f'<path d="M{u+184} {v+21}C{u+224} {v+21} {x-40} {y+21} {x-2} {y+21}" '
                         'stroke="#84c1bb" stroke-width="1.8" fill="none" marker-end="url(#arr)"/>')
    lines.append('<g font-family="Consolas,monospace" font-size="17">')
    for name, (x, y) in coords.items():
        size = parts[name]["size"]
        color = "#fbcb8a" if name in ("Guide", "Forest") else "#91d7cc"
        lines.append(f'<a href="graphs/{name}.json" target="_blank">'
                     f'<rect x="{x}" y="{y}" width="184" height="42" rx="6" fill="#172e34" '
                     f'stroke="{color}"/><text x="{x+13}" y="{y+27}" fill="{color}">{name}</text>'
                     f'<text x="{x+169}" y="{y+27}" text-anchor="end" fill="#b7c7c4">{size}</text></a>')
    edges = sum(len(p["upstream"]) for p in parts.values())
    lines.append('<text x="18" y="342" font-size="21" fill="#fbcb8a">/Trail</text>'
                 f'<text x="18" y="367" font-size="15" fill="#b7c7c4">{len(parts)} PRIMS</text>'
                 f'<text x="18" y="389" font-size="15" fill="#b7c7c4">{edges} DEPENDENCIES</text></g></svg>')
    return "\n".join(lines)


def ecology_study(out, parts):
    """Run one intervention at a time against the real graph-only Stage."""
    driver = stage_py.Stage(str((out/"graphs.usdc").resolve()))
    driver.save_on_destruct = False
    live = driver.get_pxr_stage()
    live.GetSessionLayer().Clear()
    original = {key: live.GetAttributeAtPath(f"/Trail/{key}.node_json").Get() for key in parts}
    cases = [
        ("原始林地", []),
        ("移除成树", [("Canopy", label, "Density", 0.) for label in ("Stand 0","Stand 1")]),
        ("少雨 · 0", [("Terrain","Habitat","Rainfall",0.)]),
        ("多雨 · 1", [("Terrain","Habitat","Rainfall",1.)]),
        ("涨水 30 cm", [("River","Ripple surface","A",None)])]
    batches = []
    def measures():
        return {key: driver.graph_cook_count("/Trail/"+key) for key in parts}
    def tick():
        before = measures()
        driver.tick(1./60)
        for key in parts:
            error = driver.graph_cook_error("/Trail/"+key)
            if error:
                raise RuntimeError(f"{key} failed to cook: {error}")
        return [key for key,v in measures().items() if v != before[key]]
    def points(path):
        inst = UsdGeom.PointInstancer.Get(live, "/Trail/"+path)
        p = inst.GetPositionsAttr().Get()
        s = inst.GetScalesAttr().Get()
        if len(p) != len(s):
            raise RuntimeError(f"Scale count mismatch for {path}")
        return [[round(q[0],3), round(q[2],3), round(scale[0],3)] for q,scale in zip(p,s)]

    for title,changes in cases:
        touched = {}
        for group, label, name, value in changes:
            body = touched.setdefault(group, json.loads(original[group]))
            key = next(k for k,v in body["labels"].items() if v == label)
            pins = (body["sockets_info"][str(k)] for k in body["nodes_info"][key]["inputs"].values())
            pin = next(p for p in pins if p["identifier"] == name)
            pin["value"] = pin["value"]+.3 if value is None else value
        for group,data in touched.items():
            live.GetAttributeAtPath(f"/Trail/{group}.node_json").Set(json.dumps(data))
        changed = tick()
        layers = [points(f"Forest/Branch{i}") for i in range(3)]
        layers.extend(points("Understory/"+name) for name in ("Fern","Sedge","Tuft"))
        counts = [len(layer) for layer in layers]
        print(title, counts, changed)
        batches.append(dict(title=title, layers=layers, counts=counts, cooks=changed))
        # Return to baseline before each experiment, including the cook counters.
        for group in touched:
            live.GetAttributeAtPath(f"/Trail/{group}.node_json").Set(original[group])
        if touched:
            tick()
    (out/"study.json").write_text(json.dumps(batches,ensure_ascii=False), encoding="utf8")
    return batches


def gallery(out, study=False):
    graph = json.loads((out/"trail.json").read_text(encoding="utf8"))
    names = {"shore": "水岸", "rain": "雨夜", "dawn": "晨雾", "needles": "针叶特写", "overlook": "俯瞰"}
    shots = [k for k in names if (out/(k+".usdc")).is_file()
             and (out/"final"/(k+"_dxr_0000.png")).is_file()]
    if not shots:
        raise FileNotFoundError(f"Render a trail shot into {out}/final first")
    scene = Usd.Stage.Open(str(out/"rain.usdc"))
    stands = []
    forest = "/Trail/Forest" if scene.GetPrimAtPath("/Trail/Forest") else "/Trail"
    for band in range(3):
        inst = UsdGeom.PointInstancer.Get(scene, f"{forest}/Branch{band}")
        stands.append([[round(p[0], 3), round(p[2], 3), round(s[0], 3)] for p, s in
                       zip(inst.GetPositionsAttr().Get(), inst.GetScalesAttr().Get())])
    template = Path(__file__).with_name("trail_inspector.html").read_text(encoding="utf8")
    template = template.replace("__STANDS__", json.dumps(stands))
    info = {}
    if forest.endswith("/Forest"):
        for prim in scene.GetPrimAtPath("/Trail").GetChildren():
            body = json.loads(prim.GetAttribute("node_json").Get())
            imports = sorted({pin["value"].split("/")[-1] for pin in body["sockets_info"].values()
                              if pin["identifier"] == "Prim Path" and "value" in pin})
            info[prim.GetName()] = dict(size=len(body["nodes_info"]), upstream=imports,
                                        labels=list(body["labels"].values()))
    svg = dependency_diagram(info)
    if svg:
        (out/"dependencies.svg").write_text(svg, encoding="utf8")
        template = template.replace('<p id="summary">', '<details open><summary>依赖图 · 点击方框查看 JSON</summary>'+svg+'</details><p id="summary">')
    template = template.replace("__PARTS__", json.dumps(info).replace("<", "\\u003c"))
    buttons = "".join(f'<button id="{k}">{names[k]}</button>' for k in shots)
    template = template.replace("<!--shots-->", buttons).replace("__SHOTS__", json.dumps(shots))
    if study and "Canopy" not in info:
        raise ValueError("The study requires a multi-prim --ecology build")
    batches = ecology_study(out, info) if study else []
    template = template.replace("__STUDY__", json.dumps(batches, separators=(",",":")))
    payload = json.dumps(graph).replace("<", "\\u003c")
    (out/"index.html").write_text(template.replace("__TRAIL_GRAPH__", payload), encoding="utf8")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--graph", type=Path, help="load an edited trail graph JSON")
    p.add_argument("--out", type=Path, default=OUT)
    p.add_argument("--bend", type=float, default=2.5)
    p.add_argument("--trees", type=int, default=320,
                   help="tree target or adult density multiplier relative to 320 in ecology mode")
    p.add_argument("--ecology", action="store_true", help="use habitat and crown feedback")
    p.add_argument("--rainfall", type=float, default=.55, help="soil rainfall input, 0 to 1")
    p.add_argument("--water-level", type=float, default=-.46)
    p.add_argument("--solid-needles", action="store_true",
                   help="use round needle geometry in the near stand")
    p.add_argument("--resolution", type=int, default=257)
    p.add_argument("--adaptive", action="store_true",
                   help="refine terrain around the rain camera's ground position")
    p.add_argument("--seed", type=int, default=71)
    p.add_argument("--gallery", action="store_true", help="inspect finished renders")
    p.add_argument("--study", action="store_true", help="include a live ecology sweep in the gallery")
    p.add_argument("--single", action="store_true", help="legacy single-graph layout")
    args = p.parse_args()
    if args.gallery or args.study:
        gallery(args.out, args.study)
        return
    graph = (json.loads(args.graph.read_text(encoding="utf8")) if args.graph
             else build(args.bend, args.seed, args.trees, args.solid_needles,
                        args.resolution, args.adaptive, args.ecology, args.rainfall, args.water_level))
    args.out.mkdir(parents=True, exist_ok=True)
    stage = cook(graph) if args.single else cook_parts(graph, args.out)
    shade(stage)
    saved = args.out/"trail.json"
    if not args.graph or args.graph.resolve() != saved.resolve():
        saved.write_text(json.dumps(graph, indent=2), encoding="utf8")
    for name in ("rain", "dawn"):
        environment(stage, name=="dawn")
        stage.GetRootLayer().Export(str(args.out/(name+".usdc")))
    shore_camera(stage)
    stage.GetRootLayer().Export(str(args.out/"shore.usdc"))
    environment(stage, True)
    detail_camera(stage)
    stage.GetRootLayer().Export(str(args.out/"needles.usdc"))
    if args.solid_needles:
        macro_camera(stage)
        stage.GetRootLayer().Export(str(args.out/"tip.usdc"))
    if args.adaptive:
        environment(stage, True)
        basin = terrain_study(stage)
        basin.GetRootLayer().Export(str(args.out/"basin.usdc"))
        overlook_camera(stage)
        stage.GetRootLayer().Export(str(args.out/"overlook.usdc"))
    print(f"{len(graph['nodes_info'])} nodes, {len(graph['links_info'])} links in {args.out}")


if __name__ == "__main__":
    main()
