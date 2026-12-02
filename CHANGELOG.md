# Changelog

All notable changes to EmbodiedUE are documented in this file.
The project is pre-`1.0` (`0.1.0` development line); interfaces and artifact formats may change without backward compatibility until `v0.1.0` is tagged.

## Unreleased (0.1.0)

### UE 5.8 Plugin Experience & 3-Tier Blueprint Customization (M1)
- Make `UERLEngine` content self-contained under `/UERLEngine/Samples/PhantomX/` (`SK_PhantomX`, `SK_PhantomX_Skeleton`, `PA_PhantomX`, `DA_PhantomX_FlatWalk`), `/UERLEngine/Blueprints/BP_UERLPolicyRobot`, and `/UERLEngine/Maps/L_UERLQuickStart` with zero `/Game/` references, enforced by `PLUGIN_GAME_REF` in `scripts/check_arch_boundaries.py`.
- Upgrade `scripts/package_plugin.py` with `--zip` packaging and `PLUGIN_GAME_REF` preflight, add `uerl deploy --init-cpp-target`, and refine `UERLPolicyEditorChecks` for UE 5.8 installed-engine packaging readiness and one-click `DefaultEngine.ini` physics repair.
- Remove `final` on `UUERLPolicyComponent`, eliminate per-tick `LoadArtifact()` parsing, and add Tier 1–3 Blueprint customization (`SetCommandScalar`/`Vector2D`/`Vector`/`SetPlanarVelocityCommand`, `ActionWeight` target-space blending, `TorqueScale` `[0, 2]` with `0` free-ragdoll & `1` parity bypass, single-runtime live-pose `HotSwapPolicy` crossfade, zero-alloc `GetTelemetrySummary`, `OnPolicyStarted`/`Stopped`/`HotSwapped`/`OnRobotFallen`/`OnFootContactChanged`, and `EvaluateFallCondition`/`PostProcessActionTargets` hooks).
- Add `UERLPolicyEditor` UX: topology-validated `.uerlpol` drag-import auto-matching (`UUERLPolicyArtifactFactory`), `FUERLPolicyComponentDetails` & `FUERLPolicyArtifactAssetDetails`, non-intrusive Viewport preflight overlay, and compile-time Blueprint channel/width validation (`FUERLPolicyBlueprintValidator`).

### Engineering & Repository Hygiene
- Replace legacy external skills with the curated Superpowers, Karpathy, Deslop, and UE 5.8 skill stack plus three repo-native `embodied-*` skills (`embodied-operator-admission`, `embodied-ue-validation`, `embodied-pr-evidence`).
- Add mechanical architecture boundary checks (`scripts/check_arch_boundaries.py`), PR validation evidence generation (`scripts/generate_pr_evidence.py`), and fast `pre-commit` / `pre-push` hook separation.
- Decouple `pyproject.toml` from personal CUDA 12.8 host pins via mutually exclusive `cpu` and `cu128` extras.
- Standardize policy artifacts on a single clean `.uerlpol` container (`format_version = 1`) and remove pre-1.0 legacy Format 1/2 compatibility, online export fallback (`--online`), legacy checkpoint recovery shims, and obsolete helper/experimental scripts.
- Remove the unused Egypt pursuit task and remove CartPole hardcoding from `uerl check host`.
- Replace brittle test-file and `AC_*` hardcoding in test runners with pytest markers (`heavy_memory`) and semantic UE Automation prefixes; rename internal phase test codes (`p1`/`p2`/`U4`/`U5`) to semantic names.

### Platform Core (Pre-0.1.0 Baseline)
- Generic Skeletal Mesh robot runtime (`UERLEngine`) decoupled from the training host (`UERLTraining`), with `NNERuntimeORT` inference and zero Python runtime dependency in packaged games.
- Fixed Chaos physics steps with per-step variable decimation (`physics_dt` and inclusive `[min, max]` decimation range), final-step geometric contact observations, and cross-language Python/C++ observation and action plans.
- Unified `uerl` CLI (`tasks`, `config`, `check`, `train`, `play`, `export`, `deploy`, `runs`, `diagnose`, `new`).
