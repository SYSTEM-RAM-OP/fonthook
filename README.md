# Fonthook

Windows x64 下的 **JVMTI 原生 agent**：在 Minecraft 进程内 hook `CreateFileW`，
把游戏读取的字体文件替换成你自己的 TTF，同时自动安装一个指向该字体的资源包。
无需修改游戏文件，无需安装模组。

```
java -agentpath:D:\inject\fonthook.dll -jar minecraft.jar
```

## 工作原理

1. **IAT 钩子**：启动时枚举进程内模块，只给白名单模块
   （`java.dll` / `zip.dll` / `nio.dll` / `net.dll` / `jimage.dll` / `management.dll` /
   `instrument.dll`）打 `CreateFileW` 的导入表补丁；另有监视线程每 250ms 复查，
   补上启动早期尚未加载的 `nio.dll` 等。
2. **字体替换**：当游戏打开 `*.ttf` / `*.otf`，且路径**位于游戏目录内**、
   且落在 `\font\` 或 `\fonts\` 目录下时，改为打开自定义字体。
   系统字体（`C:\Windows\Fonts`）与第三方软件自带字体一律不动。
3. **资源包装载**：在游戏目录写出 `resourcepacks\FonthookFont\`
   （`pack.mcmeta` + `assets/minecraft/font/default.json` + `uniform.json` + `myfont.ttf`），
   并改写 `options.txt`：把 `file/FonthookFont` 放到资源包列表末尾（最高优先级）、
   清空不兼容列表、把 `forceUnicodeFont` 置为 `false`。
4. **版本适配**：从游戏目录里的 `*.jar` 里解出 `version.json` 读取版本号
   （DEFLATE 与 stored 两种都支持，自带 RFC1951 inflate 实现），据此生成对应格式的
   `pack.mcmeta`。**仅支持 Minecraft 1.20.1 及以上**；更低版本只打钩子、不装资源包。

## 目录结构

```
Fonthook.sln            Visual Studio 解决方案
Fonthook.vcxproj        项目文件（Release|x64 生成 fonthook.dll）
Fonthook.def            导出表：Agent_OnLoad / Agent_OnAttach / Agent_OnUnload / FonthookStart
src/fonthook.c          DllMain、CreateFileW 钩子、IAT 补丁、JVMTI 入口、日志
src/fonthook_pack.c     版本探测、资源包安装、options.txt 改写
src/inflate.c           手写 raw DEFLATE 解压（读 jar 内 version.json 用）
```

## 构建

### Visual Studio

用 VS 2022 / 2026 打开 `Fonthook.sln`，选择 `Release | x64` 生成，
输出 `bin\Release\fonthook.dll`。

命令行等价：

```
msbuild Fonthook.sln /p:Configuration=Release /p:Platform=x64
```

项目使用 `/MT` 静态链接 CRT，生成的 DLL 只依赖 `KERNEL32.dll` / `USER32.dll`，
不需要 VC 运行库。

> `Fonthook.vcxproj` 里的 `PlatformToolset` 是 `v145`（VS 2026）。
> 用 VS 2022 的话改成 `v143`。

### MinGW-w64（可选）

```
x86_64-w64-mingw32-gcc -O2 -shared -o fonthook.dll ^
    src\fonthook.c src\fonthook_pack.c src\inflate.c
```

## 部署

1. 把 `fonthook.dll` 和一个 `myfont.ttf` 放在同一目录（例如 `D:\inject\`）。
   字体查找顺序：**DLL 所在目录** → 找不到时回退 `D:\inject\myfont.ttf`。
2. 在启动器里加 JVM 参数（**必须加在 JVM 参数栏，不是游戏参数栏**）：

   ```
   -agentpath:D:\inject\fonthook.dll
   ```

   或使用全局环境变量（对所有 Java 进程生效）：

   ```
   setx JAVA_TOOL_OPTIONS "-agentpath:D:\inject\fonthook.dll"
   ```

3. 启动游戏后，日志写在 `D:\inject\fonthook_debug.log`。

### 日志样例

```
[fonthook] DllMain 进入 (ATTACH)
[fonthook] Agent_OnLoad 触发（JVMTI -agentpath）
[fonthook] 自定义字体路径 = D:\inject\myfont.ttf
[fonthook] 共 392 个模块，只给白名单模块打补丁
[fonthook] 补丁统计：成功 3 处
[fonthook] 游戏目录 = D:\mc\.minecraft\versions\1.20.4-Fabric_0.19.5
[fonthook] 探测版本 = 1.20.4 (pack_format=18)
[fonthook] 已写入资源包 ...\resourcepacks\FonthookFont (pack_format=18)
[fonthook] options.txt 已更新，加入 file/FonthookFont
[fonthook] 命中字体请求: ...\resourcepacks\FonthookFont\assets\minecraft\font\myfont.ttf
[fonthook] 已用自定义字体顶替
```

## 注意事项

- **不包含字体文件**：`myfont.ttf` 请自备，并遵守字体自身的授权（本项目测试用
  Maple Mono NF CN，SIL OFL 1.1）。
- `options.txt` 的 `forceUnicodeFont` 必须为 `false`，否则游戏会改用 `uniform`
  字体，绕开 `default.json`。本工具会自动改，但进游戏后手动打开“强制使用 Unicode
  字体”仍然会覆盖。
- 部分模组（例如 ModernUI）会接管文本渲染并忽略资源包里的 `size` 设置，
  字号以模组自身规则为准；此时可游戏内按 `F3+T` 重载资源包看效果。
- 只支持 Windows x64；只在 JVM 启动早期加载（`-agentpath` / `-javaagent`）时稳定。
  用 `VirtualMachine.loadAgent` 附加到已运行进程会崩在 `System.load` 里面，属已知限制。
