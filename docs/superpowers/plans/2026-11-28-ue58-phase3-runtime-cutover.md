# Phase 3 Implementation Plan: Layer 1 Native Components & Legacy Cutover

**Branch / Worktree:** `feat/ue58-native-phase3` (`e:\EmbodiedUE\.worktrees\ue58-native-phase3`)  
**Architecture Spec:** `docs/ue58-native-architecture.md` (Phase 3)  
**Predecessor:** Phase 2 (`90335f1`) — GroundTraceChannel, authored collision preservation, Chaos PT joint drives + PT→GT clock, Option A tiered physics diagnostics, and C++ internal trace hook on `FUERLPolicyController`.

## Objectives & Exit Criteria

1. Eliminate `DetachFromComponent` from deployment claiming (`UERLGenericRobotAssetLoader.cpp`) so floating-base mobile robots drive the Pawn's `RootComponent` (`USkeletalMeshComponent`) natively and standard `GetActorLocation()` / `GetActorTransform()` works.
2. Implement `UUERLRobotMovementComponent : UPawnMovementComponent` (custom `GetActorFeetLocation()`, `GetSimpleCollisionCylinder()`, `RequestPathMove()`, `RequestDirectMove()`, `EstimateNavPropsFromMesh()`, `OrientToMovement` / `FaceControllerYaw` / `Manual` bridge, UE-native units `cm/s`, `deg/s`, `cm`, `deg`, zero-code neutral standing via `UUERLPolicyAsset` `control_interface` defaults, `SwitchBehavior`, `EnterRagdoll`/`RecoverFromRagdoll`, optional fall/contact events).
3. Implement `AUERLRobotPawn : APawn` (Root = `USkeletalMeshComponent`, `UUERLRobotMovementComponent`, low-pass filtered `CameraAnchor`).
4. Implement `UUERLPhysicalControlComponent : UActorComponent` (fixed-base / non-Pawn policy driver sharing `FUERLPolicyRuntimeHost`).
5. Execute pre-1.0 clean cutover: delete legacy `UUERLPolicyComponent` and public `UUERLPolicyTraceRecorder`, migrate `UERLPolicyEditor` (`DetailsCustomization`, `BlueprintValidator`, `ViewportOverlay`, `EditorModule`, `EditorTests`), migrate component test suites (preserving all runtime/timing/overrun/staleness/reset/hot-swap/fall/contact/dilation/async/trace-hook coverage), and update `demos/BossArena` C++ sources.
6. Verify: `check_arch_boundaries.py --strict` (0 violations), `check_docs.py` (0 findings), `pytest tests/python -q` (all pass), `UERLHostEditor` Win64 build (0 errors), full headless UE Automation (`UERL.Unit.Robot`, `UERL.Integration.Robot`, `UERL.Unit.Policy`, `UERL.Integration.Policy`, 0 failures).

---

## Task 1: Remove `DetachFromComponent` & Build Shared `FUERLPolicyRuntimeHost`

### Files
- Modify: `engine/Plugins/UERLEngine/Source/UERLRobot/Private/UERLGenericRobotAssetLoader.cpp`
- Modify: `engine/Plugins/UERLEngine/Source/UERLRobot/Private/UERLSkeletalMeshRobotRuntime.cpp`
- Create: `engine/Plugins/UERLEngine/Source/UERLPolicy/Public/UERLRobotTypes.h`
- Create: `engine/Plugins/UERLEngine/Source/UERLPolicy/Private/UERLPolicyRuntimeHost.h`
- Create: `engine/Plugins/UERLEngine/Source/UERLPolicy/Private/UERLPolicyRuntimeHost.cpp`

### Key Design Details
- In `SpawnGenericRobotSlots`:
  - Remove `Component->DetachFromComponent(...)`.
  - Compute `const bool bComponentIsOwnerRoot = !bOwnsActor && Owner && Owner->GetRootComponent() == Component;`.
  - Set `Slot.bPreserveOwnerTransform = !bOwnsActor && !bComponentIsOwnerRoot;` so when the claimed mesh IS the Actor's `RootComponent`, physics and `ResetToReferencePose` update the Actor transform directly; when it is a fixed-base child component, it stays attached without detaching.
  - Validate skeleton root bone 0 vs PhysicsAsset `RootBodyIndex` (preserving `CanonicalBodies` root offset compensation so chassis placement matches physical root body).
