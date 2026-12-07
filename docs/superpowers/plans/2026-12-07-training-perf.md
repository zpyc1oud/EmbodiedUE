# Precision-First Training Performance Optimization Implementation Plan

- **Spec**: `docs/superpowers/specs/2026-12-07-training-perf-design.md`
- **Worktree / Branch**: `E:/EmbodiedUE-perf` (`perf/training-100x`)
- **Python runtime**: `E:/EmbodiedUE-perf/.venv/Scripts/python.exe` (`torch 2.11.0+cu128`; invoke `uv run --no-sync` or direct venv python)

## Execution Sequence

### Stage 1A: Python `DirectEnv`, MDP & Codec Hot-Path Optimization
1. Write unit/parity tests in `tests/python/unit/test_perf_parity.py` covering `include_terminal_info=False`, shared `StepContext._cache` across rewards/terminations/metrics/`mdp_terms`, and `BatchCodec` / `UERLSessionAdapter` batch parity + negative validation cases.
2. Optimize `Layout` lookup/slice precomputation and vectorized padding/finiteness validation in `src/uerl/core/codec/batch.py`.
3. Precompute encode/decode plans and single-copy contiguous decode buffer in `src/uerl/runtime/session/direct.py` (`owns_fresh_batches = True`).
4. Add `include_terminal_info: bool = True` to `UERLDirectEnv` (`src/uerl/core/direct/env.py`), wire `include_terminal_info=(debug_recorder is not None)` from `src/uerl/training/runner.py`, eliminate redundant `_move_state` / `_clone_observations` copies, and speed up `merge_metadata_rows` in `src/uerl/core/direct/env_helpers.py`.
5. Avoid redundant mapping wraps and repeated gravity allocations in `src/uerl/core/mdp/executor.py` and `src/uerl/core/mdp/operators.py`.
6. Share `StepContext._cache` across `src/uerl/core/mdp/lib/{rewards.py,terminations.py,metrics.py}` and `src/uerl/tasks/phantomx/mdp_terms.py`, and cache noise slices in `src/uerl/tasks/phantomx/task.py`.
7. Verify with `pytest -q` and benchmark `phantomx_walk_256_cuda` & `phantomx_walk_1024_cuda` against Phase 0.

### Stage 1B: CUDA PPO & Logger Optimization (Strict `fp32`)
1. Write parity tests in `tests/python/unit/test_fast_ppo_parity.py` comparing `FastPPO` / `TimeAwarePPO` losses and weights against `rsl_rl.algorithms.ppo:PPO`, plus fast logger aggregation and checkpoint compatibility.
2. Implement `FastPPO` in `src/uerl/training/rsl_rl/fast_ppo.py` (fused CUDA `Adam`, flat pre-normalized minibatch loop, no wasted `distribution.sample()` during `update()`, single end-of-update `.item()` sync) and inherit `TimeAwarePPO` from `FastPPO`. Keep `build_rsl_rl_train_config` defaults intact for config-contract callers while selecting `FastPPO` at runtime in `run_training` when `debug_trace_path is None`.
3. Optimize `UERLOnPolicyRunner` episode metric logging in `src/uerl/training/rsl_rl/runner.py` to remove O(N^2) GPU `torch.cat` synchronization loops.
4. Benchmark Windows PyTorch `2.11.0+cu128` compilation/graph capture applicability; adopt only if verified faster without warmup/parity regression.
5. Verify all Python gates (`check_arch_boundaries.py --strict`, `check_docs.py`, `ruff`, `mypy`, `pytest -q`) and re-benchmark against Phase 0.

### Stage 1C: UE Headless Single-Frame Native Chaos Substepping & Lossless Scheduling
1. Implement single-frame Chaos solver substepping (`SetUpForFrame` -> `StartFrame` -> `EndFrame`) for `PresentationMode::None` in `UERLWorker` (`UERLStepPipeline.cpp`, `UERLFrameGate.cpp`, `UERLWorkerRuntimeStep.cpp`), leaving `Viewport` and `Gameplay` untouched.
2. Benchmark `p.Chaos.BroadPhase.MidPhaseRedistributionEnabled=1` and `IslandGroups` tuning in `src/uerl/training/configuration.py`; keep only settings proven lossless and faster.
3. Build `UERLHostEditor` and verify UE Automation tests, `tests/e2e/test_phantomx_physical_response.py`, fixed-action trajectory parity, and benchmark.

### Stage 1D: Multi-Worker Parallel Vectorization & Cooked Standalone `UERLHost`
1. Add per-worker `-abslog=<path>` in `build_launch_overrides` (`src/uerl/training/configuration.py`) to eliminate concurrent log lock contention.
2. Implement `MultiWorkerDirectSession` (`--num-workers`) behind the `DirectSession` boundary, executing parallel UE workers concurrently and stitching slot batches transparently.
3. Add standalone packaged executable launch support and `scripts/build_headless_worker.py` helper for cooked `UERLHost.exe` (`Game` target) while keeping zero-cook `UnrealEditor-Cmd.exe` default.
4. Run multi-worker `W=2,4,6,8` RAM/CPU/FPS sweep, clean-exit zero-orphan checks, and short `phantomx_walk` training sanity run.

### Stage 1E (Data-Gated): Shared Memory IPC Upgrade
- Evaluate remaining IPC share after Stage 1D; implement Windows shared-memory batch transport only if loopback TCP + encode/decode exceeds `5%` of total step time.

### Layer 2 (Post-Layer-1 Accuracy-Gated Spike): `ImmediatePhysics_Chaos`
- Run an isolated Chaos PBD (`32 pos / 8 vel`) trajectory parity & net-speedup spike on `PhantomX` vs `FPhysScene_Chaos`; promote to a full production spec only if error meets strict tolerance and net gain over Layer 1 is `>= 2x`.

### Final Verification Gates
- `check_arch_boundaries.py --strict`, `check_docs.py`, `ruff check src scripts tests`, `mypy src tests`, `pytest -q`, `Build.bat UERLHostEditor`, targeted E2E, and `scripts/run_all_tests.py --fast --timeout 2400`.
