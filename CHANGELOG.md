# Changelog

All notable changes to EmbodiedUE are documented in this file.
The project is pre-`1.0` (`0.1.0` development line); interfaces and artifact formats may change without backward compatibility until `v0.1.0` is tagged.

## Unreleased (0.1.0)

### Actuator and root-state contract (breaking)

- Use export contract schema 4 and policy container version 2. Re-train and re-export earlier runs; both readers reject v1 before parsing the payload. Reimport any existing UE policy asset from a v2 source. Shipped demonstration fixtures retain their historical ONNX weights, not a fresh training baseline.
- Declare `target_mode` and `coordinate` in each robot actuator config. A scalar action column binds its zero-based index, reflected joint, coordinate, positive local constraint axis (twist X, swing1 Z, swing2 Y, or linear X/Y/Z), target mode and SI unit (position m/rad; effort N/N*m). The ordered `action_columns` binding also records the command field and raw policy source for each joint, including grouped or reordered fields. Gain checks no longer select the deployment mode.
- Root pose and linear velocity refer to the mesh origin in both observation and reset. Root velocity is `v_com + omega × (p_mesh - p_com)`. Named non-root linear velocities still refer to the body COM.

### UE 5.8 Plugin Experience & 3-Tier Blueprint Customization (M1)
- Make `UERLEngine` content self-contained under `/UERLEngine/Samples/PhantomX/` (`SK_PhantomX`, `SK_PhantomX_Skeleton`, `PA_PhantomX`, `DA_PhantomX_FlatWalk`), `/UERLEngine/Blueprints/BP_UERLPolicyRobot`, and `/UERLEngine/Maps/L_UERLQuickStart` with zero `/Game/` references, enforced by `PLUGIN_GAME_REF` in `scripts/check_arch_boundaries.py`.
- Upgrade `scripts/package_plugin.py` with `--zip` packaging and `PLUGIN_GAME_REF` preflight, add `uerl deploy --init-cpp-target`, and refine `UERLPolicyEditorChecks` for UE 5.8 installed-engine packaging readiness and one-click `DefaultEngine.ini` physics repair.
- Remove `final` on `UUERLPolicyComponent`, eliminate per-tick `LoadArtifact()` parsing, and add Tier 1–3 Blueprint customization (`SetCommandScalar`/`Vector2D`/`Vector`/`SetPlanarVelocityCommand`, `ActionWeight` target-space blending, `TorqueScale` `[0, 2]` with `0` free-ragdoll & `1` parity bypass, single-runtime live-pose `HotSwapPolicy` crossfade, zero-alloc `GetTelemetrySummary`, `OnPolicyStarted`/`Stopped`/`HotSwapped`/`OnRobotFallen`/`OnFootContactChanged`, and `EvaluateFallCondition`/`PostProcessActionTargets` hooks).
- Add `UERLPolicyEditor` UX: topology-validated `.uerlpol` drag-import auto-matching (`UUERLPolicyArtifactFactory`), `FUERLPolicyComponentDetails` & `FUERLPolicyArtifactAssetDetails`, non-intrusive Viewport preflight overlay, and compile-time Blueprint channel/width validation (`FUERLPolicyBlueprintValidator`).

### Engineering & Repository Hygiene
- Add mechanical architecture boundary checks (`scripts/check_arch_boundaries.py`), PR validation evidence generation (`scripts/generate_pr_evidence.py`), and fast `pre-commit` / `pre-push` hook separation.
- Decouple `pyproject.toml` from personal CUDA 12.8 host pins via mutually exclusive `cpu` and `cu128` extras.
- Standardize policy artifacts on a single clean `.uerlpol` container (`format_version = 2`) and remove pre-1.0 legacy Format 1/2 compatibility, online export fallback (`--online`), legacy checkpoint recovery shims, and obsolete helper/experimental scripts.
- Remove the unused Egypt pursuit task and remove CartPole hardcoding from `uerl check host`.
- Replace brittle test-file and `AC_*` hardcoding in test runners with pytest markers (`heavy_memory`) and semantic UE Automation prefixes; rename internal phase test codes (`p1`/`p2`/`U4`/`U5`) to semantic names.

### Platform Core (Pre-0.1.0 Baseline)
- Generic Skeletal Mesh robot runtime (`UERLEngine`) decoupled from the training host (`UERLTraining`), with `NNERuntimeORT` inference and zero Python runtime dependency in packaged games.
- Fixed Chaos physics steps with per-step variable decimation (`physics_dt` and inclusive `[min, max]` decimation range), final-step geometric contact observations, and cross-language Python/C++ observation and action plans.
- Unified `uerl` CLI (`tasks`, `config`, `check`, `train`, `play`, `export`, `deploy`, `runs`, `diagnose`, `new`).
