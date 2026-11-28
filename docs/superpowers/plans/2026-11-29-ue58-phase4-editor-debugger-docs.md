# UE 5.8 Native Product Form — Phase 4: Reflection UI, GameplayDebugger, Asset Cutover & Docs

**Goal:** Deliver **Phase 4** of `docs/ue58-native-architecture.md`: complete the pre-1.0 cutover from legacy `UUERLPolicyArtifactAsset` to `UUERLPolicyAsset`, deliver reflection-driven Details customizations (`UUERLPolicyAsset`, `UUERLRobotMovementComponent`, `UUERLPhysicalControlComponent`), implement the runtime `GameplayDebugger` category (`UERL`) under `#if WITH_GAMEPLAY_DEBUGGER`, regenerate shipped sample `.uasset` policy assets as `UUERLPolicyAsset`, and cut over user-facing documentation and deploy CLI hints to the implemented Layer 1 APIs.

**Worktree / Branch:** `e:\EmbodiedUE\.worktrees\ue58-native-phase4` (`feat/ue58-native-phase4`)

---

## Task 1: Asset Layer Cutover (`UUERLPolicyAsset` Factory, Reimport, Import Commandlet, Checks, & Legacy Deletion)
- Update `UERLPolicyArtifactFactory` (`UERLPolicyArtifactFactory.h/.cpp`) to create/reimport `UUERLPolicyAsset` using `UAssetImportData` (`AssetImportData->Update(Filename)` / `AssetImportData->GetFirstFilename()`) and `AutoMatchTargetMesh` binding `TargetMesh`.
- Update `UERLPolicyImportCommandlet.cpp` (`-run=UERLPolicyImport`) to import and save `UUERLPolicyAsset`, binding `TargetMesh` and recording `AssetImportData`.
- Update `UERLPolicyEditorChecks.h/.cpp` to scan `UUERLPolicyAsset` exclusively (removing all legacy `UUERLPolicyArtifactAsset` branches).
- Delete `UERLPolicy/Public/UERLPolicyArtifactAsset.h` and `UERLPolicy/Private/UERLPolicyArtifactAsset.cpp`.

## Task 2: Reflection-Driven Details Customizations & Viewport Overlay Polish
- Replace `FUERLPolicyArtifactAssetDetails` with `FUERLPolicyAssetDetails` registered on `UUERLPolicyAsset`:
  - Hide `ArtifactBytes`.
  - Status banner with deployment validation + tiered Editor physics check (`Ready` / `TimingWarning` / `InstabilityRisk` / `Unsupported`), plus `Auto-Match TargetMesh`, `Reimport .uerlpol`, and opt-in `Apply Recommended Physics Settings` buttons.
  - Human-readable capability overview (`cm/s`, `deg/s`, `ms`, perception features).
  - Soft warning in `Locomotion` when `DefaultMaxForwardSpeed` / `DefaultMaxStrafeSpeed` / `DefaultMaxTurnRate` exceed trained `Overview.RecommendedMax*`.
  - Formatted UE-unit custom channel summary when `CustomChannelDefaults` is non-empty.
- Enhance `FUERLRobotMovementComponentDetails`:
  - Check `NNERuntimeORT`, `RootComponent == USkeletalMeshComponent`, `DefaultBehavior` validity, `custom` policy warning in `StandardMovement` mode, tiered physics status with opt-in fix button, `Estimate Nav Props`, and live PIE state/controls (`Activate`, `Deactivate`, `Reset Pose`, `Enter Ragdoll`, `Recover`).
- Add `FUERLPhysicalControlComponentDetails` registered on `UUERLPhysicalControlComponent` (status banner, UE-unit channels summary, tiered physics status, PIE controls).
- Register all 3 layouts in `UERLPolicyEditorModule.cpp` and clean `UERLPolicyViewportOverlay.cpp` copy.

## Task 3: Runtime `GameplayDebugger` Category (`UERL`)
- Add `SetupGameplayDebuggerSupport(Target);` in `UERLPolicy.Build.cs`.
- Implement `FGameplayDebuggerCategory_UERL` (`UERLPolicy/Private/UERLGameplayDebuggerCategory.h/.cpp`) guarded by `#if WITH_GAMEPLAY_DEBUGGER`:
  - Supports any `DebugActor` with `UUERLRobotMovementComponent` or `UUERLPhysicalControlComponent`.
  - Collects telemetry (state, task/robot ID, speed `cm/s`, tilt `deg`, clearance `cm`, active contacts, inference `ms`), effective locomotion limits, control timing (`ObservationDt`, `SolverDt`), velocity arrow (`FGameplayDebuggerShape::MakeArrow`), and active foot contact spheres (`FGameplayDebuggerShape::MakePoint`).
  - Draws color-coded HUD telemetry lines.
- Register/unregister `"UERL"` category in `FUERLPolicyModule::StartupModule()` / `ShutdownModule()`.
- Add unit/integration test `UERL.Unit.Policy.GameplayDebugger.CategoryCollectsRobotState` verifying registration, instantiation, and data collection on `AUERLRobotPawn`.

## Task 4: Migrate Editor Tests, Regenerate Shipped Sample `.uasset`s, & Cut Over Docs / CLI Hints
- Update `UERLPolicyEditorTests.cpp` to test `UUERLPolicyAsset` end-to-end (factory import + `UAssetImportData` reimport, `AutoMatchTargetMesh`, `IsDataValid`, `CollectArtifactIssues`, `CollectDeployPhysicsIssues`, `BlueprintValidator`, `AssetDefinition`).
- Regenerate `/UERLEngine/Samples/PhantomX/DA_PhantomX_FlatWalk` and `/Game/UERLEngine/Policies/PhantomXContinuousTerrain` as `UUERLPolicyAsset` via `-run=UERLPolicyImport` using their exact extracted `.uerlpol` payloads.
- Update `src/uerl/cli/deploy.py` next-step hint to reference `AUERLRobotPawn` / `UUERLRobotMovementComponent`.
- Update `docs/deployment.md`, `docs/extending.md`, `docs/architecture.md`, `docs/ue58-native-architecture.md`, and `README.md` to reflect the implemented Layer 1 UE 5.8 native APIs.

## Task 5: Full Verification Gate
- `Build.bat UERLHostEditor Win64 Development` (0 errors)
- `Build.bat UERLHost Win64 Development` (standalone Win64 runtime + `GameplayDebugger` verification, 0 errors)
- Headless UE Automation: `UERL.Unit.Robot+UERL.Integration.Robot+UERL.Unit.Policy+UERL.Integration.Policy` (0 failures)
- `scripts/check_arch_boundaries.py --strict` (0 violations)
- `scripts/check_docs.py` (0 findings)
- `pytest tests/python -q` (0 failures)
- Zero C++ references to `UUERLPolicyArtifactAsset`, `UUERLPolicyComponent`, or `UUERLPolicyTraceRecorder`.
