# Precision-First Training Performance Optimization Design

- **Worktree / Branch**: `E:/EmbodiedUE-perf` (`perf/training-100x`, branched from `main` at `47d1a70`)
- **Product Goal**: Maximize end-to-end RL training throughput (`FPS`) on Unreal Engine 5.8 Chaos while preserving **100% physics fidelity and training quality** in Layer 1 (zero sim-to-sim gap relative to `UERLEngine` deployment), followed by a bounded, accuracy-gated **Layer 2 Spike** evaluating `ImmediatePhysics_Chaos`.

## 1. Non-Negotiable Invariants (Layer 1)

- **Physics fidelity**: Preserve UE 5.8 `FPhysScene_Chaos`, `>= 32` position / `>= 8` velocity solver iterations (`engine/Plugins/UERLEngine/Source/UERLRobot/Private/UERLGenericRobotAssetLoader.cpp`), preserved projection behavior, configured `physics_dt` and inclusive `decimation` range, and the contract that contact observations reflect geometric support (`0` or `1`) at the final completed solver step of the control window.
- **RL & MDP equivalence**: Preserve exact `fp32` `PPO` and `TimeAwarePPO` mathematics, identical hyperparameters, identical reward/termination/observation definitions, and all 23 `phantomx/*` diagnostic metrics.
- **Architecture & pre-1.0 boundaries**: `UERLEngine` stays robot-agnostic and independent of `UERLTraining` (enforced by `scripts/check_arch_boundaries.py --strict`). Replace internal slow paths directly without compatibility shims, while preserving `UERLDirectEnv` default API semantics and zero-cook `UnrealEditor-Cmd.exe` developer workflows.
- **Host memory & process hygiene**: Stay safely within the `15.70 GB` physical RAM budget and leave zero lingering `UnrealEditor-Cmd.exe` or `UERLHost.exe` processes.

## 2. Measured Phase 0 Baseline

All measurements below were collected in `E:/EmbodiedUE-perf` and recorded in `.scratch/perf-baseline/report.md`:

- **Host hardware & software**: Intel Core i9-13900HX (`24` physical cores / `32` logical threads), NVIDIA GeForce RTX 4060 Laptop GPU (`8 GiB`), `15.70 GB` host RAM, UE `5.8.3`, PyTorch `2.11.0+cu128`.

| Run | Task | Slots | Device | Steady FPS | Collection (s/iter) | Learn (s/iter) | Step Total (ms) | UE Physics (ms/step) | us/(robot*frame) | Python Client Overhead | UE Peak RAM (MB) | Host CPU Mean (%) |
|---|---|---:|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| `cartpole_64_cpu` | `UERL-CartPole-Direct-v0` | 64 | `cpu` | 1296.2 | 0.451 | 0.339 | 21.42 | 10.39 | 81.2 | — | 1745.1 | 12.6 |
| `phantomx_terrain_64_cuda` | `UERL-PhantomX-ContinuousTerrain-v0` | 64 | `cuda:0` | 382.0 | 5.897 | 0.818 | 124.73 | 77.36 | 302.2 | — | 3200.8 | 10.6 |
| `phantomx_walk_256_cuda` | `UERL-PhantomX-Walk-v0` | 256 | `cuda:0` | 820.5 | 11.684 | 0.805 | 267.90 | 209.98 | 205.1 | ~35.4 ms/step | 2069.1 | 12.9 |
| `phantomx_walk_1024_cuda` | `UERL-PhantomX-Walk-v0` | 1024 | `cuda:0` | 1096.8 | 36.533 | 0.831 | 879.64 | 749.36 | 182.9 | ~62.6 ms/step | 2522.4 | 22.9 |

