# UE 5.8 Native Layer 1 — Phase 2: Physics & Ground Query Foundation Implementation Plan

> **For agentic workers:** Execute via `subagent-driven-development` or inline in this isolated worktree. Steps adhere to TDD, exact file/symbol verification, and the Option A non-intrusive UE 5.8 architecture contract.

**Goal:** Deliver the complete **Phase 2: Physics & Ground Query Foundation (Option A)** in `UERLEngine` without breaking existing `UUERLPolicyComponent` / `UUERLPolicyArtifactAsset` functionality or regression tests before Phase 3 cutover.

**Architecture Reference:** [`docs/ue58-native-architecture.md`](../../ue58-native-architecture.md) (Phase 2 section, Sections 1, 3, and 4).

**Working Directory / Branch:** Isolated worktree `e:\EmbodiedUE\.worktrees\ue58-native-phase2` on branch `feat/ue58-native-phase2` (branched from `feat/m2-v01-release` at `1f0fd41`).

---

## Architecture & Invariants (Must Preserve Across All Tasks)

1. **Robot-Agnostic Boundary:** `UERLEngine` must NEVER reference concrete robot names (`PhantomX`, `CartPole`, `Go2`, etc.) or depend on `UERLTraining` (enforced by `scripts/check_arch_boundaries.py --strict`).
2. **Pre-1.0 Cutover Sequencing:** Legacy `UUERLPolicyComponent`, `UUERLPolicyArtifactAsset`, and `UUERLPolicyTraceRecorder` remain compiling and passing throughout Phase 2; deletion happens only in Phase 3 after replacement components land.
3. **Strict Training vs. Deployment Separation:**
   - Training slots (`EUERLTerrainQueryPurpose::TrainingOwned`, `EUERLEnvironmentCollisionScope::SlotIsolated`, `EUERLEnvironmentCollisionScope::SharedWorld` with explicit `TerrainQueryActors`, and `bPreserveAuthoredCollisionProfile == false`) MUST preserve exact multi-slot isolation (`ApplyRobot`, `ApplyRobotBody`, owner actor whitelisting, `ExplicitBinding`).
   - Game deployment (`EUERLTerrainQueryPurpose::DeploymentWorldStatic`, `bPreserveAuthoredCollisionProfile == true`) preserves the skeletal mesh's authored Collision Profile and unifies ground/clearance/support/reset/ray-input queries onto the configured `GroundTraceChannel`.
4. **Chaos PT/GT Thread Split:**
   - Physics Thread (`Chaos::TSimCallbackObject`) owns physics-step drive targets, effort torques/forces, `TorqueScale` updates, and completed solver step/time accumulation (`OnPreSimulate_Internal` + `OnPostSolve_Internal`).
   - Game Thread owns ray/ground traces, `ObservationPlan`, and NNE `RunSync`, exchanging inputs and completed solver clocks via `TSimCallbackObject` double-buffered queues.
5. **Option A Zero-Intrusion Physics & TimeDilation:**
   - Never silently modify host `Config/DefaultEngine.ini`.
   - Support both Async Physics (`bTickPhysicsAsync = true`) and Sync Physics (`bTickPhysicsAsync = false`, with or without `bSubstepping`), plus global `WorldTimeDilation >= 0.0` (including paused World `0.0`).
   - Emit tiered non-blocking warnings (`Ready`, `TimingWarning`, `InstabilityRisk`) unless `bStrictPhysicsTimingCheck = true` is explicitly set; warn on unsupported `CustomTimeDilation != 1.0` while keeping control anchored to `SolverTime`.
6. **UE 5.8 & Toolchain Constraints Verified on This Machine:**
   - Non-Editor `FNamePool` has `WITH_CASE_PRESERVING_NAME == 0`; never compare `FName::ToString()` case-sensitively — always compare static `FName` values.
   - `ETraceTypeQuery::TraceTypeQuery1` maps to `ECC_Visibility` via `UEngineTypes::ConvertToCollisionChannel`; all test floors use `SetCollisionResponseToAllChannels(ECR_Block)`.
   - Windows PowerShell 5.1 does not support `&&`; chain shell commands with `; if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE };`.
   - Run Python via `e:\EmbodiedUE\.venv\Scripts\python.exe` with `$env:PYTHONPATH = "e:\EmbodiedUE\.worktrees\ue58-native-phase2\src"` (never `uv run`, which attempts network downloads in offline mode).
   - Build host Editor target with `"E:\Epic Games\UE_5.8\Engine\Build\BatchFiles\Build.bat" UERLHostEditor Win64 Development "e:\EmbodiedUE\.worktrees\ue58-native-phase2\engine\UERLHost.uproject" -WaitMutex -NoHotReloadFromIDE` (safe alongside an open Unreal Editor Live Coding session).
   - Run UE Automation tests headless with:
     `-unattended -nullrhi -nosound -NoSplash -notraceserver -trace=none -traceautostart=false -ExecCmds="Automation RunTests <Suite>; Quit" -abslog=<log>`

---

## Task 1: Unified `GroundTraceChannel` (All 5 Deployment Sites + `uerl.ray_ground`) & Preserve Authored Collision Profiles

**Objective:** Replace scattered `ECC_WorldStatic` object-type ground traces across all 5 deployment paths with unified channel tracing on a configurable `GroundTraceChannel`, allow `uerl.ray_ground` in deployment with empty `InputGroundActors`, and stop overwriting authored mesh Collision Profiles when `bPreserveAuthoredCollisionProfile` is true.

### Files to Modify
- `engine/Plugins/UERLEngine/Source/UERLProvider/Public/UERLProvider.h`
- `engine/Plugins/UERLEngine/Source/UERLRobot/Private/UERLGroundQuery.h`
- `engine/Plugins/UERLEngine/Source/UERLRobot/Private/UERLGroundQuery.cpp`
- `engine/Plugins/UERLEngine/Source/UERLRobot/Private/UERLRayGroundInput.cpp`
- `engine/Plugins/UERLEngine/Source/UERLRobot/Private/UERLGenericRobotContactListener.h`
- `engine/Plugins/UERLEngine/Source/UERLRobot/Private/UERLGenericRobotContactListener.cpp`
- `engine/Plugins/UERLEngine/Source/UERLRobot/Private/UERLGenericRobotObservationSampler.h`
- `engine/Plugins/UERLEngine/Source/UERLRobot/Private/UERLGenericRobotObservationSampler.cpp`
- `engine/Plugins/UERLEngine/Source/UERLRobot/Private/UERLGenericRobotAssetLoader.cpp`
- `engine/Plugins/UERLEngine/Source/UERLRobot/Private/UERLGenericRobotProvider.cpp`
- `engine/Plugins/UERLEngine/Source/UERLRobot/Public/UERLPhysicsSnapshot.h`
- `engine/Plugins/UERLEngine/Source/UERLRobot/Private/UERLPhysicsSnapshot.cpp`
- `engine/Plugins/UERLEngine/Source/UERLRobot/Public/UERLSkeletalMeshRobotRuntime.h`
- `engine/Plugins/UERLEngine/Source/UERLRobot/Private/UERLSkeletalMeshRobotRuntime.cpp`
- `engine/Plugins/UERLEngine/Source/UERLPolicy/Public/UERLPolicyController.h`
- `engine/Plugins/UERLEngine/Source/UERLPolicy/Private/UERLPolicyController.cpp`
- `engine/Plugins/UERLEngine/Source/UERLPolicy/Public/UERLPolicyComponent.h`
- `engine/Plugins/UERLEngine/Source/UERLPolicy/Private/UERLPolicyComponent.cpp`
- Tests:
  - `engine/Plugins/UERLEngine/Source/UERLRobot/Private/Tests/Unit/UERLGroundQueryTests.cpp`
  - `engine/Plugins/UERLEngine/Source/UERLRobot/Private/Tests/Unit/UERLGenericRobotDriveTests.cpp`
  - `engine/Plugins/UERLEngine/Source/UERLPolicy/Private/Tests/Unit/UERLPolicyComponentTests.cpp` (line 429 expected error string)
  - `engine/Plugins/UERLEngine/Source/UERLPolicy/Private/Tests/Unit/UERLPolicyControllerTests.cpp` (check `static_assert` size guard!)

### Steps (TDD)

