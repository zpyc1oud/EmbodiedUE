<div align="center">

<p>
  <img src="docs/assets/logo-banner.png" alt="KineGen: Physics is the game" width="820">
</p>

<p>
  <strong>你决定追谁，脚下交给我。</strong>
</p>

<p>
  <a href="LICENSE"><img src="https://img.shields.io/badge/License-Apache--2.0-111318?style=flat-square&labelColor=0b0d10" alt="Apache 2.0 License"></a>
  <img src="https://img.shields.io/badge/Unreal%20Engine-5.8%20Chaos-111318?style=flat-square&logo=unrealengine&logoColor=c8ff00&labelColor=0b0d10" alt="Unreal Engine 5.8 Chaos">
  <img src="https://img.shields.io/badge/Platform-Windows%20x64-111318?style=flat-square&labelColor=0b0d10" alt="Windows x64">
  <a href="https://github.com/zpyc1oud/KineGen/actions/workflows/static-checks.yml"><img src="https://github.com/zpyc1oud/KineGen/actions/workflows/static-checks.yml/badge.svg" alt="Static checks"></a>
</p>

<p>
  <a href="#blueprint">蓝图接入</a> &nbsp;·&nbsp;
  <a href="#quickstart">快速开始</a> &nbsp;·&nbsp;
  <a href="#how-it-works">工作原理</a> &nbsp;·&nbsp;
  <a href="#train-your-own-policy">训练</a> &nbsp;·&nbsp;
  <a href="#export-a-policy">导出</a> &nbsp;·&nbsp;
  <a href="#from-training-to-gameplay">部署</a> &nbsp;·&nbsp;
  <a href="README.md"><strong>English</strong></a>
</p>

<p>
  <img src="docs/assets/teaser.webp" alt="KineGen PhantomX teaser showing six legs and eighteen joints" width="820">
</p>

<p><em>六条腿，十八个关节，每一步都由 Chaos 实时求解。</em></p>

</div>

让一只六足机器人跟随玩家、追逐鼠标，或去救援坠落的无人机。你的蓝图负责选目标、算路径、判定任务完成。KineGen 在 Unreal Engine 5.8 里根据移动指令控制关节，Chaos 实时求解每一步。

