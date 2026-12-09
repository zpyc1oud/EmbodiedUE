# EmbodiedUE Training & Iteration Checklist

## 1. Pre-Train Preflight Gate
- [ ] `uv run uerl check host` passes (UE 5.8 executable and `.uproject` valid).
- [ ] `uv run uerl check task <task_id>` passes with 0 errors.
- [ ] `uv run uerl train --task <task_id> --max-iterations 1` completes with finite rewards and zero worker crashes.
- [ ] Developer explicitly approved full training iteration budget.

## 2. Symptom-to-Fix Iteration Guide

| Observed Symptom | Likely Cause | First Targeted Adjustment |
|---|---|---|
| Falls immediately (< 1s) | Weak upright/survival incentive or overly large action scale | Reduce action scale, verify default joint pose matches standing rest pose, increase upright/orientation weight |
| High-frequency leg jitter / vibration | Under-penalized action rate or overly stiff PD gains | Increase `action_rate_l2` and `joint_torque_l2` penalties before touching PD stiffness |
| Robot stands still & ignores velocity commands | Survival reward dominates tracking reward | Increase linear/angular velocity tracking weight or add curriculum ramping command range |
| Dragging or shuffling feet | No swing-phase clearance incentive | Add `FeetAirTime` reward term and verify foot contact sensor body names |
| Policy works in train but wobbles on deploy | Overfit to noise-free observations or unmodeled latency | Add training-only `noise=` on `policy` observations (keep `critic` clean) and re-export `.uerlpol` |
| NaN / Inf reward or state | Extreme joint velocity/impulse or unstable reset pose | Inspect `uerl diagnose training-debug <trace_path>`, narrow `reset_root_state_uniform` / `reset_joints_by_offset` bounds |

## 3. Pre-Export & Deploy Sign-Off Gate
- [ ] Evaluation video (`uerl play --record rollout.mp4`) reviewed and approved by the developer.
- [ ] `.uerlpol` exported via `uv run uerl export --run <run_id>`.
- [ ] Read-only preflight `uv run uerl deploy --project <uproject> --check` passes before touching the target UE 5.8 project.
