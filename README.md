# 猫猫光标 · CatCursor Native 二创版

一款运行在 Windows 10/11 上的低占用桌面宠物 / 动态猫猫光标，基于原生 C++17 与 Win32 API 实现，使用 WIC 解码精灵图，纯 GUI 无控制台黑框。可直接启动可执行文件，完整 Gemini 皮肤依赖 `assets/` 目录中的素材，运行时请保留仓库原有目录结构。

> 本项目为社区非官方二创版本，基于 [nemo-tutu/catcursor-native](https://github.com/nemo-tutu/catcursor-native) 整理与二次开发；其架构与交互灵感源自 [SpaceX-Vision/CatCursor](https://github.com/SpaceX-Vision/CatCursor)（MIT License）。

## 非官方同人皮肤声明

- 本仓库是个人/社区维护的非官方同人二创皮肤项目，与 Nemo、SpaceX-Vision/CatCursor 及其关联维护者不存在隶属、合作、赞助或官方背书关系。
- 上游项目名称、标识与相关商标归各自权利人所有；本仓库使用上述名称仅用于说明来源与致谢。
- 代码部分依据 MIT License 开源（见 [LICENSE](LICENSE)）。`assets/sprites/`、`assets/AppIcon.ico` 等二创美术素材不自动等同于上游代码许可的覆盖范围；如需公开分发、商用或再改编，请自行确认素材权利与授权。
- 如权利人认为本仓库内容侵犯其权益，请联系维护者处理。

## 发布限制与待验事项

**R2 定向整改验收已通过，整体公开发布验收仍未通过，暂不建议公开发布。** 公开发布须另行批准，发布前还需完成以下核对与验证。

- 上游原始署名及二创美术素材的公开分发许可尚未核实。现有署名和许可文件不足以证明已获素材分发授权，亦无据据此认定侵权。发布前须核对上游原始版权声明及素材授权范围。
- R2 复验确认，前次被 Git 跟踪的 28 个生成项已全部移出当前 Git 索引，并全部命中 `.gitignore` 规则，涵盖构建日志、离屏样本及 `build_run.txt`、`selftest_stdout.txt` 等。28 个本地原件均保留且内容未变。当前 `build/` 索引仅保留 `catcursor.exe`，该文件未被忽略。旧 HEAD（`8d9f594`）仍包含这些生成项，公开发布前须核对实际发布快照与发布包清单，确认全部 28 个生成项已排除。
- 独立 Zig 编译已通过，但验收环境的 PowerShell 执行策略阻止了原样运行 `build.ps1`，该构建入口仍待验证。
- `--self-test` 会创建实际窗口并写入、删除 HKCU 下的测试键，尚未独立执行。作者自测日志不能替代独立验证。真实 GUI、桌面拖拽与点击测试须另行批准后进行。

## 功能与阶段升级

### 6 层 Live2D 混合骨骼（本阶段升级）

- 在 `src/sprite_skin.h` 中实现 6 层混合部件骨骼，结合高清拆分素材 `assets/sprites/rig/head.png` 与 `assets/sprites/rig/torso.png`：
  1. 多节弹簧猫尾；
  2. 左腿 2 节 IK；
  3. 右腿 2 节 IK；
  4. 高清躯干图层；
  5. 高清头部图层与独立颈部二次弹簧；
  6. 实时自然眨眼眼睑。
- 支持 2.5D 平滑转身、180° 交替迈步、移动惯性跟随与动作过渡；睡眠、眩晕、呼噜等特殊状态继续使用表现力更强的整帧精灵图。
- 保留 `assets/sprites/` 中的整帧精灵与 `assets/sprites/rig/` 拆分素材，兼顾画质与透明边缘质量。

### 交互与体验

- 拖球双腿奔跑：按住左键拖动毛线球时，小猫伸出双爪推动毛线球并交替迈步奔跑/跟随。
- 单击轻跳：单击左键触发轻快跳跃与拍爪反馈。
- 纯 GUI 无黑框：`build.ps1` 使用 `-Wl,--subsystem,windows` 链接为 Windows GUI 子系统，双击 `build\catcursor.exe` 不弹出控制台窗口。
- 程序退出或暂停时恢复系统指针；异常退出后可使用恢复命令手动恢复。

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
.\build\catcursor.exe --restore
.\build\catcursor.exe --bench 4
```

启动后程序会临时替换当前会话的鼠标指针；正常退出、暂停或执行恢复命令时会还原系统指针。若程序异常退出未能恢复，请执行 `.\start.ps1 -Restore` 或 `.\build\catcursor.exe --restore`。

## 本阶段升级记录（2026-12-27）

- [x] **GUI 无黑框**：`build.ps1` 使用 `-Wl,--subsystem,windows` 链接参数，编译产出 PE `Subsystem=2`（`WINDOWS_GUI`），双击启动不再弹出常驻 CMD 窗口。
- [x] **6 层 Live2D 混合骨骼**：拆分高清部件 `assets/sprites/rig/head.png`、`torso.png`，在 `src/sprite_skin.h` 实现多节弹簧猫尾、180° 交替迈步 2 节 IK 双腿、独立颈部二次弹簧、实时自然眨眼、2.5D 平滑转身与 6 层混合部件渲染。
- [x] **交互保持**：保留拖球双腿奔跑、单击轻跳与纯 GUI 无黑框行为。
- [x] **构建与素材整理**：清理构建脚本本机路径回退，统一 `assets/sprites` 精灵尺寸为 512×512 以降低仓库体积。
- [x] **生成项整改**：R2 复验确认 28/28 个生成项已移出当前 Git 索引且全部命中忽略规则，本地原件保持不变。
- [ ] **发布前清单核对**：核对实际发布快照与发布包内容，确认排除旧 HEAD 中的 28 个生成项，详见「发布限制与待验事项」。

## 开源协议与致谢

以下署名按本仓库现有 [LICENSE](LICENSE) 列出，尚待与上游原始版权声明逐项核对。

- 上游项目：[SpaceX-Vision/CatCursor](https://github.com/SpaceX-Vision/CatCursor)，MIT License，版权声明 `Copyright (c) 2026 CatCursor contributors`。
- 上游项目：[nemo-tutu/catcursor-native](https://github.com/nemo-tutu/catcursor-native)，MIT License，版权声明 `Copyright (c) 2026 Nemo (CatCursor Native rewrite & customizations)`。
- 本仓库代码基于 MIT License 开源，[LICENSE](LICENSE) 收录上述两项版权声明与 MIT 许可正文。
- 感谢 Nemo 与 SpaceX-Vision/CatCursor 贡献者的开源工作；本项目是非官方同人二创，美术素材授权范围请以「非官方同人皮肤声明」为准。
