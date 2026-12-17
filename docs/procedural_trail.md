# 程序化栈桥与针叶林

[场景脚本](../source/tests/procedural_trail.py) 用 RuzinoGraph 组装节点。所有网格、
散布点和实例来自几何节点。脚本绑定材质、灯光、相机和天气。地形由
TerrainGen 生成，TreeGen 负责针叶树。栈桥、灯柱、灯罩、灯笼骨架和水面
只依赖通用几何节点。

## 重建

使用启用了 TerrainGen 和 TreeGen 的 Release 配置。新增节点需要重新运行
CMake 的生成阶段。已有 build 目录请沿用原缓存和编译工具链。

```powershell
cmake -S . -B build
pwsh -File scripts/build_devshell.ps1
$env:PXR_WORK_THREAD_LIMIT = '16'
Push-Location Binaries/Release
try {
    python313 ../../source/tests/procedural_trail.py
    $out = 'test_output/procedural_trail'
    python313 ../../source/tests/render_weather.py --trace --scene "$out/rain.usdc" --width 960 --samples 3072 --checkpoints --out "$out/final"
    python313 ../../source/tests/render_weather.py --trace --scene "$out/dawn.usdc" --width 960 --samples 1536 --checkpoints --out "$out/final"
    python313 ../../source/tests/render_weather.py --trace --scene "$out/needles.usdc" --width 800 --samples 1536 --out "$out/final"
    python313 ../../source/tests/procedural_trail.py --gallery
} finally {
    Pop-Location
}
```

在 `Binaries/Release/test_output/procedural_trail/` 里打开 `index.html`。
点选节点可沿连线查看输入和输出。浏览器端可修改参数、预览默认路径的
平面形状和导出节点图。图中的树位取自已生成的 USD。重新执行原生节点才
会重新整地、布树和出图。特写与远景使用不同取景和光照。

脚本的 `--bend` 调整弯度，`--seed` 控制地形和林木，`--trees` 指定远林目标
数量，近林和幼树数量按比例生成。散布受间距和坡度限制。例子从
`Binaries/Release` 运行。

```powershell
python313 ../../source/tests/procedural_trail.py --bend 0 --seed 27 --out test_output/trail_straight
python313 ../../source/tests/procedural_trail.py --graph trail-edit.json --out test_output/trail_edit
```

`--graph` 读取已保存的栈桥节点图，优先使用其中的参数。只加载可信来源的
工程。场景脚本以 `/Trail` 为根，写入 `node_json` 和网格快照。执行所有静态图后，
仅将各个 `write_usd` 终点的输出从 session layer 复制到成图场景。子路径决定材质
分配。修改拓扑时保留已有输出的名字。湿木材质来自 Ruzino 的
`callables/wet_timber.slang`，其他软件能读取 USD Preview Surface 回退材质。

## 分图和依赖

默认栈桥工程以 `/Trail` 为根。83 个创作节点是编辑参数和连线的配方。
脚本按资产边界分成 11 个子 Prim。每个子 Prim 有自己完整的 `node_json`，
可以单独打开。生成目录中的 `graphs.usdc` 只保存建模输入和场景设置，
`graphs/*.json` 是各张图的独立副本。成图用的 `rain.usdc`、`dawn.usdc`
和 `needles.usdc` 同时带图、材质和烘焙后的网格快照。通用 USD 查看器可以
读取快照。针叶镂空、湿木、天气和透光材质要用 Ruzino 渲染。
`--single` 保留早期单图布局。特写相机按默认种子 71 的近景枝条取景。

| Prim | 输入来自 | 职责 |
| --- | --- | --- |
| Guide | 无 | 路径中心线 |
| Profiles | 无 | 共用缆线及灯笼截面 |
| Boardwalk | Guide | 木板、木钉 |
| Railings | Guide、Profiles | 扶手、钢缆、立柱 |
| Lanterns | Guide、Profiles | 灯具 |
| Terrain | Guide | 山地、河床和种植距离 |
| River | 无 | 水面 |
| Trees0、Trees1、Trees2 | 无 | 近景、远景、幼树各一张原型图 |
| Forest | Terrain、三个树原型 | 分带散布，六个 PointInstancer |

### 在其他场景里用

