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
  <a href="#quickstart">QuickStart</a> &nbsp;·&nbsp;
  <a href="#how-it-works">How it works</a> &nbsp;·&nbsp;
  <a href="#train-your-own-policy">Train</a> &nbsp;·&nbsp;
  <a href="#export-a-policy">Export</a> &nbsp;·&nbsp;
  <a href="#from-training-to-gameplay">Ship</a> &nbsp;·&nbsp;
  <a href="README.zh-CN.md"><strong>简体中文</strong></a>
</p>

<p>
  <img src="docs/assets/teaser.webp" alt="KineGen PhantomX teaser showing six legs and eighteen joints" width="820">
</p>

<p><em>Six legs. Eighteen joints. Every step solved live in Chaos.</em></p>

</div>

Baked walk cycles break when a character gets shoved, turns hard, or steps across uneven ground. KineGen trains reinforcement learning policies inside Unreal Engine 5.8 Chaos, so the solver you train on is the solver your game runs.

## Features

- **One solver for training and shipping.** Policies train against the same Chaos physics your game uses, with fixed physics steps and per-step variable decimation.
- **One file to deploy.** `kinegen export` writes a standard `.onnx` file. Observation and action layouts, joint bindings, units, and timing travel in its `metadata_props`. There is no sidecar file.
- **Zero Python at runtime.** `UERLEngine` runs inference through `NNERuntimeORT` inside a packaged Win64 game, on standard `APawn`, `AIController`, NavMesh, and Enhanced Input.
- **Isaac-Lab-style training in pure Python.** Define tasks in Python 3.11, train with `rsl-rl`, and register custom robots and tasks from external packages.
- **Strict import.** The Editor importer rejects missing, duplicate, or mismatched deployment metadata and never replaces a valid policy asset with a bad one.

## How it works

<p align="center">
  <img src="docs/assets/how-it-works.svg" alt="How KineGen works: Train in Unreal (UE 5.8 Chaos, rsl-rl) -> checkpoint -> Export ONNX (Model + embedded metadata) -> .onnx -> Run in-game (Win64, NNE, No Python)" width="820">
</p>

Training and deployment meet only at the `.onnx` file, so the Python training stack never ships with your game.

<a id="getting-started"></a>
<a id="install-and-build"></a>
<a id="quickstart"></a>

## QuickStart

