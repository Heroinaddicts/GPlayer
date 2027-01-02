# Linux 构建

## Linux x64 托管服务器模板

引擎开发者可在 Linux 或 WSL 里运行 [BuildServerTemplate.cmake](BuildServerTemplate.cmake)。脚本分别构建 Release 的 Runtime 和 GameSproutServer，两个目标都启用 `GAMESPROUT_SERVER_ONLY=ON`。构建和运行都无需图形设备、SDL、GRHI 动态库或 libcurl。

准备 CMake 3.24 或更高版本、Ninja、GCC 13 和 GNU binutils。x86_64 构建机使用本机编译器，ARM64 构建机安装 `g++-x86-64-linux-gnu` 和 `binutils-x86-64-linux-gnu`。在仓库根目录执行以下命令，示例将缓存和模板放在两个独立目录。

```sh
work="$HOME/.cache/gamesprout-linux-server"
export CMAKE_BUILD_PARALLEL_LEVEL=4
cmake -DBUILD_DIRECTORY="$work/build" \
    -DOUTPUT_DIRECTORY="$work/templates/linux-amd64" \
    -P GameSprout/GPlayer/Platforms/Linux/BuildServerTemplate.cmake
```

命令默认同时构建 Jolt 与 NVIDIA PhysX CPU。新建项目时，macOS 默认选择 Jolt，Linux 等其他平台默认选择 PhysX。导出 Linux 服务器时保留项目中已保存的 `PhysicsBackend`，例如从 macOS 导出的 Jolt 项目在 Linux 上仍使用 Jolt。

首次配置由 GPhysics 下载并核对所选后端的锁定版本。已有同版源码时，在 `-P` 前传入对应的绝对路径。

| 参数 | 所需文件 |
| --- | --- |
| `-DFETCHCONTENT_SOURCE_DIR_GAMESPROUT_JOLT=/路径/JoltPhysics` | `Build/CMakeLists.txt` |
| `-DFETCHCONTENT_SOURCE_DIR_GAMESPROUT_PHYSX=/路径/PhysX` | `physx/include/foundation/PxPhysicsVersion.h`，参数指向包含 `physx/` 的仓库根目录 |