设置 Prim 上的 `Animatable = true` 和 `graph:static = true`，将序列化图写入
字符串属性 `node_json`。生产者把 Geometry 接入 `publish_geometry`，
指定非空、不重复的 Port。使用者通过 `object_info` 的 Prim Path 和 Port
取得同一 Stage 上的结果。Prim Path 填绝对路径或本 Prim 上的
`graph:source:*` 关系名，关系解析后必须恰好指向一个 Prim。
两端共享建模坐标系，跨图传递原始 Geometry，不自动叠加 Prim 的世界变换。
中间输出保留顶点标量等几何属性，不写入场景。需要显示的结果使用
`write_usd`，Sub Path 指定当前 Prim 下的输出名字。

```python
# 两个已加载 geometry_nodes.json 的 RuzinoGraph
guide = producers.createNode("geometry_formula", {"X":"u", "Y":"0", "Z":"-10*u"})
out = producers.createNode("publish_geometry", {"Port":"Path"})
producers.addEdge(guide, "Geometry", out, "Geometry")
info = consumers.createNode("object_info", {"Prim Path":"/Trail/Guide", "Port":"Path"})
sweep = consumers.createNode("curve_to_mesh")
consumers.addEdge(info, "Geometry", sweep, "Curve")
# 再给 Profile Curve 接上截面，并将 Mesh 连接到 write_usd
```

`Stage.tick()` 会先解析依赖，再求值变更的图及下游。相同的图在后续帧
跳过执行。Python 的 `stage.graph_cook_count(path)` 返回成功次数，
`stage.graph_cook_error(path)` 返回当前错误或空字符串。循环、缺失 Prim
或无效 Port 不能沿用上一次发布的结果。文件、输入设备及模拟区仍走动态执行路径。

### 通用端口和 USD 参数

`publish_output` 的 Value 输入和 `get_output` 的 Value 输出复用节点系统的
通用 socket。可传递能安全复制且拥有自身数据的 socket 值。读取端按实际类型
检查每条有效连线。几何专用节点仍可使用，和通用节点共享端口名空间。
端口名区分大小写，在同一张图内必须唯一且非空。

场景参数可以写到控制 Prim 的原生 USD 属性上，用 `usd_input` 读出。
下面的代码假定 `controls` 和 `deck` 是同一 Stage 上的两个 UsdPrim，
`producer` 和 `consumer` 是对应的 RuzinoGraph，`boards` 是 Curve Array。

```python
from pxr import Sdf

spacing = controls.CreateAttribute("inputs:spacing", Sdf.ValueTypeNames.Float)
spacing.Set(0.20)
read = producer.createNode("usd_input", {"Attribute": "inputs:spacing"})
publish = producer.createNode("publish_output", {"Port": "spacing"})
producer.addEdge(read, "Value", publish, "Value")

deck.CreateRelationship("graph:source:controls").SetTargets([controls.GetPath()])
fetch = consumer.createNode("get_output", {
    "Prim Path": "graph:source:controls", "Port": "spacing"})
consumer.addEdge(fetch, "Value", boards, "Spacing")
for prim, graph in [(controls, producer), (deck, consumer)]:
    prim.CreateAttribute("graph:static", Sdf.ValueTypeNames.Bool).Set(True)
    prim.CreateAttribute("node_json", Sdf.ValueTypeNames.String).Set(graph.serialize())
    prim.CreateAttribute("Animatable", Sdf.ValueTypeNames.Bool).Set(True)
```

在 Stage Viewer 选中控制 Prim，展开 Inspector 的 `inputs` 组即可修改参数。
USD Input 读取所在 Prim 在当前时间的合成值，支持图层覆盖和时间采样。
使用关系作为源时，USD 可以在引用组合时映射目标路径。不同资产的实例
可通过覆写关系绑定到不同的控制 Prim，无须改写节点 JSON。

编辑器的 `Outputs` 列出当前成功发布的端口、类型和运行时版本。
`stage.graph_outputs(path)` 在 Python 中提供相同信息。消费者记录实际读取的
端口及版本，未改动的分支可继续使用执行器缓存。参数或上游值变化时，
按 socket 的相等语义决定是否传播。Geometry 使用写时复制的存储身份。
修改拓扑或强制重算可能重新创建几何，即使外观相同，版本也可能更新。
一次执行失败会撤销本次图的全部端口，避免消费半成品。修复后自动重试。

