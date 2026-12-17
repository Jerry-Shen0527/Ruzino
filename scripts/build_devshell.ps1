# build_devshell.ps1 — 在 VS DevShell 环境中构建 Ruzino
# 用法:
#   pwsh -File scripts/build_devshell.ps1               # 增量构建
#   pwsh -File scripts/build_devshell.ps1 -Reconfigure   # 重新 cmake 配置
#   pwsh -File scripts/build_devshell.ps1 -Target <name> # 只构建指定目标
#   pwsh -File scripts/build_devshell.ps1 -Clean         # Clean 后重建
#   pwsh -File scripts/build_devshell.ps1 -Target node_brush_capture -LogFile build\_build_out.txt -MachineReadable
#       # 日志落盘 + 打印机器可读的 BUILDEXIT=<code>，等价于旧 _build_one.bat 的行为，
#       # 用于无头/CI/agent 场景。

param(
    [switch]$Reconfigure,
    [switch]$Clean,
    [string]$Target = "",
    [string]$BuildDir = "build",
    [string]$BuildType = "Release",
    # 可选：覆盖根 CMakeLists 的 SDK 变体目录（SDK/OpenUSD/<SdkFolder> 等），
    # 用于针对并排 SDK 前缀构建，如 -SdkFolder 26.08-Release。留空走默认逻辑。
    [string]$SdkFolder = "",
    # 可选：覆盖运行时输出目录（默认 Binaries/<BuildType>）。
    # 换 SDK 构建时务必与 -SdkFolder 搭配使用（如 -OutBinaryDir Binaries/Release-2608），
    # 避免不同 SDK ABI 的 DLL 混进共享 Binaries。
    [string]$OutBinaryDir = "",
    [string]$LogFile = "",
    [switch]$MachineReadable,
    # Explicit toolchain migration. Regenerate CMake metadata only.
    [switch]$RefreshToolchain
)

$ErrorActionPreference = "Stop"
$RootDir = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)

# -SdkFolder 单独使用时，构建产物会落进共享 Binaries/<BuildType>，把不同
# SDK ABI 的 DLL 混在一起（2026-09-02 的 Binaries 混态事故就是这一模式）。
# 强制与 -OutBinaryDir 搭配；反向单独使用 -OutBinaryDir（仅隔离输出目录）无碍。
if ($SdkFolder -and -not $OutBinaryDir) {
    Write-Host "✗ 指定了 -SdkFolder 但缺少 -OutBinaryDir：不同 SDK ABI 的 DLL 会写进共享 Binaries。" -ForegroundColor Red
    Write-Host "  请同时传 -OutBinaryDir（如 -OutBinaryDir Binaries/Release-2608），或去掉 -SdkFolder 走默认 SDK。" -ForegroundColor Red
    exit 1
}

# ======== Step 1: 进入 VS DevShell ========
$VSDir = "C:\Program Files\Microsoft Visual Studio\18\Community"
$DevShellModule = "$VSDir\Common7\Tools\Microsoft.VisualStudio.DevShell.dll"

if (-not (Test-Path $DevShellModule)) {
    # 尝试搜索其他 VS 版本
    $VSDirs = Get-ChildItem "C:\Program Files\Microsoft Visual Studio" -Directory -ErrorAction SilentlyContinue
    foreach ($vs in $VSDirs) {
        $candidate = Get-ChildItem "$($vs.FullName)" -Directory -Recurse -Filter "Microsoft.VisualStudio.DevShell.dll" -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($candidate) {
            $DevShellModule = $candidate.FullName
            $VSDir = $candidate.Directory.Parent.Parent.FullName
            break
        }
    }
}

if (Test-Path $DevShellModule) {
    Import-Module $DevShellModule
    Enter-VsDevShell -VsInstallPath $VSDir -SkipAutomaticLocation -DevCmdArguments "-arch=x64 -host_arch=x64" 2>$null
    Write-Host "✓ VS DevShell 已加载" -ForegroundColor Cyan
} else {
    Write-Host "! 未找到 VS DevShell 模块，使用当前环境" -ForegroundColor Yellow
}

# ======== Step 2: 检查 build 目录 ========
$BuildPath = Join-Path $RootDir $BuildDir

