<div align="center">

# EmbodiedUE

**UE 5.8 Chaos 原生、类 Isaac Lab 风格的机器人 RL 训练与零 Python 游戏部署平台**

[English](README.md) | **简体中文**

[![License](https://img.shields.io/badge/License-Apache--2.0-blue.svg)](LICENSE)
[![UE 5.8](https://img.shields.io/badge/Unreal%20Engine-5.8%20Chaos-0e1128?logo=unrealengine)](docs/ue58-native-architecture.md)
[![Python 3.11](https://img.shields.io/badge/Python-3.11%20%7C%20rsl--rl-3776ab?logo=python&logoColor=white)](docs/training.md)
[![Static checks](https://github.com/zpyc1oud/EmbodiedUE/actions/workflows/static-checks.yml/badge.svg)](https://github.com/zpyc1oud/EmbodiedUE/actions/workflows/static-checks.yml)

*当前处于早期开发阶段（`0.1.0` 主线，面向 Windows x64 + UE 5.8）· 详见[发布准备](docs/release-readiness.md)与[开发路线图 (#51)](https://github.com/zpyc1oud/EmbodiedUE/issues/51)。*

</div>

---

EmbodiedUE 让游戏中的物理机器人在 **Unreal Engine 5.8 Chaos** 中直接学会运动与平衡，再通过 **ONNX + `NNERuntimeORT`** 在游戏里**零 Python 运行时依赖**地原生运行。

## 演示效果

| 平地步行（PhantomX） | 程序化地形（PhantomX） |
|---|---|
| https://github.com/user-attachments/assets/eb8b7149-0238-4596-8da4-c0415cfd1e0b | https://github.com/user-attachments/assets/54cee6e4-43f3-4293-963f-9a206a7c94d3 |

[步行演示 MP4](https://github.com/user-attachments/assets/eb8b7149-0238-4596-8da4-c0415cfd1e0b) · [地形演示 MP4](https://github.com/user-attachments/assets/54cee6e4-43f3-4293-963f-9a206a7c94d3) · **[BossArena 物理战斗 Demo](demos/BossArena/README.md)** *（支持 PIE 试玩 3x 巨型 PhantomX Boss 基线，并附带 10x 多技能训练任务）*

> 视频展示历史策略运行效果；实际使用请结合目标场景和目标帧率独立评估新策略。

## 按角色快速上手

<table>
<tr>
<td width="50%" valign="top">

### 面向 UE 5.8 游戏开发者
*以极低侵入度，把训练好的物理机器人接入现有 Unreal 游戏流程。*

- **原生零侵入工作流**：将 `.uerlpol` 拖入 Content Browser 生成 `UUERLPolicyAsset`，放置 `AUERLRobotPawn`（或挂载 `UUERLPhysicalControlComponent`），直接对接 `AddMovementInput`、Enhanced Input、`AIController::MoveTo`、`NavMesh` 与 Ragdoll 恢复。
- **工程友好**：`uerl deploy` 默认不改写 `Config/DefaultEngine.ini` 与 C++ `Source/`，兼容 Chaos Async/Sync 与 `WorldTimeDilation`，正式发布仅依赖 `UERLEngine` + `NNERuntimeORT`。
- **立即体验**：
  - 在 UE 5.8 打开 **[BossArena](demos/BossArena/README.md)** 并按 **Play (Alt+P)**，直接发射物理弹丸测试策略驱动的 PhantomX Boss。
  - 或把仓库内置的 [`PhantomXContinuousSmooth.uerlpol`](engine/Content/UERLHost/Policies/PhantomXContinuousSmooth.uerlpol) 接入你的工程：

```powershell
uv run uerl deploy --project '<target-project-directory>' --demo phantomx
uv run uerl deploy --project '<target-project-directory>' --check
```

→ 下一步：[游戏部署指南](docs/deployment.md#in-game-deployment-guide) · [UE 5.8 原生目标架构](docs/ue58-native-architecture.md)

</td>
<td width="50%" valign="top">

### 面向 RL 与策略训练开发者
*类 Isaac Lab 的 Python 训练体验，原生跑在 UE 5.8 Chaos 里。*

- **零 Sim2Sim 引擎迁移差距**：训练阶段直接运行目标游戏的 Chaos 物理后端，告别 PhysX / MuJoCo 迁入 UE 的动力学漂移。
- **无需编写 UE C++ 或 Chaos 求解器代码**：用纯 Python（`Manager` / `DirectEnv` / `RobotConfig` + `rsl-rl`）专注定义任务、奖励与课程，单世界最高支持 **512 个并发 Slot**，支持 **5 ms 固定物理步 + 1–7 步变帧率 `decimation`**。
- **3 条命令完成 训练 → 录屏评估 → 离线导出**：

```powershell
uv run uerl train --task UERL-PhantomX-ContinuousTerrain-v0 --run-name terrain
uv run uerl play --task UERL-PhantomX-ContinuousTerrain-v0 --run $runDir --terrain-level 0 --record artifacts/walk.mp4
uv run uerl export --task UERL-PhantomX-ContinuousTerrain-v0 --run $runDir
```

→ 下一步：[训练与录制指南](docs/training.md) · [扩展机器人与任务](docs/extending.md)

</td>
</tr>
</table>

## 工作原理

<div align="center">
<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/media/architecture-dark.svg">
  <source media="(prefers-color-scheme: light)" srcset="docs/media/architecture-light.svg">
  <img alt="EmbodiedUE 解耦训练与 UE 5.8 零 Python 部署架构图" src="docs/media/architecture-light.svg" width="960">
</picture>

[亮色架构图](docs/media/architecture-light.svg) · [暗色架构图](docs/media/architecture-dark.svg) · [英文版产品定位](README.md#from-training-to-gameplay)
</div>

- **职责彻底隔离**：RL 任务与训练逻辑留在 Python（`src/uerl/`）和 `UERLTraining`；游戏包体只启用 `UERLEngine` + `NNERuntimeORT`。
- **`.uerlpol` 跨语言契约**：离线导出封装 ONNX 权重、观测/动作计划、时序与 `control_interface`，通过 Python/C++ 数值一致性（Parity）套件校验。
- **PT/GT 线程分离运行**：游戏线程负责射线查询与 `NNERuntimeORT` 推理；Chaos 物理线程直接驱动关节目标并维护严格物理时钟。

## 快速开始

### 环境要求

完整训练与部署流程面向 **Windows x64 和 Unreal Engine 5.8**（纯 Python 单元测试与配置检查可不启动 UE）。

| 使用场景 | 所需环境 | 说明 |
|---|---|---|
| **仅游戏部署** | **Unreal Engine 5.8**（启用 `NNERuntimeORT`）+ `UERLEngine` 插件 | **游戏包体零 Python、无需 NVIDIA GPU**；开发期可用 `uv run uerl deploy` 一键装入目标工程 |
| **RL 训练与插件编译** | **Git + Git LFS**、**UE 5.8**（MSVC Win64）、**Python 3.11 + `uv`**、可选 **NVIDIA GPU（CUDA 12.8）** | 打开工程前务必执行 `git lfs pull`，否则未拉取的 LFS 指针 `.uasset` 会在编辑器中加载失败 |

### 安装与构建

在仓库根目录的 **PowerShell** 中执行（替换为本机 UE 5.8 安装路径）：

```powershell
git lfs install
git lfs pull
uv sync --locked --extra cpu   # 或：uv sync --locked --extra cu128

$ueRoot = 'C:\Program Files\Epic Games\UE_5.8'
$project = (Resolve-Path 'engine/UERLHost.uproject').Path
& "$ueRoot\Engine\Build\BatchFiles\Build.bat" UERLHostEditor Win64 Development $project -WaitMutex
```

不启动 UE 先校验任务与宿主配置，或运行 1 轮最小训练烟测（可复用路径请保存在[宿主配置](docs/training.md#ue-host-profile)）：

```powershell
uv run uerl tasks
uv run uerl check task UERL-PhantomX-ContinuousTerrain-v0
uv run uerl check host
uv run uerl train --task UERL-CartPole-Direct-v0 --num-envs 2 --max-iterations 1 --device cpu --run-name smoke
```

### 内置参考任务

| Task ID | 用途 | 默认 Slot 数 |
|---|---|---:|
| `UERL-CartPole-Direct-v0` | 倒立摆平衡与训练流程烟测 | 64 |
| `UERL-PhantomX-Walk-v0` | 六足平地运动控制 | 512 |
| `UERL-PhantomX-ContinuousTerrain-v0` | 八级连续地形 | 64 |
| `UERL-PhantomX-DiscreteTerrain-v0` | 六级离散障碍地形 | 64 |

随时用 `uv run uerl config --task <TaskID>` 查看解析后的默认配置（机器人声明位于 [`src/uerl/assets/robots/`](src/uerl/assets/robots/)）。

## 愿景与路线图

**当前已落地能力：** UE 5.8 原生 Layer 1 运行时与编辑器集成（`UUERLPolicyAsset`、`AUERLRobotPawn`、`UUERLRobotMovementComponent`、`UUERLPhysicalControlComponent`）、无头 Chaos Worker 变帧率并发训练、`.uerlpol` 离线导出与跨语言算子一致性、Isaac Lab USD 机器人导入（`#76`），以及可交互试玩的 [BossArena](demos/BossArena/README.md) Demo。

**后续演进方向** *（动态进度与验收门禁统一追踪在 **[开发路线图 (#51)](https://github.com/zpyc1oud/EmbodiedUE/issues/51)**）*：

1. **开箱即用预训练策略库与极简插件分发（[#81](https://github.com/zpyc1oud/EmbodiedUE/issues/81)）** — 沉淀带标准化评测卡的多机器人 `.uerlpol` 基线策略与独立 `UERLEngine` 插件包，让游戏开发者几分钟即可拖入试玩。
2. **面向游戏开发者的 Agent 训练 Skill（[#82](https://github.com/zpyc1oud/EmbodiedUE/issues/82)）** — 提供外部用户侧 `embodied-train-policy` Skill，指导 AI Coding Agent 帮纯游戏开发者搭任务、跑烟测、诊断视频/指标、调奖励并导出 `.uerlpol`，大幅降低 RL 门槛。
3. **`v0.1.0` 候选发布与独立打包验收（[#53](https://github.com/zpyc1oud/EmbodiedUE/issues/53)）** — 完成干净宿主环境下的 Win64 打包实测与零 Python 插件导入闭环。

## 文档索引与贡献

| 我想做什么 | 阅读文档 |
|---|---|
| 配置宿主、训练参数与视频录制 | [训练指南](docs/training.md) |
| 导入 `.uerlpol`、蓝图与 AI 集成、游戏打包 | [部署指南](docs/deployment.md) |
| 查看 UE 5.8 原生组件与反射面板设计 | [UE 5.8 原生目标架构](docs/ue58-native-architecture.md) |
| 添加自定义机器人、外部任务或数值输入 | [扩展指南](docs/extending.md) |
| 理解算子、单位、时序与核心契约 | [架构说明](docs/architecture.md) |
| 机器可读能力地图（CLI、算子、插件、门禁） | [能力地图](docs/feature-map.yaml) · [会话状态图](docs/session-state-chart.md) |
| 运行诊断与异常轨迹排查 | [故障排查与诊断](docs/troubleshooting.md) |
| 编写测试、Parity 用例与物理回归验证 | [测试指南](tests/README.md) |
| 参与 Issue 协作、门禁检查与提 PR | [贡献指南](CONTRIBUTING.md) |

#### 用你自己的 `SkeletalMesh` 接入（5 步清单）

1. 准备 `SkeletalMesh` 与 `PhysicsAsset`（确保相邻父子骨骼已禁用自碰撞，驱动关节配置为单自由度 Angular Drive）。
2. 在 `robot.yaml` 中声明关节、观测与重置范围（或从 Isaac Lab USD 导入，详见[扩展指南](docs/extending.md)）。
3. 使用 `uv run uerl train` 与 `uv run uerl export` 训练并导出 `.uerlpol` 资产。
4. 将 `.uerlpol` 拖入 UE 5.8 Content Browser，绑定 `TargetMesh` 并在策略预览面板点击 **Verify Behavior** 校验。
5. 挂载 `UUERLPhysicalControlComponent`（或放置 `AUERLRobotPawn`），即可用 `AddMovementInput` 或 `AIController::MoveTo` 驱动。

无需 UE，运行全部静态门禁与纯 Python 单元测试：

```powershell
uv run python scripts/dev.py check static   # 或仅跑测试：uv run pytest -q
```

## 许可证与第三方说明

项目原创代码、文档与配置采用 [Apache-2.0](LICENSE) 协议；第三方依赖与 Unreal Engine 5.8 遵循各自原始授权，详见[第三方声明](THIRD_PARTY_NOTICES.md)、[安全政策](SECURITY.md)与[变更记录](CHANGELOG.md)。
