<p align="center">
  <img src="Content/Engine/Branding/UnicornAppIcon.png" alt="UnicornEngine Logo" width="140" />
</p>

<h1 align="center">UnicornEngine</h1>

<p align="center">
  基于 <b>C++20</b> 与 <b>Vulkan 1.3+</b> 的现代化模块化实时渲染引擎（参考 UE 架构与命名规范）
</p>

---

## 核心特性

- **三线程渲染架构**：`GameThread` / `RenderThread` / `RHIThread` 流水线并行 + 帧背压与安全延迟销毁
- **Vulkan 1.3+ 现代化 RHI**：Dynamic Rendering、Synchronization2、Timeline Semaphores、Bindless `Set 0`、BDA、VMA
- **双语言 Shader 系统**：`HLSL`（`.usf`/`.ush` + DXC 主力）与 `Slang`（`.slang` 一等扩展）双兼容，统一产出 SPIR-V 与 `SPIRV-Cross` 反射
- **两阶段 2×2 渲染管线**：Visibility（Forward / GPU-Driven）+ Deferred Shading（Standard / Cluster-Based）
- **全局光照与特效**：SSGI / DDGI（无硬光追自动降级 Probe Cubemap / Sky fallback）、粒子、Billboard、贴花、半透明、大气与体积云、植被、骨骼动画
- **双模式与中文化**：Editor Mode / Game Mode，除窗口标题 `UnicornEngine Editor` 外 UI 全面中文化
- **Falcor 风格可视化特效图**：固定全阶段拓扑 + 右键热切换阶段实现 / 空实现置灰直通 + `Ctrl + 鼠标悬停` 资源/显存详情浮窗

## 快速启动

直接双击仓库根目录的 [StartUnicornEngine.bat](StartUnicornEngine.bat) 即可启动引擎（若尚未编译会自动尝试调用 VS/CMake 编译 `UnicornGame`）。也可在命令行透传参数：

```bat
StartUnicornEngine.bat --model path\to\scene.obj
```

## 文档

- [架构设计文档 v1.10](docs/EngineArchitectureDesign.md)

## 当前进度

- ✅ **Milestone 1**：CMake 工程骨架、`Core` 模块（UE 左手 Z-Up 1cm 数学/日志/TaskGraph/中文本地化）、`RHI`、`VulkanRHI` 1.3、`RenderCore` 三线程与 DXC/Slang 双后端、旋转纹理立方体实测（Validation Errors = 0）
- ✅ **Milestone 2**：`FRDGBuilder` 渲染依赖图（自动 Barrier、死 Pass 裁剪、瞬态显存池、固定阶段特效图与 `Default.ugraph`）、`AssetCore`（Assimp OBJ/FBX/glTF/Collada 导入、UE 左手 Z-Up 1cm 转换、meshoptimizer LOD/Meshlet、`.uasset` 二进制缓存）、`Renderer`（`ForwardVisibilityPass` + `StandardDeferredLightingPass` + `ToneMappingPass` ACES 延迟管线，30 帧冒烟实测 瞬态显存峰值 24.61 MB / Validation Errors = 0）
- ✅ **Milestone 3**：RHI Compute/Bindless/Indirect 扩展、`FGPUScene` + GPU-Driven Two-Pass Hi-Z 可见性与 `VisibilityResolve`、CSM 4 级级联阴影（`2048×2048` 图集 + 3×3 PCF）、`ClusteredDeferredLighting`（`16×9×24 = 3,456` 簇、最多 1,024 动态点光源），全部 4 种 2×2 正交组合实测通过（128 光源 + 45 GPU 实例，瞬态显存峰值 40.61 MB / Validation Errors = 0）
