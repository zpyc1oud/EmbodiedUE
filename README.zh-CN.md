<div align="center">

<p>
  <img src="docs/assets/logo-banner.png" alt="RigDrive：物理即玩法" width="760">
</p>

# RigDrive

在 Unreal Engine 5.8 Chaos 中训练物理机器人，导出一份 `.uerlpol` 文件，零 Python 依赖原生运行在你的游戏里。

<p>
  <a href="LICENSE"><img src="https://img.shields.io/badge/License-Apache--2.0-blue.svg" alt="Apache 2.0 许可"></a>
  <img src="https://img.shields.io/badge/Unreal%20Engine-5.8%20Chaos-0e1128?logo=unrealengine" alt="Unreal Engine 5.8 Chaos">
  <img src="https://img.shields.io/badge/Python-3.11%20%7C%20rsl--rl-3776ab?logo=python&logoColor=white" alt="Python 3.11 与 rsl-rl">
  <img src="https://img.shields.io/badge/Platform-Windows%20x64-0078d6" alt="Windows x64">
  <a href="https://github.com/zpyc1oud/EmbodiedUE/actions/workflows/static-checks.yml"><img src="https://github.com/zpyc1oud/EmbodiedUE/actions/workflows/static-checks.yml/badge.svg" alt="静态检查"></a>
</p>

<p>
  <a href="#install-and-build">1. 环境准备</a> ·
  <a href="#try-phantomx">2. 试玩 QuickStart</a> ·
  <a href="#train-your-own-policy">3. 训练策略</a> ·
  <a href="#export-a-policy">4. 导出策略</a> ·
  <a href="#from-training-to-gameplay">5. 部署到 Win64 游戏</a> ·
  <a href="README.md">English</a>
</p>

<p>
  <img src="docs/assets/teaser.webp" alt="RigDrive PhantomX 宣传片，展示六条腿与十八个关节" width="800">
</p>

<p><em>六条腿，十八个关节，每一步都在 Chaos 中实时求解。</em></p>

</div>

一旦角色被撞击、急转或踩在不平地面上，预烘焙的行走动画就会失真。RigDrive 直接在 Unreal Engine 5.8 Chaos 中训练强化学习策略，训练所用的物理求解器就是游戏上线运行的求解器。通过一次离线导出，ONNX 权重、观测与动作定义以及时序参数会被打包成单份 `.uerlpol` 文件，由 `UERLEngine` 经 `NNERuntimeORT` 原生推理，打包后的游戏不带任何 Python 运行时。

> 本 README 对应 `refactor/embodiedue` 分支，目标环境为 Windows x64、Unreal Engine 5.8 与同步 Chaos。请使用编译插件的同一份代码导出 `.uerlpol` 文件。

<a id="getting-started"></a>
<a id="install-and-build"></a>

## 第一步：准备开发环境

准备 Windows x64 的 Unreal C++ 编译工具、Unreal Engine 5.8、Git LFS 和 `uv`。如需使用 NVIDIA GPU 训练，请安装 CUDA 12.8 驱动，并将下方命令中的 `--extra cpu` 替换为 `--extra cu128`。

在仓库根目录打开 PowerShell，拉取 LFS 资产、安装 Python 3.11 依赖、检测引擎路径并构建样例编辑器工程：

```powershell
git lfs install
git lfs pull
uv sync --locked --extra cpu   # GPU 训练请用：uv sync --locked --extra cu128
uv run uerl init
uv run python scripts/dev.py build editor
```

如果 `uerl init` 未能自动找到 Unreal Engine 5.8，请手动传入安装目录：

```powershell
uv run uerl init --ue-root 'C:\Program Files\Epic Games\UE_5.8'
```

<a id="try-phantomx"></a>

## 第二步：试玩 PhantomX QuickStart

QuickStart 已预置训练好的策略，不用先训练就能直接体验 Chaos 实时物理行走。

