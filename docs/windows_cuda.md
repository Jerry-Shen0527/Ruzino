# Windows CUDA 构建

这台机器的旧 CMake 缓存指向已经移除的 MSVC 14.51。改用系统里的
14.52 后，CUDA 13.3.33 在编译独立的最小 .cu 文件时就触发 cudafe++
访问冲突（0xC0000005）。在同一台机器上换成 14.51.36231，最小程序
编译、启动 kernel 和读回结果都正常。这个结论限于这次实测的工具链组合。

## 修复相同的环境

正常工作的机器可以继续使用原有 VS 工具链。出现上述问题时，从仓库根目录
用 PowerShell 7 运行下面的命令。需要已安装 VS 的 x64 C++ 组件、Windows SDK、
CUDA、Ninja、CMake 和 curl.exe。首次下载需要访问微软服务器。

```powershell
pwsh -NoProfile -File scripts/setup_cuda_msvc.ps1
pwsh -NoProfile -File scripts/build_devshell.ps1 -RefreshToolchain -Target cuda_graph_test -MachineReadable
python313 scripts/run_all_tests.py cuda_graph_test
```

第一步读取本机 VS Installer 的 catalog.json，下载 x64 编译器和 CRT 等组件，
核对 SHA-256，再解压到仓库内的 build-tools/msvc-14.51。若目录中已有包仍会
核对哈希。脚本需要安装清单提供对应的 14.51 组件。系统 VS 和 CUDA 保持原样。

第二步仅在迁移时使用。它在选定的构建目录执行 CMake --fresh，重新探测
C、C++ 和 CUDA，保留已有的 FETCHCONTENT_SOURCE_DIR_* 和 CMAKE_MAKE_PROGRAM。
默认配置为 Release、CUDA ON、USTC_HOMEWORK_PLUGINS OFF。其他自定义 CMake
缓存值会重置，运行前请记录。按需重传 -BuildDir、-BuildType、-SdkFolder 和
-OutBinaryDir，不同 ABI 的构建请分开输出。

## 日常增量构建

```powershell
pwsh -NoProfile -File scripts/build_devshell.ps1 -Target path_tracing -MachineReadable
```

脚本会根据已有的 CMake 编译器路径选择本地工具集。新建构建目录时，
已部署的本地版本优先。避免直接在选择了其他 MSVC 版本的终端运行 Ninja，
否则 PATH、INCLUDE 和 LIB 可能与缓存中的编译器不一致。

项目 SDK 提供 USD 等依赖。若独立 CUDA 编译也失败，优先检查 nvcc、
宿主编译器及其缓存路径。SDK 缺少头文件、库或运行时 DLL 时再处理依赖部署。
