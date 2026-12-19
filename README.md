<div align="center">

<p>
  <img src="docs/assets/logo-banner.png" alt="KineGen: Physics is the game" width="820">
</p>

<p>
  <strong>Train a physical robot in Unreal Engine 5.8 Chaos, export one <code>.onnx</code> file, and run it natively in your game with zero Python.</strong>
</p>

<p>
  <a href="LICENSE"><img src="https://img.shields.io/badge/License-Apache--2.0-111318?style=flat-square&labelColor=0b0d10" alt="Apache 2.0 License"></a>
  <img src="https://img.shields.io/badge/Unreal%20Engine-5.8%20Chaos-111318?style=flat-square&logo=unrealengine&logoColor=c8ff00&labelColor=0b0d10" alt="Unreal Engine 5.8 Chaos">
  <img src="https://img.shields.io/badge/Python-3.11%20%7C%20rsl--rl-111318?style=flat-square&logo=python&logoColor=c8ff00&labelColor=0b0d10" alt="Python 3.11 and rsl-rl">
  <img src="https://img.shields.io/badge/Platform-Windows%20x64-111318?style=flat-square&labelColor=0b0d10" alt="Windows x64">
  <a href="https://github.com/zpyc1oud/KineGen/actions/workflows/static-checks.yml"><img src="https://github.com/zpyc1oud/KineGen/actions/workflows/static-checks.yml/badge.svg" alt="Static checks"></a>
</p>

<p>
  <a href="#install-and-build">1. Set up</a> &nbsp;·&nbsp;
  <a href="#try-phantomx">2. QuickStart</a> &nbsp;·&nbsp;
  <a href="#train-your-own-policy">3. Train</a> &nbsp;·&nbsp;
  <a href="#export-a-policy">4. Export</a> &nbsp;·&nbsp;
  <a href="#from-training-to-gameplay">5. Ship in Win64</a> &nbsp;·&nbsp;
  <a href="README.zh-CN.md"><strong>简体中文</strong></a>
</p>

<br>

<p>
  <img src="docs/assets/teaser.webp" alt="KineGen PhantomX teaser showing six legs and eighteen joints" width="820">
</p>

<p><em>Six legs. Eighteen joints. Every step solved live in Chaos.</em></p>

</div>

<br>

Baked walk cycles break as soon as a character gets shoved, turns hard, or steps across uneven ground. KineGen trains reinforcement learning policies inside Unreal Engine 5.8 Chaos, so the solver you train on is the solver your game runs.

| 1. Train in Chaos | 2. Export `.onnx` | 3. Run in Win64 |
| --- | --- | --- |
| Author tasks in Python 3.11 and train with `rsl-rl` against a headless UE 5.8 Chaos worker. | Pack the ONNX weights, observation and action specs, and timing into one offline `.onnx` bundle. | Import `.onnx` in Unreal Editor and run inference via `UERLEngine` and `NNERuntimeORT` with no Python. |

## Features

- **One solver, train and ship.** Policies train against the same UE 5.8 Chaos physics your game runs, with fixed physics steps and per-step variable decimation.
- **One file to deploy.** `uerl export` writes a standard `.onnx` file. Observation and action layouts, joint bindings, units, and timing travel in its `metadata_props`; there is no sidecar file.
- **Zero Python at runtime.** `UERLEngine` runs inference through `NNERuntimeORT` inside a packaged Win64 game, using standard `APawn`, `AIController`, NavMesh, and Enhanced Input.
- **Isaac-Lab-style training in pure Python.** Define tasks in Python 3.11, train with `rsl-rl`, and register custom robots and tasks from external packages.
- **Strict import.** The Editor importer rejects missing, duplicate, or mismatched deployment metadata and never overwrites a valid policy asset with a bad one.

**Requirements:** Windows x64, Unreal Engine 5.8 with synchronous Chaos. Export `.onnx` files with the same checkout you use to build the plugin.


<a id="getting-started"></a>
<a id="install-and-build"></a>

## Step 1. Set up the workspace

**Requirements**
- Windows x64 with the C++ build tools for Unreal Engine 5.8
- Unreal Engine 5.8, Git LFS, and `uv`
- Optional CUDA 12.8 drivers for NVIDIA GPU training (`--extra cu128`)

From the repository root in PowerShell, pull LFS assets, install Python 3.11 dependencies, detect Unreal Engine 5.8, and build the sample editor project:

```powershell
git lfs install
git lfs pull
uv sync --locked --extra cpu   # GPU training: uv sync --locked --extra cu128
uv run uerl init
uv run python scripts/dev.py build editor
```