- [ ] **Step 1.1 (Red Tests):** Add/stage unit tests first in `UERLGroundQueryTests.cpp` and `UERLGenericRobotDriveTests.cpp`:
  1. In `UERLGroundQueryTests.cpp`, add test `UERL.Unit.Robot.GroundQuery.DeploymentGroundChannelAndRayProvider`:
     - Spawn a **non-`WorldStatic`** floor (`ECC_WorldDynamic`, `ECollisionResponse::ECR_Ignore` on `ECC_WorldStatic`, `ECollisionResponse::ECR_Block` on `ECC_Visibility` and `ECC_GameTraceChannel1`) AND a second actor only blocking `ECC_GameTraceChannel1`.
     - Verify `QueryUERLGroundHit` with `Purpose = EUERLTerrainQueryPurpose::DeploymentWorldStatic` and `GroundTraceChannel = ECC_GameTraceChannel1` hits the non-`WorldStatic` floor even though `PermittedActors` is empty and `ECC_WorldStatic` is ignored.
     - Verify `uerl.ray_ground` bound with `Binding.Slot.TerrainQueryPurpose = EUERLTerrainQueryPurpose::DeploymentWorldStatic`, `Binding.Slot.GroundTraceChannel = ECC_GameTraceChannel1`, and **empty** `SceneBindings["ground"]` succeeds and returns the exact floor height (`1.0m` clearance / `-1.0m` height), while ignoring `Binding.Robot->GetOwner()`.
     - Verify `uerl.ray_ground` bound with `TrainingOwned` and **empty** `SceneBindings["ground"]` still fails loudly.
     - Verify `MeasureUERLWorldStaticClearanceMeters` accepts the custom `ECollisionChannel` (`ECC_GameTraceChannel1`) and measures clearance accurately off the `ECC_WorldDynamic` floor.
  2. In `UERLGenericRobotDriveTests.cpp`, add test `UERL.Integration.Robot.GenericSkeletalMesh.DeploymentPreservesCollisionAndUsesGroundChannel`:
     - Spawn a `WorldDynamic` floor (`ECR_Block` on `ECC_GameTraceChannel1`, `ECR_Ignore` on `ECC_WorldStatic`).
     - Initialize `FUERLSkeletalMeshRobotRuntime` on a claimed mesh whose authored collision profile has `ECC_Visibility = ECR_Overlap`, `ECC_WorldDynamic = ECR_Block`, and custom responses, with `bPreserveAuthoredCollisionProfile = true` and `GroundTraceChannel = ECC_GameTraceChannel1`.
     - Verify after `Initialize`:
       - The mesh retains `ECR_Overlap` on `ECC_Visibility` and `ECR_Block` on `ECC_WorldDynamic` (NOT wiped to `ECR_Ignore` by `ApplyRobot`).
       - `ResetToReferencePose` hits the `ECC_GameTraceChannel1` `WorldDynamic` ground and succeeds.
       - Foot support contact (`EUERLObservationType::Contact`) detects support on the `ECC_GameTraceChannel1` floor.
     - Verify in contrast that a training slot (`bPreserveAuthoredCollisionProfile = false`) still isolates channels (`ECR_Ignore` on unrelated channels).

- [ ] **Step 1.2 (Config & Context Plumbing):**
  1. In `UERLProvider.h` (`FUERLSlotContext`):
     - Add `#include "Engine/EngineTypes.h"` (or ensure `ECollisionChannel` is declared; verify UBT header include cleanly).
     - Add:
       ```cpp
       /** Collision trace channel used when TerrainQueryPurpose is DeploymentWorldStatic. */
       ECollisionChannel GroundTraceChannel = ECC_WorldStatic;
       /** When true (game deployment), do not overwrite the SkeletalMesh authored collision profile. */
       bool bPreserveAuthoredCollisionProfile = false;
       ```
  2. In `UERLSkeletalMeshRobotRuntime.h` (`FUERLSkeletalMeshRobotRuntimeConfig`):
     - Add:
       ```cpp
       ECollisionChannel GroundTraceChannel = ECC_WorldStatic;
       bool bPreserveAuthoredCollisionProfile = true;
       ```
  3. In `UERLPolicyController.h` (`FUERLPolicyControllerConfig`):
     - Add:
       ```cpp
       ECollisionChannel GroundTraceChannel = ECC_WorldStatic;
       bool bPreserveAuthoredCollisionProfile = true;
       ```
     - **Important check:** Inspect `UERLPolicyControllerTests.cpp:176` `static_assert(sizeof(FUERLPolicyControllerConfig) < sizeof(FForbiddenCallerEnumeratedConfig))` — two enum/bool fields (~2-8 bytes) keep `FUERLPolicyControllerConfig` strictly smaller than `FForbiddenCallerEnumeratedConfig` (which carries two `TArray`s). Verify this compiles cleanly!
  4. In `UERLPolicyController.cpp` (`BuildRuntimeConfigFromArtifact`):
     - Copy `OutRuntimeConfig.GroundTraceChannel = Config.GroundTraceChannel;` and `OutRuntimeConfig.bPreserveAuthoredCollisionProfile = Config.bPreserveAuthoredCollisionProfile;`.
  5. In `UERLSkeletalMeshRobotRuntime.cpp` (`Initialize`):
     - Populate `Slot.GroundTraceChannel = Config.GroundTraceChannel;` and `Slot.bPreserveAuthoredCollisionProfile = Config.bPreserveAuthoredCollisionProfile;` (and ensure `ReconfigureInPlace` preserves `Impl->SlotContext` without regressing).
  6. In `UERLPolicyComponent.h` & `.cpp`:
     - Add `UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Policy|Inputs") TEnumAsByte<ETraceTypeQuery> GroundTraceChannel = TraceTypeQuery1;` (`ECC_Visibility`).
     - In `StartPolicy` & `HotSwapPolicy`: convert via `const ECollisionChannel TraceChannel = UEngineTypes::ConvertToCollisionChannel(GroundTraceChannel);`, pass into `Config.GroundTraceChannel = TraceChannel;` and `Config.bPreserveAuthoredCollisionProfile = true;`, and pass `TraceChannel` into `MeasureUERLWorldStaticClearanceMeters`.

