# EmbodiedUE

**在 Unreal 里训练机器人，把同一份策略带进你的游戏。**

在 QuickStart 里，你移动玩家，六足机器人跟上来。每一步的接触和关节运动由 Chaos 求解。游戏只需告诉机器人往哪走，不用手工摆出每条腿的姿势。

[试试 PhantomX](#try-phantomx) · [训练自己的策略](#train-your-own-policy) · [English](README.md)

| 在 Chaos 里训练 | 导出一份策略 | 在游戏里运行 |
| --- | --- | --- |
| 用 Python 定义任务和奖励，RSL-RL 通过 Unreal Worker 训练。 | `.uerlpol` 封装 ONNX 模型、观测和动作定义，以及时序参数。 | 在 Unreal 编辑器导入策略。`UERLEngine` 通过 `NNERuntimeORT` 运行策略，游戏不需要 Python。 |

**Windows x64 · Unreal Engine 5.8 · 同步 Chaos**

本指南对应 `refactor/embodiedue` 开发分支。请用编译插件的同一份代码导出策略。

<a id="getting-started"></a>
<a id="install-and-build"></a>
<a id="try-phantomx"></a>

## 试试 PhantomX

准备 Unreal Engine 5.8、用于编译 Unreal 工程的 Windows C++ 工具、Git LFS 和 `uv`。在仓库根目录打开 PowerShell，拉取 Unreal 资产，配置 Python 3.11 环境，再构建样例工程。

```powershell
git lfs install
git lfs pull
uv sync --locked --extra cpu
uv run uerl init
uv run python scripts/dev.py build editor
```

如果 `init` 没找到引擎，请用 `uv run uerl init --ue-root 'C:\Program Files\Epic Games\UE_5.8'`，并将路径替换为你的安装目录。

1. 打开 [`engine/UERLHost.uproject`](engine/UERLHost.uproject)。在 **内容浏览器（Content Browser）** 中打开 **显示插件内容（Show Plugin Content）**，进入 `UERLEngine` 插件的 **Maps** 文件夹，打开 `L_UERLQuickStart`。
2. 点击 **播放（Play）**。操控玩家离开 PhantomX，观察机器人跟随。回到它周围 125 cm 内，样例会向它发送停止指令。
3. 按 **1** 停用策略控制，按 **4** 恢复。

QuickStart 已绑定预置策略，不用训练模型，也不用导入策略文件。

<a id="train-your-own-policy"></a>

## 训练自己的策略

在样例工程里训练平地行走。回放和导出都读取 `$run` 指定的训练目录。每次开始新训练时，请换一个目录。

```powershell
$run = 'runs/phantomx-first'
uv run uerl check task UERL-PhantomX-Walk-v0
uv run uerl train --task UERL-PhantomX-Walk-v0 --device cpu --run-dir $run
uv run uerl play --run $run --record "$run/walk.mp4"
uv run uerl export --run $run --output "$run/phantomx.uerlpol"
```

导入前先看 `walk.mp4` 中的实际表现。训练跑完，不代表步态符合你的要求。想先用较小的任务检查训练环境，可以跑 `UERL-CartPole-Direct-v0`。用 `uv run uerl tasks` 查看已有任务。

<a id="from-training-to-gameplay"></a>

## 把策略用在 Win64 游戏里

1. 把 `phantomx.uerlpol` 拖进**内容浏览器**。将 **Target Mesh** 设为机器人正在用的骨骼网格。在 QuickStart 地图中选中机器人，把 **Physical Control** 组件的 **Policy Asset** 换成刚导入的策略。保存策略资产和地图。
2. 在 **Project Settings > Engine > Physics** 中关闭 **Tick Physics Async**，打开 **Substepping**。将 **Max Substep Delta Time** 设为不大于策略的物理步长。PhantomX 任务的物理步长为 0.005 秒。这些设置影响整个工程。可在编辑器控制台运行 `UERL.CheckProject` 检查工程。
3. 先在 **Play In Editor** 中试跑。把测试关卡设为 **Game Default Map**，再打包 Win64。启动打包后的游戏，用相同的输入再试一遍。训练和游戏都使用 Chaos，但碰撞、时序和输入仍可能不同。

要在另一个 UE 5.8 工程中使用策略，先为它安装源码插件。将 `$project` 设为目标工程的 `.uproject` 路径，再在本仓库运行以下命令。安装程序会启用所需插件，不会改写 `Config/DefaultEngine.ini` 或 `Source/`。

```powershell
uv run uerl deploy --project $project --demo phantomx
uv run uerl deploy --project $project --artifact 'runs/phantomx-first/phantomx.uerlpol' --check
```

如果目标工程只有蓝图，而且没有用于此插件的预编译游戏二进制文件，请先添加 C++ Game Target 再打包。

## 文档

- [Python 和 Unreal 测试指南](tests/README.md)
- [在仓库外注册任务](examples/external-cartpole/README.md)
- [贡献指南和发布检查](CONTRIBUTING.md)
- [变更记录](CHANGELOG.md)

原创代码、文档和配置采用 [Apache 2.0](LICENSE) 许可。另见[第三方声明](THIRD_PARTY_NOTICES.md)和[安全政策](SECURITY.md)。