运行时端口不会自动写入 USD。`Outputs → Snapshot...` 或
`stage.export_graph_output(path, "spacing", "outputs:spacing")` 将当前值作为
默认值写入当前编辑目标，后续计算不会覆盖这个快照。已有属性必须类型匹配、
无连接且无时间采样。原生 USD 输入和快照目前支持 bool、int、float、
double、string 和 GfVec2f/3f/4f。Geometry 使用 Write USD 节点。

### 在节点编辑器中检查依赖

静态图由 Stage 统一执行。改参数或接线会在下一次 tick 生效，平移画布、
缩放、移动节点和选中节点不会触发重算。只有参与输出的 Object Info 和 Get Output
会建立跨图依赖。编辑器上方的 `Stage ready` 表示最近一次计算成功。
点击 Boardwalk 的 `From Guide` 可以打开或切到 Guide。多个输入会列在
`Inputs` 菜单里，悬停可查看路径和端口。

出现 `Stage failed` 时，点击 `Locate` 跳到报错节点。例如端口拼错会把
Object Info 标红，缺少输入的下游节点标黄。视口可能仍显示此前写入的几何。
修正端口后会自动重算，也可以用 `Run Graph` 请求在下一次 tick 重新执行
当前图并更新受影响的下游。Python 可使用 `stage.request_graph_cook(path)`，
并通过 `stage.graph_cook_nodes(path)` 按节点 ID 查看同一份诊断结果。

### 法线

`mesh_shading` 节点提供 `preserve`、`flat`、`smooth` 和 `auto`。
auto 的 Angle 是角度制，以当前面为参照在共享顶点的相邻面中筛选并加权。
写出时保留有效的顶点和面角法线，缺失或无效时使用面法线。背面和介质
进出方向以几何法线判断。栈桥的扶手截面默认用 32 个采样点。

### 针叶和 OMM

TreeGen 的 `tree_conifer` 保持树干与一级分枝的独立种子。Detail 控制
侧枝层次，Fullness 控制密度。关闭 Needle Cards 使用原先的实心三角叶簇。
旧的 `tree_generate` 生长模型仍保留其环境响应、叶片图集和生长参数。
三组原型按离路径的距离分配。当前没有相机移动时的动态 LOD 切换。

开启 Needle Cards 后，每个叶簇用折叠的三角形表示，固定顶点顺序为根、
尖、侧缘。TreeGen 通过命名字段将标签传给写出节点，在 USD 原型上设置
`primvars:rzNeedles = 1`。专用着色器 `callables/spruce.slang` 按枝梗和
叶尖调整反射，使用正反两个半球的漫反射与薄片透射。针叶遮罩在光栅、
光追主射线、反弹和阴影中使用同一函数。保持三角形顺序及拓扑，任意
重新三角化会破坏这种参数化。此功能只针对标记的针叶几何，不会改变
通用材质的半透明行为。

每个原型烘焙 4 个 9 级二态微映射，单个映射 262144 个微三角形，
4 张合计 128 KiB 原始遮罩数据。每个基础三角形映射到四张之一，
所有实例共用 BLAS。NVRHI 查询 RayTracingOpacityMicromap 能力后
自动选择硬件路径。未支持时通过 Any-Hit 计算同样的二值裁剪。
在初始化场景前设置 `RZ_FOLIAGE_OMM=0` 可强制使用 Any-Hit。
日志中查找 `coverage=OMM` 或 `coverage=any-hit` 即可检查实际路径。

从 Binaries/Release 运行基准。四次独立启动，顺序为 OMM、Any-Hit、
Any-Hit、OMM。每次预热 16 SPP，再测四批，每批 24 SPP，含同步读回，
不含写 PNG 和初始化。结果在 test_output/treegen_omm/results.json。
性能数字只代表指定镜头和机器。测试需要支持 OMM 的设备。

```powershell
python313 ../../source/tests/perf_treegen_omm.py test_output/procedural_trail/rain.usdc
```

## Geometry Formula

节点类型为 `geometry_formula`。直接填 X、Y、Z 三个 ExprTk 数值表达式。
每个表达式都读取同一份原始坐标。支持三角函数、幂、条件表达式和
常量 pi、tau。节点不执行 Python。循环、赋值、本地变量定义和文件访问
均未开放。输入有误时查看节点错误里的轴名和采样位置。

