<div align="center">

<p>
  <img src="docs/assets/logo-banner.png" alt="RigDrive: Physics is the game" width="760">
</p>

# RigDrive

Train a physical robot in Unreal Engine 5.8 Chaos, export one `.uerlpol` file, and run it natively in your game with no Python.

<p>
  <a href="LICENSE"><img src="https://img.shields.io/badge/License-Apache--2.0-blue.svg" alt="Apache 2.0 License"></a>
  <img src="https://img.shields.io/badge/Unreal%20Engine-5.8%20Chaos-0e1128?logo=unrealengine" alt="Unreal Engine 5.8 Chaos">
  <img src="https://img.shields.io/badge/Python-3.11%20%7C%20rsl--rl-3776ab?logo=python&logoColor=white" alt="Python 3.11 and rsl-rl">
  <img src="https://img.shields.io/badge/Platform-Windows%20x64-0078d6" alt="Windows x64">
  <a href="https://github.com/zpyc1oud/EmbodiedUE/actions/workflows/static-checks.yml"><img src="https://github.com/zpyc1oud/EmbodiedUE/actions/workflows/static-checks.yml/badge.svg" alt="Static checks"></a>
</p>

<p>
  <a href="#install-and-build">1. Set up</a> ·
  <a href="#try-phantomx">2. Run QuickStart</a> ·
  <a href="#train-your-own-policy">3. Train</a> ·
  <a href="#export-a-policy">4. Export</a> ·
  <a href="#from-training-to-gameplay">5. Ship in Win64</a> ·
  <a href="README.zh-CN.md">简体中文</a>
</p>

<p>
  <img src="docs/assets/teaser.webp" alt="RigDrive PhantomX teaser showing six legs and eighteen joints" width="800">
</p>

<p><em>Six legs. Eighteen joints. Every step solved live in Chaos.</em></p>

</div>

Baked walk cycles break as soon as a character gets shoved, turns hard, or steps across uneven ground. RigDrive trains reinforcement learning policies directly inside Unreal Engine 5.8 Chaos, so the solver you train on is the solver your game runs. One offline export packs the ONNX weights, observation and action definitions, and timing into a single `.uerlpol` file that `UERLEngine` runs through `NNERuntimeORT` with zero Python in packaged builds.

> This README tracks the `refactor/embodiedue` branch on Windows x64 with Unreal Engine 5.8 and synchronous Chaos. Export `.uerlpol` files with the same checkout you use to build the plugin.

<a id="getting-started"></a>
<a id="install-and-build"></a>

## Step 1. Set up the workspace

Install Windows x64 build tools for Unreal, Unreal Engine 5.8, Git LFS, and `uv`. If you plan to train on an NVIDIA GPU, install CUDA 12.8 drivers and replace `--extra cpu` with `--extra cu128`.

Run these commands in PowerShell from the repository root to pull LFS assets, install Python 3.11 dependencies, detect Unreal Engine 5.8, and build the sample editor project:

```powershell
git lfs install
git lfs pull
uv sync --locked --extra cpu   # GPU training: uv sync --locked --extra cu128
uv run uerl init
uv run python scripts/dev.py build editor
```

If `uerl init` cannot find Unreal Engine 5.8 automatically, pass your installation folder:

```powershell
uv run uerl init --ue-root 'C:\Program Files\Epic Games\UE_5.8'
```

<a id="try-phantomx"></a>

## Step 2. Run the PhantomX QuickStart

QuickStart ships with a trained policy already assigned, so you can see live Chaos locomotion before training anything.

1. Open [`engine/UERLHost.uproject`](engine/UERLHost.uproject) in Unreal Editor.
2. In the **Content Browser**, enable **Show Plugin Content** and open `L_UERLQuickStart` under the `UERLEngine` plugin's **Maps** folder.
3. Click **Play** and move the player away from PhantomX. Chaos solves all six legs and 18 joint drives as the robot follows you.
4. Walk back within 125 cm to trigger a stop command. Press **1** to disable policy control and **4** to turn it back on.

<a id="train-your-own-policy"></a>

## Step 3. Train and inspect a policy

Use one fresh `$run` folder per training run. Validate the task, train with `rsl-rl` against the headless Chaos worker, and record an MP4 before importing the checkpoint:

```powershell
$run = 'runs/phantomx-first'
uv run uerl check task UERL-PhantomX-Walk-v0
uv run uerl train --task UERL-PhantomX-Walk-v0 --device cpu --run-dir $run
uv run uerl play --run $run --record "$run/walk.mp4"
```

Watch `walk.mp4` to verify the gait. Finishing a training run does not guarantee a stable policy.

### Built-in tasks

| Task ID | What it trains |
| --- | --- |
| `UERL-PhantomX-Walk-v0` | Six-legged flat-ground walking on PhantomX (18 actuated joints). |
| `UERL-CartPole-Direct-v0` | Small balance task for testing the training pipeline. |

Run `uv run uerl tasks` to list all registered tasks, or `uv run uerl config --task UERL-PhantomX-Walk-v0` to inspect resolved defaults.

<a id="export-a-policy"></a>

## Step 4. Export a `.uerlpol` bundle

Export the trained run offline into a standalone `.uerlpol` file containing the ONNX model, observation and action specs, and timing parameters:

```powershell
uv run uerl export --run $run --output "$run/phantomx.uerlpol"
```

<a id="from-training-to-gameplay"></a>

## Step 5. Run the policy in a Win64 game

Test your exported `.uerlpol` inside QuickStart first, then package for Win64:

1. Drag `phantomx.uerlpol` into the **Content Browser** and set **Target Mesh** to the robot's skeletal mesh.
2. In `L_UERLQuickStart`, select the robot and replace **Policy Asset** on its **Physical Control** component with your imported asset. Save the asset and the map.
3. Open **Project Settings > Engine > Physics**, turn off **Tick Physics Async**, turn on **Substepping**, and set **Max Substep Delta Time** to `0.005` seconds or lower for PhantomX. These settings apply across the project.
4. Run `UERL.CheckProject` in the Editor console to confirm the physics configuration.
5. Verify behavior in **Play In Editor**, set the test level as **Game Default Map**, package for Win64, and repeat the same player input in the packaged build. Both Editor and packaged builds use Chaos, but collision, timing, and input can still differ.

To bring the plugin and policy into a separate UE 5.8 project, point `$project` to its `.uproject` path and run these commands from this repository. The installer enables the required plugins without changing `Config/DefaultEngine.ini` or `Source/`:

```powershell
uv run uerl deploy --project $project --demo phantomx
uv run uerl deploy --project $project --artifact 'runs/phantomx-first/phantomx.uerlpol' --check
```

If the target project is Blueprint-only and lacks prebuilt game binaries for `UERLEngine`, add a C++ Game Target before packaging.

## Go further

- [Testing in Python and Unreal](tests/README.md)
- [Register an external task package](examples/external-cartpole/README.md)
- [Author an external DirectTask package](examples/external-direct-cartpole/README.md)
- [Add a custom native UE input provider](examples/external-input/README.md)
- [Contributing and release checks](CONTRIBUTING.md)
- [Changelog](CHANGELOG.md)

## License

Original code, documentation, and configuration use [Apache 2.0](LICENSE). See [third-party notices](THIRD_PARTY_NOTICES.md) and the [security policy](SECURITY.md).