Note on `phantomx_walk_256_cuda` & `phantomx_walk_1024_cuda`: `~35.4 ms/step` and `~62.6 ms/step` represent steady-state client overhead outside UE `Wait`/`recv` (`Step Total - Client Wait` plus Python-side encode/decode/move: e.g., at 256 slots `267.90 - 232.30 = 35.60 ms`; client stages break down as `reward_term=11.86 ms`, `terminal_obs=6.69 ms`, `build_obs=5.98 ms`, `preprocess=3.76 ms`, `reset_roundtrip=2.38 ms`, plus `4.72 ms` for `action_encode` / `req_validate` / `sock_send` / `resp_validate` / `state_decode` / `state_move`).

### Root Causes Identified

1. **Single-`UWorld` Chaos lockstep + full `UEngine::Tick` per physics frame + `Development Editor` overhead**: `UUERLFrameGate` and `UUERLStepPipeline` tick the entire `UEngine` and `UWorld` once per physics frame (`1` to `7` engine ticks per RL control step), running in unoptimized `Development Editor` binaries (`2.0–3.2 GB` RAM/process) and leaving the 32-thread CPU largely idle at `10.6–22.9%`.
2. **Python per-step allocation & redundant observation/kinematics work**: Under 200-step `cProfile` (`phantomx_walk_256_cuda`), `UERLDirectEnv.step()` calls `build_observations` twice per step (`terminal_obs = 6.69 ms/step` even though `UERLVecEnvWrapper` discards `terminal_observation` and `terminal_raw_state`). Dict-of-tensors state accesses cause `16,217` `torch.cat` calls (`1.559 s`), `39,008` `Tensor.to` calls (`2.178 s`), and `33,536` `Tensor.clone` calls (`0.569 s`), while `_quat_rotate_inverse` is recomputed repeatedly across observations, rewards, and 23 diagnostic metrics (`0.445 s` in `operators.py`, `0.369 s` in `rewards.py`).
3. **Constant `0.805–0.831 s/iter` CUDA PPO eager dispatch overhead**: Learn time stays nearly flat from `64` to `1024` slots, showing small-kernel launch and Python loop dispatch latency rather than GPU ALU saturation.
4. **Missing `-abslog=` in `build_launch_overrides`**: Launching multiple concurrent `UnrealEditor-Cmd.exe` workers fails (`multi_w2` returned `[0, 1]`) due to log file contention on the shared `Saved/Logs/UERLHost.log`.

## 3. Layer 1 Design — 5 Incremental, Data-Gated Stages

Each stage preserves Layer 1 invariants cleanly and is benchmarked against the Phase 0 baseline before advancing.

### Stage 1A: Python `DirectEnv`, MDP & Codec Hot-Path Optimization

- **Target files**:
  - `src/uerl/core/direct/env.py`
  - `src/uerl/training/rsl_rl/vecenv.py`
  - `src/uerl/training/runner.py`
  - `src/uerl/core/mdp/lib/rewards.py`
  - `src/uerl/core/mdp/lib/metrics.py`
  - `src/uerl/core/mdp/lib/terminations.py`
  - `src/uerl/tasks/phantomx/mdp_terms.py`
  - `src/uerl/tasks/phantomx/task.py`
  - `src/uerl/runtime/session/direct.py`
  - `src/uerl/core/codec/batch.py`
- **Changes**:
  1. Add `include_terminal_info: bool = True` to `UERLDirectEnv.__init__`. Default `True` preserves existing Gymnasium, evaluation, and trace contracts; `run_training` passes `False` when `debug_recorder is None` (and `step_trace_callback is None`), because `UERLVecEnvWrapper` discards `terminal_observation` and `terminal_raw_state`. This removes `6.69 ms/step` plus redundant observation noise draws from `self._noise_generator`.
  2. Remove redundant double `_clone_observations` / `_clone_mapping` calls in `UERLDirectEnv.step()` while preserving caller mutation safety on returned observations.
  3. Share `StepContext._cache` across `rewards.py`, `terminations.py`, `metrics.py`, and `mdp_terms.py` so derived quantities (`body_pose`, `body_lin_vel_b`, `body_ang_vel_b`, projected gravity, and grouped joint/contact tensors) are computed at most once per step instead of 5+ times.
  4. Cache resolved field groups/metadata and eliminate per-step dict rebuilds and unnecessary CPU tensor copies in `PhantomXTask._contact_force_block`, `PhantomXTask._corrupt_policy`, `UERLSessionAdapter._decode_state_mapping`, `UERLSessionAdapter._encode_commands`, and `BatchCodec.validate_and_map`.