| 输入 | 语义 |
| --- | --- |
| Mode | curve 按行生成多条曲线，mesh 生成四边形网格，points 生成散点 |
| U Count、V Count | 每行采样数和行数。开放方向至少两个点，周期方向至少三个。点集允许单点 |
| Wrap U、Wrap V | 周期采样不重复终点。曲线沿 U 闭合，网格可双向闭合 |
| u、v / i、j | 归一化坐标 / 从零开始的列、行索引 |
| x、y、z | 默认是 u、v、0。连接输入几何时读取其原始顶点 |
| a、b、c | A、B、C 三个可连线的浮点输入 |
| r、s | 由 Seed 驱动的单点、整行随机数，范围 [0,1) |

输入已有几何时，节点保留拓扑，按顶点顺序用一行计算，u 归一化顶点索引，
v 为 0。变形后网格和曲线的原法线会被清除。点集保留原来的朝向和宽度。
一次生成最多 200 万个点，每个表达式最多 1024 字节。

例如用两条公式曲线生成一根弹簧。将以下代码放在已设置好 Ruzino Python
环境的脚本中。输出仍可继续接变换、实例化或写入节点。

```python
helix = g.createNode("geometry_formula", {
    "U Count": 241, "X": "a*cos(tau*b*u)", "Y": "c*u",
    "Z": "a*sin(tau*b*u)", "A": 1., "B": 6., "C": 3.})
ring = g.createNode("geometry_formula", {
    "U Count": 12, "Wrap U": True, "X": ".06*cos(tau*u)",
    "Y": ".06*sin(tau*u)"})
tube = g.createNode("curve_to_mesh")
g.addEdge(helix, "Geometry", tube, "Curve")
g.addEdge(ring, "Geometry", tube, "Profile Curve")
```

## 沿曲线建模

* `curve_to_mesh` 支持多条独立导线和一条开放或闭合截面。通过平行移动
  构建截面坐标系，保留有效的手工法线。闭合导线在没有手工法线时分摊
  首尾扭转。按线性段扫掠，不自动拟合三次曲线或封端。旧图想闭合截面，
  请将截面设为周期曲线。
* `curve_array` 按弧长放置网格副本。局部 −Z 朝前，X 为横向，Y 为上方。
  两侧共享中心线距离。Offset Curve 适合接扫掠，Mesh 可选。阵列会展开
  网格，适合数量有限的硬表面。大面积树林使用 `instance_on_points`。
* `terrain_grade` 接收规则高度场和路径，在 XZ 平面投影到最近的线段，
  对其 Y 插值并施加 Offset。Half Width 以内按 Strength 整地，外侧按
  Falloff 平滑过渡。输出顶点字段 `path_mask` 从内至外为 1 到 0，
  `path_distance` 单位为米，在 Half Width + Falloff 处截断。
  将字段名填入 `terrain_scatter_points` 的 Mask Field 即可做分带种植。
* `tree_conifer` 输出 Branch Mesh 和 Leaf Mesh，分别绑定材质，配合同一组
  散布点实例化。Detail 控制叶簇与次级枝条细节。Whorls、Droop、Crown Base、
  Crown Radius 控制树形。属于造型用的轮生针叶树原型。原有
  `tree_generate` 生长模型继续可用。

## Blackwell 实体针叶与地形

