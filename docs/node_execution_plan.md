# 节点编译、执行与渲染资源

## 编译

Windows 内部构建对几何、TerrainGen、基础和渲染节点分别生成一个共享预编译头。
DLL 仍可单独加载。只有编译定义、编译选项和头文件环境相同的节点才能共用。
节点源文件有局部类型特化、特殊宏或编译选项时，把目标名加到对应
`add_nodes(... NO_PCH ...)` 列表。外部 SDK 插件默认不共享这些头。

在现有 Release 目录里可一次构建多个目标，再按名字运行相关测试。

```powershell
pwsh -File scripts/build_devshell.ps1 -Target nodes_core_test,nodes_exec_test,socket_group_bugs_test,frame_resources_test -MachineReadable
python313 scripts/run_all_tests.py nodes_exec_test
python313 scripts/run_all_tests.py frame_resources_test
```

修改公共头或 DLL 接口后要重建受影响的插件。此次改动涉及节点类型、插槽、
执行器和渲染辅助函数的二进制接口，仓库外的二进制插件也需要重新编译。
可用 CMake 选项 `RZNODE_SHARED_PCH=OFF` 关闭预编译头。项目默认跳过 C++ 模块
扫描，引入模块时可显式设置 `CMAKE_CXX_SCAN_FOR_MODULES=ON`。

## CPU 执行计划

执行器按拓扑版本和目标节点集合复用最近一次计划。正常的加删节点、连线、
动态插槽和子图修改会使计划失效。直接修改公开的图容器后要调用
`invalidate_topology()`。直接改插槽默认值的底层调用方应调用
`notify_socket_dirty()`。常用 Python 接口 `setSocketDefault` 已处理通知。
批量连线期间，插槽立即更新连接关系，到查询环或准备执行时再整体排序。
若图在准备和执行之间发生变化，重新调用 `prepare_tree`。

命中缓存时沿用输出槽，只有需要执行的消费者才复制输入。失败节点的输出失效，
缺少必需输入的下游不会执行，下一次执行可以重试。含环的图整图拒绝执行，
原生执行器在统计里报告 `cycle`，Python 图接口会抛出 `ValueError`。

```python
g.set_parallelism(4)
g.execute()
print(g.execution_stats())
g.set_parallelism(1)
```

- `0` 使用 TBB 默认并行度，`1` 强制串行，其他正数限制单批并行度。未提供
  `TBB::tbb` 或设置 `RZNODE_USE_TBB=OFF` 时自动串行。
- 只有标记 `NODE_DECLARATION_PARALLEL_SAFE(name)` 或
  `NodeTypeInfo::PARALLEL_SAFE` 的独立 CPU 回调才能并发。回调和输入复制必须
  可重入，不能改共享对象、全局载荷、图、设备或 UI。复制句柄不会复制其指向的对象。
- 当前启用 `create_grid`、`create_uv_sphere`、`create_ico_sphere`、
  `create_wave_mesh`。拓扑顺序中连续且无依赖的节点成批运行，至少有两个未命中
  才调度。按原顺序发布结果。节点组、模拟、带观察回调的执行和 GPU 提交保持串行。
  在执行期间不要从其他线程改图，也不要并发调用同一图或执行器。
- `reused_plan` 只描述计划是否复用。`executed`、`cached`、`parallel_batches`
  分别统计尝试执行、命中缓存和已提交的并行批次。`parallel_supported` 表示构建
  包含 TBB。`prepare_ms` 和 `execute_ms` 不含调用方在两者之间同步外部输入的时间。

## 渲染资源归属

每个渲染器各有一份 `RenderResources`，绑定到一台设备。节点依然可以调用
`resource_allocator.create(desc)`，具体行为由描述符类型决定。旧的
`ResourceAllocator` 名称是兼容别名。设备切换和清理应在图停止提交后进行。
渲染回调共用一条串行提交路径。跨队列操作仍需调用方同步。

| 用途 | 创建和回收 |
| --- | --- |
| 单个节点内的临时纹理、缓冲区、命令列表 | `RenderResources::Pass` 自动接管当前线程在回调内创建的对象。正常返回后归还未发布的临时资源。失败时丢弃这些对象，防止复用仍在录制的命令列表。 |
| 仅本帧使用的输出 | 通过池创建并调用 `params.set_output`。图按最后一个消费者回收。同一底层句柄的多个输出共享最长生存期，展示和未连接的输出保留到帧结束。 |
| 跨帧写入的输出或私有常量 | 用 `OutputLifetime::Persistent` 或设备直接创建，节点保存原生句柄。缓存的计算上下文应在绑定的句柄变化时重绑。常量内容可在原缓冲区上按队列顺序更新。 |
| 上一帧的值 | 渲染执行器管理 `storage_in` 和 `storage_out`。池中临时输出直接交给历史记录，节点持有的可写纹理和缓冲区在帧末做 GPU 快照。 |
| 程序、着色器、布局、采样器和流水线 | 每类最多缓存 128 项，可在其他节点持有时复用。图形流水线键包含帧缓冲格式与采样信息。帧缓冲对象、加速结构和暂存纹理由原生句柄管理。 |
| 跨帧上下文的命令列表 | `CommandListLease` 持有列表并弱引用池。上下文销毁时归还已关闭的列表，池先销毁也安全。 |

节点回调内不需要手动归还输出。回调外用池分配的临时对象须在最后一次使用后
显式调用 `release`。保留一份句柄只能延长底层对象的生命，无法阻止池将内容
交给其他节点改写。外部插件使用的 `destroy` 只归还池中仍在使用的可变对象。

### 跨帧句柄复用

