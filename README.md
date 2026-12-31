<p align="center">
  <img src="Content/Engine/Branding/UnicornAppIcon.png" alt="UnicornEngine Logo" width="140" />
</p>

<h1 align="center">UnicornEngine</h1>

<p align="center">
  基于 <b>C++20</b> 与 <b>Vulkan 1.3+</b> 的现代化模块化实时渲染引擎（参考 UE 架构与命名规范）
</p>

---

## 核心特性

- **双线程默认流水线与硬件剖析**：默认 `GameThread` + `RenderThread`（内联 RHI 录制与提交，保留可选独立 `RHIThread` 三线程模式）+ Chunked FIFO 命令 Arena 与不可变帧快照、零阻塞 GPU-Driven Cluster 剔除统计、`VK_EXT_memory_budget` 真实显存分类统计、`VK_KHR/EXT_calibrated_timestamps` 与自适应 3/4 泳道时间轴剖析面板
- **Vulkan 1.3+ 现代化 RHI**：Dynamic Rendering、Synchronization2（已清零 `ALL_COMMANDS_BIT` 停顿）、Timeline Semaphores、Bindless `Set 0`（只读/读写缓冲拆分 + GPU 完成回收）、Per-Frame AS `Set 1`、SPIR-V 反射紧凑 `VkPipelineLayout` + `SpecializationInfo`、Linear Staging Ring、真 `vmaCreateAliasingImage2` 显存别名、Opaque/Masked 双 BLAS + `ALLOW_UPDATE` AS Refit；`WebGPURHI` 当前为 `[Device/Resource + Clear/Copy Replay Only — 完整 SPIR-V→WGSL 绘制/计算管线回放待实现]`
- **双语言 Shader 系统与契约化**：`HLSL`（`.usf`/`.ush` + DXC 主力）与 `Slang`（`.slang` 一等扩展，如 `ToneMappingACES.slang`）双兼容，全仓 **74 个着色器（65 `.usf` + 8 `.ush` + 1 `.slang`）**经 `scripts/tools/check_shader_contracts.py` 静态检查 0 裸字节偏移违规，支持进程内编译 API 与离线预编译 `Shaders/Compiled/*.spv`
- **双顶层渲染管线（`GraphVersion = 2` 有向边特效图）**：
  - **光栅化管线（`Default.ugraph` · 13 阶段）**：骨骼蒙皮 & 稀疏 MorphTarget → Visibility（`GPU-Driven Two-Pass Hi-Z` `Task+Mesh+PS`/Compute 紧缩回退，或 `Forward`）→ 延迟贴花 → 阴影（4 级 CSM + 最多 8 盏 360° 点光阴影，Opaque 纯深度/Masked 分流）→ 延迟光照（`Clustered 16×9×24` / `Standard`，含 ClearCoat 双层能量守恒）→ 全局光照（默认 `ReSTIR GI` 自适应 1/2~1/4 追踪分辨率 / `Hybrid` / `SSGI` / `DDGI`）→ GI 降噪（动态匹配追踪尺寸：`SVGF` / `ReLAX` / `Bilateral` / `DLRR`）→ 光照合成（含动态天空预滤波 IBL、Split-Sum LUT、独立 RayQuery/3D SSR 镜面反射、`SpecReflTemporalPass` 高光反射时域稳帧与通用步长联合双边上采样）→ 大气与体积云 → 半透明 → GPU 粒子与公告牌 → 抗锯齿/超分（默认 `DLSSPass` / `TAAPass`）→ 后处理（5 级 Karis Bloom + Slang ACES）
  - **纯光追管线（`PathTracing.ugraph` · 5 阶段）**：骨骼蒙皮 → 光追核心（默认 `ReSTIR PT` / `Unbiased PT` / `Direct RT`，含 PSR 与 Ray Cone 纹理过滤）→ FP32 渐进式累积 → 光追降噪（全分辨率 `RayTracingSVGF` / 四阶段原生 HLSL `RayTracingReBLUR` / `RayTracingDLRR`）→ 后处理（Bloom + ACES）