# Keep nvcc's host compiler, standard library and the cached Ninja rules on
# the same toolset. Only opt in via setup_cuda_msvc.ps1 or its existing cache.
$portable = Join-Path $RootDir 'build-tools/msvc-14.51/VC/Tools/MSVC/14.51.36231'
$cache = Join-Path $BuildPath 'CMakeCache.txt'
$cachedCompiler = if (Test-Path -LiteralPath $cache) {
    (Select-String -LiteralPath $cache -Pattern '^CMAKE_CXX_COMPILER:FILEPATH=(.*)$').Matches |
        ForEach-Object { $_.Groups[1].Value }
}
$localCompiler = Join-Path $portable 'bin/Hostx64/x64/cl.exe'
if ($RefreshToolchain -or
    ($cachedCompiler -and [IO.Path]::GetFullPath($cachedCompiler) -eq [IO.Path]::GetFullPath($localCompiler)) -or
    (!$cachedCompiler -and (Test-Path -LiteralPath $localCompiler))) {
    if (!(Test-Path -LiteralPath $localCompiler)) {
        throw 'Missing local MSVC toolset. Run pwsh -File scripts/setup_cuda_msvc.ps1.'
    }
    $env:VCToolsInstallDir = "$portable\"
    $env:VCToolsVersion = Split-Path $portable -Leaf
    $env:Path = "$(Split-Path $localCompiler);$env:Path"
    $env:INCLUDE = "$portable\include;$env:INCLUDE"
    $env:LIB = "$portable\lib\x64;$env:LIB"
    $env:LIBPATH = "$portable\lib\x64;$env:LIBPATH"
    Write-Host "CUDA host toolset: $portable"
} elseif ($cachedCompiler -and !(Test-Path -LiteralPath $cachedCompiler)) {
    throw "CMake references a missing compiler: $cachedCompiler. See docs/windows_cuda.md to refresh the build cache."
}

if ($RefreshToolchain -or $Reconfigure -or -not (Test-Path "$BuildPath\build.ninja")) {
    Write-Host "✓ CMake 配置中..." -ForegroundColor Cyan
    if (-not (Test-Path $BuildPath)) {
        New-Item -ItemType Directory -Path $BuildPath | Out-Null
    }
    Push-Location $BuildPath
    # NOTE: -D 变量参数必须整体作为单一 token 传给 cmake.exe。历史教训：
    # ① `$BuildType` 这类变量若插值失效，字面量会被写进 CMakeCache.txt，
    #   rules.ninja 出现非法配置名（CXX_COMPILER__gmock_$BuildType），在
    #   `ninja -t recompact` 阶段崩 "expected newline, got lexing error"；
    # ② -DSDK_FOLDER=26.08-Release 这类含点号的值被拆成多个 token，吃掉
    #   后面的 `..` 源目录参数。用参数数组 + splatting（cmake @cmakeArgs）
    #   每个元素天然是单一参数，插值稳定，两种坑都规避。
    $cmakeArgs = @(
        "-G", "Ninja",
        "-DCMAKE_BUILD_TYPE=$BuildType",
        "-DRUZINO_WITH_CUDA=ON",
        "-DUSTC_HOMEWORK_PLUGINS=OFF"
    )
    if ($SdkFolder) { $cmakeArgs += "-DSDK_FOLDER=$SdkFolder" }
    if ($OutBinaryDir) { $cmakeArgs += "-DOUT_BINARY_DIR=$OutBinaryDir" }
    if ($RefreshToolchain) {
        # A compiler switch requires re-probing CUDA as well as C and C++.
        # Keep cached dependency checkouts usable offline.
        $cmakeArgs += "--fresh"
        if (Test-Path -LiteralPath $cache) {
            foreach ($entry in (Get-Content -LiteralPath $cache)) {
                if ($entry -match '^(FETCHCONTENT_SOURCE_DIR_\w+|CMAKE_MAKE_PROGRAM):\w+=(.+)$') {
                    $cmakeArgs += "-D$($Matches[1])=$($Matches[2])"
                }
            }
        }
    }
    $cmakeArgs += @("-S", $RootDir, "-B", $BuildPath)
    cmake @cmakeArgs
    if ($LASTEXITCODE -ne 0) {
        Write-Host "✗ CMake 配置失败" -ForegroundColor Red
        # 自检:cache 里的 CMAKE_BUILD_TYPE 必须是 Debug/Release/RelWithDebInfo/MinSizeRel
        # 之一。若出现字面量(如 "$BuildType" 或空),说明上面的变量插值又失效了,
        # 或 build 目录被外部污染。直接给出可操作的诊断,免得手动排查。
        $cacheFile = Join-Path $BuildPath "CMakeCache.txt"
        if (Test-Path $cacheFile) {
            $cachedType = (Select-String -Path $cacheFile -Pattern '^CMAKE_BUILD_TYPE:STRING=(.+)$').Matches.Groups[1].Value
            $validTypes = @('Debug','Release','RelWithDebInfo','MinSizeRel')
            if ($cachedType -and ($cachedType -notin $validTypes)) {
                Write-Host "  ! 诊断: CMakeCache.txt 里 CMAKE_BUILD_TYPE='$cachedType' 不是合法值。" -ForegroundColor Yellow
                Write-Host "    合法值: $($validTypes -join ', ')。通常是 build_devshell.ps1 的变量插值失效," -ForegroundColor Yellow
                Write-Host "    或 build 目录被旧缓存污染。删除 build/ 目录后重试 -Reconfigure。" -ForegroundColor Yellow
            }
        }
        Pop-Location
        exit 1
    }
    Pop-Location
}

