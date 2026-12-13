# Game deployment

[Project home](../README.md) · [UE 5.8 native architecture](ue58-native-architecture.md) · [Architecture reference](architecture.md)

## Contents

- [Try the bundled PhantomX](#try-the-bundled-phantomx)
- [In-game policy deployment](#in-game-deployment-guide)
- [Validate a static-ground policy deployment](#policy-deployment-validation)

## Try the bundled PhantomX

The UE 5.8 sample runs without Python or the `UERLTraining` plugin.

1. Extract `UERLEngine.zip` into `<YourUE58Project>/Plugins/`. The archive includes the `UERLEngine/` directory, so the descriptor should be at `Plugins/UERLEngine/UERLEngine.uplugin`.
2. Enable `UERLEngine`. In [game physics settings](#in-game-deployment-guide-game-physics-settings), set the async fixed timestep to `0.005 s` or enable substepping with `MaxSubstepDeltaTime = 0.005` and `MaxSubsteps >= 7`.
3. In the Content Browser, enable **Show Plugin Content**, open `/UERLEngine/Maps/L_UERLQuickStart`, and press **Play** to run `DA_PhantomX_FlatWalk`.

<a id="in-game-deployment-guide"></a>

<a id="in-game-deployment-guide-in-game-policy-deployment"></a>
## In-game policy deployment

Use a trained robot controller directly in your Unreal Engine 5.8 game with zero Python runtime dependency.
Game code drives standard UE 5.8 Pawn movement (`APawn::AddMovementInput`, Enhanced Input, `AIController::MoveTo`, `NavMesh`) or semantic Blueprint channels; `UERLEngine` executes the trained ONNX policy via `NNERuntimeORT` and applies physical Chaos joint drives in native C++.

Core runtime types in `UERLEngine`:

- **`UUERLPolicyAsset` (`UDataAsset`)**: Native UE asset imported from `.uerlpol`, storing the compiled payload, validated `TargetMesh`, UE-unit locomotion defaults (`cm/s`, `deg/s`), and custom channel defaults.
- **`AUERLRobotPawn` (`APawn`)**: Ready-to-use physical robot Pawn whose `RootComponent` is the simulating `USkeletalMeshComponent` (`RobotMesh`), paired with `UUERLRobotMovementComponent` and a low-pass filtered `CameraAnchor`.
- **`UUERLRobotMovementComponent` (`UPawnMovementComponent`)**: Bridges standard UE movement and `AIController` navigation into trained locomotion commands (`OrientToMovement`, `FaceControllerYaw`, or `Manual`), with stable NavMesh feet/cylinder bounds, `SwitchBehavior`, `EnterRagdoll` / `RecoverFromRagdoll`, and zero-code neutral standing (`bAutoActivate = true`).
- **`UUERLPhysicalControlComponent` (`UActorComponent`)**: Lightweight physical policy driver for fixed-base or non-Pawn assemblies (e.g., `CartPole`, articulated arms, turrets) sharing the exact same Chaos PT/GT runtime core.

<a id="in-game-deployment-guide-before-you-deploy"></a>
### Before you deploy

Prepare a trained Run, matching robot assets, and a target UE 5.8 project.
First [evaluate the policy](training.md#phantomx-robust-training-evaluation) against the commands and conditions you intend to use.
Keep a version-controlled backup of the target project before running `uerl deploy`.

Follow this sequence:

1. Install `UERLEngine` into the target project (non-invasive: plugin + uproject enablement only) and inspect readiness with `--check`.
2. Build the target Editor and import `.uerlpol` into a `UUERLPolicyAsset`.
3. Run behavior verification (`Run Behavior Check` or `Open Behavior Preview`) independently of `TargetMesh` binding.
4. Choose your integration entry point: place `AUERLRobotPawn` for an autonomous physical Pawn, or add `UUERLPhysicalControlComponent` for a local/attached mechanism on an existing Actor/`ACharacter`.
5. Optionally review and apply project-wide physics timing (`--apply-physics --dry-run` or **Review & Apply Physics Settings...**).
6. Cook and test the packaged game.

<a id="in-game-deployment-guide-prepare-a-target-project"></a>
### Prepare a target project

Deployment uses three explicit steps (**Install** / **Diagnose** / **Modify**) and **never silently edits `Config/DefaultEngine.ini` or creates C++ `Source/` files by default**:

Run from the repository root in PowerShell to install and enable `UERLEngine`:

```powershell
uv run uerl deploy --project '<target-project-directory>' --demo phantomx
```

This command copies `UERLEngine` and enables `UERLEngine` and `NNERuntimeORT` (without requiring `UERLTraining` or `ProceduralMeshComponent`).
With `--demo phantomx`, it copies the mesh, Skeleton, and PhysicsAsset to `/Game/Robots/PhantomX/`.
Existing C++ files and `Config/DefaultEngine.ini` are left untouched.
Use `--force` to overwrite an existing plugin/demo copy.

Diagnose project readiness and preview any recommended INI diff read-only without launching UE:

```powershell
uv run uerl deploy --project '<target-project-directory>' --check
uv run uerl deploy --project '<target-project-directory>' --check --strict-physics
uv run uerl deploy --project '<target-project-directory>' --check --task UERL-PhantomX-Walk-v0 --artifact latest
```

By default `--check` treats UE Async/default physics timing mismatches as warnings so existing games keep working; pass `--strict-physics` to fail when Chaos settings differ from the policy's trained `physics_dt`.

When you explicitly want `Config/DefaultEngine.ini` updated for strict physics parity or want a minimal C++ Game Target scaffolded for a Blueprint-only project, preview first with `--dry-run`, then apply:

```powershell
uv run uerl deploy --project '<target-project-directory>' --apply-physics --dry-run
uv run uerl deploy --project '<target-project-directory>' --apply-physics
uv run uerl deploy --project '<target-project-directory>' --init-cpp-target --dry-run
uv run uerl deploy --project '<target-project-directory>' --init-cpp-target
```

<a id="in-game-deployment-guide-import-an-artifact"></a>
### Import an artifact

Drag and drop any `.uerlpol` file into the Content Browser to create a `UUERLPolicyAsset`.
`UUERLPolicyArtifactFactory` automatically scans `/UERLEngine` and `/Game` for a unique topology-compatible `USkeletalMesh` via `ValidateCandidateMesh` (failing closed with a notification on zero or ambiguous matches) and records the source path in standard `UAssetImportData` for one-click reimport.

You can also import headlessly via `uerl deploy --import`:

```powershell
uv run uerl deploy --project '<target-project-directory>' --task UERL-PhantomX-Walk-v0 --artifact latest
uv run uerl deploy --project '<target-project-directory>' --task UERL-PhantomX-Walk-v0 --artifact latest --import
```

For a custom engine installation, supply `--host-profile '<path-to-host.toml>'` or `--ue-executable '<UE-root>\Engine\Binaries\Win64\UnrealEditor-Cmd.exe'`.
The generated command invokes `-run=UERLPolicyImport`:

```powershell
& '<UE-root>\Engine\Binaries\Win64\UnrealEditor-Cmd.exe' '<target-project-directory>\<Project>.uproject' `
  -run=UERLPolicyImport `
  '-artifact=<RunDir>\exported\<task>.uerlpol' `
  -asset=/Game/UERLEngine/Policies/<PolicyName> `
  -robotmesh=/Game/Robots/PhantomX/SK_PhantomX `
  -unattended -nop4
```

Pass `--replace-existing` (`-replaceexisting`) to update an existing `UUERLPolicyAsset` in place.
The packaged game reads only the cooked `UUERLPolicyAsset`; no loose `.uerlpol` file is needed at runtime.

To distribute precompiled Editor & static Game plugin packages:

```powershell
uv run python scripts/package_plugin.py --output '<output-directory>' --zip
```

Standalone Win64 game packaging on an installed UE 5.8 engine requires a C++ Game Target (`Tools -> New C++ Class` or `uerl deploy --project <dir> --init-cpp-target`):

```powershell
uv run uerl deploy --project '<target-project-directory>' --init-cpp-target
```

<a id="in-game-deployment-guide-artifact-and-mesh-contract"></a>
### Artifact and mesh contract

`UERLEngine` ships self-contained sample content under `/UERLEngine/` (zero `/Game/` dependencies, enforced by `scripts/check_arch_boundaries.py --strict`):

```text
/UERLEngine/Samples/PhantomX/SK_PhantomX
/UERLEngine/Samples/PhantomX/SK_PhantomX_Skeleton
/UERLEngine/Samples/PhantomX/PA_PhantomX
/UERLEngine/Samples/PhantomX/DA_PhantomX_FlatWalk
```

Every `.uerlpol` embeds a top-level `control_interface` declaration (`planar_locomotion` or `custom`, UE left-handed Z-up coordinate frame, channel defaults, recommended bounds, and SI units).
On import, `UUERLPolicyAsset` derives `Overview`, populates UE-unit locomotion defaults (`cm/s`, `deg/s`), and converts custom channel defaults into UE units (`cm`, `cm/s`, `deg`, `deg/s`, `scalar`).
Save and cook validation (`IsDataValid`) reject missing bytes or topology-mismatched `TargetMesh` assets.

All five deployment ground-query paths (`uerl.ray_ground`, terrain scan, foot-support rays, startup ground clearance, and `ResetPose`) trace against **`GroundTraceChannel`** (`TEnumAsByte<ETraceTypeQuery>`, default `Visibility`) while ignoring the owning robot Actor.
No manual `InputGroundActors` actor list is required.
Authored SkeletalMesh Collision Profiles are preserved on deployment (never overwritten with `ECR_Ignore`).

<a id="in-game-deployment-guide-game-physics-settings"></a>
### Game physics settings

`UERLEngine` uses strict Physics Thread (PT, `Chaos::TSimCallbackObject`) / Game Thread (GT) separation and supports both **Async Physics** (`bTickPhysicsAsync = true`) and **Synchronous Physics** (`bTickPhysicsAsync = false`, with substepping), as well as global **`WorldTimeDilation`** and world pause.
Actor `CustomTimeDilation != 1.0` emits a warning because Chaos advances on global `SolverTime`.

The plugin **never silently mutates `Config/DefaultEngine.ini`**.
Instead, Editor diagnostics and runtime startup classify solver timing into four tiers:

- **`Ready`**: Solver step matches the policy's trained `physics_dt` and control window (`[DtMin, DtMax]`).
- **`TimingWarning`**: Mild mismatch (`1.0x < SolverDt / TrainingPhysicsDt <= 2.0x` and `<= DtMax`) — non-blocking warning.
- **`InstabilityRisk`**: Severe mismatch (e.g., default UE `AsyncFixedTimeStepSize = 1/30 s` with a `5 ms` locomotion policy) — runs in non-strict mode with a prominent Editor advisory; fails activation only when **`Advanced > bStrictPhysicsTimingCheck = true`**.
- **`Unsupported`**: Missing Chaos solver or invalid physics settings.

For strict training/deployment parity on a `5 ms` policy, use either Async Physics (`bTickPhysicsAsync=True`, `AsyncFixedTimeStepSize=0.005`) or Synchronous Substepping (preview first via `uv run uerl deploy --project '<target-project-directory>' --apply-physics --dry-run` or click **Review & Apply Physics Settings...** in Details / Viewport overlay to inspect the project-wide INI diff before confirming):

```ini
[/Script/Engine.PhysicsSettings]
bTickPhysicsAsync=False
bSubstepping=True
bSubsteppingAsync=False
MaxSubstepDeltaTime=0.005
MaxSubsteps=7
MaxPhysicsDeltaTime=0.033333
```

<a id="in-game-deployment-guide-editor-project-checks"></a>
### Editor project checks, Details panels, and GameplayDebugger

Run project diagnostics or behavior verification any time from the Editor console (or **Tools > EmbodiedUE (UERL)**):

```text
UERL.CheckProject
UERL.VerifyPolicy /UERLEngine/Samples/PhantomX/DA_PhantomX_FlatWalk
UERL.PreviewPolicy /UERLEngine/Samples/PhantomX/DA_PhantomX_FlatWalk
```

| Check | Meaning |
|---|---|
| Runtime | `NNERuntimeORT` must be enabled so ONNX policy inference can initialize. |
| Packaging | A Blueprint-only project without prebuilt UnrealGame binaries needs a C++ Game Target. |
| Artifact | Every `UUERLPolicyAsset` must have valid `.uerlpol` bytes and a topology-matching `TargetMesh`. |
| DeployPhysics | Reports `TimingWarning` / `InstabilityRisk` / `Unsupported` timing advisories against project `UPhysicsSettings`. |

Editor & runtime diagnostic tooling included in `UERLEngine`:

- **Reflection-driven Details (`FUERLPolicyAssetDetails`, `FUERLRobotMovementComponentDetails`, `FUERLPhysicalControlComponentDetails`)**: Separates **Binding**, **Project Physics**, and **Behavior Verification** status (so `TargetMesh` binding never implies behavioral pass), tracks verification staleness across policy byte / mesh / `PhysicsAsset` / `UPhysicsSettings` changes with `delta vs prev` comparison, hides raw `ArtifactBytes`, surfaces host conflict diagnostics (`[CONFLICT]`), and provides **Auto-Match TargetMesh**, **Reimport .uerlpol**, **Run Behavior Check**, **Open Behavior Preview**, **Estimate Nav Props**, opt-in **Review & Apply Physics Settings...**, and PIE controls (`Activate`, `Deactivate`, `Reset Pose`, `Ragdoll`, `Recover`).
- **Live 3D Policy Behavior Preview tab (`UERLPolicyBehaviorPreview`)**: Isolated `FAdvancedPreviewScene` viewport (with Play/Pause, Restart, individual `Stand` / `Forward` / `Turn` / `Stop` phase triggers, **Run & Record Check**, telemetry bar, yellow target-velocity arrow, green actual-velocity arrow, and cyan feet marker).
- **Viewport preflight overlay**: Appears in the Level Viewport only when the active map contains a `UUERLRobotMovementComponent` or `UUERLPhysicalControlComponent` with a failing prerequisite or host conflict.
- **Blueprint compile-time validator**: Checks `UUERLRobotMovementComponent` / `UUERLPhysicalControlComponent` host compatibility (`ACharacter` conflicts, non-`USkeletalMeshComponent` roots, mismatched `TargetMesh`) and literal channel names/widths on `SetChannelScalar`, `SetChannelVector2D`, `SetChannelVector`, `SetChannelValues`, `SetCustomChannelScalar`, and `SetCustomChannelValues`.
- **Runtime `GameplayDebugger` (`UERL`)**: Press `'` (Apostrophe) in PIE or Development standalone builds to inspect live robot state, active task/robot ID, `Target:` vs `Actual:` speed (`cm/s`), tilt (`deg`), body clearance (`cm`), active contacts, inference latency (`ms`), control window timing, feet anchor marker, yellow commanded velocity arrow, and green actual planar velocity arrow.

<a id="in-game-deployment-guide-choosing-an-entry-point"></a>
### Choosing an integration entry point

`UERLEngine` separates full-body Pawn locomotion from local/attached mechanism control:

| Scenario | Component / Actor | Host requirements & behavior |
|---|---|---|
| Autonomous physical robot Pawn (locomotion, AI/NavMesh, player input) | **`AUERLRobotPawn`** (or a Pawn with a `USkeletalMeshComponent` root + **`UUERLRobotMovementComponent`**) | `RobotMesh` is the `RootComponent`; Chaos physics drives full-body balance & travel (`AddMovementInput`, `AAIController::MoveToLocation`, `RequestPathMove`). **Cannot** be added to `ACharacter` or coexist with `UCharacterMovementComponent`. |
| Attached/local physical mechanism on an existing Actor or `ACharacter` (arm, tail, props, fixed-base rig) | **`UUERLPhysicalControlComponent`** | Targets a dedicated `USkeletalMeshComponent` via `TargetMesh` while the host Actor keeps its existing capsule/movement component. Avoid pointing a floating-base policy at `ACharacter`'s primary `Mesh`. |

<a id="in-game-deployment-guide-place-the-demonstration-blueprint"></a>
### Place and drive a robot Pawn

1. Create a Blueprint subclass of `AUERLRobotPawn` (or place `AUERLRobotPawn` directly in a map above a blocking surface on `GroundTraceChannel`).
2. Assign `RobotMesh`'s SkeletalMesh (e.g., `/UERLEngine/Samples/PhantomX/SK_PhantomX`).
3. On `RobotMovement` (`UUERLRobotMovementComponent`), assign `DefaultBehavior` (e.g., `/UERLEngine/Samples/PhantomX/DA_PhantomX_FlatWalk`) and click **Estimate Nav Props** if using Recast `NavMesh`.
4. Press Play — with `bAutoActivate = true`, the robot automatically stands and balances using the policy's declared neutral command defaults with **zero BeginPlay code**.

Drive the Pawn using standard UE 5.8 workflows:

- **Player / Enhanced Input**: Call `APawn::AddMovementInput(WorldDirection, ScaleValue)` — `UUERLRobotMovementComponent` maps world travel into robot-frame forward, lateral (when supported), and yaw-rate commands according to `RotationMode` (`OrientToMovement`, `FaceControllerYaw`, or `Manual`).
- **AI / NavMesh / BehaviorTree / StateTree**: Possess with `AAIController` and call `MoveToLocation` / `MoveToActor`. `UUERLRobotMovementComponent` implements `RequestPathMove`, `RequestDirectMove`, `StopActiveMovement`, `GetActorFeetLocation()`, and `GetSimpleCollisionCylinder()` (constant across gait cycles).
- **Camera**: Attach a `USpringArmComponent` + `UCameraComponent` to `AUERLRobotPawn::CameraAnchor` for low-pass filtered third-person tracking free of gait vibration.
- **Gameplay location**: Because `RobotMesh` is the Pawn's `RootComponent` (no `DetachFromComponent`), standard `GetActorLocation()` and `GetActorTransform()` always reflect the live physical chassis.

For fixed-base or non-Pawn mechanisms (e.g., `CartPole`, robotic arms), add **`UUERLPhysicalControlComponent`** to any `AActor`, assign `PolicyAsset` (and `TargetMesh` if multiple SkeletalMeshes exist), and drive declared channels via `SetChannelScalar`, `SetChannelVector2D`, `SetChannelVector`, or `SetChannelValues` in UE-native units.

<a id="in-game-deployment-guide-commands-diagnostics-and-reset"></a>
### Runtime controls, events, and reset

Blueprint / C++ runtime controls on `UUERLRobotMovementComponent` (and matching subset on `UUERLPhysicalControlComponent`):

- `SwitchBehavior(NewBehavior, BlendTime)`: Hot-swaps to another `UUERLPolicyAsset` targeting the same SkeletalMesh topology with smoothstep crossfade (no teleport).
- `SetActuatorStrengthScale(NewScale, BlendTime)` / `EnterRagdoll(BlendTime)` / `RecoverFromRagdoll(BlendTime)`: Scales joint effort in `[0, 2]` (`0.0` releases joints into free physical ragdoll).
- `SetActionBlendWeight(NewWeight, BlendTime)`: Interpolates decoded physical targets between reference pose (`0.0`) and policy output (`1.0`).
- `SetManualVelocityCommand(ForwardCmPerSec, StrafeCmPerSec, YawRateDegPerSec)`: Direct locomotion commands in UE-native units when `InputMode == Manual` or `RotationMode == Manual`.
- `ResetPose()` / `SoftReset()`: `ResetPose()` restores chassis and joints on the ground beneath the robot's current XY while preserving yaw; `SoftReset()` clears policy observation/action history in place.
- `GetRobotState()` (`Idle`, `Active`, `Fallen`, `Ragdoll`, `Faulted`) and `GetTelemetry()` (`FUERLRobotTelemetry` in UE units: `cm`, `cm/s`, `deg`, `ms`).

Opt-in gameplay delegates:

| Event | Meaning |
|---|---|
| `OnRobotFallen(Reason, TiltAngleDegrees, BodyClearanceCm)` | Opt-in (`bEnableFallDetection = true`, off by default); optionally triggers ragdoll via `bRagdollOnFall` |
| `OnFootContactChanged(BoneName, bInContact, ImpactForceNewtons)` | Opt-in (`bEnableContactEvents = true`, off by default) for VFX/SFX footsteps |
| `OnBehaviorSwitched(NewBehavior)` | Broadcast after `SwitchBehavior` crossfade completes |
| `OnPolicyFault(Reason)` | Policy stopped due to runtime/ground/inference error; handle fallback and reactivate |
| `OnControlStepOverrun(GameSeconds, PhysicsSeconds, ObservationSeconds)` | Completed control window exceeded artifact `DtMax` |
| `OnCommandTimeout(ChannelName, ElapsedSeconds)` | Channel exceeded `CommandTimeout` (when `> 0`) |

<a id="in-game-deployment-guide-multiple-instances-and-timing"></a>
### Multiple instances and timing

Each component instance owns its independent `FUERLPolicyController`, command latches, history buffers, contact state, and terrain cache.
Multiple robot Pawns can collide and interact in one World without sharing policy state.
Control windows advance on completed Chaos solver time (`SolverTime`) and execute once accumulated solver time reaches `DtMin`.

<a id="in-game-deployment-guide-cook-package-and-validate"></a>
### Cook, package, and validate

Build through a project with a C++ Game Target (`UERL.CheckProject` detects missing Game Targets before packaging).
Ensure cooked maps reference the robot Pawn Blueprint, `UUERLPolicyAsset`, SkeletalMesh, PhysicsAsset, and enabled `NNERuntimeORT` plugin.
Runtime never loads loose `.uerlpol` files from disk.

<a id="in-game-deployment-guide-limitations"></a>
### Limitations

- Integrated training, deployment automation, and packaging target **Windows x64 + UE 5.8**.
- Contact observations report terminal support state (`0` or `1`) at the final completed solver step of each control window.
- Partial-body coexistence with `AnimBlueprint` / `ControlRig`, networked Chaos rewind/resimulation prediction, and turnkey Blueprint-only distribution without a C++ Game Target remain outside Layer 1 (see [Open questions](ue58-native-architecture.md#open-questions)).

<a id="policy-deployment-validation"></a>

<a id="policy-deployment-validation-validate-a-static-ground-policy-deployment"></a>
## Validate a static-ground policy deployment

Use this layered procedure to verify numerical computation, fixed-action actuator response, and native Pawn/component integration on static ground.

<a id="policy-deployment-validation-prepare-a-reproducible-target"></a>
### Prepare a reproducible target

From the checkout root in PowerShell:

```powershell
git lfs install
git lfs pull
uv sync --locked

$ueRoot = $env:UE_ROOT
if (-not $ueRoot) { throw 'Set UE_ROOT to the UE 5.8 installation root.' }
$ueCmd = "$ueRoot\Engine\Binaries\Win64\UnrealEditor-Cmd.exe"
$project = (Resolve-Path 'engine/UERLHost.uproject').Path
$runDir = (Resolve-Path 'runs/UERL-PhantomX-Walk-v0/<run-directory>').Path
$map = '/UERLEngine/Maps/L_UERLQuickStart'
& "$ueRoot\Engine\Build\BatchFiles\Build.bat" UERLHostEditor Win64 Development $project -WaitMutex
```

Run read-only deployment preflight:

```powershell
uv run uerl deploy --project $project --check `
  --task UERL-PhantomX-Walk-v0 --artifact $runDir
```

<a id="policy-deployment-validation-phase-1-compare-computation-with-fixed-inputs"></a>
### Phase 1: compare computation with fixed inputs

Run the Python parity corpus and matching C++ UE Automation tests:

```powershell
uv run pytest tests/parity/test_deploy_parity.py tests/parity/test_deploy_variable_dt.py -q
```

```powershell
& $ueCmd $project '/Engine/Maps/Entry' `
  '-ExecCmds=Automation RunTests UERL.Unit.Policy.DeployParity+UERL.Unit.Policy.DeployVariableDtParity;Quit' `
  -unattended -nullrhi -nosound -NoSplash
```

<a id="policy-deployment-validation-phase-2-compare-fixed-action-physical-response"></a>
### Phase 2: compare fixed-action physical response

Run the fixed-action actuator parity test and controller smoke test:

```powershell
& $ueCmd $project '/Engine/Maps/Entry' `
  '-ExecCmds=Automation RunTests UERL.Integration.Robot.GenericSkeletalMesh.AC_UE_E2E_ROBOT_CONTENT_005+UERL.Integration.Policy.Controller.AC_UE_INT_POLICY_003;Quit' `
  -unattended -nullrhi -nosound -NoSplash
```

<a id="policy-deployment-validation-phase-3-evaluate-a-held-out-static-target-scene"></a>
### Phase 3: evaluate native Pawn, Async/Sync physics, and closed-loop traces

Run the repeatable headless policy behavior commandlet (`Stand` / `Forward` / `Turn` / `Stop` or `HoldDefaults`) and the full UE 5.8 native Pawn, movement bridge, `AAIController` navigation, Async/Sync physics, `WorldTimeDilation`, `UUERLPhysicalControlComponent`, `GameplayDebugger`, and Editor validation suites:

```powershell
& $ueCmd $project -run=UERLPolicyVerify -asset=/UERLEngine/Samples/PhantomX/DA_PhantomX_FlatWalk -unattended -nullrhi -nosound -NoSplash
& $ueCmd $project '/Engine/Maps/Entry' `
  '-ExecCmds=Automation RunTests UERL.Unit.Policy.RobotMovement+UERL.Integration.Policy.RobotMovement+UERL.Integration.Policy.PhysicalControl+UERL.Unit.Policy.GameplayDebugger+UERL.Unit.Policy.Editor+UERL.Integration.Policy.Editor;Quit' `
  -unattended -nullrhi -nosound -NoSplash
```

For closed-loop trace comparison against Task-side playback, record the Task trace with `uerl play --trace`:

```powershell
$seed = 0
$taskTrace = Join-Path $runDir 'traces/task.yaml'
uv run uerl play --project $project --ue-executable $ueCmd --run $runDir --map $map --seed $seed --steps 4000 --presentation none --trace $taskTrace --controller fixed --fixed-velocity '0.45,0,0'
```

On the C++ deployment side, diagnostic/automation harnesses attach a non-reflected callback via `GetPolicyController().SetTraceStepCallback(...)` (available under `#if WITH_DEV_AUTOMATION_TESTS || !UE_BUILD_SHIPPING`) without exposing trace recorder APIs on gameplay Blueprint surfaces. Compare recorded traces with:

```powershell
$ueTrace = Join-Path (Split-Path $project) 'Saved/UERLPolicyTraces/target-scene-ue.yaml'
uv run uerl diagnose compare-traces $taskTrace $ueTrace
```

<a id="policy-deployment-validation-respond-to-timing-and-policy-faults"></a>
### Respond to timing and policy faults

Bind `OnPolicyFault`, `OnControlStepOverrun`, and `OnCommandTimeout` in Blueprint or C++ to handle game-specific recovery (for example, entering ragdoll via `EnterRagdoll`, resetting via `ResetPose`, or switching behavior via `SwitchBehavior`).
When `bStrictPhysicsTimingCheck = false` (default), `TimingWarning` and `InstabilityRisk` log actionable diagnostics without blocking startup; enable `bStrictPhysicsTimingCheck = true` for strict parity verification runs.

<a id="policy-deployment-validation-evidence-boundary"></a>
### Evidence boundary

UE Automation cases verify native plans, PT/GT Chaos stepping, Async/Sync timing gates, `WorldTimeDilation`, navigation bridging, and Editor validation in transient preview scenes.
Passing them does not substitute for evaluating learned behavior on your target game map and hardware.
