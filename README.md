<div align="center">

<p>
  <img src="docs/assets/logo-banner.png" alt="KineGen: Physics is the game" width="820">
</p>

<p>
  <strong>You pick the target. I’ll handle the footwork.</strong>
</p>

<p>
  <a href="LICENSE"><img src="https://img.shields.io/badge/License-Apache--2.0-111318?style=flat-square&labelColor=0b0d10" alt="Apache 2.0 License"></a>
  <img src="https://img.shields.io/badge/Unreal%20Engine-5.8%20Chaos-111318?style=flat-square&logo=unrealengine&logoColor=c8ff00&labelColor=0b0d10" alt="Unreal Engine 5.8 Chaos">
  <img src="https://img.shields.io/badge/Platform-Windows%20x64-111318?style=flat-square&labelColor=0b0d10" alt="Windows x64">
  <a href="https://github.com/zpyc1oud/KineGen/actions/workflows/static-checks.yml"><img src="https://github.com/zpyc1oud/KineGen/actions/workflows/static-checks.yml/badge.svg" alt="Static checks"></a>
</p>

<p>
  <a href="#blueprint">Blueprint setup</a> &nbsp;·&nbsp;
  <a href="#quickstart">QuickStart</a> &nbsp;·&nbsp;
  <a href="#how-it-works">How it works</a> &nbsp;·&nbsp;
  <a href="#train-your-own-policy">Train</a> &nbsp;·&nbsp;
  <a href="#export-a-policy">Export</a> &nbsp;·&nbsp;
  <a href="#from-training-to-gameplay">Ship</a> &nbsp;·&nbsp;
  <a href="README.zh-CN.md"><strong>简体中文</strong></a>
</p>

<p>
  <img src="docs/assets/teaser.webp" alt="PhantomX rescues a drone, G1 crosses uneven ground and Go2 walks down stairs" width="820">
</p>

<p><em>One Blueprint movement node. Two, four or six legs. Captured in Unreal Engine 5.8.</em></p>

</div>

Build a six-legged companion that follows the player, chases a cursor or brings downed drones home. Your Blueprint picks the target and handles the mission. KineGen turns movement input into joint commands while Unreal Engine 5.8 Chaos solves each step.

**Try it first.** [Open the sample project](#quickstart), load `L_UERLQuickStart`, press **Play** and run away. PhantomX follows you. The sample includes a trained model. The game runs without Python.

**Try another robot.** Import [G1](models/G1-Rough.onnx) or [Go2](models/Go2-Rough.onnx) from the repo, pair it with `SK_G1` or `SK_Go2`, and try it on the baked terrain in `L_Go2Rough`. See [setup and gameplay tests](models/README.md).

<a id="blueprint"></a>

## Drive a robot from Blueprint

1. **Import a behavior.** With `UERLEngine` enabled, choose **Tools > KineGen (UERL) > Import ONNX Policy...** and select a KineGen-exported `.onnx`. Open the new asset under `/Game/Policies`, set **Target Mesh** and save. Dragging the file into the Content Browser uses Unreal’s generic ONNX importer.
2. **Create a robot Pawn.** Base a Blueprint on `AUERLRobotPawn`. Set **Robot Mesh** to the same skeletal mesh. Under **Robot Movement → Default Behavior**, select your imported asset. Keep **Standard Movement** input enabled.
3. **Use your existing input.** Possess the Pawn with a Player Controller. Feed the world direction and stick strength from Enhanced Input into **World Direction** and **Scale Value** on **Add Movement Input**. For an AI companion, an AIController can request movement through NavMesh instead.
4. **Press Play.** Try moving, turning and releasing the stick before testing the level. Rough policies also need a baked HeightField covering the playable area. Rebuild it when terrain collision changes.

Keep your player character and add the robot as a separate Pawn. [Physics settings](#from-training-to-gameplay) affect the whole project, so check existing vehicles and physics props. [Training a policy](#train-your-own-policy) is optional.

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

1. Follow [Blueprint setup](#blueprint) to import the model and bind it to the robot Pawn.
2. Place the Pawn in your test level and connect player input or an AI controller.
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
