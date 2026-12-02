# EmbodiedUE：面向 Unreal 游戏的机器人训练与部署平台

[English](README.md) | **简体中文**

为 **Unreal Engine 游戏开发者**提供机器人训练与部署工具。
在 **UE 5.8 / Chaos** 中训练控制策略，再把策略部署到游戏里的物理机器人上。

我们的目标是让机器人根据自身状态、环境和游戏指令调整动作。
开发者定义机器人、训练任务和游戏指令；策略控制关节，Chaos 模拟刚体运动与接触。
游戏中的“自适应”指策略根据输入作出响应，不表示游戏运行时会在线训练新的权重。

## 从训练到游戏

1. **准备机器人。** 配置刚体、关节、碰撞几何和执行器。
2. **定义行为。** 用 Python 定义观测、指令、奖励和训练条件。
3. **评估效果。** 测量指令跟踪、稳定性，以及目标条件下的表现。
4. **接入游戏。** 导出策略，将 UE 运行时连接到游戏指令。

游戏逻辑决定机器人要做什么，策略负责已经训练过的物理控制任务。
训练使用 Python 和 **rsl-rl**；游戏运行导出的网络。
训练与部署共享观测和动作执行计划，并使用同一种物理后端。
产品形态上将 RL 训练专家侧与游戏开发者侧彻底分离：`UERLEngine` 正演进为对传统 UE 5.8 工作流零侵入的原生资产与 `UPawnMovementComponent` 形态，游戏侧优先通过编辑器 Details 反射面板配置而非编写 RL 胶水代码（详见[UE 5.8 原生目标架构](docs/ue58-native-architecture.md)）。

CartPole 是入门示例，PhantomX 六足机器人是当前的运动控制与游戏部署示例。
平台希望让其他机器人也能复用这些接口。
Isaac Lab 是任务配置、训练流程和测试设计的参考；项目的重点是 Unreal 游戏中的物理机器人控制。
Isaac Sim 和 Isaac Lab 不是运行依赖。

## 演示视频

### 步行

https://github.com/user-attachments/assets/eb8b7149-0238-4596-8da4-c0415cfd1e0b

### 地形

https://github.com/user-attachments/assets/54cee6e4-43f3-4293-963f-9a206a7c94d3

