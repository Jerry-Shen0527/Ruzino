# 决策层（决策节点族）：对象挂上"大脑"的第一个切片

> 这是"对象系统 ECS 化"路线的第三步切片（前两步：发现机制 notice 驱动化见
> `ECS_Architecture.md` 与 `feature/ecs-object-system` 分支；系统调度列表化
> 暂缓——现有 tick 只有三个系统，调度器抽象暂无收益，等系统数量增长再引入）。
> 目标：让 prim 挂上一张节点图就能"按逻辑工作"——UE 行为树/蓝图的节点图版本。

## 组成

### 1. 玩法输入桥（GeomPayload 扩展）

`GeomPayload` 新增两个 POD 字段（`source/Editor/geometry/include/GCore/geom_payload.hpp`）：

- `glm::vec2 move_axis` — WASD 移动轴（x = 平移，D 为正；y = 前进，W 为正）
- `bool run_held`

填充点在 `animation.cpp` 的 `fill_input_snapshot()`（两处 payload 构造点共用）：
从 `Stage::get_input_state()` 读取快照，同一帧内所有 prim 图看到的值一致。
节点插件因此不需要依赖 input 模块。headless 驱动走
`stage_py.Stage.set_move_input()`（axis override，不被 `begin_frame` 清除）。

### 2. 决策节点族（`source/Editor/geometry_nodes/node_logic.cpp`）

| 节点 | 语义 |
|---|---|
| `fsm_state_machine` | 有限状态机。输入：`Next State`（目标状态名）、`Advance After (s)`（该状态最长停留，-1 = 永不自动切换）、`Jump`（立即切换）。输出：`State`（当前状态字符串）、`State Time`（当前状态内已过时间）、`Changed`（本帧是否发生切换/初始化）。初始状态固定 `idle`。 |
| `logic_switch_float` | 布尔门控：`Condition ? If True : If False`（float）。 |
| `input_move_axis` | 读 payload 输入快照：`Move X` / `Move Y` / `Run Held`。 |

配套小改动：`value_string` 常量节点（`node_value.cpp`，与 int/float/bool 同款）；
`equal` 节点补 `std::string` 显式比较分支（`node_equal.cpp`，不依赖 meta_any
的隐式相等语义）。

## 跨帧状态的持久化语义（关键机制）

`fsm_state_machine` 的状态存在**per-node storage**（`Node::storage`，即
`params.get_storage<FSMStorage&>()`）：

- executor 与 Node 对象随 `WithDynamicLogicPrim` 跨帧存活 → 状态天然跨帧持久；
- 与仿真区反馈闭环用的同一通道（`node_exec_eager.cpp` 的 storage 搬运）；
- `has_storage = true` 要求结构体实现 `serialize()/deserialize()`
  （编译期检查），已实现——跨进程持久化目前仍受
  `Node::serialize` 不写 `storage_info` 的已知断链限制（见
  `docs/simulation_mechanism.md`），修复后 FSM 状态即可随图 JSON 落盘；
- `fsm_state_machine` 声明 `ALWAYS_DIRTY`：输入（常量）虽不变，每帧必须重算。

**注意**：`node_storage.cpp` 的 `storage_in/out` 命名存储是**进程级全局静态**
（所有 prim 共享），不要用作 per-prim 状态；per-prim 状态一律走 per-node
storage 或仿真区反馈。

## 典型接法（"大脑"图）

```
fsm_state_machine ──State──> equal.A     string("patrol") ──> equal.B
equal.Equal ──> logic_switch_float.Condition
float(0.1) ──> If True        float(0.0) ──> If False
logic_switch_float.Value ──> transform_geom."Translate X"（进仿真区累积）
```

决策（fsm + 比较 + 门控）输出一个"意图"标量/向量，接进普通几何节点；
跨帧累积仍由仿真区负责——决策与积分解耦，正是"行为树决定 MoveTo、
MovementComponent 负责执行"的分层。

## 已知限制 / 下一步

1. FSM 是**单链**：一个节点一条 idle → next 的状态序列（`Next State` 是
   socket，可以动态接线实现分支）。多分支/优先级转移、`state_time` 阈值
   比较节点（`logic_greater`）、按状态选择向量输出的 `switch` 变体按需再补。
2. 初始状态硬编码 `"idle"`；如需自定义初始状态，加一个可选输入 socket。
3. 角色"大脑"接入：把 `CharacterControllerSystem` 的运动积分拆成
   "决策（图输出 move intent）+ 运动学（现有 gait/积分）"，让角色 prim
   挂图即可被脑图驱动——这是下一个切片。
4. 端到端用例：`source/tests/test_fsm_nodes.py`（FSM 超时切换 + 输入桥两条）。
