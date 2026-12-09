---
name: embodied-train-policy
description: End-to-end guide for AI coding agents helping Unreal Engine 5.8 game developers scaffold, preflight, train, diagnose, iterate, export (.uerlpol), and deploy custom physical robot policies with the `uerl` CLI—without touching UE C++ or Chaos solver code.
---

# EmbodiedUE Policy Training Workflow (`embodied-train-policy`)

Use this skill when a UE 5.8 game developer wants to create, tune, evaluate, export, or deploy a physics-based RL character/robot policy via the `uerl` CLI.

## Core Operating Principles

1. **Stay in Python / CLI unless C++ is explicitly required**: Robot declarations, MDP observations/rewards/terminations/events/curricula, training configs, evaluation, and `.uerlpol` export are 100% Python-driven. Do not modify `UERLEngine` C++ or Chaos solver settings to work around a reward or observation design issue.
2. **Preflight before compute**: Always validate host paths and task declarations (`uerl check host`, `uerl check task <task_id>`) and run a **1-iteration smoke run** before proposing a multi-hundred-iteration GPU training run.
3. **Human-in-the-loop gates**:
   - **Compute budget approval**: Before launching any long training run (`--max-iterations > 5`), report the planned iteration count, env count, and expected GPU wall time, and ask the developer to approve.
   - **Visual / gameplay feel sign-off**: Metrics alone do not guarantee game-ready motion. Record an evaluation video (`uerl play --record <mp4>`) and let the developer review gait quality, responsiveness, and recovery before final export/deploy.
4. **Never leak training-only state into `.uerlpol`**: Keep observation noise (`noise=...`) and asymmetric privileged observations (`critic` group) declarative in Python; the exported `.uerlpol` artifact stays strictly `policy`-only and noise-free for UE 5.8 NNE deployment.

## Step-by-Step Workflow

### 1. Preflight the Host & Existing Tasks

Verify the UE 5.8 executable, host project, and available tasks:

```powershell
uv run uerl check host
uv run uerl tasks
uv run uerl check task phantomx_walk
```

If `uerl check host` reports missing paths, create `%USERPROFILE%\.uerl\host.toml` (see `docs/training.md#ue-host-profile`) or pass `--host-profile`.

### 2. Scaffold a Custom Robot or Task (When Needed)

Generate clean starter skeletons in Python without writing UE C++:

```powershell
uv run uerl new robot my_quadruped --asset /Game/Robots/MyQuadruped/SKM_MyQuadruped.SKM_MyQuadruped
uv run uerl new task my_quadruped_walk --robot my_quadruped --template phantomx-walk
```

When authoring or iterating on a `DirectTask` in Python:
- **Observations**: Compose from `uerl.mdp.observations` with optional training-only `noise=` and an asymmetric `critic` group for privileged ground truth (contact forces, terrain height, exact root velocities).
- **Rewards**: Start with a minimal, well-scaled set from `uerl.mdp.rewards` (e.g., velocity tracking, upright/orientation stability, `joint_torque_l2`, `action_rate_l2`, `FeetAirTime` for legged gaits).
- **Commands & Resets**: Use `uerl.mdp.commands` for velocity/heading sampling and `uerl.mdp.events` (`reset_root_state_uniform`, `reset_joints_by_offset`, `reset_joints_by_scale`) for domain randomization.
- **Curriculum**: Ramp difficulty progressively with `ModifyRewardWeightTerm` or `ModifyTermCfgTerm` rather than starting on extreme terrain/commands.

Re-run static task validation after every edit:

```powershell
uv run uerl check task <task_id>
```

### 3. 1-Iteration Smoke Run (Zero Wasted GPU Time)

Verify end-to-end UE 5.8 Worker launch, observation/action widths, and finite rewards in a single iteration:

```powershell
uv run uerl train --task <task_id> --max-iterations 1
```

Do **not** scale up iterations until the 1-iteration smoke run exits cleanly with finite observations, rewards, and actions.

### 4. Full Training (After Developer Budget Approval)

Once the developer approves the compute budget, launch training with an explicit iteration cap:

```powershell
uv run uerl train --task <task_id> --max-iterations 500
```

Inspect active/completed runs at any time:

```powershell
uv run uerl runs
```

### 5. Diagnose Metrics & Record Visual Rollout

Always combine quantitative diagnostics with visual inspection:

```powershell
uv run uerl diagnose training-trace <trace_path>
uv run uerl play --task <task_id> --run <run_id> --steps 500 --record rollout.mp4 --record-seconds 15 --record-fps 30
```

Use the diagnosis checklist in [workflow-checklist.md](workflow-checklist.md) to map symptoms (early falls, jittery actions, sliding/dragging feet, command ignoring, NaN blowups) to targeted single-variable reward or config adjustments. Change **one hypothesis per iteration** and compare against the prior run.

### 6. Export Offline `.uerlpol` & Non-Invasive Deploy Preflight

Once the developer signs off on the recorded rollout:

```powershell
uv run uerl export --run <run_id> --output exports/<task_id>.uerlpol
uv run uerl deploy --project "D:\path\to\MyGame.uproject" --check
```

- `--check` is strictly read-only and verifies UE 5.8 project compatibility, plugin layout, and target asset paths without modifying the game project.
- Only run `uerl deploy` without `--check` (and never pass `--force` without explicit approval) once the developer confirms the target project path.

## References

- [workflow-checklist.md](workflow-checklist.md): Symptom-to-fix reward/MDP iteration table and pre-export sign-off checklist.
- [docs/training.md](../../docs/training.md): Host profiles, multi-worker recipes, and video recording options.
- [docs/deployment.md](../../docs/deployment.md): Importing `.uerlpol` into UE 5.8 Blueprints and packaging `UERLEngine`.
- [docs/troubleshooting.md](../../docs/troubleshooting.md): Worker connection, Chaos stability, and rollout debugging.