1. 在 Unreal 编辑器中打开 [`engine/UERLHost.uproject`](engine/UERLHost.uproject)。
2. 在 **内容浏览器（Content Browser）** 中启用 **显示插件内容（Show Plugin Content）**，打开 `UERLEngine` 插件 **Maps** 目录下的 `L_UERLQuickStart`。
3. 点击 **播放（Play）** 并控制玩家离开 PhantomX。机器人跟随时，Chaos 会实时求解六条腿和全部 18 个关节驱动。
4. 走回 125 cm 以内会触发停止指令。按 **1** 停用策略控制，按 **4** 恢复控制。

<a id="train-your-own-policy"></a>

## 第三步：训练并回放自己的策略

每次训练使用一个独立的 `$run` 目录。先检查任务配置，再用 `rsl-rl` 连接无头 Chaos Worker 训练，并在导入前录制 MP4 检查步态：

```powershell
$run = 'runs/phantomx-first'
uv run uerl check task UERL-PhantomX-Walk-v0
uv run uerl train --task UERL-PhantomX-Walk-v0 --device cpu --run-dir $run
uv run uerl play --run $run --record "$run/walk.mp4"
```

导入前请观看 `walk.mp4` 确认行走质量。训练流程跑完并不代表步态已经稳定。

### 内置任务

| Task ID | 训练内容 |
| --- | --- |
| `UERL-PhantomX-Walk-v0` | PhantomX 六足机器人平地行走（18 个驱动关节）。 |
| `UERL-CartPole-Direct-v0` | 轻量级倒立摆平衡任务，用于验证训练链路。 |

运行 `uv run uerl tasks` 查看全部已注册任务，或运行 `uv run uerl config --task UERL-PhantomX-Walk-v0` 查看解析后的默认参数。

<a id="export-a-policy"></a>

## 第四步：导出 `.uerlpol` 策略包

将训练结果离线导出为独立的 `.uerlpol` 文件，内含 ONNX 模型、观测与动作定义以及时序参数：

```powershell
uv run uerl export --run $run --output "$run/phantomx.uerlpol"
```

<a id="from-training-to-gameplay"></a>

## 第五步：部署到 Win64 游戏

先在 QuickStart 中替换策略验证效果，再打包 Win64：

1. 将 `phantomx.uerlpol` 拖入 **内容浏览器**，将 **Target Mesh** 设为机器人对应的骨骼网格。
2. 在 `L_UERLQuickStart` 中选中机器人，将其 **Physical Control** 组件上的 **Policy Asset** 替换为刚导入的策略资产，并保存资产和地图。
3. 打开 **Project Settings > Engine > Physics**，关闭 **Tick Physics Async**，开启 **Substepping**，并将 **Max Substep Delta Time** 设为不大于 `0.005` 秒（PhantomX 物理步长）。此设置对整个工程生效。
4. 在编辑器控制台运行 `UERL.CheckProject` 检查物理配置。
5. 先在 **Play In Editor** 中验证，再将测试关卡设为 **Game Default Map** 并打包 Win64，最后在打包版本里用相同输入再测一遍。编辑器和打包版都使用 Chaos，但碰撞、时序和输入仍可能存在差异。

要把插件和策略部署到另一个 UE 5.8 工程，将 `$project` 设为目标 `.uproject` 路径并在本仓库运行以下命令。安装程序会启用所需插件，不会改动 `Config/DefaultEngine.ini` 或 `Source/`：

```powershell
uv run uerl deploy --project $project --demo phantomx
uv run uerl deploy --project $project --artifact 'runs/phantomx-first/phantomx.uerlpol' --check
```

如果目标工程是纯蓝图工程且缺少 `UERLEngine` 的预编译游戏二进制文件，请先添加 C++ Game Target 再打包。

## 延伸文档

- [Python 和 Unreal 测试指南](tests/README.md)
- [在仓库外注册任务包](examples/external-cartpole/README.md)
- [在仓库外编写 DirectTask 任务包](examples/external-direct-cartpole/README.md)
- [添加自定义原生 UE 输入提供器](examples/external-input/README.md)
- [贡献指南和发布检查](CONTRIBUTING.md)
- [变更记录](CHANGELOG.md)

## 许可协议

原创代码、文档和配置采用 [Apache 2.0](LICENSE) 许可。另见[第三方声明](THIRD_PARTY_NOTICES.md)和[安全政策](SECURITY.md)。