- **NVIDIA NGX DLSS-SR / DLRR 硬件接入**：已真实链接 `NVIDIA NGX SDK v310.5.3` 并实现 `EvaluateSuperResolution` / `EvaluateRayReconstruction`（默认 **`DLAA`（1.0×）**，支持五档质量模式并配置 **DLSS 4 Transformer Preset K/M/L**，含光栅化统一 `DLUnified` 重建）；默认首选 `DLSSPass`，在非 RTX 或无 NGX 环境下自动无缝回退至 `TAAPass` / `SVGFDenoiserPass`
- **通用游戏运行时与双仓解耦**：主仓提供 `IGameMode` 宿主、统一四列表 **`FEngineEscMenu`**（渲染配置 / 游戏配置 / 当前资源 / 退出游戏）、场景驱动快捷键、全 CJK 字体、输入映射与战术轨道相机、`FGeometricPhysicsScene`、`miniaudio` 3D 音频、通用 `ENet` 传输、`FUIOverlayPass` / `FEngineSplashScreen` 与 `FProceduralMeshBuilder`；具体玩法与服务端代码位于独立可选子模块 `Content/Games/`（无子模块时主仓仍可独立编译运行）
- **Suzu UI 黑曜石编辑器与有向边特效图**：全中文 ImGui Docking 编辑器（Per-Monitor V2 高分屏缩放 + 中英切换）、顶部工具栏**五档渲染分辨率预设（适应视口 / 720P / 1080P / 2K / 4K）**、场景大纲与 3D Gizmo、`SSequencerPanel` 与 `SAnimStateMachinePanel`、横平竖直正交布线与按并行拓扑分列的特效图编辑器（右键切实现、`Ctrl + 右键` 输出预览菜单、检视器仅显示当前算法参数）
- **跨平台游戏导出与打包（M18）**：**Windows `.exe` 独立发布包**已实机验收（脱离源码与 `VULKAN_SDK` 直接运行）；Android 导出当前为 `[仅 Gradle/NDK 工程模板，未产出 libUnicornGame.so 与 .apk]`；Web 导出当前为 `[静态网格 WebGPU 预览页导出，非引擎 WASM 运行时]`；Linux 构建脚本与 CI 已就绪（待 Linux 实机/CI Runner 验收）

## 克隆与场景库（Submodule）

