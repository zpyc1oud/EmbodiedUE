<div align="center">

# EmbodiedUE

**UE 5.8 Chaos 原生、类 Isaac Lab 风格的机器人 RL 训练与零 Python 游戏部署平台**

[English](README.md) | **简体中文**

[![License](https://img.shields.io/badge/License-Apache--2.0-blue.svg)](LICENSE)
![UE 5.8](https://img.shields.io/badge/Unreal%20Engine-5.8%20Chaos-0e1128?logo=unrealengine)
![Python 3.11](https://img.shields.io/badge/Python-3.11%20%7C%20rsl--rl-3776ab?logo=python&logoColor=white)
[![Static checks](https://github.com/zpyc1oud/EmbodiedUE/actions/workflows/static-checks.yml/badge.svg)](https://github.com/zpyc1oud/EmbodiedUE/actions/workflows/static-checks.yml)

*当前处于早期开发阶段（`0.1.0` 主线，面向 Windows x64 + UE 5.8）· 当前正在 `refactor/embodiedue` 分支进行架构重构。*

</div>

---

EmbodiedUE 让游戏中的物理机器人在 **Unreal Engine 5.8 Chaos** 中直接学会运动与平衡，再通过 **ONNX + `NNERuntimeORT`** 在游戏里**零 Python 运行时依赖**地原生运行。

## 按角色快速上手

<table>
<tr>
<td width="50%" valign="top">

### 面向 UE 5.8 游戏开发者
*以极低侵入度，把训练好的物理机器人接入现有 Unreal 游戏流程。*

- **原生零侵入工作流**：将 `.uerlpol` 拖入 Content Browser 生成 `UUERLPolicyAsset`，放置 `AUERLRobotPawn`（或挂载 `UUERLPhysicalControlComponent`），直接对接 `AddMovementInput`、Enhanced Input、`AIController::MoveTo`、`NavMesh` 与 Ragdoll 恢复。
- **工程友好**：`uerl deploy` 默认不改写 `Config/DefaultEngine.ini` 与 C++ `Source/`，兼容 Chaos Async/Sync 与 `WorldTimeDilation`，正式发布仅依赖 `UERLEngine` + `NNERuntimeORT`。
- **安装插件及 PhantomX 机器人资产**：

```powershell
uv run uerl deploy --project '<target-project-directory>' --demo phantomx
uv run uerl deploy --project '<target-project-directory>' --check
```

</td>
<td width="50%" valign="top">

### 面向 RL 与策略训练开发者
*类 Isaac Lab 的 Python 训练体验，原生跑在 UE 5.8 Chaos 里。*

- **零 Sim2Sim 引擎迁移差距**：训练阶段直接运行目标游戏的 Chaos 物理后端，告别 PhysX / MuJoCo 迁入 UE 的动力学漂移。
- **无需编写 UE C++ 或 Chaos 求解器代码**：用纯 Python（`Manager` / `DirectEnv` / `RobotConfig` + `rsl-rl`）专注定义任务、奖励与课程，平地行走默认使用 **256 个并发 Slot**，支持 **5 ms 固定物理步 + 1–7 步变帧率 `decimation`**。
- **3 条命令完成 训练 → 录屏评估 → 离线导出**：

```powershell
uv run uerl train --task UERL-PhantomX-Walk --run-name flat
uv run uerl play --task UERL-PhantomX-Walk --run latest --record artifacts/walk.mp4
uv run uerl export --task UERL-PhantomX-Walk --run latest
```

</td>
</tr>
</table>

## 工作原理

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

在仓库根目录的 **PowerShell** 中执行（`init` 会校验并将本机 UE 5.8 路径写入已被 `.gitignore` 忽略的 `.uerl.toml`，只需运行一次）：

```powershell
git lfs install
git lfs pull
uv sync --locked --extra cpu   # 或：uv sync --locked --extra cu128

uv run uerl init               # 也可显式传 --ue-root "C:\Program Files\Epic Games\UE_5.8"
uv run python scripts/dev.py build editor
```

不启动 UE 先校验任务与宿主配置，或运行 1 轮最小训练烟测：

```powershell
uv run uerl tasks
uv run uerl check task UERL-PhantomX-Walk
uv run uerl check host
uv run uerl train --task UERL-CartPole-Direct --num-envs 2 --max-iterations 1 --device cpu --run-name smoke
```

### 内置参考任务

| Task ID | 用途 | 默认 Slot 数 |
|---|---|---:|
| `UERL-CartPole-Direct` | 倒立摆平衡与训练流程烟测 | 64 |
| `UERL-PhantomX-Walk` | 六足平地运动控制 | 256 |
| `UERL-PhantomX-Rough` | UE 多地形课程学习，10 行难度 × 20 列，六类地形 | 1024 |
| `UERL-Go2-Flat` | Unitree Go2 平地速度跟踪，300 轮 | 4096 |
| `UERL-Go2-Rough` | Unitree Go2 多地形课程学习，1500 轮 | 4096 |

Go2 参考 Isaac Lab 的 Unitree 速度跟踪任务，使用 12 个关节位置目标、50 Hz 控制频率和每轮 24 步 PPO 采样。
Flat 有 48 维观测，Rough 增加 187 个随偏航旋转的高度值，减去 0.5 米偏移。
Chaos 使用小腿接触近似足端接触，按 PD 目标估计关节力矩，机身质量固定。
为让 4096 个相互隔离的环境落在 UE 平地范围内，Flat 的间距设为 0.75 米。

发布流程中的 `EmbodiedUE-training-source` 包含 Python 任务与 UE 宿主工程。
Rough 加载 `/Game/Go2Rough/L_Go2Rough`，须保留同目录的 `.atlas` 文件和全部网格。
每个环境固定地形列，从第 0 至 5 行随机起步。走到距地块中心约 4 米处升档，
若位移小于 20 秒指令路程的一半则降档。地图参考 Isaac Lab 的 Go2 地形布局，
两个任务都使用随偏航旋转的 17 × 11 高度图，间距 0.1 米。

PhantomX Rough 使用 259 维观测，其中 187 维为地面高度减去机身高度，单位为米，射线未命中时取 −1 米。
关节速度乘以 0.05。策略和价值网络使用相同的观测值，关闭观测噪声和运行归一化。
机器人未跌倒时，距地块中心超过 4 米或任一局部坐标绝对值达到 3.97 米即可升档。
升档只衡量地形进度。验收速度跟踪时，需关闭探索并单独测量机身前向速度。

```powershell
uv run uerl check task UERL-PhantomX-Rough
uv run uerl train --task UERL-PhantomX-Rough --run-name rough
uv run uerl play --task UERL-PhantomX-Rough --run latest --terrain-level 4 --terrain-column 12
```

随时用 `uv run uerl config --task <TaskID>` 查看解析后的默认配置（机器人声明位于 [`src/uerl/assets/robots/`](src/uerl/assets/robots/)）。

## 愿景与路线图

**当前已落地能力：** UE 5.8 原生 Layer 1 运行时与编辑器集成（`UUERLPolicyAsset`、`AUERLRobotPawn`、`UUERLRobotMovementComponent`、`UUERLPhysicalControlComponent`）、无头 Chaos Worker 变帧率并发训练、`.uerlpol` 离线导出与跨语言算子一致性、Isaac Lab USD 机器人导入（`#76`）。

**后续演进方向**：

- **`v0.1.0` 候选发布与独立打包验收** — 完成干净宿主环境下的 Win64 打包实测与零 Python 插件导入闭环。

## 文档索引与贡献

| 我想做什么 | 阅读文档 |
|---|---|
| 编写测试、Parity 用例与物理回归验证 | [测试指南](tests/README.md) |
| 参与 Issue 协作、门禁检查与提 PR | [贡献指南](CONTRIBUTING.md) |
| 查看版本演进与未发布变更 | [变更记录](CHANGELOG.md) |

#### 用你自己的 `SkeletalMesh` 接入（5 步清单）

1. 准备 `SkeletalMesh` 与 `PhysicsAsset`（确保相邻父子骨骼已禁用自碰撞，驱动关节配置为单自由度 Angular Drive）。
2. 在 `robot.yaml` 中声明关节、观测与重置范围（或从 Isaac Lab USD 导入）。
3. 使用 `uv run uerl train` 与 `uv run uerl export` 训练并导出 `.uerlpol` 资产。
4. 将 `.uerlpol` 拖入 UE 5.8 Content Browser，绑定 `TargetMesh` 并在策略预览面板点击 **Verify Behavior** 校验。
5. 挂载 `UUERLPhysicalControlComponent`（或放置 `AUERLRobotPawn`），即可用 `AddMovementInput` 或 `AIController::MoveTo` 驱动。

无需 UE，运行全部静态门禁与纯 Python 单元测试：

```powershell
uv run python scripts/dev.py check static   # 或仅跑测试：uv run pytest -q
```

## 许可证与第三方说明

项目原创代码、文档与配置采用 [Apache-2.0](LICENSE) 协议；第三方依赖与 Unreal Engine 5.8 遵循各自原始授权，详见[第三方声明](THIRD_PARTY_NOTICES.md)、[安全政策](SECURITY.md)与[变更记录](CHANGELOG.md)。