- **Target**: Reduce Python client step overhead on 256 slots from `~35.4 ms/step` to `< 3 ms/step`.
- **Gate**: Unit/parity tests verifying bitwise or `< 1e-6` numerical equivalence for observations, rewards, terminations, and all 23 `phantomx/*` metrics.

### Stage 1B: CUDA PPO / RSL-RL Update Optimization (Strict `fp32`)

- **Target files**:
  - `src/uerl/training/rsl_rl/time_aware_ppo.py`
  - `src/uerl/training/rsl_rl/runner.py`
  - `src/uerl/training/runner.py`
- **Changes**:
  1. Eliminate small-kernel launch and Python eager dispatch bottlenecks in `PPO.update()` / `TimeAwarePPO.update()` while maintaining strict `fp32` precision, identical hyperparameters, and `TimeAwarePPO` physical-time GAE equations: enable CUDA `Adam(..., fused=True)`, eliminate redundant per-step `TensorDict` / device-move overhead, and benchmark Windows-compatible graph capture or compilation (`torch.cuda.CUDAGraph`, `torch.jit`, or `torch.compile` if supported cleanly on Windows PyTorch `2.11.0+cu128`, with a clean eager fallback).
  2. Optimize rollout `act()`, `process_env_step()`, and observation normalization overhead.
- **Target**: Reduce `Learn` time from `0.81 s/iter` to `< 0.15 s/iter`.
- **Gate**: Fixed-seed 5-iteration numerical parity test against the eager baseline (`< 1e-5` relative difference in losses and weights).

### Stage 1C: UE Headless Single-Frame Native Chaos Substepping & Lossless Scheduling CVars

- **Target files**:
  - `engine/Plugins/UERLTraining/Source/UERLWorker/Private/UERLStepPipeline.cpp`
  - `engine/Plugins/UERLTraining/Source/UERLWorker/Private/UERLFrameGate.cpp`
  - `engine/Plugins/UERLTraining/Source/UERLWorker/Private/UERLWorkerRuntimeStep.cpp`
  - `src/uerl/training/configuration.py`
  - Hot observation/contact/command sampling paths in `UERLRobot` if follow-up profiling shows significant remaining overhead
- **Changes**:
  1. In `PresentationMode::None` (headless training) when `step_decimation > 1`, advance all `step_decimation` Chaos solver steps inside a single engine frame via `FPhysScene_Chaos::SetUpForFrame` -> `StartFrame()` -> `EndFrame()` (mirroring UE 5.8 `UWorld::StartPhysicsSim` / `FinishPhysicsSim` in `PhysLevel.cpp:212-235`), preserving per-substep `ShouldApplyActiveCommands()` / `ApplyActiveCommands()`, `PhysicsFrameCount`, `StepTiming`, `EndStepMeasurement` solver clock invariants, and test hooks (`-uerltestpostphysicsdelayms`, `-uerltestapplyactionseveryframe`). Leave `PresentationMode::Viewport` and `PresentationMode::Gameplay` untouched on per-frame `UEngine::Tick`.
  2. Benchmark `p.Chaos.BroadPhase.MidPhaseRedistributionEnabled=1` and `IslandGroups` scheduling thresholds in `WORKER_CHAOS_SCHEDULING_ARGS`; retain only CVars proven to improve FPS with zero drift on physical fixtures.
- **Gate**: UE Automation tests (`UERLWorker`, `UERLRobot`, `UERLPhantomXPhysicsTests`), `tests/e2e/test_phantomx_physical_response.py`, and fixed-action trajectory diff (`max_abs_diff < 1e-5`) vs baseline.

### Stage 1D: Multi-Worker Parallel Vectorization + Cooked Standalone `UERLHost` Support