**先玩一下。** 按[快速开始](#quickstart)打开示例工程，进入 `L_UERLQuickStart`，按 **Play** 后跑开。PhantomX 会追上来。示例自带模型，游戏运行时无需 Python。

**换个机器人试试。** 仓库里的 [G1](models/G1-Rough.onnx) 和 [Go2](models/Go2-Rough.onnx) 已在 UE 游戏模式下验证。导入后分别绑定 `SK_G1` 或 `SK_Go2`，在 `L_Go2Rough` 的已烘焙区域内测试。[查看接入说明和测试范围](models/README.md)。

<a id="blueprint"></a>

## 把机器人接进现有蓝图

1. **导入行为。** 在启用了 `UERLEngine` 的工程里，选择 **Tools > KineGen (UERL) > Import ONNX Policy...**，选取由 KineGen 导出的 `.onnx`。打开 `/Game/Policies` 下的新资产，设置 **Target Mesh** 并保存。直接拖入内容浏览器会走 UE 通用导入流程。
2. **创建机器人 Pawn。** 用 `AUERLRobotPawn` 创建蓝图，把 **Robot Mesh** 设成与策略匹配的骨骼网格。在 **Robot Movement → Default Behavior** 选中导入的资产，保留 **Standard Movement** 输入模式。
3. **沿用移动输入。** 让 Player Controller 控制这个 Pawn。把 Enhanced Input 算出的世界方向和摇杆强度分别接到 **Add Movement Input** 的 **World Direction** 和 **Scale Value**。如果是 AI 队友，也可以让 AIController 通过 NavMesh 请求移动。
4. **按 Play 验证。** 先试直行、转弯和松开摇杆，再试实际关卡。Rough 模型还需要覆盖活动区域的已烘焙 HeightField。改动地形碰撞后要重新烘焙。

可以保留现有玩家角色，把机器人作为独立 Pawn 加进关卡。[物理步进设置](#from-training-to-gameplay)会影响整个项目，接入前请检查已有载具和物理道具。只有需要新行为时才需要[自己训练](#train-your-own-policy)。

<a id="how-it-works"></a>
## 工作原理

<p align="center">
  <img src="docs/assets/how-it-works.svg" alt="KineGen 工作原理：在 Unreal 中训练（UE 5.8 Chaos、rsl-rl）→ checkpoint → 导出单文件 ONNX（模型 + 内嵌元数据）→ .onnx → 游戏内运行（Win64、NNE、零 Python）" width="820">
</p>

训练与部署只通过 `.onnx` 文件衔接，Python 训练栈不会随游戏发布。

<a id="getting-started"></a>
<a id="install-and-build"></a>
<a id="quickstart"></a>

## 快速开始

**环境要求：** Windows x64 及 Unreal Engine 5.8 所需的 C++ 构建工具、Unreal Engine 5.8（同步 Chaos）、Git LFS 和 [`uv`](https://docs.astral.sh/uv/)。GPU 训练可选 CUDA 12.8 驱动（`--extra cu128`）。

用 PowerShell 克隆仓库并构建编辑器。已有本地仓库时，从 `git lfs pull` 开始。

```powershell
git lfs install
git clone https://github.com/zpyc1oud/KineGen.git
cd KineGen
git lfs pull
uv sync --locked --extra cpu   # GPU 训练：uv sync --locked --extra cu128
uv run kinegen init
uv run python scripts/dev.py build editor
```

<details>
<summary>没有自动检测到引擎？</summary>

显式指定 Unreal Engine 5.8 目录：

```powershell
uv run kinegen init --ue-root 'C:\Program Files\Epic Games\UE_5.8'
```

</details>

先试玩内置的 PhantomX 策略，再决定是否自己训练：

1. 在 Unreal 编辑器中打开 [`engine/UERLHost.uproject`](engine/UERLHost.uproject)。
2. 在**内容浏览器**中启用**显示插件内容**，打开 `UERLEngine` 插件 **Maps** 目录下的 `L_UERLQuickStart`。
3. 点击 **Play**，让玩家远离 PhantomX。Chaos 会求解六条腿共 18 个关节驱动，机器人随之跟随。
4. 走回 125 cm 以内会触发停止指令。按 **1** 关闭策略控制，按 **4** 重新开启。

<a id="try-phantomx"></a>
<a id="train-your-own-policy"></a>

## 训练自己的策略

每次训练使用新的 `$run` 目录。先校验任务，再训练，导出前录制 MP4 检查：

```powershell
$run = 'runs/phantomx-first'
uv run kinegen check task KineGen-PhantomX-Walk
uv run kinegen train --task KineGen-PhantomX-Walk --device cpu --run-dir $run
uv run kinegen play --run $run --record "$run/walk.mp4"
```

导出前请先看 `walk.mp4`。训练跑完并不保证步态稳定。

| 内置 Task ID | 说明 |
| --- | --- |
| `KineGen-PhantomX-Walk` | PhantomX 六足机器人平地行走（18 个驱动关节）。 |
| `KineGen-PhantomX-Rough` | 六足机器人在 10 × 20 个地块上学习跨越台阶、方块和坡面。默认 1024 个并行环境。 |
| `KineGen-Go2-Flat` | 四足机器人平地速度跟踪。 |
| `KineGen-Go2-Rough` | Go2 多地形课程，使用随偏航旋转的 187 点高度图。 |
| `KineGen-G1-Flat` | G1 双足机器人在平地上学习跟踪速度指令。 |
| `KineGen-G1-Rough` | G1 双足机器人在复杂地形上训练，扫描器挂在躯干上。 |
| `KineGen-CartPole-Direct` | 轻量级倒立摆平衡任务，用于验证训练链路。 |

Go2、PhantomX 和 G1 的 Rough 任务默认读取烘焙的 HeightField。首次训练前或修改地图碰撞后，请烘焙并校验地形。

```powershell
uv run python scripts/build_tools/bake_height_fields.py --map /Game/Go2Rough/L_Go2Rough --atlas
```

运行 `uv run kinegen tasks` 列出全部任务，或 `uv run kinegen config --task KineGen-PhantomX-Walk` 查看解析后的默认配置。

<a id="export-a-policy"></a>

## 导出策略

导出推理模型和部署信息到一个 `.onnx` 文件。保留训练检查点供续训使用。

```powershell
uv run kinegen export --run $run --output "$run/phantomx.onnx"
```

<a id="from-training-to-gameplay"></a>

## 部署到 Win64 游戏

1. 按[蓝图接入](#blueprint)导入模型并绑定到机器人 Pawn。
2. 把这个 Pawn 放入测试关卡，确认输入或 AI 控制器已接好。
3. 在 **Project Settings > Engine > Physics** 中关闭 **Tick Physics Async**，开启 **Substepping**，PhantomX 的 **Max Substep Delta Time** 设为 `0.005` 秒或更小。
4. 在编辑器控制台运行 `UERL.CheckProject` 确认项目物理设置。
5. 在 **Play In Editor** 中测试，将测试关卡设为 **Game Default Map**，打包 Win64，并在打包版本中重复相同的玩家操作。

<details>
<summary>部署到其他 UE 5.8 项目</summary>

把 `$project` 指向目标 `.uproject`，在本仓库中执行。安装器只启用所需插件，不会修改 `Config/DefaultEngine.ini` 或 `Source/`：

```powershell
uv run kinegen deploy --project $project --demo phantomx
uv run kinegen deploy --project $project --artifact 'runs/phantomx-first/phantomx.onnx' --check
```

如果目标项目是纯蓝图项目且没有 `UERLEngine` 的预编译游戏二进制，打包前请先添加 C++ Game Target。

</details>

## 仓库结构

| 路径 | 内容 |
| --- | --- |
| `src/kinegen/` | Python 包：任务（`tasks/locomotion/` 公共基类 + `g1/`、`go2/`、`phantomx/`、`cartpole/`）、MDP 项、训练、导出、部署与 `kinegen` CLI。 |
| `checkpoints/` | Go2 和 PhantomX Rough 的训练检查点、ONNX 策略、训练配置和评估结果。 |
| `engine/Plugins/UERLEngine/` | 运行时插件：机器人物理、策略推理与编辑器导入工具。 |
| `engine/Plugins/UERLTraining/` | 仅训练使用的无头 Chaos Worker 与传输层。 |
| `engine/UERLHost.uproject` | 带 PhantomX QuickStart 关卡的示例宿主项目。 |
| `protocol/` | Python 与 C++ 共用的 bridge 协议。 |
| `examples/` | 外部任务、DirectTask 与自定义输入示例包。 |
| `tests/` | 单元、一致性、Chaos 物理与 E2E 测试。 |

## 延伸文档与参考

| 文档 | 内容 |
| --- | --- |
| [Python 和 Unreal 测试指南](tests/README.md) | 单元测试、数值一致性测试、Chaos 物理检查与 E2E 套件。 |
| [外部任务包示例](examples/external-cartpole/README.md) | 在仓库外注册自定义任务包。 |
| [外部 DirectTask 包示例](examples/external-direct-cartpole/README.md) | 在独立包中实现公开 `DirectTask` 钩子。 |
| [自定义原生 UE 输入示例](examples/external-input/README.md) | 通过独立 UE 插件发布自定义数值输入提供器。 |
| [贡献指南](CONTRIBUTING.md) | 开发流程、静态门禁与发布检查。 |
| [变更记录](CHANGELOG.md) | 发布历史。 |

## 许可协议

原创代码、文档与配置采用 [Apache 2.0](LICENSE)。详见[第三方声明](THIRD_PARTY_NOTICES.md)与[安全策略](SECURITY.md)。