- In `UERLSkeletalMeshRobotRuntime.cpp`:
  - Distinguish `bPreservesOwnerTransform` (non-root claimed child mesh) from root-owned claimed mesh (`ClaimedMesh == Owner->GetRootComponent()`) in `Initialize` and `ResetToReferencePose` so a root-owned floating Pawn resets cleanly to ground at its current XY without locking onto its initial spawn origin.
- `FUERLPolicyRuntimeHost` owns `FUERLPolicyController`, PrePhysics bootstrap + PostPhysics step execution, PT->GT `SolverTime` accumulation, `World->IsPaused()` / `WorldTimeDilation` handling, one-shot `CustomTimeDilation` warning, tiered Option A `CheckDeployPhysicsRequirements`, UE-unit ↔ SI channel conversion, `ActionBlendWeight` / `ActuatorStrengthScale` ramps, `SwitchBehavior`, optional fall detection (`FallTiltAngle` deg, `MinBodyClearance` cm, `bRagdollOnFall`), optional contact events (`bEnableContactEvents`, `ContactImpactThreshold`, `MonitoredBones`), and `FUERLRobotTelemetry` (UE units).

---

## Task 2: `UUERLRobotMovementComponent` & `AUERLRobotPawn`

### Files
- Modify: `engine/Plugins/UERLEngine/Source/UERLPolicy/UERLPolicy.Build.cs` (add Private `"AIModule"`, `"NavigationSystem"`)
- Create: `engine/Plugins/UERLEngine/Source/UERLPolicy/Public/UERLRobotMovementComponent.h`
- Create: `engine/Plugins/UERLEngine/Source/UERLPolicy/Private/UERLRobotMovementComponent.cpp`
- Create: `engine/Plugins/UERLEngine/Source/UERLPolicy/Public/UERLRobotPawn.h`
- Create: `engine/Plugins/UERLEngine/Source/UERLPolicy/Private/UERLRobotPawn.cpp`
- Create: `engine/Plugins/UERLEngine/Source/UERLPolicy/Private/Tests/Unit/UERLRobotMovementTests.cpp`

### Key Design Details
- `UUERLRobotMovementComponent : UPawnMovementComponent`:
  - `bAutoActivate = true`, `NavMovementProperties.bUseAccelerationForPaths = true`, `NavMovementProperties.bUpdateNavAgentWithOwnersCollision = false`, `NavAgentProps.bCanWalk = true`.
  - Overrides `SetUpdatedComponent`, `GetActorFeetLocation`, `GetSimpleCollisionCylinder`, `GetMaxSpeed`, `IsMovingOnGround`, `RequestPathMove`, `RequestDirectMove`, `StopActiveMovement`, `Activate`, `Deactivate`, `TickComponent`, `EndPlay`.
  - `ComputeLocomotionCommandUE(...)` static helper for direct unit testing of `OrientToMovement` (with `ReverseAngleThreshold` and non-holonomic `bSupportsStrafe == false`), `FaceControllerYaw`, `Manual`, smoothing, and SI conversion.
  - Rejects or warns cleanly if a `Custom` policy is used under `StandardMovement`, guiding to `Manual` mode or `UUERLPhysicalControlComponent`.
  - `EstimateNavPropsFromMesh()` computes neutral-pose radius/height from PhysicsAsset/SkeletalMesh bounds.
- `AUERLRobotPawn : APawn`:
  - `RobotMesh` (`RootComponent`), `RobotMovement` (`UUERLRobotMovementComponent`), `CameraAnchor` (`USceneComponent` with exponential low-pass filtering on location + yaw in `Tick`).
- Tests (`UERLRobotMovementTests.cpp`):
  - Pure locomotion math (3-DOF, 2-DOF non-holonomic, `ReverseAngleThreshold`, `FaceControllerYaw`, `Manual`).
  - Zero-code neutral standing on `AUERLRobotPawn` with `bAutoActivate = true`, `GetActorLocation()` sync, stable `GetActorFeetLocation()` & `GetSimpleCollisionCylinder()`, `CameraAnchor` smoothing.
  - `APawn::AddMovementInput`, `RequestPathMove`, `RequestDirectMove`, and `AAIController` / `UPathFollowingComponent` path move verification.
  - `SwitchBehavior`, `ActuatorStrengthScale` / `EnterRagdoll` / `RecoverFromRagdoll`, `bEnableFallDetection` + `bRagdollOnFall`, `bEnableContactEvents`, `ResetPose` / `SoftReset`, `WorldTimeDilation` / Pause / Async Physics, and closed-loop trace capture via `GetController().SetTraceStepCallback`.

---

## Task 3: `UUERLPhysicalControlComponent`