节点继续调用 `resource_allocator.create(desc)` 和 `params.set_output`。
执行计划为每个节点分别记住上次申请纹理和缓冲区的顺序，以及各次分配在池中的
编号。下次执行时，如果对应对象仍然空闲且描述符一致，优先取回它。这样即使
LPM 和 Gamma 的输出规格相同，归还先后也不会让两个节点每帧交换纹理。
记录只存编号，不持有句柄。同一对象在一帧内可以被多个生存期不重叠的节点复用。

重建执行计划时清空记录。申请顺序变化、尺寸变化、资源遭到淘汰或被历史帧
占用时，节点可能拿到不同的句柄，仍须在句柄变化时更新绑定。资源池只在空闲
对象中查找，找不到原对象时仍可复用其他同规格对象。节点已能直接复用计算
上下文时，Binding Set 的命中和未命中计数都可能保持不变。

### 单输入图像滤镜

与 [Gamma](../source/Runtime/renderer/nodes/gamma_correction.cpp) 相同的计算节点可以用
[`ImageFilter`](../source/Runtime/renderer/include/hd_RUZINO/image_filter.hpp)。
它占用节点自己的运行时存储，每个节点限一个滤镜。输入为普通单采样 2D 纹理，
同尺寸、同格式的输出必须支持 UAV。着色器入口为 `main`，默认绑定
`InputTexture`、`OutputTexture`、`ImageSize` 和一个用户参数常量缓冲区。
线程组尺寸须与着色器一致，参数类型须与常量缓冲区布局一致，包括填充字节。

节点负责声明插槽、校验参数并调用 `filter.run`。静态描述可共享，绑定、常量和
计算上下文按节点独立保存。仅参数变化时，在派发前写入原常量缓冲区。纹理句柄变化
时更新绑定。绑定或派发失败时丢弃这份运行时状态，下一次调用重新创建，成功提交
命令后才发布输出。多输入或多次派发的节点仍可直接使用 `ProgramVars` 和 `ComputeContext`。

### 缓存容量与观测

`BindingSetCache` 可独立使用。缓存键包括布局对象、绑定顺序、槽位、数组下标、
资源和视图。命中最近一项时直接比较，其余请求先查哈希索引，再做完整比较。
`trackLiveness=false` 的请求直接创建设备对象。缓存按最近使用顺序保留最多
256 项。池真正驱逐资源时清理所有相关绑定，普通归还保留绑定以供下次复用。
缓存淘汰只释放缓存自身引用，已有句柄仍有效。

`RenderResourceLimits` 可在构造时调整。默认纹理和缓冲区空闲池分别限
512 MiB 和 128 MiB，各至多 128 项，命令列表至多 16 项。每帧调用一次
`gc()`，回收空闲 120 帧的池项和绑定。字节预算按设备报告的分配需求估算，
不涵盖活动资源、节点持有的句柄和 GPU 在途引用。对高频更新的绑定应观察实际
命中率，循环访问的组合数量超过容量时可能持续失配。

渲染完成后调用 `HydraRenderer.get_resource_stats()` 或 C++ 的
`RenderResources::stats()`。比较两次快照的差值可判断稳态下是否仍在创建资源。

```python
before = renderer.get_resource_stats()
renderer.render()
after = renderer.get_resource_stats()
for name in ("bindings", "textures", "buffers", "commands"):
    hits = after[name]["hits"] - before[name]["hits"]
    misses = after[name]["misses"] - before[name]["misses"]
    print(name, hits, misses)
```

### 历史读写

历史名称使用固定字符串，每个名字只允许一个连接数据的写入端。删除或替换写入端
会使对应历史失效。首次读取没有可用值，支持冷启动的消费者应把历史输入声明为
可选并调用 `has_input`，例如 TAA 回退到当前帧。设备持有的虚拟、分块或多重采样
纹理，以及虚拟、易失或 CPU 可访问缓冲区不支持快照，写入端会报告失败。

渲染执行器先按图编辑结果清理失效的历史，再让这一帧的读者共享上次提交的值。
所有写入先暂存，快照复制命令成功提交后才整批替换历史，无需等待 GPU 空闲。
节点失败、观察回调抛异常、快照分配或提交失败都会保留上次有效历史，并回收未提交
的临时资源。首次读取缺少历史本身允许继续，若下游因此缺少必需输入，仍会阻止提交。
这个保证限于渲染图的历史记录，已提交的其他 GPU 工作和节点私有状态不会回滚。
普通 CPU 图中基础存储节点的即时读写语义保持不变。

## 回归验证

完整构建后使用以下命令。渲染测试用 33×19 图像检查 Gamma 的边界像素、透明度、
调参时的缓存和历史回滚，另用 64×64 图像检查重绑、历史快照及 TAA 冷启动。

```powershell
python313 scripts/run_all_tests.py test_execution_plan
python313 scripts/run_all_tests.py test_geom_node_profiler
python313 source/tests/perf_parallel_nodes.py
$env:PXR_WORK_THREAD_LIMIT = '16'
$env:RZ_RHI_VALIDATION = '1'
python313 scripts/run_all_tests.py render_resources_test
python313 scripts/run_all_tests.py test_render_graph_resources
```

性能比较应分别记录建图、首次执行、热缓存、局部改动和全图重算。
`perf_parallel_nodes.py` 每轮改变 8 个五级细分球的半径，预热 3 次后记录
15 次执行的中位数，最后比较顶点和索引摘要。计时覆盖 Python 准备、传参和执行，
不含建图和摘要计算。原始样本写到
`Binaries/Release/test_output/perf_parallel_nodes/results.json`。逐节点计时见
[节点性能分析](node_profiling.md)。