仅需 Jolt 时追加 `-DGPHYSICS_ENABLE_PHYSX=OFF`，仅需 PhysX 时追加 `-DGPHYSICS_ENABLE_JOLT=OFF`。至少保留一个后端。每次调用重新指定后端和本地源码路径，省略参数会恢复默认双开并清除之前的路径覆盖。切换工具链时使用独立缓存。项目或 [--physics-backend](../../Tests/Hosting/README.md#启动时选择物理后端) 选择未编入模板的后端时，服务器启动失败。

脚本检查两个 ELF 的架构和动态依赖，去除符号后校验新服务器的Framework 模块版本和游戏连线协议版本，再写入指定模板目录并输出 SHA-256。目标目录可不存在、为空，或仅包含 `GameSproutServer` 和 `libGRuntime.so`。遇到符号链接、子目录或其他文件会停止，不清空目录。

服务器目标固定为 Linux x64。交叉编译时，Runtime 与 Server 共用 `$work/build/Runtime/sdk` 中的目标库。供 Windows 编辑器打包时，按编辑器自身架构将两件产物一起放入 `Bin/Windows_x64/ServerTemplate/linux-amd64/` 或 `Bin/Windows_arm64/ServerTemplate/linux-amd64/`。设置了 `GAMESPROUT_BIN_DIRECTORY` 时，从指定目录直接进入 `ServerTemplate/linux-amd64/`。目标 Linux 机器需要相匹配的 glibc 与 libstdc++。

### 服务器与项目脚本的版本校验

[ServerMain.cpp](../../Server/ServerMain.cpp) 在全局作用域调用一次 `GSF_EMBED_FRAMEWORK_VERSION()`。Linux 服务器在只读 ELF 节 `.gsframework` 中记录 [FrameworkApi.h](../../../GameSproutFramework/Api/GameSproutFramework/FrameworkApi.h) 的 `FrameworkModuleVersion`。这一版本描述宿主与脚本间的本地二进制接口，与游戏连线握手和 Hosting 控制协议分别管理。

[共享 CMake 函数](../../../Tools/LinuxFrameworkVersion.cmake) 从同一份公开头读取模块版本。`.gsframework` 长 19 字节，依次为 ASCII 前缀 `GSFRWK:`、左侧补零至 10 位的十进制版本号、`!` 和一个 NUL。

[ReplicationWire.cpp](ReplicationWire.cpp) 只编入 Linux 服务端。它与握手及入场控制消息共用 [ReplicationWire.h](../../Api/ReplicationWire.h) 的协议标识。`.gswire` 当前为 10 字节，依次为 ASCII `GS.REPL.9` 和一个 NUL。`.gsconfig` 取自 [IConfigData::ServiceName](../../../GameSproutFramework/Api/GameSproutFramework/ConfigData.hpp)，当前为 ASCII `GFramework.ConfigData.1` 和一个 NUL，共 24 字节。即使项目没有配置表，宿主也必须声明该能力。

[模板校验](CheckServerMarkers.cmake) 在 `strip --strip-unneeded` 后用 GNU `readelf -SW` 定位 `.gsframework`、`.gswire` 和 `.gsconfig`，每节都必须唯一、已分配、只读且不可执行，类型为 `PROGBITS`。脚本按文件偏移逐字节核对各节。其他位置的同名字符串无效。模板不额外附带版本文件。

项目自定义 Host 仍使用项目协议。所有服务器 GameLogic 都需要与宿主相同的 `.gsframework` 标记，以及版本 7、目标端 1 和唯一的 `GetGameSproutServerTarget` 端标识。构建脚本工具时使用 `--target server`。

更新时，原目录中的 x86-64 ELF 可以缺少标记。新服务器的标记缺失、重复、格式错误或与当前头文件不符时，构建在安装任一新文件前停止，原模板保持不变。此时检查本次构建采用的 Server 源码、Framework 头文件和工具脚本是否来自同一版本，重新构建模板与项目脚本。

在仓库根目录可用以下命令运行[轻量校验](../../Tests/Hosting/check_server_template.py)。它在 Linux 临时目录中使用上述交叉工具链和真实安装脚本构建微型 ELF，覆盖双后端参数、同缓存切换、异常标记拒绝、无标记旧目录重建和 SDK 升版，无需下载物理 SDK 或启动游戏。

```sh
python3 -B GameSprout/GPlayer/Tests/Hosting/check_server_template.py
```

编辑器打包时另放入同架构的 `libGameLogic.so` 和 `Game/` 数据。Hosting 使用 `GameSproutServer --hosted` 传入启动上下文。服务端从实际可执行程序所在目录加载包，通过本机回环地址收发控制消息。Framework 默认监听本机回环，受信调试网络可由控制器通过 `--direct-ipv4=<本机 IPv4 地址>` 指定本机网卡，使用明文可靠 UDP 直连。详细约定与独立复测命令见[后台测试](../../Tests/Hosting/README.md)。

## macOS 通过 Lima 导出 Linux Player

macOS Editor 通过 Lima 的 Linux 虚拟机构建目标 ELF。产物架构随 Linux 构建机，可用 ARM64 或 x86_64。默认实例名是 `gamesprout-linux`。使用 Homebrew 安装 Lima 后，启动并配置 Ubuntu 构建机。

```sh
limactl start --name=gamesprout-linux --vm-type=vz --mount-none --cpus=4 --memory=6 --disk=20 --containerd=none template:ubuntu-24.04
limactl shell --workdir=/ gamesprout-linux -- sudo apt-get update
limactl shell --workdir=/ gamesprout-linux -- sudo apt-get install -y build-essential cmake ninja-build clang pkg-config rsync libx11-dev libxext-dev libxrandr-dev libxcursor-dev libxi-dev libxfixes-dev libxss-dev libxtst-dev libxkbcommon-dev libvulkan1 mesa-vulkan-drivers xvfb xauth
```

在 Editor 中切换到 **Linux** 或 **Linux Server** 后构建 `.tar.gz`。解压后运行 `./GPlayer`。Linux Server 使用同一套 Runtime 和 GameLogic，以无窗口模式启动。Linux 图形版需要 Vulkan 和桌面会话。在无桌面的构建机中，Build And Run 通过 Xvfb 启动，画面留在虚拟显示器里。Exporter 确认首帧后即返回。它输出 Linux VM 中的进程 PID 和日志路径，可在 VM 中向 PID 发出 TERM 关闭预览。

如需指定构建机，在工程的 `UserSettings/PlayerExport.json` 中填写本机选项。示例中 `SDLSource` 为源码绝对路径，Linux 三个可选项都用字符串。省略 `preview-frames` 后预览持续运行。

```json
{
  "Version": 1,
  "SDLSource": "/Users/me/sdk/SDL",
  "Linux": { "lima": "/opt/homebrew/bin/limactl", "instance": "gamesprout-linux", "preview-frames": "60" }
}
```

单独运行脚本时将 `--sdl-source /absolute/SDL`、`--lima /absolute/limactl`、`--instance gamesprout-linux`、`--preview-frames 60` 放在 `build` 前。Linux VM 本机编译的缓存按目标架构保存在 `~/.cache/gamesprout-linux-player/Linux_x64` 或 `~/.cache/gamesprout-linux-player/Linux_arm64`，工程资源只传输到当次任务的临时目录。