Windows Release 使用 NVRHI `648f745` 的 D3D12/NVAPI 后端。
[上游差异](https://github.com/NVIDIA-RTX/NVRHI/compare/8e8c36e...648f745142a929a1a61c91799a3be1f6969bbcf8)
涉及 DX11 移除、输入布局和命令列表接口迁移。旧缓存会关闭 DX11。
如果子模块没有 Callable shader 的本地修复，CMake 在构建目录生成兼容源文件。
本机 RTX 5070 Ti、621.47 驱动提供 OMM、LSS 和 Cluster Operations。
当前没有启用预览 Agility SDK 的原生 DXR Cluster 路径。

### 资产与着色

* TreeGen 输出的枝干带有中心线和两端半径。开启 `Solid Needles` 后，
  叶片也生成细圆枝和逐根针叶，覆盖 Needle Cards 选项。常量
  `primvars:rzLss` 的类型是 float4[]，按段连续存放两个 xyzr。
  同一个 USD 仍带匹配的三角形供光栅和其他硬件使用。只支持无材质子集的实体枝叶。
  DXR 以端点列表构建带端帽的 LSS，按实例变换的逆转置处理包络面法线。
  直径、圆形轮廓和端帽会让它与低边数网格产生可见差异。
* TerrainGen 通过 `primvars:rzTerrain = 1` 标记网格。
  规则地形的每个 8×8 单元块共享同一份局部索引，每块有 81 个顶点和 128 个三角形。
  自适应地形按原始顺序每 80 个三角形分簇，局部索引压成一个字节。
  GPU 先执行 ClasBuild，再用地址表执行 BlasBuild。着色时由 GeometryIndex 和
  PrimitiveIndex 还原源三角形，沿用逐角法线、UV 和材质。几何变化时重建该网格的全部簇。
* `terrain_adaptive_mesh` 的 Focus X、Focus Z 和 Focus Radius 采用地形局部坐标，
  以零半径保留原有行为。非零半径内使用最高层级，向外每倍距离降低一级，
  同时保留坡度和曲率要求，最终由原有的 2:1 平衡与边缘缝合保证连续性。
  栈桥示例用雨夜相机在地面上的投影。焦点在节点求值时更新，移动视口不会自动重算。
* 启动前设置 `RZ_TREE_LSS=0` 或 `RZ_TERRAIN_CLAS=0` 可独立强制回退。
  要检查实际后端，在日志搜索 `RTGeometry`、`backend=LSS` 和 `backend=CLAS`。
  旧场景需要重新执行建模图才能生成新标记。

从 Binaries/Release 重建这个版本。近景用实体针叶，较远的林木和幼树保留 OMM。

```powershell
$env:PXR_WORK_THREAD_LIMIT = '16'
$out = 'test_output/mega/spruce'
python313 ../../source/tests/procedural_trail.py --solid-needles --adaptive --resolution 513 --out $out
python313 ../../source/tests/render_weather.py --scene "$out/tip.usdc" --trace --width 800 --samples 1280 --out "$out/final"
python313 ../../source/tests/render_weather.py --scene "$out/basin.usdc" --trace --width 800 --samples 512 --out "$out/final"
$env:RZ_TREE_LSS = '0'
python313 ../../source/tests/render_weather.py --scene "$out/tip.usdc" --trace --width 800 --samples 1280 --out "$out/triangles"
Remove-Item Env:RZ_TREE_LSS
python313 ../../source/tests/perf_mega_geometry.py "$out/rain.usdc" --out "$out/perf-rain"
```

打开 `perf-rain/index.html` 拖动滑块对比。若基准运行前已有两份针叶特写，
页面会链接到高采样对比。单独的 `basin.usdc` 使用同一块地形，
隐藏树林和栈桥，竖直放大 3.4 倍并延展水面，便于查看轮廓。

四种配置按正反顺序各运行一次，固定同一份 USD、相机和 OMM。
每次预热 16 SPP，随后测量四批 24 SPP 的同步渲染和读回，不含写盘。
`RZ_RT_BUILD_STATS=1` 额外启用 GPU 时间戳并等待读回，平时默认关闭。
构建时间只覆盖标记的树木原型和地形加速结构，不含 CPU 打包、传输、TLAS 或着色器编译。
as_bytes 统计设备报告的加速结构分配大小，未计入输入网格、临时缓冲和地址表。
基准会检查实际使用的后端，在 `results.json` 保存每批耗时、构建统计与 8 位图像误差。

## 回归验证

从仓库根目录按顺序运行。渲染测试保持 `PXR_WORK_THREAD_LIMIT=16`。

```powershell
python313 scripts/run_all_tests.py test_procedural_trail
python313 scripts/run_all_tests.py test_static_trail_graphs
python313 scripts/run_all_tests.py test_needle_visibility
python313 scripts/run_all_tests.py test_mega_geometry
python313 scripts/run_all_tests.py test_terrain_adaptive
python313 scripts/run_all_tests.py test_instancer_raster
python313 scripts/run_all_tests.py device_object_pool_test
python313 scripts/run_all_tests.py test_instancer_dxr
```

测试覆盖表达式和非法输入、曲线扫掠、按弧长排列、整地与散布、树木细节
稳定性、改一个中心线参数并重建全图，以及 DXR 对多批实例的处理。
