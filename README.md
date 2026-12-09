<div align="center">

# EmbodiedUE

**Isaac Lab-style RL training in UE 5.8 Chaos · Non-intrusive, zero-Python robot deployment in game**

**English** | [简体中文](README.zh-CN.md)

[![License](https://img.shields.io/badge/License-Apache--2.0-blue.svg)](LICENSE)
[![UE 5.8](https://img.shields.io/badge/Unreal%20Engine-5.8%20Chaos-0e1128?logo=unrealengine)](docs/ue58-native-architecture.md)
[![Python 3.11](https://img.shields.io/badge/Python-3.11%20%7C%20rsl--rl-3776ab?logo=python&logoColor=white)](docs/training.md)
[![Static checks](https://github.com/zpyc1oud/EmbodiedUE/actions/workflows/static-checks.yml/badge.svg)](https://github.com/zpyc1oud/EmbodiedUE/actions/workflows/static-checks.yml)

*Early-Stage (`0.1.0` line) on Windows x64 + UE 5.8 · See [Release readiness](docs/release-readiness.md) & [Roadmap (#51)](https://github.com/zpyc1oud/EmbodiedUE/issues/51).*

</div>

---

EmbodiedUE gives game robots physics-driven locomotion and balance trained directly on **Unreal Engine 5.8 Chaos** — then runs the exported policy natively via **ONNX + `NNERuntimeORT`** inside your game with **zero Python runtime dependency**.

## Demos

| Flat-Ground Walking (PhantomX) | Procedural Terrain (PhantomX) |
|---|---|
| https://github.com/user-attachments/assets/eb8b7149-0238-4596-8da4-c0415cfd1e0b | https://github.com/user-attachments/assets/54cee6e4-43f3-4293-963f-9a206a7c94d3 |

[Walking MP4](https://github.com/user-attachments/assets/eb8b7149-0238-4596-8da4-c0415cfd1e0b) · [Terrain MP4](https://github.com/user-attachments/assets/54cee6e4-43f3-4293-963f-9a206a7c94d3) · **[BossArena Physics Combat Demo](demos/BossArena/README.md)** *(playable 3x Giant PhantomX PIE baseline + 10x multi-skill training tasks)*

> Sample policies shown above reflect historical runs; evaluate every policy in your target scene and frame rate.

## Choose Your Path

<table>
<tr>
<td width="50%" valign="top">

### For Unreal Engine 5.8 Game Developers
*Drop trained physical robots into standard Unreal gameplay.*

- **Non-intrusive native workflow**: Drag `.uerlpol` into Content Browser (`UUERLPolicyAsset`), spawn `AUERLRobotPawn` (or attach `UUERLPhysicalControlComponent`), and drive it with `AddMovementInput`, Enhanced Input, `AIController::MoveTo`, `NavMesh`, and Ragdoll recovery.
- **Game-friendly by design**: `uerl deploy` leaves `Config/DefaultEngine.ini` and C++ `Source/` untouched by default, supports Async/Sync Chaos and `WorldTimeDilation`, and removes Python + `UERLTraining` completely from shipped games.
- **Try it right now**:
  - Open **[BossArena](demos/BossArena/README.md)** in UE 5.8 and hit **Play (Alt+P)** to shoot physical Chaos projectiles at a live policy-driven PhantomX Boss.
  - Or test the checked-in [`PhantomXContinuousSmooth.uerlpol`](engine/Content/UERLHost/Policies/PhantomXContinuousSmooth.uerlpol) in your own project:

```powershell
uv run uerl deploy --project '<target-project-directory>' --demo phantomx
uv run uerl deploy --project '<target-project-directory>' --check
```

→ Next: [Game Deployment Guide](docs/deployment.md#in-game-deployment-guide) · [UE 5.8 Native Architecture](docs/ue58-native-architecture.md)

</td>
<td width="50%" valign="top">

### For RL & Policy Trainers
*Isaac Lab-style Python ergonomics running natively in UE 5.8 Chaos.*

- **Zero Sim2Sim engine gap**: Policies train inside the exact Chaos physics backend your game runs — no PhysX/MuJoCo-to-Chaos retargeting drift.
- **No UE C++ or Chaos solver code needed**: Author `Manager` / `DirectEnv` tasks, rewards, commands, and curricula in pure Python (`rsl-rl`), scaling up to **512 parallel Slots** in one UE world with **5 ms physics + 1–7x variable decimation**.
- **Train -> Evaluate -> Export in 3 commands**:

```powershell
uv run uerl train --task UERL-PhantomX-ContinuousTerrain-v0 --run-name terrain
uv run uerl play --task UERL-PhantomX-ContinuousTerrain-v0 --run $runDir --terrain-level 0 --record artifacts/walk.mp4
uv run uerl export --task UERL-PhantomX-ContinuousTerrain-v0 --run $runDir
```

→ Next: [Training & Video Guide](docs/training.md) · [Add a Robot or Task](docs/extending.md)

</td>
</tr>
</table>

<a id="from-training-to-gameplay"></a>
## How It Works

<div align="center">
<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/media/architecture-dark.svg">
  <source media="(prefers-color-scheme: light)" srcset="docs/media/architecture-light.svg">
  <img alt="EmbodiedUE decoupled Chaos training and zero-Python UE 5.8 deployment architecture" src="docs/media/architecture-light.svg" width="960">
</picture>

[Light diagram](docs/media/architecture-light.svg) · [Dark diagram](docs/media/architecture-dark.svg)
</div>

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

Run in **PowerShell** from the repository root (substitute your local UE 5.8 install path):

```powershell
git lfs install
git lfs pull
uv sync --locked --extra cpu   # or: uv sync --locked --extra cu128

$ueRoot = 'C:\Program Files\Epic Games\UE_5.8'
$project = (Resolve-Path 'engine/UERLHost.uproject').Path
& "$ueRoot\Engine\Build\BatchFiles\Build.bat" UERLHostEditor Win64 Development $project -WaitMutex
```

Verify Python declarations without starting UE, or run a 1-iteration UE smoke train (save reusable paths in a [host profile](docs/training.md#ue-host-profile)):

```powershell
uv run uerl tasks
uv run uerl check task UERL-PhantomX-ContinuousTerrain-v0
uv run uerl check host
uv run uerl train --task UERL-CartPole-Direct-v0 --num-envs 2 --max-iterations 1 --device cpu --run-name smoke
```

### Built-in Tasks

| Task ID | Purpose | Default Slots |
|---|---|---:|
| `UERL-CartPole-Direct-v0` | Balance reference & training smoke test | 64 |
| `UERL-PhantomX-Walk-v0` | Flat-ground hexapod locomotion | 512 |
| `UERL-PhantomX-ContinuousTerrain-v0` | Eight-level procedural continuous terrain | 64 |
| `UERL-PhantomX-DiscreteTerrain-v0` | Six-level discrete obstacle terrain | 64 |

Inspect resolved task defaults anytime with `uv run uerl config --task <TaskID>` (robot configs live in [`src/uerl/assets/robots/`](src/uerl/assets/robots/)).

## Vision & Roadmap

**Implemented today:** UE 5.8 native Layer 1 runtime/editor/debugger (`UUERLPolicyAsset`, `AUERLRobotPawn`, `UUERLRobotMovementComponent`, `UUERLPhysicalControlComponent`), headless Chaos Worker training with variable `decimation`, offline `.uerlpol` export with Python/C++ operator parity, Isaac Lab USD robot importer (`#76`), and the playable [BossArena](demos/BossArena/README.md) demo.

**Where we are going next** *(live tracking in **[Roadmap (#51)](https://github.com/zpyc1oud/EmbodiedUE/issues/51)**)*:

1. **Plug-and-Play Pretrained Policy Zoo ([#81](https://github.com/zpyc1oud/EmbodiedUE/issues/81))** — Curated, benchmarked `.uerlpol` policies plus clean self-contained `UERLEngine` plugin distribution so game developers can test and drop in physical robots in minutes.
2. **User-Facing Agent Training Skill ([#82](https://github.com/zpyc1oud/EmbodiedUE/issues/82))** — An external `embodied-train-policy` skill guiding AI coding agents to scaffold tasks, run smoke checks, inspect rollouts/videos, iterate rewards, and export `.uerlpol` assets — lowering the RL barrier for pure game developers.
3. **`v0.1.0` Release Candidate & Packaging Gates ([#53](https://github.com/zpyc1oud/EmbodiedUE/issues/53))** — Clean-host Win64 packaged verification and zero-Python plugin drop-in acceptance.

## Documentation & Contributing

| Topic | Guide |
|---|---|
| Host profiles, training recipes, video recording | [Training Guide](docs/training.md) |
| AI coding agent training workflow (`uerl` CLI) | [embodied-train-policy Skill](skills/embodied-train-policy/SKILL.md) |
| Importing `.uerlpol`, Blueprint/AI integration, packaging | [Deployment Guide](docs/deployment.md) |
| Pretrained Policy Zoo & 5-minute zero-Python UE 5.8 quickstart | [Policy Zoo Quickstart](docs/policy-zoo.md) |
| UE 5.8 native component & Details architecture | [UE 5.8 Native Architecture](docs/ue58-native-architecture.md) |
| Adding robots, external tasks, or numeric inputs | [Extending EmbodiedUE](docs/extending.md) |
| Operators, units, timing, and architecture contracts | [Architecture Reference](docs/architecture.md) |
| Machine-readable capability index (CLI, operators, plugins) | [Feature Map](docs/feature-map.yaml) · [Session State Chart](docs/session-state-chart.md) |
| Run diagnostics and rollout debugging | [Troubleshooting](docs/troubleshooting.md) |
| Test suites, parity corpus, and Chaos physics checks | [Testing Guide](tests/README.md) |
| Issue-first workflow, validation gates, and PR evidence | [Contributing](CONTRIBUTING.md) |

#### Bring Your Own `SkeletalMesh` (5-Step Checklist)

1. Prepare a `SkeletalMesh` + `PhysicsAsset` (disable self-collision between adjacent parent/child bodies; ensure 1-DOF angular drives on actuated joints).
2. Declare joints, observations, and reset ranges in a `robot.yaml` (or import from Isaac Lab USD; see [Extending EmbodiedUE](docs/extending.md)).
3. Train and export a `.uerlpol` asset with `uv run uerl train` and `uv run uerl export`.
4. Drag the `.uerlpol` into UE 5.8 Content Browser, assign `TargetMesh`, and run **Verify Behavior** in the Policy Preview tab.
5. Attach `UUERLPhysicalControlComponent` (or spawn `AUERLRobotPawn`) and drive it via `AddMovementInput` or `AIController::MoveTo`.

Run static gates and the Python test suite locally without UE:

```powershell
uv run python scripts/dev.py check static   # or: uv run pytest -q
```

## License

Original EmbodiedUE code, documentation, and configuration are licensed under [Apache-2.0](LICENSE). Third-party software and Unreal Engine 5.8 retain their respective licenses; see [Third-party notices](THIRD_PARTY_NOTICES.md), [Security](SECURITY.md), and [Changelog](CHANGELOG.md).
