<div align="center">

<p>
  <img src="docs/assets/logo-banner.png" alt="KineGen：物理即玩法" width="820">
</p>

<p>
  <strong>在 Unreal Engine 5.8 Chaos 中训练物理机器人，导出一份 <code>.onnx</code> 文件，零 Python 依赖原生运行在你的游戏里。</strong>
</p>

<p>
  <a href="LICENSE"><img src="https://img.shields.io/badge/License-Apache--2.0-111318?style=flat-square&labelColor=0b0d10" alt="Apache 2.0 许可"></a>
  <img src="https://img.shields.io/badge/Unreal%20Engine-5.8%20Chaos-111318?style=flat-square&logo=unrealengine&logoColor=c8ff00&labelColor=0b0d10" alt="Unreal Engine 5.8 Chaos">
  <img src="https://img.shields.io/badge/Python-3.11%20%7C%20rsl--rl-111318?style=flat-square&logo=python&logoColor=c8ff00&labelColor=0b0d10" alt="Python 3.11 与 rsl-rl">
  <img src="https://img.shields.io/badge/Platform-Windows%20x64-111318?style=flat-square&labelColor=0b0d10" alt="Windows x64">
  <a href="https://github.com/zpyc1oud/KineGen/actions/workflows/static-checks.yml"><img src="https://github.com/zpyc1oud/KineGen/actions/workflows/static-checks.yml/badge.svg" alt="静态检查"></a>
</p>

<p>
  <a href="#install-and-build">1. 环境准备</a> &nbsp;·&nbsp;
  <a href="#try-phantomx">2. 试玩 QuickStart</a> &nbsp;·&nbsp;
  <a href="#train-your-own-policy">3. 训练策略</a> &nbsp;·&nbsp;
  <a href="#export-a-policy">4. 导出策略</a> &nbsp;·&nbsp;
  <a href="#from-training-to-gameplay">5. 部署到 Win64</a> &nbsp;·&nbsp;
  <a href="README.md"><strong>English</strong></a>
</p>

<br>

<p>
  <img src="docs/assets/teaser.webp" alt="KineGen PhantomX 宣传片，展示六条腿与十八个关节" width="820">
</p>

<p><em>六条腿，十八个关节，每一步都在 Chaos 中实时求解。</em></p>

</div>

<br>

一旦角色被撞击、急转或踩在不平地面上，预烘焙的行走动画就会失真。KineGen 直接在 Unreal Engine 5.8 Chaos 中训练强化学习策略，训练所用的物理求解器就是游戏上线运行的求解器。

| 1. 在 Chaos 中训练 | 2. 导出 `.onnx` | 3. 在 Win64 游戏中运行 |
| --- | --- | --- |
| 用 Python 3.11 定义任务，通过 `rsl-rl` 连接无头 UE 5.8 Chaos Worker 训练。 | 离线将 ONNX 权重、观测与动作定义以及时序参数打包成单份 `.onnx` 文件。 | 在 Unreal 编辑器导入 `.onnx`，由 `UERLEngine` 经 `NNERuntimeORT` 原生推理，不依赖 Python。 |

## 特性

- **训练与上线共用同一个求解器。** 策略直接在游戏所用的 UE 5.8 Chaos 物理中训练，采用固定物理步长与逐步可变 decimation。
- **单文件部署。** `uerl export` 导出标准 `.onnx` 文件，观测与动作布局、关节绑定、单位和时序写在 `metadata_props` 中，没有旁路文件。
- **运行时零 Python。** `UERLEngine` 通过 `NNERuntimeORT` 在打包后的 Win64 游戏内推理，使用标准 `APawn`、`AIController`、NavMesh 与 Enhanced Input。
- **Isaac-Lab 风格的纯 Python 训练。** 用 Python 3.11 定义任务，以 `rsl-rl` 训练，并可从外部包注册自定义机器人与任务。
- **严格导入。** 编辑器导入器会拒绝缺失、重复或不匹配的部署元数据，且不会用错误文件覆盖已有的有效策略资产。

**环境要求：** Windows x64、Unreal Engine 5.8 与同步 Chaos。请使用编译插件的同一份代码导出 `.onnx` 文件。


<a id="getting-started"></a>
<a id="install-and-build"></a>

## 第一步：准备开发环境

**环境要求**
- Windows x64 及 Unreal Engine 5.8 对应的 C++ 编译工具
- Unreal Engine 5.8、Git LFS 与 `uv`
- 如需 NVIDIA GPU 训练，安装 CUDA 12.8 驱动并使用 `--extra cu128`

在仓库根目录打开 PowerShell，拉取 LFS 资产、安装 Python 3.11 依赖、检测引擎路径并构建样例编辑器工程：

```powershell
git lfs install
git lfs pull
uv sync --locked --extra cpu   # GPU 训练请用：uv sync --locked --extra cu128
uv run uerl init
uv run python scripts/dev.py build editor
```

<details>
<summary>没有自动检测到 Unreal Engine 5.8？</summary>

