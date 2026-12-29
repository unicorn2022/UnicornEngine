# 04 - 研发路线图与 MVP 里程碑

> 采取 **“先无头规则闭环 → 再 3D 单机可玩 → 后权威服务器联机 → 最后内容全集与发布”** 的渐进式迭代策略，确保每个里程碑均可运行、可自动化验证。

---

## 一、推荐源码目录落位

在不破坏 `UnicornEngine` 现有渲染模块结构的前提下，新增独立业务模块：

```text
Source/
├── Runtime/
│   ├── Gameplay/              # [新增 P0-1] 纯 C++20 无头战斗内核（无 Vulkan/SDL 依赖）
│   │   ├── Simulation/        # FBattleSimulation, 回合状态机, 结算管线, 视野裁剪
│   │   ├── Data/              # CharacterDef / SkillDef / BuffDef JSON 加载器
│   │   ├── AI/                # [P1-3] Utility AI 陪练 & 黑王 Boss 三阶段大脑
│   │   └── Presentation/      # FActionPresentationQueue 演出事件定义
│   ├── Networking/            # [新增 P0-4] ENet/WebSocket 传输抽象、协议编解码、房间/重连
│   ├── Audio/                 # [新增 P1-1] miniaudio 多通道混音与 3D 空间音效
│   └── UI/                    # [新增 P0-2] 游戏局内 HUD 与选人/大厅界面层
└── Programs/
    ├── UnicornGame/           # 扩展接入游戏模式入口（--mode game / --connect / --host）
    └── FourTiersServer/       # [新增 P0-4] 无头权威专用服务器可执行程序
Content/
└── FourTiers/
    ├── Data/                  # Characters.json, Skills.json, Buffs.json
    ├── Scenes/                # Arena_FourTiers.uscene
    ├── Sequences/             # Ult_*.useq（大招特写镜头轨道）
    └── Audio/                 # BGM 与言灵 SFX
```

---

## 二、分阶段里程碑规划（M0 ~ M3）

| 阶段 | 核心目标 | 关键交付物 | 验收标准（可自动化/实机） |
| :---: | :--- | :--- | :--- |
| **M0：纯逻辑内核** | 跑通零渲染的完整规则与边界测试 | `Source/Runtime/Gameplay`、JSON 配表（全 14 角色数据框架 + 核心 4 角色完整效果）、随机 Fuzz 测试 | CTest 单元测试 100% 通过：覆盖层差、下坠公式、屏障穿透、隐身破隐、诺诺侧写、黑日叠加、1000 局随机模拟零死循环/零越界 |
| **M1：3D 单机 MVP** | 打造惊艳可玩的 3D 垂直对峙原型 | 四层竞技场 `.uscene`、首发 4 角色（**楚子航 / 康斯坦丁 / 奥丁 / 源稚生**，覆盖火海/屏障/镜面/王权四大特色）、ImGui 定制 HUD、3D 拾取与战术相机、基础 AI 对战 | 可从 `UnicornGame.exe` 独立启动完成 1v1 人机对局；Vulkan Sync Validation `0` 报错；帧率稳定 |
| **M2：权威联机闭环** | 补齐核心网络同步与大厅体验 | `Source/Runtime/Networking`（ENet）、`FourTiersServer`、创建/加入房间、LAN 发现、**猜拳暗选与隐藏信息裁剪**、30s 断线重连恢复 | 双开客户端 + 专用服务器完成 1v1/2v2 完整对局；抓包验证暗选/隐身/侧写信息无泄露；模拟断网重连状态 100% 一致 |
| **M3：全角色与打磨** | 完整体验、音效、Boss 战与发布 | 全部 14 位角色 + **黑王 30 HP BOSS 战**、`miniaudio` 多路 3D 音效、动画 Montage/Notify/Socket、粒子 Burst/Ribbon 光束、M18 Windows `.exe` 独立打包 | 独立发布包脱离源码与 `VULKAN_SDK` 运行；完成 Boss 战与多人局冒烟验收 |

---

## 三、质量门禁与验证策略

严格延续 `UnicornEngine` 现有工程规范：

1. **契约与同步验证**：涉及 C++ / Shader 改动时，提交前运行编译 + `CTest` + `scripts/tools/check_shader_contracts.py`（0 违规）+ `UNICORN_SYNC_VALIDATION=1`（`ValidationErrors == 0`）。
2. **逻辑确定性验证**：`FBattleSimulation` 须保证相同 `Seed + ActionLog` 在 Windows / Linux 产出完全一致的状态哈希（`StateHash`），支撑权威服务器与回放录像。
3. **网络弱网回归**：M2 起在自动化测试中模拟延迟（`80~200ms`）、丢包（`3~5%`）与中途断线重连，确保无状态分叉、无卡死回合。
4. **跨平台 honest 标注**：M3 优先交付已闭环的 **Windows `.exe` 独立包**；Android APK 与 Web WASM 导出待引擎主线 M22-2 / M22-4 真实现落地后再纳入发行目标。

---

## 四、主要风险与应对措施

| 风险 | 影响 | 缓解措施 |
| :--- | :--- | :--- |
| **IP 与版权边界** | 公开分发《龙族》角色名/美术存在风险 | 架构采用 100% 数据驱动（`CharacterDef.json`），原型期验证规则手感，公开发行时可一键切换原创 IP 命名与 3D 资产 |
| **猜拳纯随机挫败感** | 连续猜拳失利导致玩家负反馈 | 保留经典猜拳作为默认模式，同时内置「诺诺侧写」「昂热时零」等反制手段；并预留「策略手牌/速度值」竞技规则变体 |
| **3D 视角遮挡（上层挡下层）** | 无法直观看到 1/2 层角色与镜子 | 采用中空环形石廊设计 + 右侧 4 层剖面小地图 + 切层聚焦时自动淡化上层遮挡几何 |
| **联机作弊与状态不同步** | 隐身/暗选被篡改或透视 | 严格执行权威服务器 + 视野裁剪下发（绝不向客户端同步非可见隐藏字段） |
| **单人开发体量过大** | 14 角色全 3D 建模/特效周期长 | M1 先聚焦 4 个机制最鲜明的代表角色验证核心乐趣，复用通用骨骼与模块化言灵 VFX 模板批量扩展其余角色 |