<details>
<summary>Engine not detected automatically?</summary>

Pass your Unreal Engine 5.8 directory explicitly:

```powershell
uv run uerl init --ue-root 'C:\Program Files\Epic Games\UE_5.8'
```

</details>

<a id="try-phantomx"></a>

## Step 2. Run the PhantomX QuickStart

QuickStart ships with a trained policy already assigned, so you can test live Chaos locomotion before training anything.

1. Open [`engine/UERLHost.uproject`](engine/UERLHost.uproject) in Unreal Editor.
2. In the **Content Browser**, enable **Show Plugin Content** and open `L_UERLQuickStart` under the `UERLEngine` plugin's **Maps** folder.
3. Click **Play** and move the player away from PhantomX. Chaos solves all six legs and 18 joint drives as the robot follows you.
4. Walk back within 125 cm to trigger a stop command. Press **1** to disable policy control and **4** to turn it back on.

<a id="train-your-own-policy"></a>

## Step 3. Train and inspect a policy

Use a fresh `$run` directory for each training run. Validate the task, train with `rsl-rl`, and record an MP4 before importing a checkpoint:

```powershell
$run = 'runs/phantomx-first'
uv run uerl check task UERL-PhantomX-Walk-v0
uv run uerl train --task UERL-PhantomX-Walk-v0 --device cpu --run-dir $run
uv run uerl play --run $run --record "$run/walk.mp4"
```

Watch `walk.mp4` before exporting. Finishing a training run does not guarantee a stable gait.

| Built-in Task ID | Description |
| --- | --- |
| `UERL-PhantomX-Walk-v0` | Six-legged flat-ground walking on PhantomX (18 actuated joints). |
| `UERL-CartPole-Direct-v0` | Lightweight balance task for verifying the training setup. |

Run `uv run uerl tasks` to list all registered tasks, or `uv run uerl config --task UERL-PhantomX-Walk-v0` to inspect resolved defaults.

<a id="export-a-policy"></a>

## Step 4. Export a `.onnx` bundle

Pack the trained checkpoint, observation and action specs, and timing contract offline into one `.onnx` file:

```powershell
uv run uerl export --run $run --output "$run/phantomx.onnx"
```

<a id="from-training-to-gameplay"></a>

## Step 5. Run the policy in a Win64 game

Verify your exported `.onnx` in QuickStart first, then package for Win64:

1. Drag `phantomx.onnx` into the **Content Browser** and set **Target Mesh** to the robot's skeletal mesh.
2. In `L_UERLQuickStart`, select the robot, assign the imported **Policy Asset** on its **Physical Control** component, and save both the asset and the map.
3. In **Project Settings > Engine > Physics**, turn off **Tick Physics Async**, turn on **Substepping**, and set **Max Substep Delta Time** to `0.005` seconds or lower for PhantomX.
4. Run `UERL.CheckProject` in the Editor console to confirm the project physics settings.
5. Test in **Play In Editor**, set the test level as **Game Default Map**, package for Win64, and repeat the same player input in the packaged build.

<details>
<summary>Deploy to a different UE 5.8 project</summary>

Point `$project` to the target `.uproject` path and run these commands from this repository. The installer enables the required plugins without changing `Config/DefaultEngine.ini` or `Source/`:

```powershell
uv run uerl deploy --project $project --demo phantomx
uv run uerl deploy --project $project --artifact 'runs/phantomx-first/phantomx.onnx' --check
```

If the target project is Blueprint-only and lacks prebuilt game binaries for `UERLEngine`, add a C++ Game Target before packaging.

</details>

## Guides and reference

| Guide | What it covers |
| --- | --- |
| [Testing in Python and Unreal](tests/README.md) | Unit, parity, Chaos physics, and E2E test suites. |
| [External task package](examples/external-cartpole/README.md) | Register a custom task package outside this repository. |
| [External DirectTask package](examples/external-direct-cartpole/README.md) | Implement public `DirectTask` hooks in a standalone package. |
| [Custom native UE input](examples/external-input/README.md) | Publish a custom numeric input provider from a UE plugin. |
| [Contributing](CONTRIBUTING.md) | Development workflow, static gates, and release checks. |
| [Changelog](CHANGELOG.md) | Pre-1.0 changes and release history. |

## License

Original code, documentation, and configuration use [Apache 2.0](LICENSE). See [third-party notices](THIRD_PARTY_NOTICES.md) and the [security policy](SECURITY.md).
