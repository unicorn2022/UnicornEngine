# 《四层领域：言灵博弈》（Project FourTiers）3D 游戏设计方案

> 基于 [佳昕大定理（doge） | 华风夏韵](https://unicorn2022.github.io/2024/07/01/%E4%BD%B3%E6%98%95%E5%A4%A7%E5%AE%9A%E7%90%86%EF%BC%88doge%EF%BC%89/) 第二章《一个游戏》的原始规则，结合 **UnicornEngine**（C++20 / Vulkan 1.3+）当前真实能力，设计的一套 **3D 垂直立体回合制战术博弈游戏** 技术与玩法方案。

---

## 一、项目定位

- **游戏类型**：3D 垂直立体回合制战术博弈 / 多人竞技与协作 Boss 战
- **支持模式**：单人赛（1v1 / 多人混战）、组队赛（2v2 / 3v3）、协作 BOSS 战（挑战「黑王」）
- **目标引擎**：`UnicornEngine`（当前已验收 **Windows `.exe`** 独立运行包；其他平台状态见下节诚实声明）
- **核心特色**：
  1. **四层垂直空间博弈**：所有玩家初始位于第 1 层，通过「跳跃」「飞」「普攻打落」「高空下坠」「王权压制」围绕 Z 轴展开立体的距离与伤害计算；
  2. **位面与状态机制**：屏障内外穿透差异、隐身潜行与破隐、奥丁「镜中世界」实体镜门交互、上杉越「黑日」可叠加环境 Buff；
  3. **暗选判定心理战**：默认采用经典猜拳对决（RPS Clash）决定本回合行动权，预留策略手牌/速度值变体；
  4. **数据驱动角色架构**：完整承袭原文 4 大阵营 **14 位《龙族》角色 + 黑王 BOSS** 的技能框架，工程上以 JSON 数据表（`CharacterDef` / `SkillDef` / `BuffDef`）驱动，原型期复刻经典设定，发布期可无缝替换为原创 IP 资产与命名。

---

## 二、文档目录导航

| 文档 | 核心内容 |
| :--- | :--- |
| [01-游戏总体与核心玩法设计.md](01-游戏总体与核心玩法设计.md) | 玩法溯源、四层立体空间规则、7 大行动、状态机与结算优先级、全 14 角色 + 黑王 BOSS 技能表、原文歧义与「侧写」补完 |
| [02-3D美术视觉与交互演出设计.md](02-3D美术视觉与交互演出设计.md) | 四层竞技场 Z-Up 尺寸规划、Diegetic 状态视觉表达、言灵特效与引擎 11 阶段 RenderGraph Pass 映射、镜头与局内 HUD |
| [03-引擎能力映射与额外开发需求.md](03-引擎能力映射与额外开发需求.md) | 严格基于源码盘点 UnicornEngine 已有能力 vs **P0~P2 额外开发模块**（重点详述**权威服务器联机同步**、Gameplay 内核、HUD、音频、动画/VFX、AI） |
| [04-研发路线图与MVP里程碑.md](04-研发路线图与MVP里程碑.md) | M0~M3 分阶段研发路线、推荐源码目录落位、验证门禁与风险控制 |

---

## 三、核心示意图全览

### 1. 3D 概念与视觉表现（AI 概念渲染）

| 四层垂直竞技场概念图 | 3D 实战视口与局内 HUD 概念图 |
| :---: | :---: |
| ![四层垂直竞技场概念图](images/01_four_tier_arena_concept.png) | ![3D实战视口与局内HUD概念图](images/02_combat_viewport_hud_concept.png) |

![核心言灵技能与状态3D视觉效果四格概念图](images/03_skills_and_states_vfx_concept.png)

### 2. 规则、架构与联机时序（矢量 SVG）

- **四层空间与规则图**：[04_layer_rules_diagram.svg](images/04_layer_rules_diagram.svg)
- **引擎复用 vs 额外开发全景架构图**：[05_engine_gap_architecture.svg](images/05_engine_gap_architecture.svg)
- **权威服务器联机同步与防作弊回合时序图**：[06_multiplayer_turn_sequence.svg](images/06_multiplayer_turn_sequence.svg)

---

## 四、工程诚实度声明

本方案严格遵循仓库 `AGENTS.md` 规范，区分 **已验收可用能力** 与 **占位/未闭环能力**：

- ✅ **可直接复用**：`VulkanRHI 1.3+`、`FRDGBuilder` 11 阶段管线、`GPU-Driven Hi-Z / VK_EXT_mesh_shader`、`Clustered 16×9×24`（最多 1,024 动态点光源）、`ReSTIR GI` / `DDGI` / `SSGI`、`SVGF / ReLAX / Bilateral`、`TAA`、`FSkyAndCloudPass`、`FTranslucencyPass`、`FDeferredDecalPass`、`FParticleAndBillboardPass`、`FSkeletalSkinningPass`、`AssetCore` 异步导入、**M18 Windows `.exe` 独立导出**。
- 🚧 **部分/占位（不得宣称已支持）**：
  - `DLSS-SR / DLRR`：已接入 SDK 头文件与初始化探测，`EvaluateFeature` 闭环尚未完成，运行期自动回退至 `TAA / SVGF`；
  - `WebGPURHI`：已通过底层 `wgpu-native` Adapter/Device/Buffer/Texture/Submit 基础验证，尚未承载完整 11 阶段渲染管线；
  - **Android 导出**：当前仅为 Gradle/NDK 工程模板，尚未产出含 `libUnicornGame.so` 的可运行 `.apk`；
  - **Web 导出**：当前为静态网格预览页导出工具，非引擎 C++ `em++` 编译产物。
- ❌ **当前完全缺失、必须额外开发**：确定性 Gameplay 战斗内核、局内 HUD/UI 子系统、输入映射与 3D 射线拾取、**权威服务器联机与大厅系统**、多通道 3D 音效混音、动画 Montage/Notify/Socket、粒子 Burst/Ribbon 光束、战术 AI 与黑王 BOSS 行为树。