# ======== Step 3: 构建 ========
Push-Location $BuildPath

if ($Clean) {
    Write-Host "✓ 清理中..." -ForegroundColor Cyan
    ninja -t clean
}

Write-Host "✓ 构建中..." -ForegroundColor Cyan
$buildArgs = @('--build', '.')
# One DevShell / Ninja invocation can build a related set of tests or plugins.
# Example: -Target nodes_core_test,nodes_exec_test,socket_group_bugs_test
if ($Target) {
    $targets = @($Target -split ',' | ForEach-Object { $_.Trim() })
    if ($targets -contains '') { throw "Empty build target" }
    $buildArgs += @('--target') + $targets
}
# Windows 符号构建同时运行大量编译器进程时可能出现瞬时失败。
# 优先接受调用方设置的 CMAKE_BUILD_PARALLEL_LEVEL。
if ($BuildType -eq 'RelWithDebInfo' -and -not $env:CMAKE_BUILD_PARALLEL_LEVEL) {
    $buildArgs += @('--parallel', '8')
}
# 若指定了 -LogFile，把构建输出同时写入终端和日志文件（合并 stdout/stderr）。
# 这样既保留交互式可见性，又满足无头场景的日志落盘需求（取代旧 _build_one.bat）。
# 注意：本脚本顶部设了 $ErrorActionPreference = "Stop"，而 ninja 即使在构建成功时
# 也会向 stderr 写警告/进度，PowerShell 会把 native command 的 stderr 当作 ErrorRecord，
# 在 Stop 偏好下会触发终止性错误。因此这里临时切到 Continue，调完再恢复。
$prevEAP = $ErrorActionPreference
$ErrorActionPreference = "Continue"
try {
    if ($LogFile) {
        $LogFileAbs = if ([System.IO.Path]::IsPathRooted($LogFile)) { $LogFile } else { Join-Path $RootDir $LogFile }
        $LogFileDir = Split-Path -Parent $LogFileAbs
        if ($LogFileDir -and -not (Test-Path $LogFileDir)) {
            New-Item -ItemType Directory -Path $LogFileDir -Force | Out-Null
        }
        cmake @buildArgs 2>&1 | Tee-Object -FilePath $LogFileAbs
    } else {
        cmake @buildArgs
    }
} finally {
    $ErrorActionPreference = $prevEAP
}

$buildResult = $LASTEXITCODE
Pop-Location

if ($buildResult -eq 0) {
    Write-Host "`n✓ 构建成功!" -ForegroundColor Green
} else {
    Write-Host "`n✗ 构建失败 (exit code: $buildResult)" -ForegroundColor Red
}

# 机器可读退出码：与根目录 .bat 系列使用相同的 BUILDEXIT=<code> token，
# 便于 CI/agent 解析。仅在 -MachineReadable 时输出，避免污染交互式输出。
if ($MachineReadable) {
    Write-Host "BUILDEXIT=$buildResult"
}

exit $buildResult