- [ ] **Step 1.3 (Unify All 5 Deployment Ground Query Sites):**
  1. **Site 1 (`UERLGroundQuery.h` & `.cpp`):**
     - Add `ECollisionChannel GroundTraceChannel = ECC_WorldStatic;` to `FUERLGroundQueryContext`.
     - In `QueryUERLGroundHit`:
       - Keep `bDeploymentWorldStatic = (Query.Purpose == EUERLTerrainQueryPurpose::DeploymentWorldStatic);`.
       - When `bDeploymentWorldStatic` is true, trace with `World.LineTraceMultiByChannel(*Hits, Start, End, Query.GroundTraceChannel, QueryParams)` (preserving single blocking hit selection / fallback behavior matching existing tests).
       - Keep training paths (`ExplicitBinding`, `TrainingOwned` with `SharedWorld` `ECC_WorldStatic`, or `SlotIsolated` `Query.CollisionProfile.Channel()`) completely unchanged.
       - Update no-hit error message for deployment channel queries cleanly (keep `no permitted WorldStatic ground` check intact for `TrainingOwned` in `FUERLGroundQueryTests.cpp:127`).
  2. **Site 2 (`UERLRayGroundInput.cpp`):**
     - In `FProvider::Bind`:
       - Compute `const bool bDeploymentSlot = (Binding.Slot.TerrainQueryPurpose == EUERLTerrainQueryPurpose::DeploymentWorldStatic);`.
       - Allow binding without failing on empty actors when `bDeploymentSlot && (Actors == nullptr || Actors->IsEmpty())`:
         set `Slot.bUseDeploymentChannel = true;` and `Slot.GroundTraceChannel = Binding.Slot.GroundTraceChannel;`.
       - When `Actors != nullptr && !Actors->IsEmpty()`, set `Slot.bUseDeploymentChannel = false;` and `Slot.Actors = *Actors;` (preserving existing `FUERLConfiguredRayTest` explicit-actor filtering!).
       - When `!bDeploymentSlot && (!Actors || Actors->IsEmpty())`, fail with existing diagnostic error (preserving `FUERLDeclaredInputGameTest` line 57: Wait! Check `FUERLDeclaredInputGameTest` lines 56-57 carefully! Look at `UERLPolicyControllerTests.cpp:36-58`: `Config.TerrainQueryActors.Reset(); TestFalse(TEXT("required ground cannot bind implicitly"), Controller.Initialize(*World, Config, Error));`! **CRITICAL CHECK BEFORE WRITING CODE:** Read `controller_inputs.uerlpol` or `UERLPolicyControllerTests.cpp:36-58`! In `FUERLDeclaredInputGameTest`, `FUERLPolicyController` calls `FUERLSkeletalMeshRobotRuntime` which sets `Slot.TerrainQueryPurpose = DeploymentWorldStatic`! If `controller_inputs.uerlpol` tests that an explicit scene binding cannot bind implicitly OR tests `InputGroundActors`, let's see why `TestFalse(TEXT("required ground cannot bind implicitly"), Controller.Initialize(...))` exists in `UERLPolicyControllerTests.cpp:57`!).
       - **Note for Implementer:** Before finalizing Site 2's fail condition, inspect `UERLPolicyControllerTests.cpp:57` (`AC_UE_...` / `FUERLDeclaredInputGameTest`)! Under the Layer 1 architecture (`docs/ue58-native-architecture.md` §4: *"Replaces manual `InputGroundActors` arrays with `TEnumAsByte<ETraceTypeQuery> GroundTraceChannel`... Unifies all five deployment ground-query paths (`UERLRayGroundInput` deployment binding...)"*), deployment `uerl.ray_ground` MUST work with empty `InputGroundActors` using `GroundTraceChannel`! Therefore `FUERLDeclaredInputGameTest` line 56-57 (which previously asserted the pre-refactor requirement `TerrainQueryActors` cannot be empty in deployment) must be updated to test that deployment `uerl.ray_ground` with empty `TerrainQueryActors` succeeds against `GroundTraceChannel` (or fails when colliding channel has no ground / `GroundTraceChannel` misses), while `TrainingOwned` in `UERLGroundQueryTests.cpp` continues to fail when empty!
     - In `FProvider::Sample`:
       - When `Slot->bUseDeploymentChannel`: set `Query.Purpose = EUERLTerrainQueryPurpose::DeploymentWorldStatic; Query.GroundTraceChannel = Slot->GroundTraceChannel; Query.PermittedActors = nullptr;` and keep `Query.IgnoredActor = Slot->IgnoredActor.Get();` (owning robot actor excluded).
       - Otherwise keep `Query.Purpose = EUERLTerrainQueryPurpose::ExplicitBinding; Query.PermittedActors = &Slot->Actors;`.
  3. **Site 3 (`UERLGenericRobotContactListener.h/.cpp` + `UERLGenericRobotObservationSampler.h/.cpp` + `UERLGenericRobotProvider.cpp`):**
     - Add `ECollisionChannel GroundTraceChannel = ECC_WorldStatic;` to `FUERLRobotObservationSlotView` (`UERLGenericRobotObservationSampler.h`) and populate in `MakeObservationSlotView` + `GroundQueryContext`.
     - Add `ECollisionChannel GroundTraceChannel = ECC_WorldStatic;` to `FSlot` in `UERLGenericRobotProvider.cpp` (populated from `Context.GroundTraceChannel`).
     - Update `TestFootSupportRay`, `IsGenericRobotBodySupportedByTerrain`, `ResolveGenericRobotSlotSupportContacts`, and `SampleGenericRobotSlotPhysicsContacts` to accept `bool bUseChannelTrace` / `(EUERLTerrainQueryPurpose TerrainQueryPurpose = EUERLTerrainQueryPurpose::TrainingOwned, ECollisionChannel GroundTraceChannel = ECC_WorldStatic)`:
       - When `TerrainQueryPurpose == EUERLTerrainQueryPurpose::DeploymentWorldStatic`, run `World.LineTraceSingleByChannel` / `World.LineTraceMultiByChannel` on `GroundTraceChannel` (ignoring `&Owner`).
       - Otherwise keep `bSharedWorld ? ECC_WorldStatic ObjectType : CollisionProfile.Channel()`.
     - Update both `SamplePhysicsContacts` call paths in `UERLGenericRobotProvider.cpp` (both sequential and `ParallelFor` paths!).
  4. **Site 4 (`UERLPhysicsSnapshot.h` & `.cpp` + `UERLPolicyComponentTests.cpp`):**
     - Add defaulted `ECollisionChannel GroundTraceChannel = ECC_WorldStatic` to `MeasureUERLWorldStaticClearanceMeters`.
     - Replace `World.LineTraceSingleByObjectType(..., FCollisionObjectQueryParams(ECC_WorldStatic), ...)` with `World.LineTraceSingleByChannel(Hit, TraceStart, TraceEnd, GroundTraceChannel, QueryParams)`.
     - Update the miss error string to `TEXT("no ground under the robot to measure start clearance")` AND update `AddExpectedError(...)` in `UERLPolicyComponentTests.cpp:429` to match `"no ground under the robot to measure start clearance"`.
  5. **Site 5 (`UERLSkeletalMeshRobotRuntime.cpp`):**
     - In `ResetToReferencePose` (around line 705), replace `LineTraceSingleByObjectType(..., FCollisionObjectQueryParams(ECC_WorldStatic), ...)` with `LineTraceSingleByChannel(GroundHit, TraceStart, TraceEnd, Impl->SlotContext.GroundTraceChannel, QueryParams)`.

- [ ] **Step 1.4 (Preserve Authored Collision Profile in `UERLGenericRobotAssetLoader.cpp`):**
  - Update `FUERLGenericRobotAssetLoader.cpp` (`SpawnGenericRobotSlots`):
    - At line 316:
      ```cpp
      if (!Context.bPreserveAuthoredCollisionProfile)
      {
          Context.CollisionProfile.ApplyRobot(*Component);
          Component->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
      }
      else if (Component->GetCollisionEnabled() != ECollisionEnabled::QueryAndPhysics)
      {
          Component->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
      }
      ```
    - At line 396 (body loop):
      ```cpp
      FBodyInstance* Body = Component->GetBodyInstance(BodyName);
      if (!Body)
      {
          OutError = FString::Printf(
              TEXT("generic Robot body '%s' has no runtime body instance for Slot %d"),
              *BodyName.ToString(), Context.SlotId);
          DestroyGenericRobotSpawnedSlots(OutSlots);
          return false;
      }
      if (Context.bPreserveAuthoredCollisionProfile)
      {
          if (Body->GetPhysicsActorHandle() == nullptr)
          {
              OutError = FString::Printf(
                  TEXT("generic Robot body '%s' has no initialized physics actor for Slot %d"),
                  *BodyName.ToString(), Context.SlotId);
              DestroyGenericRobotSpawnedSlots(OutSlots);
              return false;
          }
      }
      else if (!Context.CollisionProfile.ApplyRobotBody(*Body))
      {
          OutError = FString::Printf(
              TEXT("generic Robot body '%s' has no initialized physics actor for Slot %d"),
              *BodyName.ToString(), Context.SlotId);
          DestroyGenericRobotSpawnedSlots(OutSlots);
          return false;
      }
      ```
    - Note: Keep `ClaimedCollisionProfile` / `ClaimedCollisionEnabled` restore logic intact when `!bOwnsActor`.

- [ ] **Step 1.5 (Build & Verify Task 1):**
  - Build `UERLHostEditor` (`Build.bat ... -WaitMutex -NoHotReloadFromIDE`).
  - Run `UERL.Unit.Robot.GroundQuery`, `UERL.Integration.Robot.GenericSkeletalMesh`, `UERL.Integration.Policy.DeclaredInputs`, and `UERL.Integration.Policy.Component.MeasuredStartClearance`.
  - Commit on `feat/ue58-native-phase2`.

---

## Task 2: Chaos PT `TSimCallbackObject` (PT Joint Drives + Effort + PT->GT Clock Double Buffering)

**Objective:** Move revolute angular position drive configuration & target updates (`SetAngularDrivePositionTarget`, stiffness/damping/maxTorque, enable flags) onto the Physics Thread inside `FUERLGenericRobotSolverStepCommands` (`Chaos::TSimCallbackObject`) alongside effort actuators, add PT->GT double-buffered completed solver clock outputs (`ESimCallbackOptions::Presimulate | ESimCallbackOptions::PostSolve`), and eliminate GT/PT `FConstraintInstance` races under Async Physics (`bTickPhysicsAsync = true`).

### Files to Modify
- `engine/Plugins/UERLEngine/Source/UERLProvider/Public/UERLProvider.h`
- `engine/Plugins/UERLEngine/Source/UERLRobot/Private/UERLGenericRobotCommandApplier.h`
- `engine/Plugins/UERLEngine/Source/UERLRobot/Private/UERLGenericRobotCommandApplier.cpp`
- `engine/Plugins/UERLEngine/Source/UERLRobot/Private/UERLGenericRobotProvider.cpp`
- `engine/Plugins/UERLEngine/Source/UERLRobot/Public/UERLSkeletalMeshRobotRuntime.h`
- `engine/Plugins/UERLEngine/Source/UERLRobot/Private/UERLSkeletalMeshRobotRuntime.cpp`
- `engine/Plugins/UERLEngine/Source/UERLPolicy/Private/UERLPolicyComponent.cpp` (`RefreshSolverBaseline()` consistency)
- Tests: `engine/Plugins/UERLEngine/Source/UERLRobot/Private/Tests/Unit/UERLGenericRobotDriveTests.cpp`

### Steps (TDD)

- [ ] **Step 2.1 (Red Tests):** In `UERLGenericRobotDriveTests.cpp`, add tests covering Async Physics & Sync Physics PT drives:
  1. `UERL.Integration.Robot.GenericDrive.AsyncAndSyncPhysicsThreadDrives`:
     - Under **both** `bTickPhysicsAsync = false` (sync substeps `0.005s`, `MaxSubsteps = 7`) and `bTickPhysicsAsync = true` (`AsyncFixedTimeStepSize = 0.005f` and `0.016667f`), initialize `FUERLSkeletalMeshRobotRuntime` on PhantomX (which uses revolute position drives with `bSolverStepCommands = true`), advance physics frames while:
       - Applying idle targets, then shifting thigh targets by `+0.5 rad` -> verify finite state and measurable joint motion toward target under both modes.
       - Setting `TorqueScale = 0.0f` (free ragdoll) -> verify drive releases without crash/NaN, then restore `TorqueScale = 1.0f`.
       - Running multiple short GT frames in Async mode where no PT step completes (`dt = 0.001s` when `AsyncFixedTimeStepSize = 0.020s`) -> verify `ReadCompletedSolverClock` stays monotonic and does not fault or invent progress, then advances when physics completes.
       - Calling `Reset()` / destroying world mid-run -> verify clean `Unregister()` with zero dangling callback crashes.

- [ ] **Step 2.2 (Add Optional Clock Read Method on `IUERLRobot`):**
  - Wait: check module dependencies first (`UERLRobot` -> `UERLProvider`). Does `UERLProvider` know about `FUERLSolverClockSnapshot` (which is defined in `UERLRobot/Public/UERLPhysicsSnapshot.h`)? **NO** — `UERLProvider` cannot depend on `UERLRobot`!
  - Therefore define primitive outputs on `IUERLRobot` in `UERLProvider.h` so zero reverse module dependency is added:
    ```cpp
    /** Read the PT->GT double-buffered completed solver clock when backed by a solver callback. */
    virtual bool ReadSolverStepClock(int32& OutCompletedSteps, double& OutSolverTime, double& OutLastDt) const
    {
        (void)OutCompletedSteps;
        (void)OutSolverTime;
        (void)OutLastDt;
        return false;
    }
    ```
    Then `FUERLSkeletalMeshRobotRuntime::ReadCompletedSolverClock` converts those primitives into `FUERLSolverClockSnapshot`.

- [ ] **Step 2.3 (Upgrade `FUERLGenericRobotSolverStepCommands` in `UERLGenericRobotCommandApplier.h/.cpp`):**
  1. Add includes:
     ```cpp
     #include "PhysicsProxy/JointConstraintProxy.h"
     #include "Chaos/PBDJointConstraintData.h"
     ```
     (Verified in `E:\Epic Games\UE_5.8\Engine\Source\Runtime\Experimental\Chaos\Public\PhysicsProxy\JointConstraintProxy.h` and `Chaos/JointProperties.inl`.)
  2. Define `FSolverStepDriveActuator` & `FSolverStepOutput`:
     ```cpp
     struct FSolverStepDriveActuator
     {
         Chaos::FJointConstraintPhysicsProxy* JointProxy = nullptr;
         EUERLJointCoordinate Coordinate = EUERLJointCoordinate::None;
         bool bTwist = false;
         double Stiffness = 0.0;
         double Damping = 0.0;
         double EffortLimit = 0.0;
         int32 TargetIndex = INDEX_NONE;
     };

     struct FSolverStepInput : public Chaos::FSimCallbackInput
     {
         TArray<FSolverStepActuator> Actuators;
         TArray<FSolverStepDriveActuator> DriveActuators;
         TArray<float> Targets;
         float TorqueScale = 1.0f;
         bool bActuatorsUpdated = false;
         bool bTorqueScaleUpdated = false;

         void Reset()
         {
             Actuators.Reset();
             DriveActuators.Reset();
             Targets.Reset();
             TorqueScale = 1.0f;
             bActuatorsUpdated = false;
             bTorqueScaleUpdated = false;
         }
     };

     struct FSolverStepOutput : public Chaos::FSimCallbackOutput
     {
         int32 CompletedSteps = 0;
         double SolverTime = 0.0;
         double LastDt = 0.0;

         void Reset()
         {
             CompletedSteps = 0;
             SolverTime = 0.0;
             LastDt = 0.0;
         }
     };
     ```
     - Note on extracting `JointProxy` safely on GT inside `BuildActuators`:
       ```cpp
       const FPhysicsConstraintHandle& HandleRef = Constraint->ConstraintHandle;
       Chaos::FJointConstraintPhysicsProxy* JointProxy = nullptr;
       if (HandleRef.IsValid() && HandleRef.Constraint->IsType(Chaos::EConstraintType::JointConstraintType))
       {
           Chaos::FJointConstraint* JointConstraint = static_cast<Chaos::FJointConstraint*>(HandleRef.Constraint);
           JointProxy = JointConstraint ? JointConstraint->GetProxy<Chaos::FJointConstraintPhysicsProxy>() : nullptr;
       }
       ```
       Fail with a descriptive `OutError` if any revolute drive actuator lacks a valid `JointProxy`.
       - Also add a small GT helper or parameter tracking whether only targets changed (`bActuatorsUpdated` / `bTorqueScaleUpdated`) so steady ticks only re-apply changed target orientations, while actuator/scale updates force a PT drive-parameter sync!
  3. Update `FSolverStepCallback`:
     ```cpp
     class FSolverStepCallback final
         : public Chaos::TSimCallbackObject<
             FSolverStepInput,
             FSolverStepOutput,
             Chaos::ESimCallbackOptions::Presimulate | Chaos::ESimCallbackOptions::PostSolve>
     ```
     - In `OnPreSimulate_Internal()`:
       - Pull `GetConsumerInput_Internal()` if available:
         - Copy `Targets` always.
         - If `Input->bActuatorsUpdated`: copy `EffortActuators` (`Input->Actuators`), `DriveActuators` (`Input->DriveActuators`), reset `LastAppliedDriveTargets` to NaNs (`DriveActuators.Num()`), set `bDriveParamsDirty = true`.
         - If `Input->bTorqueScaleUpdated` or `!FMath::IsNearlyEqual(TorqueScale, Input->TorqueScale)`: update `TorqueScale = Input->TorqueScale; bDriveParamsDirty = true;` and reset `LastAppliedDriveTargets` to NaNs.
       - Apply PT drives BEFORE effort actuators:
         - For each `Drive` in `DriveActuators`:
           - Guard `if (!Drive.JointProxy || !Drive.JointProxy->GetHandle()) { continue; }`
           - Get PT API: `auto* JointPT = Drive.JointProxy->GetPhysicsThreadAPI();`
           - If `!JointPT`, continue.
           - If `bDriveParamsDirty`:
             - Match `ConfigureGenericRobotRevoluteAngularDrive` + `PhysInterface_Chaos::UpdateAngularDrive_AssumesLocked` **bit-for-bit**:
               - Always `JointPT->SetAngularSLerpPositionDriveEnabled(false); JointPT->SetAngularSLerpVelocityDriveEnabled(false);`
               - If `TorqueScale <= 0.0f`:
                 - `JointPT->SetAngularTwistPositionDriveEnabled(false); JointPT->SetAngularSwingPositionDriveEnabled(false);`
                 - `JointPT->SetAngularTwistVelocityDriveEnabled(false); JointPT->SetAngularSwingVelocityDriveEnabled(false);`
                 - `JointPT->SetAngularDriveForceMode(Chaos::EJointForceMode::Force);`
                 - `JointPT->SetAngularDriveStiffness(Chaos::FVec3(0.0f)); JointPT->SetAngularDriveDamping(Chaos::FVec3(0.0f)); JointPT->SetAngularDriveMaxTorque(Chaos::FVec3(0.0f));`
               - Else:
                 - `JointPT->SetAngularTwistPositionDriveEnabled(Drive.bTwist); JointPT->SetAngularSwingPositionDriveEnabled(!Drive.bTwist);`
                 - `JointPT->SetAngularTwistVelocityDriveEnabled(Drive.bTwist); JointPT->SetAngularSwingVelocityDriveEnabled(!Drive.bTwist);`
                 - `JointPT->SetAngularDriveForceMode(Chaos::EJointForceMode::Force);`
                 - Convert gains using `Chaos::ConstraintSettings::AngularDriveStiffnessScale()` and `Chaos::ConstraintSettings::AngularDriveDampingScale()` identically to `ConfigureGenericRobotRevoluteAngularDrive` (multiplying back by `StiffnessScale` / `DampingScale` as `UpdateAngularDrive_AssumesLocked` does: when `TorqueScale == 1.0f`, `(float)(Drive.Stiffness * 10000.0)`? Wait: check float rounding parity carefully — in `ConfigureGenericRobotRevoluteAngularDrive`: `float GainGT = float(Stiffness * 10000.0 / StiffnessScale)`, then Chaos stores `StiffnessScale * FVec3(GainGT)`! Replicate the exact two-step float conversion so sync/training numeric parity is preserved, or verify against `UERLGenericRobotDriveTests`!).
           - If `TorqueScale > 0.0f && Targets.IsValidIndex(Drive.TargetIndex)`:
             - Read `const float Target = Targets[Drive.TargetIndex];`
             - Compare against `LastAppliedDriveTargets[DriveIdx]` (if finite & equal and not `bDriveParamsDirty`, skip redundant write!).
             - Otherwise `LastAppliedDriveTargets[DriveIdx] = Target;` and call `JointPT->SetAngularDrivePositionTarget(Chaos::FRotation3(FQuat(GenericJointCoordinateAxis(Drive.Coordinate), Target)));`.
         - Clear `bDriveParamsDirty = false;` after the loop!
       - If `TorqueScale > 0.0f`, iterate `EffortActuators` and call `ApplySolverStepActuator`.
     - In `OnPostSolve_Internal()`:
       - Read `const double StepDt = static_cast<double>(GetDeltaTime_Internal());`
       - Increment `CompletedSteps_Internal += 1; AccumulatedSolverTime_Internal += (FMath::IsFinite(StepDt) && StepDt > 0.0 ? StepDt : 0.0);`
       - Write `FSolverStepOutput& Output = GetProducerOutputData_Internal(); Output.CompletedSteps = CompletedSteps_Internal; Output.SolverTime = AccumulatedSolverTime_Internal; Output.LastDt = StepDt;`.
  4. On GT (`FUERLGenericRobotSolverStepCommands::ReadCompletedClock`):
     - Drain `while (Chaos::TSimCallbackOutputHandle<FSolverStepOutput> Output = Impl->Callback->PopOutputData_External())` into `Impl->CachedCompletedSteps`, `Impl->CachedSolverTime`, `Impl->CachedLastDt` (and maintain `Impl->bHasCompletedOutput`).
     - Wait: verify `PopOutputData_External()` lifetime vs World teardown: guard `if (!Impl || !Impl->Callback || !Impl->World.IsValid()) { return false; }`.
     - Initialize `CompletedSteps = 0, SolverTime = 0.0, LastDt = 0.0` at registration; before the first PT step finishes, `ReadCompletedClock` returns `true` with `{0, 0.0, 0.0}` so `RearmPolicyLoop()` and `TickComponent` zero-step async ticks behave consistently!
     - Expose `bool HasActiveCallback() const` on `FUERLGenericRobotSolverStepCommands`.
  5. **Important UE Check (`FUERLGenericRobotSolverStepCommands::BuildActuators`):**
     - Handle BOTH `IsGenericRobotDriveActuator(Actuator)` (populate `OutDriveActuators`) AND effort actuators (populate `OutEffortActuators`) instead of skipping drives!
     - In `Register` & `UpdateActuators`, register `FSolverStepCallback` whenever `!Actuators.IsEmpty()` (either drive or effort actuators exist!).

- [ ] **Step 2.4 (Wire Provider, Runtime, and Component Baseline):**
  1. In `UERLGenericRobotProvider.cpp`:
     - Update `SpawnIntoSlots` (line 252): `if (bSolverStepCommands && !Actuators.IsEmpty())` -> always create and register `Slot.SolverStepCommands` so revolute drives ALSO run on PT!
     - Update `ApplyCommands` (lines 294-305):
       ```cpp
       if (Slot.SolverStepCommands && Slot.SolverStepCommands->HasActiveCallback())
       {
           Slot.SolverStepCommands->PublishTargets(Slot.Targets, CurrentTorqueScale);
       }
       else if (!ApplyGenericRobotActuatorForces(MakeCommandSlotView(Slot), Topology, Actuators, OutError, CurrentTorqueScale))
       {
           return false;
       }
       ```
       Wait — double-check immediate first-frame GT torque behavior if ANY existing test calls `ApplyCommands` AND reads forces or expects initial drive orientation synchronously before ticking! Check `UERLGenericRobotDriveTests` and `UERLProductEffortTests` and `UERLPhysicalJointTests`:
       - Remember `FUERLGenericRobotProvider` constructor gets `bSolverStepCommands == true` in `FUERLSkeletalMeshRobotRuntime` (`UERLSkeletalMeshRobotRuntime.cpp:126`), whereas training Workers (`Session`) set `bSolverStepCommands = false`!
       - Check if any `FUERLSkeletalMeshRobotRuntime` test inspects `Constraint->ProfileInstance.AngularDrive.OrientationTarget` synchronously without ticking, OR checks body motion after `World->Tick`! During `SpawnIntoSlots` -> `Initialize`, `ConfigureGenericRobotRevoluteAngularDrives` runs once cleanly during setup; then once simulation starts (`ApplyCommands` / `SetTorqueScale` / `ReconfigureInPlace`), if `Slot.SolverStepCommands` is active:
         - In `SetTorqueScale`: update `Slot.SolverStepCommands->SetTorqueScale(CurrentTorqueScale)` without calling `ConfigureGenericRobotRevoluteAngularDrives` on GT (to avoid GT/PT race!).
         - In `ReconfigureInPlace`: update `Slot.SolverStepCommands->UpdateActuators(...)` cleanly.
     - Implement `ReadSolverStepClock` on `FUERLGenericRobot`:
       ```cpp
       virtual bool ReadSolverStepClock(int32& OutCompletedSteps, double& OutSolverTime, double& OutLastDt) const override
       {
           if (Slots.IsEmpty() || !Slots[0].SolverStepCommands || !Slots[0].SolverStepCommands->HasActiveCallback())
           {
               return false;
           }
           return Slots[0].SolverStepCommands->ReadCompletedClock(OutCompletedSteps, OutSolverTime, OutLastDt);
       }
       ```
  2. In `UERLSkeletalMeshRobotRuntime.cpp` (`Initialize` line 317 & `ReadCompletedSolverClock` line 359):
     - In `ReadCompletedSolverClock`:
       Try `Impl->Robot->ReadSolverStepClock(OutClock.Frame, OutClock.SolverTime, OutClock.LastDt)` first! Fall back to `ReadUERLSolverClock` only if `Impl->Robot` is null or has no active solver-step callback (e.g. `bSolverStepCommands = false`).
     - In `Initialize` line 317: read `Impl->LastSampledSolverFrame` via `ReadCompletedSolverClock` so it uses the same clock source.
  3. In `UERLPolicyComponent.cpp` (`RefreshSolverBaseline` line 591):
     - When `Controller.IsInitialized()`, call `Controller.ReadCompletedSolverClock(Clock, Error)` instead of raw `ReadUERLSolverClock`, so `LastSolverFrame` and `LastSolverTime` match `TickComponent`'s `Controller.ReadCompletedSolverClock` epoch!

- [ ] **Step 2.5 (Build & Verify Task 2):**
  - Build `UERLHostEditor`.
  - Run `UERL.Integration.Robot.GenericDrive`, `UERL.Integration.Robot.GenericSkeletalMesh`, `UERL.Unit.Robot.PhysicalJoint`, `UERL.Integration.Policy.Component` to verify zero sync/async regressions and new PT Async+Sync drive tests pass!
  - Check **Async Physics 120Hz GT / 30Hz PT** zero-step GT frames specifically.
  - Commit on `feat/ue58-native-phase2`.

---

## Task 3: Option A Tiered Physics Diagnostics & `WorldTimeDilation` Contract

**Objective:** Capture `AsyncFixedTimeStepSize` in `FUERLPhysicsSnapshot`, upgrade `UERLPolicyPhysicsGate` to Option A tiered evaluation (`Ready`, `TimingWarning`, `InstabilityRisk`, `Unsupported`) supporting Async Physics, Sync Physics (substepped or non-substepped), and `WorldTimeDilation >= 0.0`, keep `bStrictPhysicsTimingCheck` (default `false`) opt-in, handle `WorldTimeDilation` / pause + warn on `CustomTimeDilation != 1.0` in `UUERLPolicyComponent`, and align `UERLPolicyEditorChecks` / `UERLPolicyViewportOverlay` with non-intrusive tiered reporting.

### Files to Modify
- `engine/Plugins/UERLEngine/Source/UERLRobot/Public/UERLPhysicsSnapshot.h`
- `engine/Plugins/UERLEngine/Source/UERLRobot/Private/UERLPhysicsSnapshot.cpp`
- `engine/Plugins/UERLEngine/Source/UERLPolicy/Public/UERLPolicyPhysicsGate.h`
- `engine/Plugins/UERLEngine/Source/UERLPolicy/Private/UERLPolicyPhysicsGate.cpp`
- `engine/Plugins/UERLEngine/Source/UERLPolicy/Public/UERLPolicyComponent.h`
- `engine/Plugins/UERLEngine/Source/UERLPolicy/Private/UERLPolicyComponent.cpp`
- `engine/Plugins/UERLEngine/Source/UERLPolicyEditor/Private/UERLPolicyEditorChecks.h`
- `engine/Plugins/UERLEngine/Source/UERLPolicyEditor/Private/UERLPolicyEditorChecks.cpp`
- `engine/Plugins/UERLEngine/Source/UERLPolicyEditor/Private/UERLPolicyViewportOverlay.cpp`
- `engine/Plugins/UERLEngine/Source/UERLPolicyEditor/Private/UERLPolicyDetailsCustomization.cpp`
- Tests:
  - `engine/Plugins/UERLEngine/Source/UERLPolicy/Private/Tests/Unit/UERLPolicyPhysicsGateTests.cpp`
  - `engine/Plugins/UERLEngine/Source/UERLPolicy/Private/Tests/Unit/UERLPolicyComponentTests.cpp`
  - `engine/Plugins/UERLEngine/Source/UERLPolicyEditor/Private/UERLPolicyEditorTests.cpp`

### Steps (TDD)

- [ ] **Step 3.1 (Red Tests):**
  1. Update/expand `UERLPolicyPhysicsGateTests.cpp`:
     - Keep/adapt baseline coverage AND test all Option A behaviors explicitly:
       - `Ready`: Sync substepping matching `physics_dt`, AND Async Physics (`bTickPhysicsAsync = true`, `AsyncFixedTimeStepSize = 0.005`), returning `bPassed = true`, `Tier = Ready`, `Warnings.IsEmpty()`.
       - `TimingWarning`: Sync `bSubstepping = false` with `MaxPhysicsDeltaTime = 0.008` (`1.6x * 0.005 <= DtMax`) or Async `AsyncFixedTimeStepSize = 0.008`, or insufficient `MaxSubsteps` (`MaxSubsteps = 6` for `35ms/5ms`), or `OwnerTimeDilation != 1.0`:
         - Non-strict (`bStrictPhysicsTimingCheck = false`): `bPassed = true`, `Tier = TimingWarning`, issue present in `Warnings`.
         - Strict (`bStrictPhysicsTimingCheck = true`): `bPassed = false`, promoted into `Failures`.
       - `InstabilityRisk`: Default UE5.8 `bTickPhysicsAsync = true` + `AsyncFixedTimeStepSize = 1/30` (`33.33ms` vs `5ms`), OR `bSubstepping = false` + `MaxPhysicsDeltaTime = 1/30`:
         - Non-strict (`false`): `bPassed = true`, `Tier = InstabilityRisk`, issue in `Warnings`.
         - Strict (`true`): `bPassed = false`, issue promoted into `Failures`.
       - `WorldTimeDilation`: `0.0` (paused), `0.5` (slow-mo), `2.0` (fast-forward) ALL produce `Tier = Ready`, `bPassed = true` (even in strict mode!) whenever step sizes match! Negative or NaN `WorldTimeDilation` is `Unsupported` (`bPassed = false`).
       - `Unsupported`: Missing/non-Chaos solver, invalid artifact timing (`PhysicsDt <= 0`, `DecimationMax < DecimationMin`), non-positive effective step dt -> `bPassed = false` in BOTH non-strict and strict modes.
       - Preserve float boundary check (`35ms / 5ms` with `7` substeps passes as `Ready` without needing an 8th substep).
       - Read-only snapshot invariant preserved.
  2. In `UERLPolicyComponentTests.cpp`, add runtime integration tests:
     - `UERL.Integration.Policy.Component.WorldTimeDilationAndPauseAndAsync`:
       - **Slow-motion (`WorldTimeDilation = 0.25f`)**: `WorldSettings->SetTimeDilation(0.25f)` under both Sync and Async settings -> component starts cleanly, control step rate/observation timing follows `SolverTime`, finite outputs, ZERO false faults or `OnPolicyFault`.
       - **Paused World (`World->GetWorldSettings()->SetPauserPlayerState` or `SetTimeDilation(0.0f)`)**: component holds actuator targets across zero-progress ticks without faulting, and resumes cleanly when unpaused.
       - **CustomTimeDilation (`Host->CustomTimeDilation = 0.5f`)**: starts and ticks using `SolverTime` (no crash/fault) and emits clear warning log (verified via `AddExpectedError` or log expectation / gate warning).
       - **Async Physics non-strict start (`bTickPhysicsAsync = true`, `AsyncFixedTimeStepSize = 0.005f` and `1/30f`)**: `StartPolicy()` succeeds with `bStrictPhysicsTimingCheck = false`, runs `TickComponent` cleanly without faulting; with `bStrictPhysicsTimingCheck = true` on `1/30f`, `StartPolicy()` fails as expected with `InstabilityRisk`.

- [ ] **Step 3.2 (Extend `FUERLPhysicsSnapshot`):**
  - In `UERLPhysicsSnapshot.h/.cpp`:
    - Add `double AsyncFixedTimeStepSize = 0.0;` to `FUERLPhysicsSnapshot`.
    - Populate `OutSnapshot.AsyncFixedTimeStepSize = static_cast<double>(Settings->AsyncFixedTimeStepSize);` in `ReadUERLPhysicsSnapshot`.

- [ ] **Step 3.3 (Upgrade `UERLPolicyPhysicsGate.h/.cpp`):**
  - Add:
    ```cpp
    enum class EUERLPhysicsCompatibilityTier : uint8
    {
        Ready,
        TimingWarning,
        InstabilityRisk,
        Unsupported,
    };
    ```
  - On `FUERLPhysicsGateReport`:
    - Keep `bool bPassed = true;`, `TArray<FUERLPhysicsGateItem> Failures;`, `TArray<FUERLPhysicsGateItem> Diagnostics;`.
    - Add `EUERLPhysicsCompatibilityTier Tier = EUERLPhysicsCompatibilityTier::Ready;`, `double EffectiveSolverDt = 0.0;`, `TArray<FUERLPhysicsGateItem> Warnings;`.
    - Add `const FUERLPhysicsGateItem* FindWarning(FName Item) const;` + `static const TCHAR* TierToString(EUERLPhysicsCompatibilityTier InTier);`.
    - Update `ToString()` to format `Tier`, `Failures`, `Warnings`, and `Diagnostics`.
  - Update signature:
    ```cpp
    UERLPOLICY_API FUERLPhysicsGateReport CheckDeployPhysicsRequirements(
        const FUERLPhysicsSnapshot& Snapshot,
        const FUERLPolicyArtifactTiming& Timing,
        bool bStrictPhysicsTimingCheck = false);
    ```
  - Implement tiered logic cleanly:
    - Validate `Timing.PhysicsDt`, `Timing.DecimationMin/Max`, `Snapshot.bHasSolver && SolverPath == "Chaos"`, `WorldTimeDilation` (`IsFinite && >= 0.0`) -> any violation is `Unsupported` (`bPassed = false`).
    - Compute `Report.EffectiveSolverDt`:
      - If `Snapshot.bTickPhysicsAsync`: `Snapshot.AsyncFixedTimeStepSize` (note: Chaos ignores `bSubstepping` when fixed-dt Async Physics is enabled).
      - Else if `Snapshot.bSubstepping`: `Snapshot.MaxSubstepDeltaTime`.
      - Else: `Snapshot.MaxPhysicsDeltaTime`.
      - If `!IsFinite(EffectiveSolverDt) || EffectiveSolverDt <= 0.0` -> `Unsupported` (`bPassed = false`).
    - Evaluate timing stability tier (worst tier wins):
      - `SolverRatio = EffectiveSolverDt / Timing.PhysicsDt`.
      - If `bTimingRangeValid && EffectiveSolverDt > Timing.PhysicsDt + GateTolerance`:
        - If `EffectiveSolverDt > Timing.DtMax() + GateTolerance || SolverRatio > 2.0 + GateTolerance` -> escalate to `InstabilityRisk` (`Item = "solver_step_dt"`).
        - Else (`1.0x < SolverRatio <= 2.0x` and `<= DtMax`) -> escalate to `TimingWarning` (`Item = "solver_step_dt"`).
      - If `!Snapshot.bTickPhysicsAsync && Snapshot.bSubstepping`:
        - Check `MaxSubsteps` capacity (`RequiredRatio = Timing.DtMax() / Snapshot.MaxSubstepDeltaTime`, `RequiredSubsteps = Max(2, CeilToInt(RequiredRatio - BoundaryTolerance(RequiredRatio)))`):
          - If `Snapshot.MaxSubsteps < 0` or `Snapshot.MaxSubsteps < RequiredSubsteps` -> escalate to `TimingWarning` (`Item = "MaxSubsteps"`).
      - Check `MinPhysicsDeltaTime`:
        - If `!IsFinite || < 0.0` -> `Unsupported`.
        - Else if `Snapshot.MinPhysicsDeltaTime > Timing.DtMin() + GateTolerance` -> escalate to `TimingWarning` (`Item = "MinPhysicsDeltaTime"`).
      - Check `OwnerTimeDilation`:
        - If `Snapshot.bOwnerTimeDilationKnown && (!IsFinite(OwnerTimeDilation) || !IsNearlyEqual(OwnerTimeDilation, 1.0, GateTolerance))` -> escalate to `TimingWarning` (`Item = "owner_time_dilation"` explaining UE scales `TickActor` without scaling Chaos solver, keeping control anchored to `SolverTime`).
      - Include `EffectiveSolverDt`, `WorldTimeDilation`, `MaxPhysicsDeltaTime`, `gravity_z` in `Diagnostics`.
    - Strictness finalization:
      - `Unsupported` always adds to `Failures` and sets `bPassed = false`.
      - Timing warning/risk items stay in `Warnings` with `bPassed = true` when `bStrictPhysicsTimingCheck == false`, and are also copied/moved to `Failures` with `bPassed = false` when `bStrictPhysicsTimingCheck == true`!
      - Never treat `bTickPhysicsAsync = true`, `bSubsteppingAsync = true`, or `WorldTimeDilation != 1.0` (>= 0) as an automatic failure!

- [ ] **Step 3.4 (Update `UUERLPolicyComponent`):**
  - Add `UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Policy", meta = (AdvancedDisplay)) bool bStrictPhysicsTimingCheck = false;`.
  - In `StartPolicy` & `HotSwapPolicy`:
    - Call `CheckDeployPhysicsRequirements(Snapshot, ..., bStrictPhysicsTimingCheck)`.
    - If `!Gate.bPassed`, fail as before (`StartFailure(Gate.ToString(), true)` / `LastError = Gate.ToString()`).
    - If `Gate.bPassed && !Gate.Warnings.IsEmpty()`, `UE_LOG(LogUERLPolicy, Warning, TEXT("[UERLPolicyComponent] %s"), *Gate.ToString());` (also broadcast `OnPhysicsBaselineMismatch`? **Check existing tests!** Read `UERLPolicyComponentTests.cpp` for `OnPhysicsBaselineMismatch` first so non-strict start doesn't surprise any listener that binds `OnPhysicsBaselineMismatch` expecting failure only! If tests expect `OnPhysicsBaselineMismatch` only on mismatch failure, log warning cleanly without failing).
    - Warn once on `StartPolicy` / runtime change if `GetOwner() && !FMath::IsNearlyEqual(GetOwner()->CustomTimeDilation, 1.0f, 1.0e-5f)`.
  - In `TickComponent`:
    - Check `World->IsPaused()` or `Clock.Frame <= LastSolverFrame` or `PhysicsSeconds <= 0.0`: return cleanly without faulting, holding current actuator targets!
    - Note on `AccumulatedGameSeconds`: keep exact `AC_UE_INT_COMPONENT_009` behavior (`TickComponent(0.030f)` when paused accumulates game time so game-only overrun fires once on resume), while checking whether `WorldTimeDilation` causes any issue: in real UE `UWorld::Tick`, `DeltaTime` passed into `TickComponent` ALREADY has `WorldTimeDilation` multiplied (`0.0f` when `WorldTimeDilation == 0.0f`, `0.25 * RealDt` when `0.25x`), so `AccumulatedGameSeconds` and `AccumulatedPhysicsSeconds` stay aligned under Sync AND Async!
    - When `bTickPhysicsAsync == true` and Async dt is fixed at e.g. `1/30s = 33.3ms`, verify `TickComponent` accumulates cleanly and handles frames where `Clock.Frame` does not advance cleanly!

- [ ] **Step 3.5 (Update Editor Checks & Viewport Overlay):**
  - In `UERLPolicyEditorChecks.h/.cpp`:
    - Update `CollectArtifactAssets` helper to scan BOTH `UUERLPolicyAsset` and `UUERLPolicyArtifactAsset` (so `CollectArtifactIssues`, `CollectDeployPhysicsIssues`, and `ApplyRecommendedDeployPhysicsSettings` cover both!).
    - In `CollectDeployPhysicsIssues`: populate `Snapshot.AsyncFixedTimeStepSize = Settings->AsyncFixedTimeStepSize;` and evaluate `CheckDeployPhysicsRequirements(Snapshot, Parsed.Timing(), /*bStrictPhysicsTimingCheck=*/true)` ONLY for classifying `Warnings`/`Tier` in editor diagnostics, reporting `EUERLPhysicsCompatibilityTier` cleanly on `FUERLProjectCheckIssue`:
      - Add `EUERLPhysicsCompatibilityTier PhysicsTier = EUERLPhysicsCompatibilityTier::Ready;` (or `bool bBlocking`) on `FUERLProjectCheckIssue` so Details/ViewportOverlay can differentiate `TimingWarning` vs `InstabilityRisk` vs `Unsupported`!
      - For non-`Ready` assets, emit message containing tier label (`TimingWarning` / `InstabilityRisk` / `Unsupported`) AND keep actionable guidance referencing `[/Script/Engine.PhysicsSettings]` (`bTickPhysicsAsync`, `AsyncFixedTimeStepSize`, `bSubstepping`, `MaxSubstepDeltaTime`, `MaxSubsteps`) so `AC_UE_EDITOR_CHECK_020` passes cleanly and explains risk honestly without saying Async Physics is broken/disallowed.
      - Never call `ApplyRecommendedDeployPhysicsSettings` automatically — only from explicit user button click!
  - Update `UERLPolicyViewportOverlay.cpp`, `UERLPolicyDetailsCustomization.cpp`, and `UERLPolicyEditorTests.cpp` if needed so colors/labels distinguish `TimingWarning` (yellow, non-blocking) vs `InstabilityRisk` / error, and verify `AC_UE_EDITOR_CHECK_011` and `AC_UE_EDITOR_CHECK_020`.

- [ ] **Step 3.6 (Build & Verify Task 3):**
  - Build `UERLHostEditor`.
  - Run `UERL.Unit.Policy.PhysicsGate`, `UERL.Integration.Policy.Component`, and `UERL.Unit.Policy.Editor`.
  - Commit on `feat/ue58-native-phase2`.

---

## Task 4: Non-Reflected C++ Internal Trace Hook on `FUERLPolicyController`

**Objective:** Add a lightweight, non-`UPROPERTY` / non-`BlueprintAssignable` C++ trace probe callback on `FUERLPolicyController` under `#if WITH_DEV_AUTOMATION_TESTS || !UE_BUILD_SHIPPING` so closed-loop `compare-traces` regression testing remains decoupled from public gameplay components/delegates ahead of Phase 3's deletion of `UUERLPolicyTraceRecorder` & `OnControlStepCompleted`.

### Files to Modify
- `engine/Plugins/UERLEngine/Source/UERLPolicy/Public/UERLPolicyController.h`
- `engine/Plugins/UERLEngine/Source/UERLPolicy/Private/UERLPolicyController.cpp`
- Tests: `engine/Plugins/UERLEngine/Source/UERLPolicy/Private/Tests/Unit/UERLPolicyControllerTests.cpp`

### Steps (TDD)

- [ ] **Step 4.1 (Red Test):** In `UERLPolicyControllerTests.cpp`, add `UERL.Unit.Policy.Controller.InternalTraceHook`:
  - Verify `FUERLPolicyController` initially has `HasTraceStepCallback() == false`.
  - Step once with `bCaptureDiagnostics = false` and no callback -> verify `LastPreviousAction()` and `LastCommands()` remain empty (zero allocation fast path).
  - Bind a `SetTraceStepCallback(...)` lambda recording snapshots, run `Reset()`, then execute a bootstrap step (`bBootstrap = true`) followed by two normal steps (`bBootstrap = false`):
    - Verify 3 snapshots captured in order with accurate `bBootstrap` flags (`true, false, false`), `ObservationDtSeconds`, `LastSolverStepSeconds`, `EpisodeElapsedSeconds`, and non-negative `InferenceTimeMs`.
    - Verify on bootstrap step `Trace.PreviousAction` is all zeros, while on step 1 `Trace.PreviousAction` equals step 0 `Trace.Action` **before** `PreviousAction` was overwritten at the end of step 0!
    - Verify `Trace.RawState`, `Trace.Observation`, `Trace.Action`, `Trace.ActuatorTargets`, and `*Trace.Commands` match the controller's buffers and supplied commands.
  - Call `SetTraceStepCallback(nullptr)` and verify `HasTraceStepCallback() == false` and another `Step(..., bCaptureDiagnostics = false)` invokes nothing and keeps `LastPreviousAction()` empty.

- [ ] **Step 4.2 (Implement Hook on `FUERLPolicyController`):**
  1. In `UERLPolicyController.h` under `#if WITH_DEV_AUTOMATION_TESTS || !UE_BUILD_SHIPPING`:
     ```cpp
     /** Aligned control-step snapshot emitted to C++ internal trace probes only (not reflected to Blueprint). */
     struct UERLPOLICY_API FUERLPolicyStepTrace
     {
         double ObservationDtSeconds = 0.0;
         double LastSolverStepSeconds = 0.0;
         double EpisodeElapsedSeconds = 0.0;
         double InferenceTimeMs = 0.0;
         bool bBootstrap = false;
         TConstArrayView<float> RawState;
         TConstArrayView<float> Observation;
         TConstArrayView<float> PreviousAction;
         TConstArrayView<float> Action;
         TConstArrayView<float> ActuatorTargets;
         const TMap<FName, TArray<float>>* Commands = nullptr;
     };
     ```
     And inside `FUERLPolicyController` (`public:` under `#if WITH_DEV_AUTOMATION_TESTS || !UE_BUILD_SHIPPING`):
     ```cpp
     using FTraceStepCallback = TFunction<void(const FUERLPolicyStepTrace&)>;
     void SetTraceStepCallback(FTraceStepCallback InCallback);
     bool HasTraceStepCallback() const { return static_cast<bool>(TraceStepCallback); }
     ```
     And private member:
     ```cpp
     #if WITH_DEV_AUTOMATION_TESTS || !UE_BUILD_SHIPPING
         FTraceStepCallback TraceStepCallback;
     #endif
     ```
  2. In `UERLPolicyController.cpp`:
     - Implement `SetTraceStepCallback`: `TraceStepCallback = MoveTemp(InCallback);`.
     - In `Step(...)`:
       - Compute `bool bNeedStepCommands = bCaptureDiagnostics;`
       - `#if WITH_DEV_AUTOMATION_TESTS || !UE_BUILD_SHIPPING`: `bNeedStepCommands = bNeedStepCommands || static_cast<bool>(TraceStepCallback);`
       - Pass `bNeedStepCommands` to `EvaluatePipeline(...)` so `StepCommands` is populated whenever either diagnostics OR `TraceStepCallback` is active (zero overhead when neither is active!).
       - Invoke `TraceStepCallback` right after `Robot.ApplyActuatorTargets(*TargetsToApply, OutError)` succeeds and **before** `ActivePipeline.PreviousAction = ActivePipeline.Action;` overwrites `PreviousAction`:
         ```cpp
         #if WITH_DEV_AUTOMATION_TESTS || !UE_BUILD_SHIPPING
             if (TraceStepCallback)
             {
                 FUERLPolicyStepTrace Trace;
                 Trace.ObservationDtSeconds = Timing.ObservationDtSeconds;
                 Trace.LastSolverStepSeconds = Timing.LastSolverStepSeconds;
                 Trace.EpisodeElapsedSeconds = EpisodeElapsedSeconds;
                 Trace.InferenceTimeMs = StepInferenceMs;
                 Trace.bBootstrap = bBootstrap;
                 Trace.RawState = ActivePipeline.RawState;
                 Trace.Observation = ActivePipeline.Observation;
                 Trace.PreviousAction = ActivePipeline.PreviousAction;
                 Trace.Action = ActivePipeline.Action;
                 Trace.ActuatorTargets = *TargetsToApply;
                 Trace.Commands = &StepCommands;
                 TraceStepCallback(Trace);
             }
         #endif
         ```
       - Notice `Reset()` preserves `TraceStepCallback`; `Shutdown()` clears `TraceStepCallback` (or leaves explicit unbind — wait: `Shutdown()` resets session state, so let's keep explicit `SetTraceStepCallback(nullptr)` vs resetting in `Shutdown()`? Actually resetting `TraceStepCallback = nullptr;` on `Shutdown()` prevents stale lambdas capturing dead host pointers across re-init, while `Reset()` keeps it bound across episode resets!). Test both!

- [ ] **Step 4.3 (Build & Verify Task 4):**
  - Build `UERLHostEditor`.
  - Run `UERL.Unit.Policy.Controller` and `UERL.Integration.Policy`.
  - Commit on `feat/ue58-native-phase2`.

---

## Final Phase 2 Full Verification Gate (After Task 4)

Before reporting Phase 2 complete, run **all** of the following on `e:\EmbodiedUE\.worktrees\ue58-native-phase2` and record exact counts/outputs:

1. **Architecture boundary check:**
   ```powershell
   $wt = "e:\EmbodiedUE\.worktrees\ue58-native-phase2"
   $env:PYTHONPATH = "$wt\src"
   & "e:\EmbodiedUE\.venv\Scripts\python.exe" "$wt\scripts\check_arch_boundaries.py" --strict
   ```
   Expected: `[PASS] Checked 6 boundary rules; 0 violation(s).`
2. **Documentation consistency check:**
   ```powershell
   & "e:\EmbodiedUE\.venv\Scripts\python.exe" "$wt\scripts\check_docs.py"
   ```
   Expected: `0 findings`.
3. **Python full suite (zero regression):**
   ```powershell
   & "e:\EmbodiedUE\.venv\Scripts\pytest.exe" "$wt\tests" -q
   ```
   (Run with `$env:PYTHONPATH = "$wt\src"`.)
4. **UE 5.8 Editor build:**
   ```powershell
   & "E:\Epic Games\UE_5.8\Engine\Build\BatchFiles\Build.bat" UERLHostEditor Win64 Development "$wt\engine\UERLHost.uproject" -WaitMutex -NoHotReloadFromIDE
   ```
5. **UE 5.8 Automation suites (headless, serialized to avoid Unreal Trace Server locks):**
   Run:
   - `UERL.Unit.Robot.GroundQuery`
   - `UERL.Unit.Robot`
   - `UERL.Integration.Robot`
   - `UERL.Unit.Policy`
   - `UERL.Integration.Policy`
   Via:
   ```powershell
   & "E:\Epic Games\UE_5.8\Engine\Binaries\Win64\UnrealEditor-Cmd.exe" "$wt\engine\UERLHost.uproject" -unattended -nullrhi -nosound -NoSplash -notraceserver -trace=none -traceautostart=false -ExecCmds="Automation RunTests <Suite>; Quit" -abslog="$wt\.tmp_ue_phase2.log"
   ```
   Confirm `Test Completed. Result={Success}` for all tests, 0 failures, and remove any temporary `.tmp_ue_phase2.log` afterward.