[步行演示](docs/media/phantomx-walk.mp4) · [地形演示](docs/media/phantomx-terrain.mp4) · [项目定位](README.md#from-training-to-gameplay)

视频展示历史策略的表现。新策略需要在目标场景中单独评估。

## 项目状态

项目仍处于早期开发阶段，已包含训练、评估、导出和游戏内推理流程。
在不同游戏场景中提供可靠的自适应行为，仍是正在推进的目标。
训练结束或模型导入成功，不等于机器人已经达到预期行为。

接口、策略格式和操作流程可能变化，不保证向后兼容。
发布前还需要验证策略质量、目标场景表现，以及独立环境下的构建和打包。
详见[发布准备](docs/release-readiness.md)。

## 当前包含的能力

- UE 世界中的按请求推进物理与批量机器人实例。
- CartPole 平衡，以及 PhantomX 步行与地形任务。
- PhantomX 固定 5 ms 物理步长，每次动作保持 1–7 个物理步。
- 通过 `uerl` 完成训练、检查 checkpoint、回放、录制、导出与部署。
- `.uerlpol` 策略包：包含观测与动作计划、时序、机器人元数据，以及供 UE NNE 推理的 ONNX 网络。
- Python、协议、跨语言数值一致性、UE Automation 和端到端测试。

## 快速开始

### 环境要求

完整训练与部署流程面向 **Windows x64 和 UE 5.8**。
其他 UE 版本及 Linux/macOS 上的 UE 执行不在当前验证范围内。
纯 Python 配置检查和测试可以不启动 UE。

| 工具 | 用途 |
|---|---|
| Git、Git LFS | 获取源码及 `.uasset`、`.umap` 资产 |
| UE 5.8 及对应 Windows C++ 工具链 | 构建 `UERLHostEditor Win64 Development`，运行 Chaos Worker |
| Python 3.11、`uv` | 安装 Python 包及锁定依赖 |
| NVIDIA GPU 与兼容 CUDA 12.8 的驱动（可选） | 可选 `--extra cu128` 在 `cuda:0` 训练；`--extra cpu` 与 `--device cpu` 无需 CUDA |

Chaos 仿真在 UE 中运行。选择 CPU 策略执行仍然需要 UE。
使用 UE 5.8 支持的 C++ 编译器和 Windows SDK。
项目锁定 `rsl-rl-lib==5.4.2`，并提供互斥的 PyTorch 扩展 `--extra cpu`（`torch==2.11.0`）与 `--extra cu128`（`torch==2.11.0+cu128`）。
目前没有已验证的最低内存、显存或吞吐保证。

训练宿主项目启用 `UERLEngine`、`UERLTraining`、`ProceduralMeshComponent` 和 `NNERuntimeORT`。
游戏部署仅需启用 `UERLEngine` 和 `NNERuntimeORT`。
构建前请确认引擎提供所需插件。遇到问题可查阅[故障排查](docs/troubleshooting.md#troubleshooting)。

### 安装与构建

以下命令在仓库根目录的 **PowerShell** 中执行。替换为实际安装路径。

```powershell
git lfs install
git lfs pull
uv sync --locked --extra cpu   # 或：uv sync --locked --extra cu128

$ueRoot = 'C:\Program Files\Epic Games\UE_5.8'
$project = (Resolve-Path 'engine/UERLHost.uproject').Path
& "$ueRoot\Engine\Build\BatchFiles\Build.bat" UERLHostEditor Win64 Development $project -WaitMutex
```

LFS 指针文件不能作为 UE 资产加载。训练前先确认资产下载完成、Editor 构建成功。
Unreal Engine 需要自行安装，仓库不授予引擎或第三方内容的再分发权利。

### 不启动 UE，先检查任务

```powershell
uv run uerl tasks
uv run uerl config --task UERL-PhantomX-ContinuousTerrain-v0
uv run uerl check task UERL-PhantomX-ContinuousTerrain-v0
```

Task 检查验证 Python 声明，不验证 UE 二进制、内容加载或 GPU 可用性。
`uv run uerl check host` 提供静态宿主、插件与构建产物检查（可附加 `--robot cartpole` 或 `--robot phantomx` 检查指定机器人资产）。
使用[宿主配置](docs/training.md#ue-host-profile)保存引擎与项目路径。

### 运行最小训练验证

Editor 构建成功后执行：

```powershell
uv run uerl train --task UERL-CartPole-Direct-v0 --num-envs 2 --max-iterations 1 --device cpu --run-name smoke
```

该命令会启动 UE 并运行一轮训练，用于检查基本流程。
它不用于证明策略已经学会任务。

`train` 和 `play` 的启动模式使用宿主配置中的路径。
`--ue-executable` 和 `--project` 可以分别覆盖相应路径。
这些命令不会自动读取 `UE_ROOT`。

### 训练 PhantomX

```powershell
uv run uerl train --task UERL-PhantomX-ContinuousTerrain-v0 --run-name terrain
```

命令会输出 `[RUN] directory=...`。
请保留该 Run 目录中的配置快照、日志和 checkpoint。
生成的 `runs/` 内容不随源码分发。

连续地形任务默认使用 64 个 Slot，平地步行任务默认使用 512 个 Slot。
一个 Slot 表示一个机器人实例及其任务状态。
调整并行数量或恢复旧 checkpoint 前，阅读[训练与评估指南](docs/training.md#phantomx-robust-training)。

### 评估与录制

```powershell
$runDir = 'runs/UERL-PhantomX-ContinuousTerrain-v0/<run-directory>'
uv run uerl play --task UERL-PhantomX-ContinuousTerrain-v0 --run $runDir --terrain-level 0 --steps 4000 --presentation none
uv run uerl play --task UERL-PhantomX-ContinuousTerrain-v0 --run $runDir --terrain-level 0 --record artifacts/walk.mp4
```

将 `<run-directory>` 替换为训练输出的目录名。
回放使用一个机器人，并从已注册 Task 的课程设置开始。
`--terrain-level` 用于选择程序化地形等级。
控制间隔可变时，相同控制步数不代表相同仿真时长。

评估时同时查看实际速度、指令误差、摔倒和完成的 episode 数。
机器人不摔倒，并不代表能够跟踪运动指令。
录制及键盘控制请看[回放与视频指南](docs/training.md#record-video)。

### 导出并接入游戏

```powershell
uv run uerl export --task UERL-PhantomX-ContinuousTerrain-v0 --run $runDir
uv run uerl deploy --project '<target-project-directory>' --demo phantomx --task UERL-PhantomX-ContinuousTerrain-v0 --artifact $runDir
```

导出统一根据训练 Run 目录中记录的 `export_contract.yaml` 离线生成 `.uerlpol`，不启动 UE Session。
默认情况下 `uerl deploy` 只复制并启用 `UERLEngine`（无侵入，不修改 `Config/DefaultEngine.ini` 或自动创建 C++ 源码文件），并输出导入命令。
只读预检请使用 `deploy --check`，显式物理/工程修改请先用 `--apply-physics --dry-run` 或 `--init-cpp-target --dry-run` 预览差异；目标 Editor 构建成功后，再添加 `--import` 执行导入。

游戏代码提供目标与指令，策略负责对应的物理控制。
有关 Blueprint、物理设置和打包，请看[游戏部署指南](docs/deployment.md#in-game-deployment-guide)。
在目标地图中按[部署验证流程](docs/deployment.md#policy-deployment-validation)检查结果。

## 参考任务

| Task ID | 用途 | 默认 Slot 数 |
|---|---|---:|
| `UERL-CartPole-Direct-v0` | 平衡与训练流程验证 | 64 |
| `UERL-PhantomX-Walk-v0` | 平地运动控制 | 512 |
| `UERL-PhantomX-ContinuousTerrain-v0` | 八级连续地形 | 64 |
| `UERL-PhantomX-DiscreteTerrain-v0` | 六级离散障碍 | 64 |

用 `uerl config --task <TaskID>` 查看实际解析后的默认配置。
机器人声明位于 `src/uerl/assets/robots/`。Task 工厂可以覆盖基础 YAML 设置。
详见[配置指南](docs/training.md#configuration)。

## 文档与贡献

| 我想做什么 | 阅读文档 |
|---|---|
| 配置宿主、训练、评估与录制 | [训练指南](docs/training.md) |
| 添加机器人、外部任务或数值输入声明 | [扩展指南](docs/extending.md) |
| 故障排查、运行诊断与逐 Slot 调试 | [故障排查与诊断](docs/troubleshooting.md) |
| 导入策略、接入游戏指令、验证与打包 | [部署指南](docs/deployment.md) |
| 理解接口、单位、时序与扩展约定 | [架构说明](docs/architecture.md) |
| 查看已批准的 UE 5.8 原生组件与资产目标形态 | [UE 5.8 原生目标架构](docs/ue58-native-architecture.md) |
| 编写测试、执行检查或测量运行开销 | [测试指南](tests/README.md) |
| 提出、审阅、验证与合并改动 | [贡献指南](CONTRIBUTING.md) |

开始开发前，先查找或新建 [GitHub Issue](https://github.com/zpyc1oud/EmbodiedUE/issues)。
优先级和依赖关系见[开发路线图](https://github.com/zpyc1oud/EmbodiedUE/issues/51)。

安装依赖后，可运行纯 Python 测试：

```powershell
uv run pytest -q
```

UE Automation、端到端训练、录制和打包需要 Windows/UE 宿主环境。
软件测试通过与策略行为达到预期，是两项不同的检查。
其他项目说明：[安全](SECURITY.md)、[变更记录](CHANGELOG.md)、[发布准备](docs/release-readiness.md)。

## 许可证与资产

项目原创代码、文档与配置采用 [Apache-2.0](LICENSE)。
第三方依赖与 Unreal Engine 保留各自协议，Unreal Engine 5.8 需按 Epic 的适用协议单独获取。
详见[第三方声明](THIRD_PARTY_NOTICES.md)。