手动传入你的引擎安装目录：

```powershell
uv run uerl init --ue-root 'C:\Program Files\Epic Games\UE_5.8'
```

</details>

<a id="try-phantomx"></a>

## 第二步：试玩 PhantomX QuickStart

QuickStart 已预置训练好的策略，不用先训练就能直接体验 Chaos 实时物理行走。

1. 在 Unreal 编辑器中打开 [`engine/UERLHost.uproject`](engine/UERLHost.uproject)。
2. 在 **内容浏览器（Content Browser）** 中启用 **显示插件内容（Show Plugin Content）**，打开 `UERLEngine` 插件 **Maps** 目录下的 `L_UERLQuickStart`。
3. 点击 **播放（Play）** 并控制玩家离开 PhantomX。机器人跟随时，Chaos 会实时求解六条腿和全部 18 个关节驱动。
4. 走回 125 cm 以内会触发停止指令。按 **1** 停用策略控制，按 **4** 恢复控制。

<a id="train-your-own-policy"></a>

## 第三步：训练并回放自己的策略

每次训练使用一个独立的 `$run` 目录。先检查任务配置，再用 `rsl-rl` 训练，并在导出前录制 MP4 检查步态：

```powershell
$run = 'runs/phantomx-first'
uv run uerl check task UERL-PhantomX-Walk-v0
uv run uerl train --task UERL-PhantomX-Walk-v0 --device cpu --run-dir $run
uv run uerl play --run $run --record "$run/walk.mp4"
```

导出前请先观看 `walk.mp4` 确认行走质量。训练跑完并不代表步态已经稳定。

| 内置 Task ID | 说明 |
| --- | --- |
| `UERL-PhantomX-Walk-v0` | PhantomX 六足机器人平地行走（18 个驱动关节）。 |
| `UERL-CartPole-Direct-v0` | 轻量级倒立摆平衡任务，用于验证训练链路。 |

运行 `uv run uerl tasks` 查看全部已注册任务，或运行 `uv run uerl config --task UERL-PhantomX-Walk-v0` 查看解析后的默认参数。

<a id="export-a-policy"></a>

## 第四步：导出 `.onnx` 策略包

将训练结果、观测与动作定义以及时序参数离线打包成一份 `.onnx` 文件：

```powershell
uv run uerl export --run $run --output "$run/phantomx.onnx"
```

<a id="from-training-to-gameplay"></a>

## 第五步：部署到 Win64 游戏

先在 QuickStart 中验证导出的 `.onnx`，再打包 Win64：

1. 将 `phantomx.onnx` 拖入 **内容浏览器**，将 **Target Mesh** 设为机器人对应的骨骼网格。
2. 在 `L_UERLQuickStart` 中选中机器人，将其 **Physical Control** 组件上的 **Policy Asset** 替换为刚导入的策略资产，并保存资产和地图。
3. 在 **Project Settings > Engine > Physics** 中关闭 **Tick Physics Async**，开启 **Substepping**，并将 **Max Substep Delta Time** 设为不大于 `0.005` 秒（PhantomX 物理步长）。
4. 在编辑器控制台运行 `UERL.CheckProject` 检查工程物理配置。
5. 先在 **Play In Editor** 中验证，再将测试关卡设为 **Game Default Map** 打包 Win64，并在打包版本中用相同输入复测一遍。

<details>
<summary>部署到其他 UE 5.8 工程</summary>

将 `$project` 设为目标 `.uproject` 路径并在本仓库运行以下命令。安装程序会启用所需插件，不会改动 `Config/DefaultEngine.ini` 或 `Source/`：

```powershell
uv run uerl deploy --project $project --demo phantomx
uv run uerl deploy --project $project --artifact 'runs/phantomx-first/phantomx.onnx' --check
```

如果目标工程是纯蓝图工程且缺少 `UERLEngine` 的预编译游戏二进制文件，请先添加 C++ Game Target 再打包。

</details>

## 延伸文档与参考

| 文档 | 内容 |
| --- | --- |
| [Python 和 Unreal 测试指南](tests/README.md) | 单元测试、数值一致性测试、Chaos 物理检查与 E2E 套件。 |
| [外部任务包示例](examples/external-cartpole/README.md) | 在仓库外注册自定义任务包。 |
| [外部 DirectTask 包示例](examples/external-direct-cartpole/README.md) | 在独立包中实现公开 `DirectTask` 钩子。 |
| [自定义原生 UE 输入示例](examples/external-input/README.md) | 通过独立 UE 插件发布自定义数值输入提供器。 |
| [贡献指南](CONTRIBUTING.md) | 开发流程、静态门禁与发布检查。 |
| [变更记录](CHANGELOG.md) | Pre-1.0 变更与发布历史。 |

## 许可协议

原创代码、文档和配置采用 [Apache 2.0](LICENSE) 许可。另见[第三方声明](THIRD_PARTY_NOTICES.md)和[安全政策](SECURITY.md)。
