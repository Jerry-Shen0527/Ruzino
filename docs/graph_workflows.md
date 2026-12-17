# 用脚本驱动节点图，用执行记录检查结果

在仓库根目录使用 Python 3.13。需要同一构建版本的 `nodes_core_py`、`nodes_system_py`、对应插件和配置文件。几何预览使用 `geometry_py`，场景示例还需要 `stage_py` 和 USD。默认加载 `Binaries/Release`，其他构建可先设置 `$env:RZ_BUILD_TYPE = "RelWithDebInfo"`。更新本次节点声明头文件后，需重编译使用它的插件才能得到确定的隐式默认值。

## 先发现，再校验，最后执行

```powershell
python313 scripts/rzgraph.py list
python313 scripts/rzgraph.py describe create_grid transform_geom triangulate
python313 scripts/rzgraph.py check scripts/examples/grid.json
python313 scripts/rzgraph.py run scripts/examples/grid.json --events
```

- `list` 从当前加载的节点注册表读取可见类型。需要其他插件时，在命令前加 `--config geometry_nodes.json --config basic_nodes.json`。相对配置路径以构建的二进制目录为基准。
- `describe` 实例化节点，返回端口标识符、类型、可选性、动态占位符和可读取的默认值。软范围只作提示。请原样使用标识符，当前三角化输出拼写为 `Ouput`。
- `check` 建图并校验节点、端口、类型、环和缺失的必需输入，不调用节点执行函数。它无法确认外部资产、GPU 或 Stage 上下文可用。
- `run` 只调度输出所需的分支。每个共享上游节点只参与一次。正常完成返回 0，建图错误或节点执行失败返回非零。可识别的节点失败和缺失输入也生成报告。加载失败、原生崩溃或中途抛出的异常可能没有完整报告。
- stdout 是单个 UTF-8 JSON 对象。插件日志在 stderr，`--events` 额外把每个已完成节点的 JSON 行写入 stderr。需要纯数据回调时用下面的 Python API。

只加载可信配置和工作流。插件可执行原生代码，节点可能写文件。运行记录包含参数值和小网格数据，分享前请检查内容。

## 工作流文件

[网格示例](../scripts/examples/grid.json) 包含 `name`、`nodes` 和 `outputs`。每个节点有唯一的不含点号的 `id`、注册的 `type` 及可选的 `inputs`。输入可写字面量或 `{"from": "节点ID.输出端口"}`。可以先引用后声明。以下示例可搭配 `--config basic_nodes.json` 运行，两个结果应分别为 18 和 16。

```json
{
  "name": "两种计算",
  "nodes": [
    {"id": "base", "type": "value_add", "inputs": {"A": 5, "B": 3}},
    {"id": "plus", "type": "value_add", "inputs": {"A": {"from": "base.Result"}, "B": 10}},
    {"id": "twice", "type": "value_mul", "inputs": {"A": {"from": "base.Result"}, "B": 2}}
  ],
  "outputs": ["plus.Result", "twice.Result"]
}
```

普通 JSON 工作流适合有明确输出的无环计算。包含仿真区、节点组、无输出的写入节点，或需要 Stage、渲染上下文的任务请用 Python，参见[仿真机制](simulation_mechanism.md)和[场景绑定](apply_to_stage_usage.md)。发现类型不代表每个插件都能脱离运行环境独立执行。

## Python 与 USD

```python
from scripts.rzgraph import BIN, open_graph, write_report

g = open_graph("网格")
grid = g.createNode("create_grid", {"size": 3.0}, name="grid")
g.setInput(grid, "resolution", 6).markOutput(grid, "Geometry")
report = g.execute_traced(on_step=lambda step: print(step["name"], step["status"]))
write_report(report, BIN / "test_output" / "my_grid")
assert report["ok"]
print(report["outputs"]["grid.Geometry"]["faces"])
```

`createNode` 的第二个参数设置可序列化的输入默认值。`setInput` 在下一次调度该节点时生效，同次调用的 `input_values` 优先。原生执行器可将输入回写到已有默认值。显式 `required_node` 优先于标记输出。未指定目标或输出时只调度原生声明为始终需要的节点及其上游。回调在当前节点完成后同步调用，回调内请勿修改图或重入执行器。普通 `execute()` 不收集预览。

运行 `python313 -m scripts.examples.sphere` 可执行[完整 Python 示例](../scripts/examples/sphere.py)。它创建球体、平移、写入场景，并重新打开导出的文件验证顶点数量和中心。结果在 `Binaries/<Build>/test_output/rzgraph_sphere/`。编辑器使用 `sphere.usdc` 和配套的 `sphere_modifiers.usdc`，独立 USD 阅读器可直接打开 `sphere_baked.usdc`。

## 看懂一次执行

默认结果在 `Binaries/<Build>/test_output/rzgraph/`。用 `--out` 指定每次运行独立的目录，同目录会覆盖上次报告。

- `index.html` 是离线快照。点击节点或用左右方向键查看各步的端口值，点击输入来源跳到上游。滑杆改变预览视角。实时进度由 `on_step` 或 `--events` 提供。
- `trace.json` 保存执行顺序、节点 ID、连接、输入来源、输出摘要和 CPU 毫秒数。状态为 `executed`、`cached`、`missing_input`、`failed` 或 `not_requested`。未请求节点列在末尾。耗时不含回调，也不测 GPU 完成时间。
- 记录覆盖顶层 eager 执行器。标量和支持的向量保留值。几何摘要检查首个相应组件，网格包围盒包含待应用的变换。最多 512 个顶点、1024 个面和 4096 个索引的网格附带线框数据。其他复杂类型仅显示类型名，完整结果仍可用 `getOutput()` 获取。
