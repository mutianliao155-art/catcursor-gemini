# 猫猫光标 · CatCursor Native 二创版

一款运行在 Windows 10/11 上的低占用桌面宠物 / 动态猫猫光标，基于原生 C++17 与 Win32 API 实现，使用 WIC 解码精灵图，纯 GUI 无控制台黑框。可直接启动可执行文件，完整 Gemini 皮肤依赖 `assets/` 目录中的素材，运行时请保留仓库原有目录结构。

> 本项目为社区非官方二创版本，基于 [nemo-tutu/catcursor-native](https://github.com/nemo-tutu/catcursor-native) 整理与二次开发；其架构与交互灵感源自 [SpaceX-Vision/CatCursor](https://github.com/SpaceX-Vision/CatCursor)（MIT License）。

## 效果预览

<div align="center">
  <img src="docs/promo/01_hero_chase.gif" width="640" alt="追逐逗猫棒与单击轻跳" />
</div>

| 拖球双腿奔跑 | 丰富情绪反馈 |
| :---: | :---: |
| <img src="docs/promo/02_yarn_push.gif" width="380" alt="拖球双腿奔跑" /> | <img src="docs/promo/03_emotions_showcase.gif" width="380" alt="丰富情绪反馈" /> |

<div align="center">
  <img src="docs/promo/04_gemini_specs.gif" width="640" alt="Gemini 猫猫娘与核心特性" />
</div>

## Gemini 主题皮肤的创作过程

紫发猫猫娘是基于 **Gemini 非官方拟人化二创形象** 再创作的桌宠皮肤。项目作者把已有的角色表情包作为参考图发给 Google Gemini，借助 AI 调整姿势和表情，生成适合桌宠交互的动作图。例如，拖拽时双手向前推的动作使用 `assets/sprites/push.png`。项目随后对贴图进行透明通道处理、尺寸优化和骨骼动画适配。

这是个人兴趣项目，与 Google、上游开发者及参考图作者没有官方合作或背书关系。项目用于学习和非商业交流。**代码采用 MIT 许可，美术素材的分发授权仍待核实。** 图标来源单独核对。

- [美术素材与使用范围](ASSETS_LICENSE.md)列出各类素材的来源、授权状态和使用注意事项。
- [项目致谢](CREDITS.md)记录上游代码、角色参考和制作分工。

## v1.1.1 发布与核验（推荐下载）

最新版本 [GitHub Release v1.1.1](https://github.com/mutianliao155-art/catcursor-gemini/releases/latest) 已发布。**请优先下载 `catcursor-gemini-v1.1.1-win64.zip`**，完整解压后保留目录结构，直接双击根目录 `catcursor.exe` 即可运行。

| 项目 | 核验结果 |
| --- | --- |
| 8 层骨骼与 4 张新姿态 | 新增 `head_base`、`ear_l`、`ear_r`、`torso_base`、`arm_l`、`arm_r` 共 6 张拆件与 `stretch`、`startle`、`pounce`、`happy` 共 4 张新姿态（12/12 完整精灵集），缺图或损图时自动无损回退至程序化/旧部件渲染。 |
| 动作与物理扩展 | 实装正反 360° 滚轮空翻（支持连滚与反转收尾）、起居睡眠/伸懒腰链、左/右/连击拍爪、Dash 蓄力前摇与冲刺、加载动画，以及拖球切文字选择自动释放抓取状态。 |
| 性能与真机实测 | PE Subsystem 为 `2`（纯 GUI 无黑框），通用 `-mcpu=x86_64` 编译（无 AVX-512 闪退）；`--verify-v11`、`--self-test` 全绿（`gdi_delta=0`, `user_delta=0`）；`--bench-gemini 20`（2245 帧）平均每帧 `1.48ms`、峰值内存 `11.5 MB`；启停与 `--guard` 守护恢复零残留。 |
| 美术素材说明 | [ASSETS_LICENSE.md](ASSETS_LICENSE.md) 已更新记录 v1.1 四张新姿态与拆件来源。代码采用 MIT 许可；原参考角色、贴图与图标的公开分发授权仍待核实。 |

## 功能与阶段升级

### 8 层 Live2D 混合骨骼（v1.1.0 升级）

- 在 `src/sprite_skin.h` 中升级为 8 层混合部件骨骼，结合 `assets/sprites/rig/` 拆分素材（`head_base.png`、`ear_l.png`、`ear_r.png`、`torso_base.png`、`arm_l.png`、`arm_r.png`，保留 `head.png`、`torso.png` 供缺图回退）：
  1. 多节弹簧猫尾（实时程序绘制）；
  2. 后臂图层；
  3. 后腿 2 节 IK（实时程序绘制）；
  4. 前腿 2 节 IK（实时程序绘制）；
  5. 高清躯干图层（`torso_base.png`）；
  6. 前臂图层；
  7. 高清头部图层与独立颈部二次弹簧（`head_base.png` + 实时自然眨眼）；
  8. 独立左右猫耳图层（`ear_l.png`、`ear_r.png`）。
- 支持 2.5D 平滑转身、180° 交替迈步、移动惯性跟随与动作过渡；睡眠、眩晕、呼噜、伸懒腰、受惊、飞扑、开心等特殊状态使用表现力更强的 12 张整帧精灵图。

### 交互与体验

- 滚轮 360° 空翻：上下滚动鼠标滚轮触发正反 360° 翻转，支持连续滚动与中途反转平滑收尾。
- 丰富动作反馈：包含单击左/右键及连击拍爪、轻跳、Dash 蓄力前摇与冲刺、起居睡眠→醒来伸懒腰、受惊、飞扑、开心与加载动画。
- 拖球双腿奔跑：按住左键拖动毛线球时，小猫伸出双爪推动毛线球并交替迈步奔跑/跟随。
- 拖选文本自动半透明：使用文本光标（`IDC_IBEAM`）拖动选中文字时，自动释放毛线球抓取并隐藏毛线球，将猫猫平滑淡出为半透明，松开鼠标后自动恢复，不遮挡所选文字。
- 纯 GUI 无黑框：`build.ps1` 使用 `-Wl,--subsystem,windows` 链接为 Windows GUI 子系统，双击 `catcursor.exe` 不弹出控制台窗口。
- 程序退出或暂停时恢复系统指针；内置 `--guard` 守护进程在异常退出后自动还原，也可使用恢复命令手动恢复。

## 环境要求

- Windows 10/11 x64
- PowerShell 5.1+（Windows 自带）或 PowerShell 7+
- Zig 0.13.0（`zig.exe` 位于 PATH，或通过环境变量 `ZIG_EXE` / `build.ps1 -Zig <path>` 指定）

## 构建

在仓库根目录执行：

```powershell
# 使用 PATH 中的 zig，或 ZIG_EXE 指定的 zig
.\build.ps1

# 显式指定 Zig 路径
.\build.ps1 -Zig 'C:\path\to\zig.exe'
```

- 脚本仅使用仓库相对路径，不依赖本机固定目录。
- 构建产物为 `build\catcursor.exe`；编译日志写入 `build\build.log` 与 `build\build.err.log`，Zig 缓存限制在 `build\.zig-cache\`。
- 验证 PE 子系统（`2` 表示 `WINDOWS_GUI`）：

```powershell
$bytes = [System.IO.File]::ReadAllBytes((Resolve-Path '.\build\catcursor.exe'))
$pe = [BitConverter]::ToInt32($bytes, 0x3C)
[BitConverter]::ToUInt16($bytes, $pe + 0x5C)  # 应输出 2
```

## 使用

```powershell
# 启动猫猫光标（若 exe 不存在会自动先构建）
.\start.ps1

# 强制重新构建并启动
.\start.ps1 -Build

# 运行内置自测（会创建实际窗口并写删 HKCU 测试键，全部通过时退出码为 0）
.\start.ps1 -SelfTest

# 恢复系统原始鼠标指针
.\start.ps1 -Restore

# 渲染基准测试（结果写入 build\bench.log）
.\start.ps1 -Bench -BenchSeconds 4
```

也可以直接运行可执行文件或使用命令行参数：

```powershell
.\build\catcursor.exe --self-test
.\build\catcursor.exe --verify-v11
.\build\catcursor.exe --restore
.\build\catcursor.exe --bench-gemini 20
```

启动后程序会临时替换当前会话的鼠标指针；正常退出、暂停或执行恢复命令时会还原系统指针。若程序异常退出未能恢复，请执行 `.\start.ps1 -Restore` 或 `.\build\catcursor.exe --restore`。

## 本阶段升级记录（2026-12-27 ~ 2026-12-28）

- [x] **v1.1.1 骨骼手部视觉精修**：躯干默认优先使用高清原画 `assets/sprites/rig/torso.png` 展现自然精致的女仆双手，移除突兀的程序化线条手臂叠加，同时完整保留独立动态双耳、12 张姿态、滚轮 360° 空翻与全部 v1.1 新特性。
- [x] **v1.1.0 动作丰富化与 8 层骨骼升级**：新增 4 张新姿态（`stretch`、`startle`、`pounce`、`happy`）与 6 张骨骼拆件（`head_base`、`ear_l`、`ear_r`、`torso_base`、`arm_l`、`arm_r`），升级 8 层混合骨骼、正反 360° 滚轮空翻、Dash 前摇冲刺、起居链与拖球转文字选择状态释放；通过离屏全检、`--self-test`、`--bench-gemini 20` 及启停守护恢复实测并发布 `v1.1.0` Release。
- [x] **v1.0.1 通用 x86-64 兼容修复**：`build.ps1` 指定 `-target x86_64-windows-gnu -mcpu=x86_64` 移除 AVX-512 指令，兼容所有 64 位 Windows 10/11 电脑（含 Intel 12–14 代酷睿）；`start.ps1` 兼容 Release 根目录 `catcursor.exe`；同步新增 README 6 层骨骼动图预览。
- [x] **GUI 无黑框**：`build.ps1` 使用 `-Wl,--subsystem,windows` 链接参数，编译产出 PE `Subsystem=2`（`WINDOWS_GUI`），双击启动不再弹出常驻 CMD 窗口。
- [x] **6 层 Live2D 混合骨骼**：拆分高清部件 `assets/sprites/rig/head.png`、`torso.png`，在 `src/sprite_skin.h` 实现多节弹簧猫尾、180° 交替迈步 2 节 IK 双腿、独立颈部二次弹簧、实时自然眨眼、2.5D 平滑转身与 6 层混合部件渲染。
- [x] **交互保持**：保留拖球双腿奔跑、单击轻跳与纯 GUI 无黑框行为。
- [x] **构建与素材整理**：清理构建脚本本机路径回退，统一 `assets/sprites` 精灵尺寸为 512×512 以降低仓库体积。
- [x] **生成项整改**：R2 复验确认 28/28 个生成项已移出当前 Git 索引且全部命中忽略规则，本地原件保持不变。

## 开源协议与致谢

本项目代码采用 [MIT License](LICENSE)。感谢 Nemo 和 CatCursor 贡献者的开源工作。上游署名及原文链接见 [CREDITS.md](CREDITS.md)，角色贴图和图标的使用范围见 [ASSETS_LICENSE.md](ASSETS_LICENSE.md)。
