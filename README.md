# 猫猫光标 (PRJ-001)

- 创建时间：2026-12-26 22:24:58
- 来源：四AI工作台群聊立项

## 初始构思与需求记录

- 看下GitHub上nemo-tutu/catcursor-native这个
- 下载下来我看看

## 构建与使用

环境要求：Windows 10/11、PowerShell、Zig 0.13.0（`zig` 在 PATH 中，或通过环境变量 `ZIG_EXE` / `build.ps1 -Zig <path>` 指定）。

```powershell
# 1. 构建 build\catcursor.exe
.\build.ps1

# 2. 启动猫猫光标（若 exe 不存在会自动先构建）
.\start.ps1

# 常用附加操作
.\start.ps1 -Build            # 强制重新构建并启动
.\start.ps1 -SelfTest         # 运行内置离线自测
.\start.ps1 -Restore          # 恢复系统原始鼠标指针
.\start.ps1 -Bench -BenchSeconds 4   # 渲染基准测试（结果写入 build\bench.log）
```

说明：程序无需额外配置运行时环境变量；单独运行时直接双击 `build\catcursor.exe` 即可。系统托盘/右键菜单可退出或恢复指针；若切换过指针后程序异常退出，可执行 `.\start.ps1 -Restore` 手动恢复。
