# 游戏服务器宿主契约与回环联调

自定义服务器项目必须在服务端 GameLogic 中提供本端 Host，可以同时提供客户端入口。[脚本入口](../../../GRuntime/Api/RuntimeScriptApi.h)发布脚本和游戏模块目录，当前脚本 ABI 为 23，Runtime ABI 为 13。Player 的[服务器入口](../../Api/GameSproutHost/ServerHostApi.h)单独采用 ABI 1。普通项目无须导出服务器入口。使用同版本的 C++20 SDK、目标架构和运行库构建 Player 与 GameLogic。

服务器根据版本 4 的项目设置[选择物理后端](../Hosting/README.md#启动时选择物理后端)，可在 `--hosted` 后追加一次 `--physics-backend Jolt` 或 `--physics-backend PhysX`。自定义 Host 仍由项目确定入场规则，内置连接的 `GS.REPL.9` 握手仅用于内置连接。服务器每步推进 `1 / SimulationHz` 秒。自定义 Host 可通过 `GetProjectSettings().SimulationHz` 读取本端频率，并由项目协议核对客户端频率。

宿主类型位于 `GameSproutHost` 命名空间。服务器代码包含 `<GameSproutHost/ServerHostApi.h>`，世界接口仍使用 `GRuntime::IGRuntime`。CMake 项目引入 [HostApi.cmake](../../HostApi.cmake) 后链接 `GameSproutHost::Api`，即可同时使用这两个公开接口。只消费 Runtime 的项目无需引入宿主 SDK。

## 项目和宿主如何配合

1. Player 校验启动信息，加载 GameLogic 并登记脚本和游戏模块。按 `ServerHostEntryName` 查找 `GetGameSproutServerHost`，用 `fGetServerHost` 调用。若只提供客户端入口、函数表为空、版本不符或任一回调缺失，应拒绝启动，不调用项目回调。函数表必须保持到动态库卸载。
2. 在场景加载并成功执行 `BeginExecution` 后，用空的 `void* state` 和全新的 `ServerHostStatus` 调用 `Start(runtime, launch, state, status)`。一进入 Start 就必须安排一次 Stop，覆盖分配前失败、部分初始化、取消、租约终止和正常退出。状态内存始终由项目分配和释放。
3. 项目根据 `ListenHost`、主机字节序的非零 `Port` 和 `Transport` 精确绑定所分配的 TCP 或 UDP 端点，绑定失败时报告 `bind`，不能回退到任意空闲端口。启动值还包括实例、分配、模板、构建、启动 ID、代次、宿主协议号和业务键值对。`Context` 最多 16 个获准的业务键，值为 1 至 256 字节的 UTF-8 字符串。凭据、控制地址和完整启动报文留在 Player。
4. 主循环每次用新状态调用 `Tick(runtime, state, phase, status)`。宿主负责控制面上报、截止时间、租约与授权。业务初始化较慢时应让出主循环，在后续 Tick 继续推进。人数为当前连接数，不能用人数为零推断已完成排空。
5. 在销毁执行会话前调用 `Stop(runtime, state)`。项目停止接入、关闭套接字、撤销订阅、结束工作线程并释放状态。Player 随后调用 `EndExecution`，释放世界，最后卸载 GameLogic。回调全部在 Runtime 所属线程串行执行，不在 Runtime 的其他回调内重入，异常不得跨越动态库边界。

`runtime` 仅在本次回调中借用。`launch` 的字符串视图、上下文数组和元素仅在 Start 内有效，需要留存的业务值必须复制。失败结果的字符串由项目持有到下一次回调，Player 须在 Stop 前复制。只报告稳定代码、合法阶段和最多 512 字节的脱敏简述，禁止拼接启动报文或业务上下文。

| Player 给出的阶段 | 项目可报告的正常状态 | 操作边界 |
| --- | --- | --- |
| Start 或 Starting | Starting，之后 Ready | 已绑定且业务初始化完成才报告 Ready。等待授权时保持 Ready，人数为 0，不接客 |
| Serving | Ready | 仅在收到就绪确认且租约有效的本次调用中接收新玩家，报告实际人数 |
| Draining | Draining，之后 Drained | 立即拒绝新玩家，仅完成已有业务。可安全退出且人数为 0 才报告 Drained，不再恢复接入 |

任何阶段均可返回 Failed，阶段使用 `bind`、`load`、`init`、`run` 或 `drain`。失败和排空完成都是终态，不再调用 Tick。初始化尚未结束时也要允许直接停止或进入排空。状态矛盾、租约失效或停止指令下不能继续提供服务。

## macOS 回环验收

使用 AppleClang、CMake 和同架构的 Runtime SDK。在仓库根目录运行下列命令，先把 `sdk` 设为含 `libGRuntime.dylib` 的绝对目录。单人和多人测试各自在自己的构建子目录生成 `Fixture/Release/libGameLogic.dylib`，不会写入 SDK。

```sh
work=$(mktemp -d)
cmake -S GameSprout/GPlayer/Tests -B "$work/tests" -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DGRUNTIME_BINARY_DIRECTORY="$sdk"
cmake --build "$work/tests" --target PlayerHostSdkBoundaryChecks PlayerServerHostChecks PlayerMultiplayerChecks
ctest --test-dir "$work/tests" -R '^Player\.HostContract\.' --no-tests=error --output-on-failure
```

也可将 `ServerHost.cpp` 单独导入测试工程。使用脚本工具生成的动态库复验时，执行 `"$work/tests/ServerHost/PlayerServerHostChecks" "$sdk" /绝对路径/libGameLogic.dylib`。测试只绑定 IPv4 回环地址，使用非阻塞 UDP，未启用端口复用。它验证进程内回调和端口生命周期，不涉及 Hosting 控制器。复测后核对临时目录的归属、占用和链接情况，再清理本次生成的文件。

## Windows 构建最小 DLL

以下夹具只用于 Windows 本机回环测试，不提供正式游戏协议或身份认证。所有命令从仓库根目录开始，示例采用 Visual Studio 2026 ARM64 开发者 PowerShell 和匹配的 Release Runtime SDK。将 DLL 放进本次测试包的服务器可执行文件旁，避免覆盖已发布的产物。

```powershell
$rt = (Resolve-Path GameSprout/GRuntime).Path
$player = (Resolve-Path GameSprout/GPlayer).Path
$source = "$player/Tests/ServerHost"
$work = Join-Path $env:TEMP ("GS-ServerHost-" + [guid]::NewGuid().ToString("N"))
New-Item -ItemType Directory -Path $work | Out-Null
Push-Location $work
try {
    cl.exe /nologo /DTEST_SERVER_TARGET /std:c++20 /utf-8 /EHsc /O2 /MD /I"$player/Api" /I"$rt/Api" /LD "$source/ServerHost.cpp" "$source/EmptyGameLogic.cpp" /Fe:GameLogic.dll
    if ($LASTEXITCODE) { throw "独立 DLL 构建失败" }
    dumpbin /exports GameLogic.dll | Select-String 'GetGameSprout'
} finally { Pop-Location }
```

独立路径用 [EmptyGameLogic.cpp](EmptyGameLogic.cpp) 提供零脚本、零模块目录。[ServerHost.cpp](ServerHost.cpp) 只导出服务器入口，并为 MSVC 自动链接 `ws2_32.lib`。走[项目脚本工具](../../../Module/ScriptCompiler/Tools/README.md)时只将 `ServerHost.cpp` 导入测试工程的 Assets，保留工具生成的源文件身份与工程程序集身份。不要导入 `EmptyGameLogic.cpp`，脚本工具会生成同名入口。

```powershell
& ./Bin/Windows_arm64/Tools/GameSproutScriptBuild.exe "--ProjectRoot=$project" --target server
if ($LASTEXITCODE) { throw "项目 DLL 构建失败" }
$projectDll = "$project/Library/ScriptBuildServer/Build/Output/GameLogic.dll"
```

## 运行测试

沿用上面的 `$work` 和 `$source`，指定与 Player 匹配的 Runtime DLL 目录。测试加载真实的 Runtime，建立场景并启动执行会话。夹具用本机随机空闲端口作为分配值，还会占用同一端口触发冲突。测试覆盖授权前隔离、上下文副本、慢启动、人数、排空、三阶段失败、取消、停止配对与端口重绑。

```powershell
$sdk = (New-Item -ItemType Directory -Path "$work/sdk").FullName
foreach ($file in 'GRuntime.dll', 'GRHI.dll', 'SDL3.dll') {
    Copy-Item -LiteralPath "Bin/Windows_arm64/PlayerTemplate/Windows/$file" -Destination $sdk
}
cmake -S $source -B "$work/build" -G "Visual Studio 18 2026" -A ARM64 "-DGRUNTIME_BINARY_DIRECTORY=$sdk"
cmake --build "$work/build" --config Release --target PlayerServerHostChecks
ctest --test-dir "$work/build" -C Release -R '^Player\.HostContract\.ServerHost$' --no-tests=error --output-on-failure
& "$work/build/Release/PlayerServerHostChecks.exe" $sdk "$work/GameLogic.dll"
```

独立 CMake 构建的夹具在 `$work/build/Fixture/Release/GameLogic.dll`。若选择零脚本、零模块的测试工程，还可把最后一个参数改成 `$projectDll`，复核脚本编译工具生成的候选库。联调后核对 `$work` 的归属、占用与链接情况，移除本次临时构建目录。

## 回环协议和故障注入

测试端只绑定 `127.0.0.1` 的 UDP 端口，其他地址、TCP 和零端口都拒绝。每条命令是独立的 UTF-8 数据报，不附加换行或终止符。首次授权时先丢弃排队报文，待监听队列为空才开放。测试端应在获得授权后重试探测，并复用同一个 UDP 源端口。

| 发送 | 收到 | 条件 |
| --- | --- | --- |
| `ping` | `pong` | 已授权且未排空 |
| `instance` | 原始实例 ID | 已授权且未排空 |
| `sessionRef` | 上下文中该键的原值 | 已授权且未排空，缺失时不答复。仅传无敏感信息的测试引用 |
| `join` | `joined` | 仅允许一个回环来源端口，重复加入保持人数 1 |
| `leave` | `left` | 当前参与者退出，人数归零。排空时仅允许这条操作 |

所有测试键都须由模板明确允许，值是字符串。`startDelayMs` 与 `drainDelayMs` 默认为零，可填 0 至 60000 的十进制整数。排空同时等待计时结束和参与者退出。`failStage` 可填 `init`、`run` 或 `drain`，分别在初始化结束、首次服务或排空时报告故障。省略该键表示不注入故障。控制服务的真实上报、授权及进程回收需要通过 Player 单独联调。
