<div align="center">

# EmbodiedUE

**Isaac Lab-style RL training in UE 5.8 Chaos · Non-intrusive, zero-Python robot deployment in game**

**English** | [简体中文](README.zh-CN.md)

[![License](https://img.shields.io/badge/License-Apache--2.0-blue.svg)](LICENSE)
![UE 5.8](https://img.shields.io/badge/Unreal%20Engine-5.8%20Chaos-0e1128?logo=unrealengine)
![Python 3.11](https://img.shields.io/badge/Python-3.11%20%7C%20rsl--rl-3776ab?logo=python&logoColor=white)
[![Static checks](https://github.com/zpyc1oud/EmbodiedUE/actions/workflows/static-checks.yml/badge.svg)](https://github.com/zpyc1oud/EmbodiedUE/actions/workflows/static-checks.yml)

*Early-Stage (`0.1.0` line) on Windows x64 + UE 5.8 · Active refactor on `refactor/embodiedue`.*

</div>

---

EmbodiedUE gives game robots physics-driven locomotion and balance trained directly on **Unreal Engine 5.8 Chaos** — then runs the exported policy natively via **ONNX + `NNERuntimeORT`** inside your game with **zero Python runtime dependency**.

## Choose Your Path

<table>
<tr>
<td width="50%" valign="top">

### For Unreal Engine 5.8 Game Developers
*Drop trained physical robots into standard Unreal gameplay.*

- **Non-intrusive native workflow**: Drag `.uerlpol` into Content Browser (`UUERLPolicyAsset`), spawn `AUERLRobotPawn` (or attach `UUERLPhysicalControlComponent`), and drive it with `AddMovementInput`, Enhanced Input, `AIController::MoveTo`, `NavMesh`, and Ragdoll recovery.
- **Game-friendly by design**: `uerl deploy` leaves `Config/DefaultEngine.ini` and C++ `Source/` untouched by default, supports Async/Sync Chaos and `WorldTimeDilation`, and removes Python + `UERLTraining` completely from shipped games.
- **Install the plugin with the PhantomX robot assets**:

```powershell
uv run uerl deploy --project '<target-project-directory>' --demo phantomx
uv run uerl deploy --project '<target-project-directory>' --check
```

</td>
<td width="50%" valign="top">

### For RL & Policy Trainers
*Isaac Lab-style Python ergonomics running natively in UE 5.8 Chaos.*

- **Zero Sim2Sim engine gap**: Policies train inside the exact Chaos physics backend your game runs — no PhysX/MuJoCo-to-Chaos retargeting drift.
- **No UE C++ or Chaos solver code needed**: Author `Manager` / `DirectEnv` tasks, rewards, commands, and curricula in pure Python (`rsl-rl`), with **256 parallel Slots** by default for flat walking with **5 ms physics + 1–7x variable decimation**.
- **Train -> Evaluate -> Export in 3 commands**:

```powershell
uv run uerl train --task UERL-PhantomX-Walk --run-name flat
uv run uerl play --task UERL-PhantomX-Walk --run latest --record artifacts/walk.mp4
uv run uerl export --task UERL-PhantomX-Walk --run latest
```

</td>
</tr>
</table>

<a id="from-training-to-gameplay"></a>
## How It Works

- **Strict separation of concerns**: RL authoring stays in Python (`src/uerl/`) and `UERLTraining`; shipped games depend only on `UERLEngine` + `NNERuntimeORT`.
- **Parity-checked `.uerlpol` contract**: Offline export bundles ONNX weights, observation/action plans, timing, and `control_interface` with automated Python/C++ numerical parity tests.
- **Thread-safe Chaos runtime**: Game Thread handles ray queries, observations, and `NNERuntimeORT`; Physics Thread applies Chaos joint targets and accumulates completed solver clocks.

<a id="getting-started"></a>
## Getting Started

### Prerequisites

Integrated training and deployment target **Windows x64 and Unreal Engine 5.8** (Python-only unit tests and config checks run without UE).

| Track | Required Tools | Notes |
|---|---|---|
| **Game Deployment Only** | **Unreal Engine 5.8** (`NNERuntimeORT` enabled) + `UERLEngine` plugin | **No Python or NVIDIA GPU needed** in packaged games; use `uv run uerl deploy` once to install into your project |
| **RL Training & Plugin Build** | **Git + Git LFS**, **UE 5.8** (MSVC Win64), **Python 3.11 + `uv`**, optional **NVIDIA GPU (CUDA 12.8)** | Run `git lfs pull` before opening `.uproject`/`.uasset` files—unpulled LFS pointers fail to load in Unreal Editor |

<a id="install-and-build"></a>
### Install and Build

Run in **PowerShell** from the repository root (`init` detects or records your UE 5.8 path once in gitignored `.uerl.toml`):

```powershell
git lfs install
git lfs pull
uv sync --locked --extra cpu   # or: uv sync --locked --extra cu128

uv run uerl init               # or pass --ue-root "C:\Program Files\Epic Games\UE_5.8"
uv run python scripts/dev.py build editor
```

Verify Python declarations without starting UE, or run a 1-iteration UE smoke train:

```powershell
uv run uerl tasks
uv run uerl check task UERL-PhantomX-Walk
uv run uerl check host
uv run uerl train --task UERL-CartPole-Direct --num-envs 2 --max-iterations 1 --device cpu --run-name smoke
```

### Built-in Tasks

| Task ID | Purpose | Default Slots |
|---|---|---:|
| `UERL-CartPole-Direct` | Balance reference & training smoke test | 64 |
| `UERL-PhantomX-Walk` | Flat-ground hexapod locomotion | 256 |
| `UERL-PhantomX-Rough` | Six terrain families on a 10 × 20 UE map | 1024 |
| `UERL-Go2-Flat` | Unitree Go2 flat velocity tracking, 300 iterations | 4096 |
| `UERL-Go2-Rough` | Unitree Go2 rough terrain curriculum, 1500 iterations | 4096 |

Go2 follows Isaac Lab's Unitree velocity tasks. Both use 12 position targets, a 50 Hz
control loop and 24 steps per PPO rollout. Flat uses 48 observations. Rough adds
187 yaw-aligned heights with a 0.5 m offset. The Chaos model uses calf contact as
a proxy for foot contact and estimates joint torque from the PD targets. Base mass
is fixed. Flat uses 0.75 m spacing to keep all 4096 isolated slots on the UE floor.

The release workflow supplies the Python tasks and UE host in `EmbodiedUE-training-source`.
Rough loads `/Game/Go2Rough/L_Go2Rough`. Keep the adjacent `.atlas` file and all meshes.
Each slot keeps its column and starts on a random row from 0–5. Reaching the edge of
the 4 m training radius advances the row. Covering less than half the commanded
distance over the 20 s episode budget lowers it. The map follows Isaac Lab's Go2
terrain layout. Both tasks use a yaw-aligned 17 × 11 height map at 0.1 m spacing.

PhantomX Rough uses 259 inputs, including 187 ground heights relative to the base
in metres. A missed ray returns −1 m. Joint velocities are scaled by 0.05.
The actor and critic share the same observation values without noise or running
normalization. An upright robot advances when its distance from the tile center
exceeds 4 m or either local axis reaches ±3.97 m. This measures terrain progress.
Check body-frame forward speed separately with exploration off.

```powershell
uv run uerl check task UERL-PhantomX-Rough
uv run uerl train --task UERL-PhantomX-Rough --run-name rough
uv run uerl play --task UERL-PhantomX-Rough --run latest --terrain-level 4 --terrain-column 12
```

Inspect resolved task defaults anytime with `uv run uerl config --task <TaskID>` (robot configs live in [`src/uerl/assets/robots/`](src/uerl/assets/robots/)).

## Vision & Roadmap

**Implemented today:** UE 5.8 native Layer 1 runtime/editor/debugger (`UUERLPolicyAsset`, `AUERLRobotPawn`, `UUERLRobotMovementComponent`, `UUERLPhysicalControlComponent`), headless Chaos Worker training with variable `decimation`, offline `.uerlpol` export with Python/C++ operator parity, and Isaac Lab USD robot importer (`#76`).

**Where we are going next**:

- **`v0.1.0` Release Candidate & Packaging Gates** — Clean-host Win64 packaged verification and zero-Python plugin drop-in acceptance.

## Documentation & Contributing

| Topic | Guide |
|---|---|
| Test suites, parity corpus, and Chaos physics checks | [Testing Guide](tests/README.md) |
| Issue-first workflow, validation gates, and PR evidence | [Contributing](CONTRIBUTING.md) |
| Release history and pre-1.0 changes | [Changelog](CHANGELOG.md) |

#### Bring Your Own `SkeletalMesh` (5-Step Checklist)

1. Prepare a `SkeletalMesh` + `PhysicsAsset` (disable self-collision between adjacent parent/child bodies; ensure 1-DOF angular drives on actuated joints).
2. Declare joints, observations, and reset ranges in a `robot.yaml` (or import from Isaac Lab USD).
3. Train and export a `.uerlpol` asset with `uv run uerl train` and `uv run uerl export`.
4. Drag the `.uerlpol` into UE 5.8 Content Browser, assign `TargetMesh`, and run **Verify Behavior** in the Policy Preview tab.
5. Attach `UUERLPhysicalControlComponent` (or spawn `AUERLRobotPawn`) and drive it via `AddMovementInput` or `AIController::MoveTo`.

Run static gates and the Python test suite locally without UE:

```powershell
uv run python scripts/dev.py check static
```

## License

Original EmbodiedUE code, documentation, and configuration are licensed under [Apache-2.0](LICENSE). Third-party software and Unreal Engine 5.8 retain their respective licenses; see [Third-party notices](THIRD_PARTY_NOTICES.md), [Security](SECURITY.md), and [Changelog](CHANGELOG.md).