Requirements: Windows x64 with the C++ build tools for Unreal Engine 5.8, Unreal Engine 5.8 (synchronous Chaos), Git LFS, and [`uv`](https://docs.astral.sh/uv/). CUDA 12.8 drivers are optional for GPU training (`--extra cu128`).

In PowerShell, clone the repository and build the editor target. If you already have a checkout, start with `git lfs pull`.

```powershell
git lfs install
git clone https://github.com/zpyc1oud/KineGen.git
cd KineGen
git lfs pull
uv sync --locked --extra cpu   # GPU training: uv sync --locked --extra cu128
uv run kinegen init
uv run python scripts/dev.py build editor
```

<details>
<summary>Engine not detected automatically?</summary>

Pass your Unreal Engine 5.8 directory explicitly:

```powershell
uv run kinegen init --ue-root 'C:\Program Files\Epic Games\UE_5.8'
```

</details>

Then try the bundled PhantomX policy before training anything:

1. Open [`engine/UERLHost.uproject`](engine/UERLHost.uproject) in Unreal Editor.
2. In the **Content Browser**, enable **Show Plugin Content** and open `L_UERLQuickStart` under the `UERLEngine` plugin's **Maps** folder.
3. Click **Play** and move the player away from PhantomX. Chaos solves all six legs and 18 joint drives as the robot follows you.
4. Walk back within 125 cm to trigger a stop command. Press **1** to disable policy control and **4** to turn it back on.

<a id="try-phantomx"></a>
<a id="train-your-own-policy"></a>

## Train your own policy

Use a fresh `$run` directory for each run. Validate the task, train, and record an MP4 before exporting:

```powershell
$run = 'runs/phantomx-first'
uv run kinegen check task KineGen-PhantomX-Walk
uv run kinegen train --task KineGen-PhantomX-Walk --device cpu --run-dir $run
uv run kinegen play --run $run --record "$run/walk.mp4"
```

Watch `walk.mp4` before exporting. A finished run does not guarantee a stable gait.

| Built-in task ID | Description |
| --- | --- |
| `KineGen-PhantomX-Walk` | Six-legged flat-ground walking on PhantomX (18 actuated joints). |
| `KineGen-PhantomX-Rough` | Traverse stairs, blocks and slopes on a 10 × 20 map with 1,024 parallel environments. |
| `KineGen-Go2-Flat` | Track velocity commands on level ground with a quadruped. |
| `KineGen-Go2-Rough` | Train Go2 across terrain levels with a yaw-aligned 187-point height map. |
| `KineGen-G1-Flat` | Train G1 to follow velocity commands on flat ground. |
| `KineGen-G1-Rough` | Train G1 with a torso-mounted scanner. |
| `KineGen-CartPole-Direct` | Lightweight balance task for verifying the training setup. |

Go2, PhantomX and G1 Rough tasks use baked HeightFields. Bake and verify the atlas before training and after changing map collision.

```powershell
uv run python scripts/build_tools/bake_height_fields.py --map /Game/Go2Rough/L_Go2Rough --atlas
```

Run `uv run kinegen tasks` to list all registered tasks, or `uv run kinegen config --task KineGen-PhantomX-Walk` to inspect resolved defaults.

<a id="export-a-policy"></a>

## Export a policy

Export the inference graph and its deployment contract as one `.onnx` file. Keep the checkpoint for resuming training.

```powershell
uv run kinegen export --run $run --output "$run/phantomx.onnx"
```

<a id="from-training-to-gameplay"></a>

## Ship in a Win64 game

Verify the exported file in QuickStart first, then package:

1. Choose **Tools > KineGen (UERL) > Import ONNX Policy...** and select `phantomx.onnx`. Open the new policy asset in `/Game/Policies`, set **Target Mesh**, and save. Dragging an ONNX file into the Content Browser uses Unreal's generic importer.
2. In `L_UERLQuickStart`, select the robot, assign the imported **Policy Asset** on its **Physical Control** component, and save the asset and the map.
3. In **Project Settings > Engine > Physics**, turn off **Tick Physics Async**, turn on **Substepping**, and set **Max Substep Delta Time** to `0.005` seconds or lower for PhantomX.
4. Run `UERL.CheckProject` in the Editor console to confirm the project physics settings.
5. Test in **Play In Editor**, set the test level as **Game Default Map**, package for Win64, and repeat the same player input in the packaged build.

<details>
<summary>Deploy to a different UE 5.8 project</summary>

Point `$project` to the target `.uproject` path and run these commands from this repository. The installer enables the required plugins without changing `Config/DefaultEngine.ini` or `Source/`:

```powershell
uv run kinegen deploy --project $project --demo phantomx
uv run kinegen deploy --project $project --artifact 'runs/phantomx-first/phantomx.onnx' --check
```

If the target project is Blueprint-only and lacks prebuilt game binaries for `UERLEngine`, add a C++ Game Target before packaging.

</details>

## Repository layout

| Path | Contents |
| --- | --- |
| `src/kinegen/` | Python package: tasks (`tasks/locomotion/` shared base + `g1/`, `go2/`, `phantomx/`, `cartpole/`), MDP terms, training, export, deploy, and the `kinegen` CLI. |
| `checkpoints/` | Go2 and PhantomX Rough checkpoints, ONNX policies, training settings and evaluation results. |
| `engine/Plugins/UERLEngine/` | Runtime plugin: robot physics, policy inference, and Editor import tools. |
| `engine/Plugins/UERLTraining/` | Headless Chaos worker and transport used only for training. |
| `engine/UERLHost.uproject` | Sample host project with the PhantomX QuickStart level. |
| `protocol/` | Bridge protocol shared by Python and C++. |
| `examples/` | External task, DirectTask, and custom input packages. |
| `tests/` | Unit, parity, Chaos physics, and E2E suites. |

## Guides and reference

| Guide | What it covers |
| --- | --- |
| [Testing in Python and Unreal](tests/README.md) | Unit, parity, Chaos physics, and E2E test suites. |
| [External task package](examples/external-cartpole/README.md) | Register a custom task package outside this repository. |
| [External DirectTask package](examples/external-direct-cartpole/README.md) | Implement public `DirectTask` hooks in a standalone package. |
| [Custom native UE input](examples/external-input/README.md) | Publish a custom numeric input provider from a UE plugin. |
| [Contributing](CONTRIBUTING.md) | Development workflow, static gates, and release checks. |
| [Changelog](CHANGELOG.md) | Release history. |

## License

Original code, documentation, and configuration use [Apache 2.0](LICENSE). See [third-party notices](THIRD_PARTY_NOTICES.md) and the [security policy](SECURITY.md).