主引擎仓库已将大体积测试场景剥离至独立仓库 [UnicornEngineScene](https://github.com/unicorn2022/UnicornEngineScene.git)（**每个场景一个独立分支，`main` 分支汇聚全部场景**），保持引擎仓库本身极轻量：

```bat
# 仅克隆轻量引擎本体（最快）
git clone https://github.com/unicorn2022/UnicornEngine.git

# 同时拉取全部测试场景至 Content/Scenes/（main 分支）
git clone --recursive https://github.com/unicorn2022/UnicornEngine.git
# 或在已有仓库中初始化：
git submodule update --init --recursive
```

### 缓存分层
- **引擎级缓存**（`<Repo>/cache/`）：引擎公共 Shader SPIR-V 缓存（`cache/Shaders/`）与 PSO 缓存，跨场景共享。
- **场景私有缓存**（`<SceneDir>/Cache/`）：该场景模型的 `.uasset` / LOD / Meshlet 展开缓存（`Cache/Assets/`）以及预留的自定义材质 Shader 缓存（`Cache/Shaders/`），已在场景库 `.gitignore` 中忽略。

### 超大型场景（网盘 ZIP）一键解压与自动重打包
`Bistro`、`SanMiguel`、`ZeroDay` 三个超大型场景及其 `.zip` 压缩包均已通过 `.gitignore` 忽略、托管于网盘（脚本位于场景子模块 `Content/Scenes/` 中）：
```bat
# 将网盘下载的 Bistro.zip / SanMiguel.zip / ZeroDay.zip 放入 Content\Scenes\ 后一键解压
Content\Scenes\UnpackLargeScenes.bat
# 若压缩包在其他下载目录，可指定 --zip-dir
Content\Scenes\UnpackLargeScenes.bat --zip-dir D:\Downloads

# 修改任意三大场景后，自动检测改动并重新打包（排除 Cache/ 与 *.uasset，原子覆盖）
Content\Scenes\PackLargeScenes.bat
# 仅查看当前三大场景目录与 zip 同步状态（只读）
python Content\Scenes\tools\manage_large_scenes.py status
```

## 快速启动

### 编辑器模式（推荐）
直接双击 [scripts/StartUnicornEditor.bat](scripts/StartUnicornEditor.bat) 一键启动中文编辑器（如未编译会自动调用 VS2022/CMake 构建 `UnicornEditorApp`）。

### 游戏模式
直接双击 [scripts/StartUnicornEngine.bat](scripts/StartUnicornEngine.bat) 启动独立游戏运行模式。

### 常用命令行参数
```bat
scripts\StartUnicornEditor.bat --scene Content\Scenes\Sponza\Sponza.uscene --gi hybrid --play-sequence
```

| 参数 | 说明 |
| :--- | :--- |
| `--scene <path.uscene>` | 打开指定 `.uscene` 场景文件（默认优先加载 `LuoTianyiDate.uscene`，次级回退 `CornellBox.uscene` / `Sponza.uscene`） |
| `--save-scene <path.uscene>` | 加载完成后导出保存为 `.uscene` 场景文件 |
| `--model <path>` | 直接导入裸模型（`.gltf/.fbx/.obj/.dae`）并自动生成默认场景树 |
| `--pipeline <raster\|pathtrace>` | 切换顶层渲染管线（光栅化管线 / 独立纯光追管线） |
| `--visibility <forward\|gpudriven>` | 覆盖可见性阶段实现 |
| `--lighting <standard\|clustered>` | 覆盖延迟光照阶段实现 |
| `--gi <off\|ssgi\|ddgi\|hybrid\|restir>` | 覆盖全局光照模式（默认 `restir`） |
| `--denoiser <off\|svgf\|relax\|bilateral\|dlrr>` | 覆盖光栅化 GI 降噪器实现 |
| `--taa <on\|off\|dlss>` | 覆盖抗锯齿/超分实现（默认 `DLSSPass`，不支持自动回退 `TAAPass`） |
| `--dlss-quality <dlaa\|quality\|balanced\|performance\|ultraperformance>` | 设置 DLSS-SR / DLRR 质量档位 |
| `--pt-core <unbiased\|restirpt\|direct>` | 选择纯光追核心算法（默认 `restirpt`） |
| `--pt-accum <progressive\|off>` | 开关纯光追 FP32 渐进式累积 |
| `--pt-denoiser <svgf\|reblur\|dlrr\|off>` | 选择纯光追全分辨率降噪器实现 |
| `--pt-spp <1..16>` / `--pt-bounces <1..16>` | 设置纯光追每帧采样数与最大弹射次数 |
| `--pt-accum-frames <N>` | 设置纯光追目标累积帧数 |
| `--shadow-cull-mode <mode>` | 覆盖阴影多视图并行剔除上下文模式 |
| `--no-mesh-shader` | 强制关闭 `VK_EXT_mesh_shader`，验证 Compute 三角形紧缩 + `DrawIndirect` 回退路径 |
| `--rdg-aliasing <on\|off>` | 开关 RDG `vmaCreateAliasingImage2` 瞬态显存别名 |
| `--lights <0..1024>` / `--point-shadows <0..8>` | 设置动态点光源数量与开启 360° 阴影的盏数 |
| `--instances <N>` | 设置压测实例化数量 |
| `--width <W>` / `--height <H>` | 设置初始窗口/无头输出分辨率 |
| `--fullscreen` / `--windowed` | 启动时使用全屏桌面或窗口模式 |
| `--camera-preset <idx>` / `--camera-sweep` | 选择预设机位或启用相机环绕扫掠 |
| `--play-sequence` | 启动时自动播放 Transform / 骨骼动画序列 |
| `--skip-splash` / `--start-screen <name>` | 跳过开机动画或指定启动界面 |
| `--connect <host>` / `--host-port <port>` | 联机客户端连接地址与端口（ENet） |
| `--export-platform <windows\|android\|web>` | 无头跨平台导出游戏包（配合 `--out`、`--game-name`、`--export-quality`、`--icon`） |
| `--dump-frame <path>` / `--smoke-frames <N>` | 无头冒烟测试 N 帧并可选导出 PNG 截图 |
| `--stress-hot-switch` | 高频热切管线/实现稳定性压测 |

### 编辑器常用快捷键
- **场景操作**：`Ctrl+O` 打开场景（`.uscene`） / `Ctrl+S` 保存当前场景（菜单支持导入模型为新场景、另存为）
- **视口漫游**：按住鼠标 **右键 + `W/A/S/D/Q/E`**（`Shift` 加速）
- **Gizmo 模式**：`W` 移动 / `E` 旋转 / `R` 缩放（非右键漫游状态下）
- **动画序列**：`K` 在当前时间点为选中节点插入/更新 Transform 关键帧
- **特效图编辑器**：**右键**阶段节点切换实现/空实现；**`Ctrl + 右键`** 弹出阶段输出缓冲预览菜单；**`Ctrl + 悬停`** 查看输入/输出/私有资源与 RAM/VRAM 占用；单击节点后右侧属性检视器仅显示当前算法参数
- **游戏模式快捷切换**：`1~4` 切换 2×2 可见性/光照组合，`5~8` 切换 GI 模式，`L` 开关点光源

## 文档

- [模块交互式架构设计网页（共 19 页：光栅化 13 阶段 + 纯光追 5 阶段逐 Pass 详解）](docs/架构设计/index.html)
- [开发里程碑总览（M1 ~ M40+ 完整状态与演进记录）](docs/开发计划/00-里程碑总览.md)
- 详细开发计划：[M1~M6](docs/开发计划/01-开发计划.md) · [M7~M12](docs/开发计划/02-开发计划.md) · [M13~M18](docs/开发计划/03-开发计划.md) · [M19~M24](docs/开发计划/04-开发计划.md) · [M25~M31](docs/开发计划/05-开发计划.md) · [M32~M35](docs/开发计划/06-开发计划.md) · [M36~M40](docs/开发计划/07-开发计划.md)

## 项目进度概览

当前代码基线为 `HEAD 9cbd9fc`，核心渲染引擎已完成 **M1 ~ M40** 绝大多数里程碑及近期专项演进（含双线程默认流水线、`SpecReflTemporalPass` 高光反射时域稳帧、DLSS 默认 `DLAA` Preset K/M/L 与抖动符号修复、`ReSTIR GI` 自适应 1/2~1/4 追踪分辨率与双边上采样、统一四列表 `FEngineEscMenu`、`VK_EXT_memory_budget` 真实显存统计、编辑器五档分辨率预设、`ReSTIR PT`、原生 HLSL `ReBLUR`、Opaque/Masked 双 BLAS、有向边特效图 v2 与 Suzu UI 黑曜石编辑器重绘）；仅以下事项仍处于进行中或待验收状态：
- 🚧 **M22-2 / M22-4**：Android NDK 真 `.apk` 编译、Emscripten 引擎本体 Web 编译；
- 🚧 **M22-3**：`WebGPURHI` 完整 SPIR-V→WGSL 绘制/计算管线回放（当前为清屏/拷贝基础回放）；
- 🚧 **M24**：Linux 跨平台实机/CI Runner 验收。

完整的逐里程碑记录与验收说明已统一迁移至 [docs/开发计划/00-里程碑总览.md](docs/开发计划/00-里程碑总览.md)。
