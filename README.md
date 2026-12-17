# EmbodiedUE

**Train a robot in Unreal. Run that same policy in your game.**

In QuickStart, you move the player. A six-legged robot follows. Chaos solves the contacts and joint motion as the robot moves. Your game tells the robot where to go without posing each leg by hand.

[Try the PhantomX sample](#try-phantomx) · [Train a policy](#train-your-own-policy) · [简体中文](README.zh-CN.md)

| Train in Chaos | Export one policy | Run it in your game |
| --- | --- | --- |
| Define the task and reward in Python. RSL-RL trains against an Unreal Worker. | `.uerlpol` holds the ONNX model, observation and action definitions, and timing. | Import the policy in Unreal Editor. `UERLEngine` runs it through `NNERuntimeORT`, without Python in the game. |

**Windows x64 · Unreal Engine 5.8 · Synchronous Chaos**

This guide follows the `refactor/embodiedue` development branch. Export policies with the same checkout you use to build the plugin.

<a id="getting-started"></a>
<a id="install-and-build"></a>

## Try PhantomX

You need Unreal Engine 5.8, the Windows C++ build tools for Unreal, Git LFS, and `uv`. From the repository root in PowerShell, pull the Unreal assets, set up Python 3.11, and build the sample project.

```powershell
git lfs install
git lfs pull
uv sync --locked --extra cpu
uv run uerl init
uv run python scripts/dev.py build editor
```

If `init` can't find the engine, use `uv run uerl init --ue-root 'C:\Program Files\Epic Games\UE_5.8'` with your installation path.

1. Open [`engine/UERLHost.uproject`](engine/UERLHost.uproject). In the **Content Browser**, enable **Show Plugin Content** and open `L_UERLQuickStart` in the `UERLEngine` plugin's **Maps** folder.
2. Click **Play**. Move the player away from PhantomX and watch the robot follow. Move back within 125 cm and the sample sends a stop command.
3. Press **1** to disable policy control and **4** to enable it again.

QuickStart already has a policy assigned. You don't need to train a model or import an artifact to play the sample.

## Train your own policy

Train on flat ground in the sample project. Use the same `$run` for playback and export. Pick a new directory for each training run.

```powershell
$run = 'runs/phantomx-first'
uv run uerl check task UERL-PhantomX-Walk-v0
uv run uerl train --task UERL-PhantomX-Walk-v0 --device cpu --run-dir $run
uv run uerl play --run $run --record "$run/walk.mp4"
uv run uerl export --run $run --output "$run/phantomx.uerlpol"
```

Use `walk.mp4` to inspect the run before you import the policy. A completed training run doesn't guarantee a useful gait. For a smaller test of the training setup, use `UERL-CartPole-Direct-v0`. Run `uv run uerl tasks` to list the available tasks.

<a id="from-training-to-gameplay"></a>

## Put the policy in a Win64 game

1. Drag `phantomx.uerlpol` into the **Content Browser**. Set **Target Mesh** to the same skeletal mesh the robot uses. In QuickStart, assign the imported **Policy Asset** on the robot's **Physical Control** component in place of the sample policy. Save the asset and the map.
2. In **Project Settings > Engine > Physics**, turn off **Tick Physics Async** and turn on **Substepping**. Set **Max Substep Delta Time** no higher than the policy's physics step. The PhantomX task uses 0.005 seconds. These settings affect the whole project. Run `UERL.CheckProject` in the Editor console to check the project.
3. Try the robot in **Play In Editor**. Set the test level as the **Game Default Map** before you package for Win64. Launch the packaged game and repeat the same input there. The two environments use Chaos, but collision, timing, and input can still differ.

To move the policy into a different UE 5.8 project, install the source plugin there first. Set `$project` to the target `.uproject` path and run the following from this repository. The installer enables the required plugins without changing `Config/DefaultEngine.ini` or `Source/`.

```powershell
uv run uerl deploy --project $project --demo phantomx
uv run uerl deploy --project $project --artifact 'runs/phantomx-first/phantomx.uerlpol' --check
```

If the target project is Blueprint-only and doesn't have prebuilt game binaries for the plugin, add a C++ Game Target before packaging.

## Project guides

- [Testing in Python and Unreal](tests/README.md)
- [Register a task outside the repository](examples/external-cartpole/README.md)
- [Contributing and release checks](CONTRIBUTING.md)
- [Changelog](CHANGELOG.md)

Original code, documentation, and configuration use [Apache 2.0](LICENSE). See [third-party notices](THIRD_PARTY_NOTICES.md) and the [security policy](SECURITY.md).
