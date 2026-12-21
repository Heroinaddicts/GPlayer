# 移动端和 Linux 导出

Android、iOS、HarmonyOS 和通过 Lima 构建的 Linux Player 需要目标平台可用的 SDL 源码。含 GPU 适配器等引擎扩展的源码与桌面 SDL 二进制 SDK 用途不同。Windows 本机多人运行和 Windows 自带的 Linux x64 远程调试构建均不读取这里的导出配置。

## 本机选择

在当前游戏工程的 `UserSettings/PlayerExport.json` 存放本机选择。此文件已加入引擎的 Git 忽略规则，独立游戏工程也应忽略该文件。最小配置只需要 `Version` 数字 1 和 `SDLSource` 绝对路径。

```json
{
  "Version": 1,
  "SDLSource": "/Users/me/SDK/SDL",
  "iOS": { "sdk": "iphonesimulator" },
  "Linux": { "instance": "gamesprout-linux", "preview-frames": "60" }
}
```

编辑器在 TaskApi 构建任务中读取一次快照。平台子对象和其中的选项都可省略。除版本号外，选项值均为非空单行字符串，文件和工具路径一律为绝对路径。文件上限 64 KiB，拒绝目录链接、文件链接、未知字段和非法 JSON。实际构建前检查 `SDLSource/CMakeLists.txt`。没有配置时可切换平台，iOS 默认使用真机资源配置。更新文件后重新构建，在鸿蒙构建面板可重新检查设备和签名。

| 平台 | 可选字段 | 默认行为 |
| --- | --- | --- |
| Android | `application-id`、`build-tools`、`ninja`、`keystore`、`key-alias`、`store-password-file`、`key-password-file` | 应用标识 `org.gamesprout.player`，Build Tools 35.0.0，CMake 查找 Ninja，使用 Android 调试签名 |
| iOS | `sdk`、`bundle`、`deployment`、`team`、`device` | `iphoneos` 或 `iphonesimulator`，默认真机，`com.gamesprout.player`，iOS 16.0。真机安装需要签名团队和设备标识 |
| HarmonyOS | `signing-config`、`jolt-source` | 构建配置管理应用标识、名称、版本、API 和输出类型。设备与工具目录在本机构建面板选择。未指定 Jolt 时由原有 CMake 依赖声明处理 |
| Linux | `lima`、`instance`、`preview-frames` | 标准路径发现 limactl，实例 `gamesprout-linux`，默认启动后脱离预览进程。详见 [Linux 导出](Linux/README.md) |

## 签名

Android 自定义签名需一起指定密钥库、别名及两个密码文件路径。密码按一行一份写入仅本机用户可读的私有文件，建议放在工程外。使用两条独立路径，避免签名工具将同一路径的第二次读取当作下一行。密码不会经过进程参数或环境。Android 的通用调试签名也通过临时文件传入，随 APK 暂存目录清理。

鸿蒙签名面板可选择读取项目本机配置、未签名或指定 DevEco 签名配置。前者用 `signing-config` 指向一个本机私有 JSON 文件，其中包含一项 DevEco `signingConfigs` 对象。缺省时导出未签名 HAP。面板选择未签名或指定文件时，以该选择为准。导出 DevEco 工程不带签名材料。签名 HAP 使用独立临时工程，正常完成或出错退回时清理。不得将签名材料放进工程、仓库或命令行。

## 脚本与验证

各平台 `Export.sh` 在 `build` 或 `run` 之前读取成对的 `--选项名 值`。`SDLSource` 对应 `--sdl-source`，其余平台字段名与脚本选项同名。鸿蒙额外使用 `--application-id`、`--app-name`、`--version-name`、`--version-code`、`--compatible-api`、`--target-api`、`--output-kind`、`--toolchain`、`--device`。CMake 缓存参数 `-D` 属于显式构建输入。Android SDK、NDK、Java、Xcode 和 DevEco 继续使用各自标准工具链发现机制。

从引擎仓库根目录执行 `python3 -B GameSprout/Tests/ProjectSettings/PlayerExportScripts.py -v` 可在 Bash 主机核对参数、模拟 Android 签名和鸿蒙打包失败，测试实际生成鸿蒙 Stage 配置。`GameSprout/Tests/ProjectSettings` 的 CMake 目标 `PlayerExportOptionsChecks` 检查编辑器本机选项读取及平台隔离。上述测试不进行设备安装和生产签名。
