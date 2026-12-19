# SmarterMousewheel (SmoothWheel)

Windows 系统级全局自适应鼠标滚轮插帧工具（C++20 / Win32，静态单文件，无需额外运行库）。

面向机械刻度滚轮及有刻度 ↔ 无极惯性滑行鼠标，通过高帧率连续指数积分与对数阻尼曲线，在**同向滚动（非反向时）总位移守恒**的前提下改善机械滚轮的顿挫感。

## 功能特性

- **连续高帧率插帧（`30 ~ 360 Hz` 可调，默认 `120 Hz`）**：采用连续一阶指数积分器与小数残差累加，非反向时同向滚动总位移守恒（高速惯性滑行中突然反向会主动丢弃多余旧方向惯性以优先保证即时掉头）。
- **对数阻尼曲线（`0 ~ ∞` 参考速度与斜率指数可调）**：
  - 随滚轮速度沿对数曲线平滑调整阻尼 $\tau \in [\tau_{\min}, \tau_{\max}]$；
  - `对数参考速度` 采用宽中段非线性滑块（`0` = 全程最大阻尼，`∞` = 全程最小阻尼，中段精细覆盖 `4 ~ 28 格/s`）；
  - 全部 5 项参数同时支持 **滑块拖动、`-`/`+` 逐单位微调、右侧输入框直接键入**。
- **速度预测与内置 EMA / GRU A/B 盲测**：
  - 支持在纯 EMA 基线与本地在线 NLMS + Tiny GRU 预测器之间切换，并提供 **A/B 盲测（隐藏标签随机分配 + 揭晓答案）** 便于直接对比实际体感；
  - 静止 `0.5s` 自动停止预测并重置序列状态；学习权重保存在本地 `model_weights.bin`，不联网。
- **配置管理与通用兼容**：
  - 支持 **恢复默认** 与自定义配置 **导入 / 导出（`.ini`）**；
  - 自动放行高精度触控板 / 硬件微步（`|delta| % 120 != 0`）与 `Ctrl+滚轮` 缩放；
  - 支持 **排除进程黑名单**（如 `cs2.exe,blender.exe,mstsc.exe`），按光标所在窗口（`WindowFromPoint`）预解析哈希表 `O(1)` 匹配并自动放行；
  - 支持 **开机自动启动（静默运行在系统托盘）**。

## 快速使用

1. 前往 [Releases 页面](https://github.com/baozehao2008dot/SmarterMousewheel/releases/latest) 直接下载单文件 **`SmoothWheel.exe`**。
2. 放到任意固定目录（如 `D:\Tools\SmoothWheel\`）双击运行，托盘区会出现滚轮图标并打开设置面板；如需开机自启，勾选「开机自动启动」。
3. 配置文件 `smoothwheel.ini` 与权重 `model_weights.bin` 会自动保存在程序同目录下。

### 常见说明

- **管理员权限窗口（UIPI）**：普通权限下无法向以管理员身份运行的窗口注入滚轮事件；如需在管理员窗口中生效，右键以管理员身份运行 `SmoothWheel.exe` 即可。
- **游戏 / 专业软件兼容**：在「排除进程」栏填写进程名（逗号分隔，如 `cs2.exe,blender.exe,mstsc.exe`）按回车保存，光标悬停在对应软件窗口时自动透传原始滚轮。

## 自行构建与测试

环境要求：Windows + MinGW64（`g++` 支持 C++20）。

```powershell
# 一键编译 SmoothWheel.exe 与单元测试
powershell -ExecutionPolicy Bypass -File build.ps1

# 运行单元测试
.\build\test_scroll_engine.exe
```

## License

[MIT](LICENSE)
