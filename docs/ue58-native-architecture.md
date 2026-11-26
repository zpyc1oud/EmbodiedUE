# UE 5.8 Native Product Form & Deployment Architecture (Target)

[Project home](../README.md) · [Architecture reference](architecture.md) · [Current deployment guide](deployment.md)

> **Status: Approved Target Architecture (Pre-1.0 Refactor)**  
> This document specifies the approved **Layer 1** UE 5.8 native product form for `UERLEngine`.  
> It is intentionally separated from currently implemented procedures: for commands and classes that run on the current checkout, use [deployment.md](deployment.md) and [architecture.md](architecture.md).

## Contents

- [Product direction and role boundary](#product-direction-and-role-boundary)
- [Target UE 5.8 component and asset architecture](#target-ue-58-component-and-asset-architecture)
- [Engine mechanics and runtime contracts](#engine-mechanics-and-runtime-contracts)
- [Artifact control interface contract](#artifact-control-interface-contract)
- [Details panel reflection specification](#details-panel-reflection-specification)
- [Phased rollout plan](#phased-rollout-plan)
- [Open questions](#open-questions)

## Product direction and role boundary

EmbodiedUE separates **RL authoring/training** from **in-game UE 5.8 consumption**:

- **Training & physics specialists** own Python robot declarations, MDP observation/action plans, Chaos Worker training, parity validation, trace diagnostics, and `.uerlpol` export (`src/uerl/` + `UERLTraining`).
- **UE 5.8 game developers** consume trained policies as native Unreal assets and components (`UERLEngine`) with zero Python runtime dependency, zero RL terminology on primary surfaces, and minimal or zero Blueprint glue.

Core design principles for **Layer 1** (native asset and component ergonomics):

1. **Locomotion-first primary form**: The primary target is mobile physical robots (walking, rough-terrain, and physical vehicle-like robots). Fixed-base mechanisms (such as `CartPole` or articulated arms) use a separate lightweight component so they do not distort the locomotion workflow.
2. **Non-intrusive to standard UE 5.8 workflows**: Game projects keep their standard `APawn`, `AIController`, `NavMesh`, `BehaviorTree`, `StateTree`, Enhanced Input, camera, collision profile, and physics settings.
3. **Zero-intrusion physics (Option A)**: `UERLEngine` supports both Chaos Async Physics and Sync Physics as well as global `WorldTimeDilation`, and never silently mutates the host project's `Config/DefaultEngine.ini`.
4. **UE-native unit and coordinate boundary**: All game-facing Details properties, Blueprint nodes, and delegates use UE-native units (`cm/s`, `deg/s`, `cm`, `deg` with `meta = (Units = ...)`) and UE left-handed Z-up conventions (`+X` forward, `+Y` right, `+Yaw` clockwise from above). SI conversions stay encapsulated at the policy/controller boundary.
5. **Pre-1.0 clean cutover**: Once the replacement foundation and migrated tests pass, legacy `UUERLPolicyComponent`, public `UUERLPolicyTraceRecorder`, and `DetachFromComponent` paths are deleted outright without compatibility shims.

## Target UE 5.8 component and asset architecture

```mermaid
flowchart LR
    subgraph Training["Training Specialists (Python + UERLTraining)"]
        T1["Task / MDP / Robot Semantics"]
        T2["UE Chaos Worker Training"]
        T3[".uerlpol Export (with control_interface)"]
        T1 --> T2 --> T3
    end

    subgraph Runtime["Game Runtime (UERLEngine)"]
        A1["UUERLPolicyAsset (UDataAsset + UAssetDefinition)"]
        C1["UUERLRobotMovementComponent (UPawnMovementComponent)"]
        C2["AUERLRobotPawn (Root = SkeletalMesh + CameraAnchor)"]
        C3["UUERLPhysicalControlComponent (Fixed-base / Non-Pawn)"]
        K1["FUERLPolicyController (GT Queries/NNE <-> PT Chaos SimCallback)"]
        D1["GameplayDebugger Category: UERL (#if WITH_GAMEPLAY_DEBUGGER)"]
        A1 --> C1
        A1 --> C3
        C1 --> C2
        C1 --> K1
        C3 --> K1
        K1 -.-> D1
    end

    subgraph UEWorkflow["Standard UE 5.8 Gameplay Workflows"]
        U1["Enhanced Input / APawn::AddMovementInput"]
        U2["AIController / NavMesh / StateTree / BehaviorTree"]
        U3["SpringArm / Camera / Triggers / Audio / VFX"]
        U1 --> C1
        U2 --> C1
        C2 --> U3
    end

    subgraph Editor["Editor Reflection & Diagnostics (UERLPolicyEditor)"]
        E1["Asset & Component Details Customization"]
        E2["Non-blocking Physics Diagnostics & BP Validation"]
    end

    T3 -->|"Import into Content Browser"| A1
    E1 -.-> A1
    E1 -.-> C1
```

### Target class mapping

| Current baseline | Target UE 5.8 native type | Responsibility & key change |
|---|---|---|
| `UUERLPolicyArtifactAsset` (`UObject`) | `UUERLPolicyAsset` (`UDataAsset` + `UAssetDefinition` + `UAssetImportData`) | Standard Unreal data asset requiring zero `DefaultGame.ini` `PrimaryAssetTypesToScan` setup; carries `.uerlpol` bytes, `TargetMesh`, and editable asset-level defaults |
| `UUERLPolicyComponent` (`UActorComponent`) + `DetachFromComponent` | `UUERLRobotMovementComponent` (`UPawnMovementComponent`) + `AUERLRobotPawn` (`APawn`) | Inherits `UPawnMovementComponent` (which extends `UNavMovementComponent`) so `APawn::GetMovementComponent()`, `AddMovementInput`, and `AIController` navigation work natively; `USkeletalMeshComponent` is the Pawn `RootComponent` |
| *(shared with `UUERLPolicyComponent`)* | `UUERLPhysicalControlComponent` (`UActorComponent`) | Lightweight physical policy driver for fixed-base or non-Pawn assemblies (e.g., arms, turrets, `CartPole`), sharing `FUERLPolicyController` |
| `UUERLPolicyTraceRecorder` + `OnControlStepCompleted` | Removed from public component/Blueprint API; non-reflected C++ hook on `FUERLPolicyController` | Keeps closed-loop `compare-traces` parity regression tests intact under `#if WITH_DEV_AUTOMATION_TESTS \|\| !UE_BUILD_SHIPPING` without polluting game-facing APIs |
| `bShowDebugHUD` + ini-patching viewport banner | Runtime `GameplayDebugger` (`UERL`) + Details inline status | `GameplayDebugger` lives in runtime `UERLPolicy` (`#if WITH_GAMEPLAY_DEBUGGER`) so Development standalone builds can inspect live vectors, rays, contacts, and latency |

## Engine mechanics and runtime contracts

### 1. Actor root, NavMesh bounds, camera stability, and collision profiles

- **No `DetachFromComponent`**: For floating-base mobile robots, the controlled `USkeletalMeshComponent` is the `Pawn`'s `RootComponent` (matching UE's `AWheeledVehiclePawn` pattern). `bClaimOwnerMesh`, manual `OwnerMesh` claiming, and `GetRobotTransform()` are retired; gameplay code uses standard `GetActorLocation()` / `GetActorTransform()`.
- **Root bone vs. PhysicsAsset root validation**: Initialization validates and accounts for any transform offset between skeleton root bone `0` and the PhysicsAsset `RootBodyIndex` so actor world placement matches physical chassis placement.
- **Stable NavMesh feet & cylinder**: Multi-body Chaos physics skeletal meshes fluctuate in `Bounds.BoxExtent` every gait cycle. `UUERLRobotMovementComponent` overrides `GetActorFeetLocation()` (using measured ground clearance or stable chassis offset instead of dynamic bounds) and `GetSimpleCollisionCylinder()`, with `NavMovementProperties.bUpdateNavAgentWithOwnersCollision = false` by default and an explicit **Estimate Nav Props** helper from the neutral standing pose.
- **Filtered camera anchor**: `AUERLRobotPawn` provides a low-pass filtered `CameraAnchor` scene component so `SpringArm` cameras do not transmit high-frequency gait vibration.
- **Preserve authored collision profiles**: Game deployment must **not** overwrite the skeletal mesh's authored Collision Profile with `SetCollisionResponseToAllChannels(ECR_Ignore)`. Training multi-slot collision isolation (`FUERLSlotCollisionProfile::ApplyRobot`) remains restricted to training Workers.

### 2. Gameplay input and AI navigation mapping

UE's `AddMovementInput` (unitless world direction), `RequestPathMove` (acceleration-style input), and `RequestDirectMove` (world-space velocity) carry linear translation without `yaw_rate`. `UUERLRobotMovementComponent` defines the explicit bridge:

- Enables `bUseAccelerationForPaths = true` by default so `UPathFollowingComponent` drives `RequestPathMove` with braking distance, while also clamping `RequestDirectMove` against speed limits as a fallback.
- Exposes `RotationMode`:
  - `OrientToMovement` (default): projects desired world travel onto the robot horizontal frame to produce `forward` (and `lateral` when supported, or zero when `lateral_index` is absent) and computes `yaw_rate` from heading error clamped by `MaxTurnRate`; prioritizes in-place turning beyond `ReverseAngleThreshold`.
  - `FaceControllerYaw`: aligns heading toward `Controller->GetControlRotation()` (player aim or AI `FocalPoint`) while projecting translation into body-frame `forward` + `lateral`.
  - `Manual`: accepts direct Blueprint/StateTree semantic commands or custom channels.

### 3. Physics pipeline (Option A): PT/GT threading, timing stability, and TimeDilation

- **Strict PT/GT thread separation**:
  - **Physics Thread (PT, `Chaos::TSimCallbackObject`)**: accumulates completed solver steps/time, reads PT rigid-body state, and applies both explicit effort torques and revolute position drive targets directly via PT Chaos joint handles (eliminating Game Thread `FConstraintInstance::SetAngularOrientationTarget` GT/PT races under Async Physics).
  - **Game Thread (GT)**: runs ground/terrain ray queries (avoiding UE 5.8 PT scene-query reads of interpolated `GTData` and UObject concurrency hazards), evaluates `ObservationPlan`, and runs `NNERuntimeORT::RunSync`.
  - **Double-buffered exchange**: GT and PT exchange state snapshots and action targets via lock-free/double-buffered SimCallback payloads; under `bTickPhysicsAsync = true`, the 1-control-step async pipeline latency is explicit and documented.
- **Honest physics step-size diagnostics**:
  - In UE 5.8, `UPhysicsSettings` defaults to `bTickPhysicsAsync = false` and `AsyncFixedTimeStepSize = 1/30 s` (`33.33 ms`); when fixed-dt Async Physics is enabled, Chaos skips `bSubstepping`. Running a `5 ms` locomotion policy at `33.33 ms` solver steps will destabilize articulation drives and contacts.
  - The plugin **never silently modifies `Config/DefaultEngine.ini`**. Instead, editor diagnostics classify timing into three tiers:
    1. **Ready**: solver step matches the artifact contract.
    2. **Timing Warning**: mild mismatch (e.g., `1.0x < SolverDt / TrainingPhysicsDt <= 2.0x` and `<= DtMax`) — non-blocking yellow warning.
    3. **Instability Risk**: severe mismatch (`SolverDt > DtMax` or `> 2.0x TrainingPhysicsDt`) — prominent Details banner explaining physical instability risk with an explicit opt-in guidance action (no silent edits) or recommendation to use a policy trained for the target game physics frequency.
  - `Advanced > bStrictPhysicsTimingCheck` (default `false`) remains available for strict parity/verification workflows.
- **`TimeDilation` contract**:
  - **Global `WorldTimeDilation` and World pause**: supported. Control windows advance strictly by completed Chaos `SolverTime`; paused or zero-substep async frames hold current actuator targets without faulting.
  - **Actor `CustomTimeDilation`**: unsupported for physical simulation because UE scales `TickActor` without scaling the Chaos solver; values `!= 1.0` emit a clear warning while keeping control anchored to `SolverTime`.

### 4. Ground and terrain perception via `GroundTraceChannel`

- Replaces manual `InputGroundActors` arrays with `TEnumAsByte<ETraceTypeQuery> GroundTraceChannel` (native Blueprint/Details dropdown that exposes custom project Trace Channels by name and converts via `UEngineTypes::ConvertToCollisionChannel`).
- Unifies all five deployment ground-query paths (`UERLRayGroundInput` deployment binding, `UERLGroundQuery`, `UERLGenericRobotContactListener::TestFootSupportRay`, `UERLPhysicsSnapshot::MeasureUERLWorldStaticClearanceMeters`, and `UERLSkeletalMeshRobotRuntime::ResetToReferencePose`) to query by `GroundTraceChannel` while ignoring the owning robot actor.
- Training Workers continue to use `ExplicitBinding` / Slot collision isolation so parallel training slots cannot cross-talk.

## Artifact control interface contract

To enable zero-code neutral standing, automatic SI ↔ UE unit conversion, `AIController` locomotion bridging, and reflection-driven Details panels without hardcoding robot names or guessing channel names, `.uerlpol` adds a required top-level `control_interface` object (synchronized across Python `src/uerl/policy/artifact.py`, `src/uerl/training/export_contract.py`, and C++ `FUERLPolicyArtifact`):

```json
"control_interface": {
  "kind": "planar_locomotion",
  "coordinate_frame": "ue_left_handed_z_up",
  "channels": [
    {
      "name": "velocity",
      "width": 3,
      "default_values": [0.0, 0.0, 0.0],
      "recommended_min": [-0.5, -0.3, -1.0],
      "recommended_max": [0.5, 0.3, 1.0],
      "units": ["m/s", "m/s", "rad/s"]
    }
  ],
  "locomotion": {
    "channel": "velocity",
    "forward_index": 0,
    "lateral_index": 1,
    "yaw_rate_index": 2
  }
}
```

Contract rules:

- `coordinate_frame` is fixed to `"ue_left_handed_z_up"` (`+X` forward, `+Y` right, `+Yaw` clockwise from above).
- Every `command` channel referenced by `observation_plan` must declare `default_values`, `recommended_min`, `recommended_max`, and per-element `units` (`m/s`, `rad/s`, `m`, `rad`, `scalar`).
- `locomotion.lateral_index` may be `null` to support non-holonomic 2-DOF robots (differential drive or forward/turn-only bipeds).
- `kind: "custom"` supports arbitrary channels including `channels: []` (self-balancing policies with zero external commands). Assigning a `custom` policy to `UUERLRobotMovementComponent` surfaces a clear Details/activation diagnostic directing the user to `Manual` mode or `UUERLPhysicalControlComponent`.
- Perception feature summaries (terrain scan, foot contacts) are derived in C++ from existing `ObservationPlan` and `InputRequirements` rather than duplicated in JSON.

## Details panel reflection specification

### `UUERLPolicyAsset` Details

| Section | Properties / Widgets | Units / Editability | Purpose |
|---|---|---|---|
| **Status Banner** | Readiness / Warning / Instability Risk badge + `Reimport` & `Auto-Match Mesh` buttons | Read-only + actions | Immediate asset health; retains `UAssetImportData` for standard reimport |
| **Overview** | Robot topology summary, control kind, recommended speed bounds, derived perception features | Read-only (`cm/s`, `deg/s`) | Human-readable capability summary without RL jargon |
| **Robot Binding** | `TargetMesh` (`TObjectPtr<USkeletalMesh>`) | Editable | Auto-matched or swapped across topology-identical reskins |
| **Default Locomotion Limits** *(when `planar_locomotion`)* | `DefaultMaxForwardSpeed`, `DefaultMaxStrafeSpeed` *(if `lateral_index != null`)*, `DefaultMaxTurnRate` | Editable (`cm/s`, `deg/s`) | Initialized from `recommended_max`; soft warning if raised above trained range |
| **Default Channel Values** *(when custom channels exist)* | Reflected sliders/fields from `control_interface.channels` | Editable (with unit/range hints) | Code-free default values for custom inputs |
| **Advanced / Technical** *(collapsed)* | Task ID, Robot ID, training `physics_dt` (`ms`), control window (`ms`) | Read-only | Diagnostics for technical artists; **`ArtifactBytes` is hidden** |

### `UUERLRobotMovementComponent` Details

| Category | Properties / Widgets | Units / Visibility | Purpose |
|---|---|---|---|
| **Status Bar** | Readiness banner + PIE controls (`Reset Pose`, `Activate`, `Deactivate`) | Expanded | Checks RootComponent, mesh compatibility, and live state (`Idle`, `Active`, `Fallen`, `Ragdoll`) |
| **Behavior** | `DefaultBehavior`, `bAutoActivate` *(inherited `UActorComponent`)* | Expanded | Drag-and-drop policy slot; `bAutoActivate = true` stands and balances with zero BeginPlay code; runtime `SwitchBehavior(NewAsset, BlendTime)` Blueprint node supports same-topology hot-swap |
| **Locomotion** | `InputMode`, `RotationMode`, `bOverrideSpeedLimits`, `MaxForwardSpeed`, `MaxStrafeSpeed`, `MaxTurnRate`, `CommandSmoothingRate`, `ReverseAngleThreshold`, `NavAgentProps` + `Estimate Nav Props` | Expanded (`cm/s`, `deg/s`, `cm`, `deg`) | Native integration with Enhanced Input, `AIController`, and Recast `NavMesh` |
| **Physics & Ground** | `GroundTraceChannel` (`TEnumAsByte<ETraceTypeQuery>`), `ActuatorStrengthScale` (`0.0–2.0`), `BehaviorBlendTime` (`s`) | Expanded | Channel-based ground perception, muscle stiffness / ragdoll scaling, transition blending |
| **Events (Optional)** | `bEnableFallDetection`, `FallTiltAngle` (`deg`), `MinBodyClearance` (`cm`), `bRagdollOnFall`, `bEnableContactEvents`, `ContactImpactThreshold`, `MonitoredBones` | **Collapsed / off by default** | Opt-in `OnRobotFallen` and `OnFootContactChanged` gameplay delegates (off by default to avoid slope false-positives) |
| **Advanced** | `ActionBlendWeight`, `BlendInTime`, `CommandTimeout`, `bStrictPhysicsTimingCheck` | **Collapsed** | Specialized tuning and strict timing enforcement |

## Phased rollout plan

Phases are ordered so the physics and query foundation lands before retiring `UUERLPolicyComponent`, avoiding rework and keeping automated regression gates green throughout:

| Phase | Scope | Exit criteria |
|---|---|---|
| **Phase 0 (Docs baseline)** | Publish this target architecture specification and align repository routing while keeping operational guides honest to current code | `scripts/check_docs.py` passes with zero broken links or contradictions |
| **Phase 1 (Artifact contract)** | Add `control_interface` to Python export/artifact parsing and C++ `FUERLPolicyArtifact`; introduce `UUERLPolicyAsset` (`UDataAsset` + `UAssetDefinition` + `UAssetImportData`) | Python, C++, and cross-language artifact tests pass |
| **Phase 2 (Physics & query foundation)** | Unify all 5 deployment ground queries + `uerl.ray_ground` onto `GroundTraceChannel`; stop overwriting authored mesh Collision Profiles in deployment; land Chaos PT `TSimCallbackObject` (including PT joint drives) + GT query/NNE double buffering, `WorldTimeDilation`, tiered step diagnostics, and C++ internal Trace hook; keep legacy `UUERLPolicyComponent` temporarily so existing tests stay green | Async Physics, Sync Physics, and `WorldTimeDilation` UE Automation regressions pass |
| **Phase 3 (Layer 1 native components & cutover)** | Implement `UUERLRobotMovementComponent : UPawnMovementComponent` (custom `GetActorFeetLocation` / `GetSimpleCollisionCylinder`, input & rotation bridge), `AUERLRobotPawn` (with `CameraAnchor`), and `UUERLPhysicalControlComponent`; migrate existing component/E2E tests and delete legacy `UUERLPolicyComponent` and public `UUERLPolicyTraceRecorder` | Zero-code neutral standing in PIE; standard `AIController::MoveTo` + `NavMesh` + Enhanced Input verified; closed-loop `compare-traces` parity green |
| **Phase 4 (Reflection UI, debugger & docs cutover)** | Implement Details customizations for `UUERLPolicyAsset` and `UUERLRobotMovementComponent`, runtime `GameplayDebugger` (`UERL`), updated Blueprint compile validator, and rewrite `docs/deployment.md` / `docs/extending.md` to the new APIs | Full zero-code Editor workflow, UE Automation suite, and standalone Win64 packaging verified |

## Open questions

- **OQ-1 (Coexistence with Unreal Animation Systems)**: Physics policy control and `AnimBlueprint` / `ControlRig` are treated as separate driving paradigms in Layer 1. Partial-body coexistence (e.g., RL locomotion on legs + `AnimBlueprint` aiming on upper body via `UPhysicsControlComponent` or custom `AnimNode`) is deferred.
- **OQ-2 (Layer 2 Turnkey Asset Packs & Blueprint-Only Packaging)**: Standardized turnkey robot Prefab packs, named multi-policy libraries (`BehaviorLibrary`), and zero-C++ / zero-Visual-Studio distribution for Blueprint-only game projects are deferred until Layer 1 is solid.
- **OQ-3 (Networked Multiplayer & Physics Prediction)**: Synchronizing policy hidden state (`PreviousAction`, smoothing buffers) under Chaos Networked Physics (Rewind & Resimulation) is deferred to a dedicated networking design.
- **OQ-4 (Training-Side Game Physics Frequency Alignment)**: Shifting default training timesteps toward common game physics frequencies (`60 Hz` / `120 Hz`) or adding solver-timestep domain randomization to eliminate instability under default UE physics settings at the source.