- **Target files**:
  - `src/uerl/training/configuration.py`
  - `src/uerl/runtime/session/` (new `MultiWorkerDirectSession`)
  - `src/uerl/training/runner.py`
  - `src/uerl/cli/train.py`
  - New `scripts/build_headless_worker.py` (cook/package helper)
- **Changes**:
  1. Fix concurrent Worker log collision by passing a unique per-worker `-abslog=<path>` in `build_launch_overrides` (unblocking parallel UE Worker processes).
  2. Implement `MultiWorkerDirectSession` conforming to the `DirectSession` protocol: spawn `W` UE Worker processes (each owning `slot_count / W` slots with deterministic per-worker seeds), execute `step()`, `reset()`, and `apply_event()` concurrently via `ThreadPoolExecutor(max_workers=W)`, and stitch/slice full slot batches transparently so `UERLDirectEnv`, tasks, curricula, events, and RSL-RL remain unchanged. Expose `--num-workers` (default `1`).
  3. Support launching cooked standalone `UERLHost.exe` (`Test`/`Shipping` build of `engine/Source/UERLHost.Target.cs`, ~300–500 MB RAM/worker vs `~2.1 GB` for `UnrealEditor-Cmd.exe`) via `--ue-executable` (omitting positional `<project.uproject>` when the target is a standalone packaged executable), backed by a helper script (`scripts/build_headless_worker.py`). Preserve zero-cook `UnrealEditor-Cmd.exe` as the default.
- **Target**: Scale CPU utilization from `12.9%` to `70–85%` across 32 logical threads within the `15.70 GB` RAM budget, achieving `~5x–15x` end-to-end speedup on `phantomx_walk`.
- **Gate**: Multi-worker unit tests, real Windows/UE `W=2, 4, 6, 8` RAM/CPU/FPS sweep, zero-orphan process cleanup verification, and short real `phantomx_walk` training convergence sanity check.

### Stage 1E (Data-Gated): IPC Transport Upgrade

- After Stages 1A–1D complete, measure remaining loopback TCP + encode/decode overhead (`action_encode`, `sock_send`, `wait_recv`, `resp_validate`, `state_decode`).
- Only introduce Windows Shared Memory IPC (reusing the negotiated `Layout` binary batch format) if IPC overhead exceeds `5%` of total step time; otherwise keep loopback TCP to avoid unnecessary complexity.

## 4. Layer 2 (Post-Layer-1 Accuracy-Gated Spike) — `ImmediatePhysics_Chaos`

Executed **only after Layer 1 is complete and verified**:

- Build a small isolated C++ benchmark spike inside `E:/EmbodiedUE-perf` running per-Slot `ImmediatePhysics_Chaos::FSimulation` (`ParallelFor` across 32 threads) strictly configured at `32` position / `8` velocity iterations and matching projection settings against `FPhysScene_Chaos` on `PhantomX`:
  1. Measure numerical pose, joint position/velocity, body velocity, and contact support errors under identical command sequences.
  2. Measure net FPS improvement relative to Layer 1 multi-worker cooked `UERLHost`.
- **Promotion criterion**: Only write a follow-up Layer 2 production spec if trajectory parity error meets strict tolerance, terrain/heightfield collision support is clean, and net speedup over Layer 1 is `>= 2x`. Otherwise conclude cleanly on Layer 1.

## 5. Verification & Reporting Floor

- Every stage re-runs the standardized benchmark suite against the Phase 0 baseline (`.scratch/perf-baseline/report.md`) and records directly measured metrics (no extrapolated claims).
- Required final merge gates before branch completion:
  - `check_arch_boundaries.py --strict`
  - `check_docs.py`
  - `ruff check src scripts tests`
  - `mypy src tests`
  - `pytest -q`
  - `Build.bat UERLHostEditor Win64 Development`
  - Targeted E2E (`tests/e2e/test_phantomx_physical_response.py`) and `scripts/run_all_tests.py --fast --timeout 2400`
