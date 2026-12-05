## Fonthook 1.0.0

Windows x64 的 Minecraft 字体替换 agent 首个发行版。在游戏进程内 hook `CreateFileW`，
把游戏读取的字体文件换成你自己的 TTF，并自动安装一个指向该字体的资源包。
不改游戏文件，不装模组，不动启动参数以外的任何东西。

### 下载

| 文件 | 说明 |
|---|---|
| `fonthook.dll` | 唯一需要的文件，放入任意目录后在启动器 JVM 参数里引用 |

字体文件 `myfont.ttf` 请自备，与本 DLL 放在**同一目录**即可（不随发行版分发）。

### 用法

在启动器的「版本设置 → 高级 → **JVM 参数**」栏填入：

```
-agentpath:<DLL 所在目录>\fonthook.dll
```

例如 `-agentpath:D:\inject\fonthook.dll`。

> `-agentpath` 是**填进 JVM 参数栏的值**，不是启动命令。游戏仍由启动器正常启动。

### 功能

- **IAT 钩子**：只给白名单模块（`java.dll` / `zip.dll` / `nio.dll` / `net.dll` /
  `jimage.dll` / `management.dll` / `instrument.dll`）打 `CreateFileW` 导入表补丁，
  另有 250ms 监视线程补上启动早期尚未加载的模块。
- **只改游戏目录内的字体**：`C:\Windows\Fonts` 等系统字体、第三方软件自带字体
  一律不动，避免破坏 ModernUI 等模组的系统字体回退。
- **自动装包**：在游戏目录写出 `resourcepacks\FonthookFont\`
  （`pack.mcmeta` + `font/default.json` + `font/uniform.json` + 字体），
  并改写 `options.txt`：`file/FonthookFont` 置于资源包列表最高优先级、
  清空不兼容列表、`forceUnicodeFont` 置为 `false`。
- **版本自适应**：自带 RFC1951 inflate 实现，从游戏 jar 内解出 `version.json`
  读取版本号（DEFLATE / stored 两种存储方式都支持），据此生成对应格式的
  `pack.mcmeta`；jar 不可解析时回退用版本目录名识别。
- **支持范围**：Minecraft **1.20.1 及以上**。低于 1.20.1 只打钩子、不装资源包
  （1.13 之前的版本没有 TTF 字体系统）。
- **零外部依赖**：`/MT` 静态链接 CRT，DLL 仅依赖 `KERNEL32.dll` 与 `USER32.dll`，
  不需要安装 VC 运行库。

### 兼容性

- 平台：Windows x64
- JDK：8 / 17 / 21 / 25 实测均可加载（`-agentpath:... -version` 全部 exit 0）
- 启动方式：**仅支持 JVM 启动早期加载**（`-agentpath`）。用
  `VirtualMachine.loadAgent` 附加到已运行进程会崩在 `System.load` 内部，属已知限制。

### 已知问题

- `forceUnicodeFont` 必须为 `false`。本工具会自动改，但进游戏后手动打开
  「强制使用 Unicode 字体」仍会覆盖它，导致字体回退到 unifont 位图。
- 部分模组（如 ModernUI）会接管文本渲染并忽略资源包里的 `size` 设置，
  字号以模组自身规则为准。此时可游戏内按 `F3+T` 重载资源包查看效果。
- 日志固定写入 `D:\inject\fonthook_debug.log`（该路径为硬编码）。

### 构建信息

- 工具链：Visual Studio 2026（MSVC 14.52，PlatformToolset `v145`），`Release | x64`
- 产物：`fonthook.dll`，176128 字节
- SHA256：`2B11131F7F5326395EC8B98CBCCCCE74A30DAEE55C3774D0A586DF822AC0784F`