### Files
- Create: `engine/Plugins/UERLEngine/Source/UERLPolicy/Public/UERLPhysicalControlComponent.h`
- Create: `engine/Plugins/UERLEngine/Source/UERLPolicy/Private/UERLPhysicalControlComponent.cpp`
- Create: `engine/Plugins/UERLEngine/Source/UERLPolicy/Private/Tests/Unit/UERLPhysicalControlTests.cpp`

### Key Design Details
- Lightweight `UActorComponent` for fixed-base or non-Pawn physical actors (`CartPole`, articulated arms, turrets), backed by `FUERLPolicyRuntimeHost`.
- Resolves `TargetMesh` (explicit or owner's matching `USkeletalMeshComponent`), supports `bAutoActivate`, `Activate`/`Deactivate`, `SwitchBehavior`, `ResetPose`/`SoftReset`, UE-unit custom channel setters (`SetChannelValues`, `SetChannelScalar`, `SetChannelVector2D`, `SetChannelVector`), `SetActuatorStrengthScale`, `SetActionBlendWeight`, telemetry, delegates, and C++ `GetController()`.
- Tests (`UERLPhysicalControlTests.cpp`): CartPole 0-channel self-balancing & 1-channel command control, overrun & stale command timeout, strict vs non-strict physics gate, `ResetPose`/`SoftReset`, `SwitchBehavior`, and closed-loop trace hook parity.

---

## Task 4: Legacy Cutover (`UUERLPolicyComponent`, `UUERLPolicyTraceRecorder`), Editor & `BossArena` Migration

### Files
- Delete:
  - `engine/Plugins/UERLEngine/Source/UERLPolicy/Public/UERLPolicyComponent.h`
  - `engine/Plugins/UERLEngine/Source/UERLPolicy/Private/UERLPolicyComponent.cpp`
  - `engine/Plugins/UERLEngine/Source/UERLPolicy/Public/UERLPolicyTraceRecorder.h`
  - `engine/Plugins/UERLEngine/Source/UERLPolicy/Private/UERLPolicyTraceRecorder.cpp`
  - `engine/Plugins/UERLEngine/Source/UERLPolicy/Private/Tests/Unit/UERLPolicyComponentTests.cpp`
  - `engine/Plugins/UERLEngine/Source/UERLPolicy/Private/Tests/Unit/UERLPolicyComponentRuntimeTests.cpp`
  - `engine/Plugins/UERLEngine/Source/UERLPolicy/Private/Tests/Unit/UERLPolicyComponentTierTests.cpp`
  - `engine/Plugins/UERLEngine/Source/UERLPolicy/Private/Tests/Unit/UERLPolicyComponentTestEvents.h`
  - `engine/Plugins/UERLEngine/Source/UERLPolicy/Private/Tests/Unit/UERLPolicyComponentTestFixtures.h`
- Modify (`UERLPolicyEditor`):
  - `UERLPolicyEditorModule.cpp`
  - `UERLPolicyDetailsCustomization.h/.cpp`
  - `UERLPolicyBlueprintValidator.cpp`
  - `UERLPolicyViewportOverlay.cpp`
  - `UERLPolicyEditorTests.cpp`
- Modify (`demos/BossArena` C++ sources so zero broken C++ references remain):
  - `demos/BossArena/Source/BossArena/Public/BossDemo/BossDemoSpiderActor.h`
  - `demos/BossArena/Source/BossArena/Private/BossDemo/BossDemoSpiderActor.cpp`
  - `demos/BossArena/Source/BossArena/Private/BossDemo/BossDemoHUD.cpp`
  - `demos/BossArena/Source/BossArena/Private/BossDemo/BossDemoBuildAssetsCommandlet.cpp`
  - `demos/BossArena/Source/BossArena/Private/Tests/BossDemoTests.cpp`

---

## Task 5: Final Phase 3 Verification Gate

1. `git grep` confirms zero C++ references to `UUERLPolicyComponent`, `UUERLPolicyTraceRecorder`, or `DetachFromComponent` in `engine/` and `demos/`.
2. `scripts/check_arch_boundaries.py --strict` -> 0 violations.
3. `scripts/check_docs.py` -> 0 findings.
4. `pytest tests/python -q` -> 0 failures.
5. `Build.bat UERLHostEditor Win64 Development` -> Succeeded.
6. Headless UE Automation (`UERL.Unit.Robot+UERL.Integration.Robot+UERL.Unit.Policy+UERL.Integration.Policy`) -> 0 failures.
