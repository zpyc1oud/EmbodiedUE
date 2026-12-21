# Changelog

All notable changes to KineGen are documented in this file.
KineGen follows semantic versioning; `0.x` minor releases may contain breaking changes.

## Unreleased (0.1.0)

### Single-file ONNX policies (breaking)

- Replace the `.uerlpol` container with a standard `.onnx` file. The deployment contract (observation and action layouts, joint bindings, units, timing) lives in `metadata_props`; no sidecar file. Re-export earlier runs with `kinegen export`.
- Migrate the shipped PhantomX policies, QuickStart asset, and all test fixtures to `.onnx`, and remove the package-specific code paths. Resolves #222.
- The Editor importer rejects missing, duplicate, malformed, or mismatched metadata without replacing an existing valid policy asset.
- Rename the Python package, distribution, CLI, local host config, and built-in task IDs to `kinegen` / `src/kinegen/` / `.kinegen.toml` / `KineGen-*`. UE C++ plugin, module, and class names keep the `UERL*` prefix.

### Actuator and root-state contract (breaking)

- Use export contract schema 4 and policy container version 2. Re-train and re-export earlier runs; both readers reject v1 before parsing the payload. Reimport any existing UE policy asset from a v2 source. Shipped demonstration fixtures retain their historical ONNX weights, not a fresh training baseline.
- Declare `target_mode` and `coordinate` in each robot actuator config. A scalar action column binds its zero-based index, reflected joint, coordinate, positive local constraint axis (twist X, swing1 Z, swing2 Y, or linear X/Y/Z), target mode and SI unit (position m/rad; effort N/N*m). The ordered `action_columns` binding also records the command field and raw policy source for each joint, including grouped or reordered fields. Gain checks no longer select the deployment mode.
- Root pose and linear velocity refer to the mesh origin in both observation and reset. Root velocity is `v_com + omega × (p_mesh - p_com)`. Named non-root linear velocities still refer to the body COM.

### UE 5.8 Plugin Experience & 3-Tier Blueprint Customization
- Make `UERLEngine` content self-contained under `/UERLEngine/Samples/PhantomX/` (`SK_PhantomX`, `SK_PhantomX_Skeleton`, `PA_PhantomX`, `DA_PhantomX_FlatWalk`), `/UERLEngine/Blueprints/BP_UERLPolicyRobot`, and `/UERLEngine/Maps/L_UERLQuickStart` with zero `/Game/` references, enforced by `PLUGIN_GAME_REF` in `scripts/checks/check_arch_boundaries.py`.
- Upgrade `scripts/build_tools/package_plugin.py` with `--zip` packaging and `PLUGIN_GAME_REF` preflight, add `kinegen deploy --init-cpp-target`, and refine `UERLPolicyEditorChecks` for UE 5.8 installed-engine packaging readiness and one-click `DefaultEngine.ini` physics repair.
- Remove `final` on `UUERLPolicyComponent`, eliminate per-tick `LoadArtifact()` parsing, and add Tier 1-3 Blueprint customization (`SetCommandScalar`/`Vector2D`/`Vector`/`SetPlanarVelocityCommand`, `ActionWeight` target-space blending, `TorqueScale` `[0, 2]` with `0` free-ragdoll & `1` parity bypass, single-runtime live-pose `HotSwapPolicy` crossfade, zero-alloc `GetTelemetrySummary`, `OnPolicyStarted`/`Stopped`/`HotSwapped`/`OnRobotFallen`/`OnFootContactChanged`, and `EvaluateFallCondition`/`PostProcessActionTargets` hooks).
- Add `UERLPolicyEditor` UX: explicit menu import (`Tools -> KineGen (UERL) -> Import ONNX Policy...`, preserving generic NNE `.onnx` drag-import), `FUERLPolicyComponentDetails` & `FUERLPolicyArtifactAssetDetails`, non-intrusive Viewport preflight overlay, and compile-time Blueprint channel/width validation (`FUERLPolicyBlueprintValidator`).

### Engineering & Repository Hygiene
- Add mechanical architecture boundary checks (`scripts/checks/check_arch_boundaries.py`), PR validation evidence generation (`scripts/reports/generate_pr_evidence.py`), and fast `pre-commit` / `pre-push` hook separation.
- Decouple `pyproject.toml` from personal CUDA 12.8 host pins via mutually exclusive `cpu` and `cu128` extras.
- Standardize policy artifacts on a single `.onnx` file and remove pre-1.0 legacy Format 1/2 compatibility, online export fallback (`--online`), legacy checkpoint recovery shims, and obsolete helper/experimental scripts.
- Remove the unused Egypt pursuit task and remove CartPole hardcoding from `kinegen check host`.
- Replace brittle test-file and `AC_*` hardcoding in test runners with pytest markers (`heavy_memory`) and semantic UE Automation prefixes; rename internal phase test codes (`p1`/`p2`/`U4`/`U5`) to semantic names.

### Platform Core (Pre-0.1.0 Baseline)
- Generic Skeletal Mesh robot runtime (`UERLEngine`) decoupled from the training host (`UERLTraining`), with `NNERuntimeORT` inference and zero Python runtime dependency in packaged games.
- Fixed Chaos physics steps with per-step variable decimation (`physics_dt` and inclusive `[min, max]` decimation range), final-step geometric contact observations, and cross-language Python/C++ observation and action plans.
- Unified `kinegen` CLI (`init`, `tasks`, `config`, `check`, `train`, `play`, `export`, `deploy`, `runs`, `diagnose`).
