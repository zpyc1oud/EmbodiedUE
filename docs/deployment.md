# Game deployment

[Project home](../README.md)

> **Baseline vs. target architecture**: This guide documents the **currently implemented** deployment workflow (`UUERLPolicyComponent`, `UUERLPolicyArtifactAsset`, and synchronous substep settings). For the approved Layer 1 refactor toward native UE 5.8 `UPawnMovementComponent`, `UUERLPolicyAsset`, non-intrusive Chaos Async/Sync physics, and reflection-driven Details panels, see [UE 5.8 native product form & deployment architecture](ue58-native-architecture.md). This guide will switch to those APIs as Phases 1–4 land.

## Contents

- [In-game policy deployment](#in-game-deployment-guide)
- [Validate a static-ground policy deployment](#policy-deployment-validation)


<a id="in-game-deployment-guide"></a>

<a id="in-game-deployment-guide-in-game-policy-deployment"></a>
## In-game policy deployment

Use a trained robot controller as part of your Unreal game.
Gameplay code supplies commands; the policy controls the robot through its physics setup.
Evaluate its response in the target map before using it as a gameplay feature.

Deploy a `.uerlpol` policy on a Skeletal Mesh Actor in UE 5.8.
Inference uses the imported `UUERLPolicyArtifactAsset`, its mesh, and its PhysicsAsset.
Editor import and reimport require the source `.uerlpol`.
The packaged game does not need that source as a loose file.

Use `BP_UERLPolicyRobot` or `UUERLPolicyComponent` to integrate a trained policy in any UE 5.8 map.

<a id="in-game-deployment-guide-before-you-deploy"></a>
### Before you deploy

Prepare a trained Run, matching robot assets, and a target UE project.
First [evaluate the policy](training.md#phantomx-robust-training-per-level-evaluation) against the commands and conditions you intend to use.
Keep a version-controlled backup of the target project because deployment changes its files and settings.

Follow this sequence:

1. Install the runtime in the target project and build its Editor.
2. Import the exported policy and resolve its robot mesh.
3. Set the supported game physics configuration.
4. Place the robot, supply every required command channel, and start the policy.
5. Validate physical response and behavior in the target scene.
6. Cook and test the packaged game.

The sections below give the commands and component details for each step.
Use [deployment validation](deployment.md#policy-deployment-validation) for the acceptance procedure.

<a id="in-game-deployment-guide-prepare-a-target-project"></a>
### Prepare a target project

Run from the repository root in PowerShell:

```powershell
uv run uerl deploy --project '<target-project-directory>' --demo phantomx
```

This command **changes the target project**.
It copies `UERLEngine` and enables `UERLEngine` and `NNERuntimeORT` (without requiring `UERLTraining` or `ProceduralMeshComponent`).
It writes the synchronous physics settings below.
With `--demo phantomx`, it copies the mesh, Skeleton, and PhysicsAsset to `/Game/Robots/PhantomX/`.
Without `--demo`, installation includes only the runtime.

Without a C++ module, deployment creates an empty Game Target with `IMPLEMENT_PRIMARY_GAME_MODULE`.
UAT can then link the plugin into a game built with an installed engine.
Existing plugins, content, and modules normally stay unchanged.
The option `--force` overwrites the plugin and selected demo assets.
Before an update, keep a version-controlled backup of the target.

Robot integration uses Blueprint and Content assets, without robot-specific policy C++.
After module generation, build the target Editor.
Then run `UERL.CheckProject` in its console.

Read-only preflight is available without launching UE:

```powershell
uv run uerl deploy --project '<target-project-directory>' --check
uv run uerl deploy --project '<target-project-directory>' --check --task UERL-PhantomX-ContinuousTerrain-v0 --artifact latest
```

The option `--artifact` accepts a `.uerlpol` file, Run directory, or `latest` for the selected Task.
For objective comparisons, select an explicit Run.

<a id="in-game-deployment-guide-import-an-artifact"></a>
### Import an artifact

First enable the plugin and build the target Editor.
Deployment supplies artifact, policy asset, and RobotMesh arguments and prints the import command.
The option `--import` executes that command:

```powershell
uv run uerl deploy --project '<target-project-directory>' --task UERL-PhantomX-ContinuousTerrain-v0 --artifact latest
uv run uerl deploy --project '<target-project-directory>' --task UERL-PhantomX-ContinuousTerrain-v0 --artifact latest --import
```

For a custom engine installation, supply `--host-profile '<path-to-host.toml>'` or `--ue-executable '<UE-root>\Engine\Binaries\Win64\UnrealEditor-Cmd.exe'`.
The generated command has this form:

```powershell
& '<UE-root>\Engine\Binaries\Win64\UnrealEditor-Cmd.exe' '<target-project-directory>\<Project>.uproject' `
  -run=UERLPolicyImport `
  '-artifact=<RunDir>\exported\<task>.uerlpol' `
  -asset=/Game/UERLEngine/Policies/<PolicyName> `
  -robotmesh=/Game/Robots/PhantomX/SK_PhantomX `
  -unattended -nop4
```

The option `-asset` accepts `/Game/Path/Asset` or `/Game/Path/Asset.Asset`.
Replacement requires `--replace-existing`, or `-replaceexisting` at Commandlet level.
The importer parses the artifact and binds RobotMesh.
It applies the same asset validation as `StartPolicy` and saves a `.uasset`.
It does not place a Blueprint in a map.

Run `UERL.CheckProject`, then validate Play and cook.
The default asset name keeps only letters, digits, and underscores from the Task ID.
Use `--asset` for another package name.

To distribute **Editor & static Game precompiled plugin packages**:

```powershell
uv run python scripts/package_plugin.py --output '<output-directory>' --zip
```

Copy the generated `UERLEngine` folder into the target project's `Plugins/` directory (or unzip `UERLEngine-UE5.8-Win64.zip`, or run `uerl deploy --from-package`).
Editor and PIE run with zero Python, CUDA, or Visual Studio installation.
Standalone Win64 game packaging on an installed UE 5.8 engine still requires a minimal C++ Game Target so UAT links the plugin static libraries into the executable:
add any empty C++ class via **Tools → New C++ Class**, or run:

```powershell
uv run uerl deploy --project '<target-project-directory>' --init-cpp-target
```

<a id="in-game-deployment-guide-artifact-and-mesh-contract"></a>
### Artifact and mesh contract

The `UERLEngine` plugin ships self-contained sample content under `/UERLEngine/` (with zero `/Game/` dependencies, enforced by `scripts/check_arch_boundaries.py --rule PLUGIN_GAME_REF`):

```text
/UERLEngine/Blueprints/BP_UERLPolicyRobot
/UERLEngine/Maps/L_UERLQuickStart
/UERLEngine/Samples/PhantomX/SK_PhantomX
/UERLEngine/Samples/PhantomX/SK_PhantomX_Skeleton
/UERLEngine/Samples/PhantomX/PA_PhantomX
/UERLEngine/Samples/PhantomX/DA_PhantomX_FlatWalk
```

Dropping a `.uerlpol` file into the Content Browser triggers `UUERLPolicyArtifactFactory`, which automatically scans `/UERLEngine` and `/Game` for a unique topology-compatible `USkeletalMesh` via `ValidateCandidateMesh` (fail-closed on zero or ambiguous matches, with a Slate notification).
Reimporting preserves a still-valid `RobotMesh` and clears it with a warning if the new policy topology is incompatible.
Save and cook validation (`IsDataValid`) reject missing or topology-mismatched meshes.

All `.uerlpol` policies carry their resolved numeric input contract (empty when no extra inputs are declared). The game validates
provider versions and field metadata before inference, then uses the same input
runtime as the Worker.
For a declared `uerl.ray_ground` input, assign the level's ground actors to the
Policy component's **Input Ground Actors** list before `StartPolicy`. This is the
explicit logical `ground` binding; the policy stores its name, not actor paths.
C++ controller users provide the list through `TerrainQueryActors`.
The attachment `root` refers to the reflected root body's physical transform;
other attachment names are reflected body names. Missing bindings or ray hits
fail the required input. See [input declarations](extending.md#extend-numeric-input-declarations).

The demo artifact has **116 observations, 18 actions, `physics_dt=0.005 s`, and decimation `[1,7]`**.
Its `velocity` command channel contains `[forward, lateral, yaw]`.
Before another export is used, examine its actual Summary.
PhantomX requires the expected 19-body/18-joint PhysicsAsset topology.

<a id="in-game-deployment-guide-game-physics-settings"></a>
### Game physics settings

`uerl deploy` writes these keys in the target `Config/DefaultEngine.ini`:

```ini
[/Script/Engine.PhysicsSettings]
bTickPhysicsAsync=False
bSubstepping=True
bSubsteppingAsync=False
MaxSubstepDeltaTime=0.005
MaxSubsteps=7
MaxPhysicsDeltaTime=0.033333
```

The value `MaxSubstepDeltaTime` must not exceed the artifact physics timestep.
The value `MaxSubsteps` must cover maximum decimation.
The policy component reads these settings but does not change them.
Training uses a separate lockstep baseline with substepping disabled.
Do not apply that training setting to gameplay deployment.

Control uses the **completed Chaos solver clock**, not game-frame duration.
World time dilation affects game time and stale-command diagnostics.
For stable-timing evaluation, keep default time dilation.

<a id="in-game-deployment-guide-editor-project-checks"></a>
### Editor project checks

After loading, the Editor automatically does a project check.
To repeat it, run this console command:

```text
UERL.CheckProject
```

Results appear in the **UERL** Message Log tab.
Errors open the log and show a notification.

| Check | Meaning |
|---|---|
| Runtime | `NNERuntimeORT` must be enabled in the project so ONNX policy inference can initialize. |
| Packaging | A Blueprint-only project without suitable game binaries needs a C++ Game Target (`Tools → New C++ Class` or `uerl deploy --project <dir> --init-cpp-target`). |
| Artifact | Artifact bytes must parse and `RobotMesh` must satisfy every actuator joint and observation body required by the policy plans. Save/cook uses the same asset validation. |
| DeployPhysics | Project settings must satisfy each artifact's timing. Use the inline **Fix Physics Settings** button in Details or the Viewport preflight overlay to apply recommended `Config/DefaultEngine.ini` settings cleanly. `StartPolicy` additionally validates the live solver. |

In addition to `UERL.CheckProject`, `UERLPolicyEditor` provides:

- **Details customization (`FUERLPolicyComponentDetails` & `FUERLPolicyArtifactAssetDetails`)**: Hides raw `ArtifactBytes`, shows live `[READY]` / `[ACTION REQUIRED]` / `[ERROR]` status, lists required command channels and recommended Blueprint nodes, provides **Auto-Match RobotMesh**, **Reimport .uerlpol**, **Fix Physics Settings**, **Auto-Pick Owner Mesh**, and PIE runtime controls.
- **Viewport preflight overlay**: Appears in the top-right corner of the Level Viewport only when the active map contains a `UUERLPolicyComponent` and a prerequisite fails, with one-click physics repair and session-hide controls.
- **Blueprint compile-time validation**: Validates `UUERLPolicyComponent` templates and literal channel names/widths on `SetCommandScalar`, `SetCommandVector2D`, `SetCommandVector`, `SetPlanarVelocityCommand`, and `SetCommand` nodes during Blueprint compilation.

Startup project checks do not run in cook or command-line mode.

<a id="in-game-deployment-guide-place-the-demonstration-blueprint"></a>
### Place the demonstration Blueprint

If necessary, import an exported `.uerlpol` through Content Browser (auto-binding `RobotMesh` when a unique topology match exists).
Open `/UERLEngine/Maps/L_UERLQuickStart` for a ready-to-run graybox scene, or place `BP_UERLPolicyRobot` in any map with `WorldStatic` ground and a `PlayerStart`.
Default settings on `BP_UERLPolicyRobot`:

- `Artifact`: `/UERLEngine/Samples/PhantomX/DA_PhantomX_FlatWalk`.
- `bClaimOwnerMesh`: true.
  The `OwnerMesh` field identifies its Skeletal Mesh component (`/UERLEngine/Samples/PhantomX/SK_PhantomX`).
  If the Owner has multiple matching meshes, select one explicitly.
  Class-default references resolve by component name on the live Owner.
- `bAutoStart`: false, because BeginPlay performs explicit startup.
- `AutoReceiveInput`: Player 0 for keyboard diagnostics.

### Blueprint three-tier customization API

`UUERLPolicyComponent` is Blueprintable (non-`final`) and exposes three customization tiers while staying strictly robot-agnostic:

1. **Tier 1 — Declarative command setters**: `SetCommandScalar` (width 1), `SetCommandVector2D` (width 2), `SetCommandVector` (width 3), `SetCommand` (arbitrary float array), `SetPlanarVelocityCommand(ForwardMps, LateralMps, YawRateRadPerSec, Channel)` (respects `MaxLinearSpeedMps` when `> 0`; raw `SetCommand*` calls are never modified), and `SetPendingCommand(TargetArtifact, Channel, Values)` for pre-latching channels before a hot-swap.
2. **Tier 2 — Blending, torque scaling, hot-swap, and O(1) telemetry**:
   - `SetActionWeight(NewWeight, BlendDurationSeconds)`: Interpolates decoded physical targets between baseline reference pose (`0`) and policy output (`1`) without perturbing `PreviousAction`. Exact `1.0` bypasses interpolation for bitwise train/deploy parity.
   - `SetTorqueScale(NewScale, BlendDurationSeconds)`: Scales Chaos revolute drive gains/effort and physics-thread explicit effort in `[0, 2]`. Exact `1.0` bypasses scaling; `0.0` releases joints into free ragdoll; `StopPolicy()` restores claimed mesh drive settings.
   - `HotSwapPolicy(NewArtifact, CrossfadeSeconds, bPreserveLatchedCommands)`: Reconfigures observations and actuators in-place on the live robot runtime without teleporting pose or registering duplicate solver callbacks, smoothstep-crossfading decoded targets and broadcasting `OnPolicyHotSwapped(OldArtifact, NewArtifact)`.
   - `GetRuntimeState()` (`Stopped`, `Bootstrapping`, `Active`, `Blending`, `Crossfading`, `Faulted`) and zero-allocation `GetTelemetrySummary(OutSummary)`.
3. **Tier 3 — Events & overridable Blueprint/C++ hooks**:
   - Delegates: `OnPolicyStarted`, `OnPolicyStopped`, `OnPolicyHotSwapped`, `OnRobotFallen(Reason, TiltDegrees, GroundClearanceMeters)`, `OnFootContactChanged(ContactSourceName, bInContact, ForceNewtons)`.
   - `BlueprintNativeEvent` hooks: `EvaluateFallCondition(Telemetry, OutReason)` and `PostProcessActionTargets(Telemetry, InOutTargets)` (validated for finiteness before applying to Chaos; bypassed with zero overhead when not overridden).

BeginPlay binds the four diagnostic events and calls `GetRequiredCommandChannels`.
It sets `velocity` to `[0,0,0]`, then calls `StartPolicy`.
Tick uses `GetPlayerPawn(0)` and `GetRobotTransform` to compute target-tracking commands.
It commands zero inside 1.25 m.
The generic API is `SetCommand`.
There is no `SetCommandVelocity` node.

The operation `GetRobotTransform` returns the claimed or spawned mesh transform, not the Owner transform.
Claiming detaches the mesh from the Owner root.
For a floating base, the physical body reference is local to the mesh. Its authored mounting offset sets the initial placement and is not added again during reset.
Chaos moves the mesh while the Owner can remain at its original position.

Ground queries start near the Robot and point down through WorldStatic, ignoring the Owner.
This prevents an overhead roof from becoming the ground reference.
Deployment terrain scans, clearance, and pose reset use the same downward-ground convention.

With the game viewport focused, the sample Blueprint exposes:

```text
1  StopPolicy
2  SoftReset             (prints return value)
3  ResetToReferencePose  (prints return value)
4  StartPolicy           (prints return value)
```

Alternatively, `bAutoStart=true` starts the component on its first tick.
Set commands in Actor BeginPlay before that tick.

<a id="in-game-deployment-guide-commands-diagnostics-and-reset"></a>
### Commands, diagnostics, and reset

`SetCommand` copies and latches each channel. Query names and widths with `GetRequiredCommandChannels`. The component checks width and finite values; it does not know task-specific units or ranges. For the documented PhantomX task, `velocity` is body-frame forward/lateral speed in m/s followed by yaw rate in rad/s. Use the saved Task's command distribution when deploying its policy; the default sampler uses 0.4–0.5 m/s linear speed, clamps yaw rate to ±1 rad/s, and includes zero-speed standing episodes. `CommandStalenessSeconds` controls stale-command diagnostics; zero disables that diagnostic. Staleness is not a control tick and does not automatically change the action.

Connect these events to logs, HUD, or gameplay state:

| Event | Meaning |
|---|---|
| `OnControlStepOverrun(GameSeconds, PhysicsSeconds, ObservationSeconds)` | Reports three distinct clocks; inspect each separately |
| `OnControlStepCompleted(Frame)` | Optional reset-input or post-physics snapshot aligns commands, raw state, network input, previous action, policy output, actuator targets, and solver/game clocks |
| `OnCommandStale(Channel, StaleSeconds)` | A channel has not been refreshed |
| `OnPolicyFault(Reason)` | Policy stops while the robot remains; handle the cause before resetting |
| `OnPhysicsBaselineMismatch(Report)` | Startup physics validation failed |

Examine reset return values and `GetLastError`:

```text
StopPolicy()                  // Releases this controller's Robot resources; does not pause the World.
SoftReset() -> bResetOK       // Clears history, contact/terrain caches, and solver accumulation.
ResetToReferencePose() -> bPoseOK
                              // Restores the live robot pose without destroying its Actor.
StartPolicy()                 // Explicitly restart after reset.
```

No old control step continues after `StopPolicy`. The runtime destroys a Robot Actor it spawned; for a claimed mesh it restores the attachment and physics settings captured at claim time. `OnPolicyFault` disables inference/ticks but leaves the host to choose a fallback. A claimed mesh may keep simulating its prior drive; restoring an originally non-simulating mesh stops that mesh. `StopPolicy` does not globally pause Chaos or provide a universal emergency stop. Resolve the fault, set every required command channel again, and call `StartPolicy` explicitly to restart. Floating-base pose reset uses current ground and the Owner mounting transform; a fixed base retains its mounting transform. Start-clearance and pose-reset traces ignore the policy component's Owner actor; other blocking `WorldStatic` surfaces below the probe origin remain eligible ground.

For the phase-separated numerical, fixed-action, target-scene, and fault-recovery procedure, see [static-ground deployment validation](deployment.md#policy-deployment-validation).

<a id="in-game-deployment-guide-multiple-instances-and-timing"></a>
### Multiple instances and timing

Each component owns its controller, command latch, previous action, contact state, and terrain cache.
Deployed Robots can collide in one World without shared policy state.
They share the synchronous solver.
Its settings must satisfy every artifact's timing requirements.

The value `DtMin` and actual completed physics advancement determine control execution.
Short physics windows accumulate until the artifact minimum interval is reached.
There is no independent deployment frequency override.
Another supported control range requires suitable training and export.
Timing outside the trained interval can cause an overrun.
Clamping does not establish policy capability outside that interval.

<a id="in-game-deployment-guide-cook-package-and-validate"></a>
### Cook, package, and validate

Build through a project with a C++ Game Target.
An installed monolithic engine without a Game Target can fail with `UERLInterface could not be found`.
The command `UERL.CheckProject` detects this setup before packaging.

Make sure that cook references include the map, Blueprint, game-side mesh, PhysicsAsset, imported policy, and ORT runtime.
Make sure that runtime does not read the original loose `.uerlpol`.
Expected startup messages have this form:

```text
[UERLPolicyComponent] StartPolicy succeeded owner=BP_UERLPolicyRobot_C_1
[UERLPolicyComponent] first control step frame=7 observation_dt=0.005000 solver_dt=0.000000
```

The host defaults to the empty `/Engine/Maps/Entry`.
Do not change the Editor startup map to a large level solely for this procedure.
Automation also loads the project.

<a id="in-game-deployment-guide-limitations"></a>
### Limitations

These runtime and packaging instructions target the repository's UE 5.8 Windows setup.
Window-end contact samples cannot recover force peaks that ended earlier.
The demo uses static ground and cached terrain queries.
Moving ground, dynamic obstacles, and new command channels require Task/artifact design and validation.

<a id="policy-deployment-validation"></a>

<a id="policy-deployment-validation-validate-a-static-ground-policy-deployment"></a>
## Validate a static-ground policy deployment

Use this procedure to separate policy computation, actuator/physics response,
and closed-loop behavior when evaluating a saved Run in a game scene. It covers
the supported static-ground path; it does not establish behavior on moving
platforms or with dynamic obstacles.

<a id="policy-deployment-validation-prepare-a-reproducible-target"></a>
### Prepare a reproducible target

Choose a target map with a fixed start area and ground that blocks a downward
`WorldStatic` query. Record the map package, its source revision, Robot mesh and
PhysicsAsset, policy asset, spawn transform, seed, and command sequence. The
repository's `/Game/Maps/UERLPolicyDemo` is a candidate authored map; inspect it
in the Editor after retrieving LFS content before using it as the target.

From the checkout root in PowerShell:

```powershell
git lfs install
git lfs pull
uv sync --locked

$ueRoot = $env:UE_ROOT
if (-not $ueRoot) { throw 'Set UE_ROOT to the UE 5.8 installation root.' }
$ueCmd = "$ueRoot\Engine\Binaries\Win64\UnrealEditor-Cmd.exe"
$project = (Resolve-Path 'engine/UERLHost.uproject').Path
$runDir = (Resolve-Path 'runs/UERL-PhantomX-ContinuousTerrain-v0/<run-directory>').Path
$map = '/Game/Maps/UERLPolicyDemo'
& "$ueRoot\Engine\Build\BatchFiles\Build.bat" UERLHostEditor Win64 Development $project -WaitMutex
```

Set `UE_ROOT` to the local UE 5.8 install directory and replace
`<run-directory>` with the saved Run folder selected for evaluation.

LFS pointers are not loadable map, mesh, PhysicsAsset, or policy assets.

Run a read-only deployment preflight against the selected Run:

```powershell
uv run uerl deploy --project $project --check `
  --task UERL-PhantomX-ContinuousTerrain-v0 --artifact $runDir
```

For an external game project, follow [in-game deployment](deployment.md#in-game-deployment-guide)
to install the plugin and import the same artifact. Build the target Editor,
run `UERL.CheckProject`, and ensure the imported policy asset and its RobotMesh
are referenced by the map's policy actor so they are included in cook.

<a id="policy-deployment-validation-phase-1-compare-computation-with-fixed-inputs"></a>
### Phase 1: compare computation with fixed inputs

Run the independent Python expected-value corpus:

```powershell
uv run pytest tests/parity/test_deploy_parity.py tests/parity/test_deploy_variable_dt.py -q
```

It checks reviewed observation, action, and actuator-target values. The
variable-dt fixture includes history reset, explicit previous action, the
5–35 ms interval endpoints, and an off-grid interval. These numerical
tolerances apply to those fixtures only; they do not set trajectory or learning
acceptance.

On the UE 5.8 host, run the corresponding C++ expected-value tests:

```powershell
& $ueCmd $project '/Engine/Maps/Entry' `
  '-ExecCmds=Automation RunTests UERL.Unit.Policy.DeployParity+UERL.Unit.Policy.DeployVariableDtParity;Quit' `
  -unattended -nullrhi -nosound -NoSplash
```

Expect both Automation cases to complete successfully and the log to contain
`**** TEST COMPLETE. EXIT CODE: 0 ****`. A passing Python-only run does not
replace the C++ result.

<a id="policy-deployment-validation-phase-2-compare-fixed-action-physical-response"></a>
### Phase 2: compare fixed-action physical response

The native `AC_UE_E2E_ROBOT_CONTENT_005.DeployedEffortActuatorMatchesTrainingPerSolverStep`
case applies the same 20 N CartPole effort for nine 5 ms solver steps in the
training lockstep and deployment substep paths, then compares joint position
and velocity. Run it with:

```powershell
& $ueCmd $project '/Engine/Maps/Entry' `
  '-ExecCmds=Automation RunTests UERL.Integration.Robot.GenericSkeletalMesh.AC_UE_E2E_ROBOT_CONTENT_005;Quit' `
  -unattended -nullrhi -nosound -NoSplash
```

This is a fixed-action physics regression in a transient Chaos scene. It
isolates the training/game actuator path; it is not a result for a target map
or a learned policy.

The policy controller also has a five-step static-ground smoke case. It checks
that the artifact initializes and the closed loop produces finite state; it
does not assert chase quality or no-fall behavior:

```powershell
& $ueCmd $project '/Engine/Maps/Entry' `
  '-ExecCmds=Automation RunTests UERL.Integration.Policy.Controller.AC_UE_INT_POLICY_003;Quit' `
  -unattended -nullrhi -nosound -NoSplash
```

<a id="policy-deployment-validation-phase-3-evaluate-a-held-out-static-target-scene"></a>
### Phase 3: evaluate a held-out static target scene

Use the same saved Run, seed, spawn transform, and command sequence on every
repeat. For a fixed-command diagnostic, pin the PhantomX sampler to a constant
forward command and record the Task-side trace:

```powershell
$seed = 0
$taskTrace = Join-Path $runDir 'traces/task.yaml'
uv run uerl play --project $project --ue-executable $ueCmd --run $runDir --map $map --seed $seed --steps 4000 --terrain-level 0 --presentation none --trace $taskTrace --controller fixed --fixed-velocity '0.45,0,0'
```

The fixed controller keeps `velocity` at `[0.45, 0, 0]` across episode resets. In the
Editor, open that same map, place the imported policy actor on the recorded
start, set its `Artifact` to `/UERLEngine/Policies/PhantomXContinuousTerrain116`,
and set `bAutoStart=false`. Add a `UERLPolicyTraceRecorder` component to the
same host (or set its `PolicyComponent` reference). In the host BeginPlay path,
call `SetCommand(velocity, [0.45, 0, 0])`, then
`StartTrace("target-scene-ue.yaml", 0)`, then `StartPolicy`. Check the boolean
return from each call and `GetLastError` on failure. StartTrace writes to
`engine/Saved/UERLPolicyTraces/target-scene-ue.yaml` and refuses to overwrite an
existing file. Stop the trace explicitly after the final sample.

`--trace` also exports the loaded policy to a temporary `.uerlpol` artifact and
records the SHA-1 of its ONNX payload. The UE recorder hashes the imported
artifact's ONNX bytes the same way. The comparator requires these fingerprints
to match before it reports a frame pair as comparable. The temporary artifact
is removed after the fingerprint is recorded.

For every host reset/restart, first call `ResetToReferencePose` or `SoftReset`,
then call `MarkEpisodeBoundary` with the episode index from the Task trace's
post-reset row and a reason. The call must occur before the next policy
bootstrap frame. This marks the new phase and resets the trace's episode clock.
The trace recorder defers applying that boundary until it receives a bootstrap
frame whose sequence is greater than the component sequence at the reset call.
This keeps the callback frame in the old episode whether the host callback runs
before or after the recorder callback. A boundary record uses the sequence of
the first new-episode bootstrap frame.
The first Task input is `post_reset_input`; UE's first-ever control callback is
`bootstrap_input`, so the comparator will mark that initial pair not comparable.
Later Task/UE rows pair only when episode index, policy step, command, timing,
and reset boundaries agree. A reset schedule that differs between the two runs
will be reported as a mismatch or a missing row.

The PhantomX host channel is `velocity`, ordered as body-frame forward speed
(m/s), lateral speed (m/s), and yaw rate (rad/s). The component checks channel
width and finite values; it does not enforce task-specific units or limits.

Bind `OnControlStepCompleted` to the host's run recorder. Each event is one
**policy-decision sample**: the initial/reset input is consumed in PrePhysics,
with zero elapsed physics and no completed solver-step dt. Subsequent samples
are emitted at the safe post-physics boundary. The raw
state, observation, previous action, and command values are the inputs consumed
to produce that frame's action; actuator targets are that action's outputs.
The event is broadcast after inference and before the next physics window runs.
Its raw state is therefore not the successor of the action in the same event.
The successor is the next event's raw state if the host did not reset or
otherwise move the Robot between events. A restart/reset must be recorded as a
separate boundary, and the first sample after it starts a new comparison phase.

The event carries a component-local sequence number, solver frame/time, elapsed
game/physics time for the preceding window, observation dt used by this input,
last solver-step dt, named raw-state fields and widths, exact deployment-plan
observation, previous action input, raw policy action, actuator targets, and
named command values with ages. The event is opt-in: the component builds and
copies snapshot arrays only while a listener is bound. The component does not
persist these events. Start and stop the host recorder explicitly.

Trace capture requires an exportable Task because it records the exported
policy identity and deployment-plan fields. Known unsupported Tasks fail this
preflight before Worker startup; ordinary playback remains available.

For a paired record, `uerl play --trace <trace.yaml>` stores the Task-side
decision sample and the result of its Worker step in the selected Run's trace
file. The Task `input` record is captured before the Worker step and contains
the raw state and observation supplied to the inference policy, previous-action
history, and current Task command values. The `transition` record is the
Worker's post-step `TransitionState` **before Reset**, with the actual
`physics_dt`, sampled `step_decimation`, `transition_dt`, reward, done flags,
validity, and fault. When done, the `reset` record separately captures the
post-reset state and the observation returned for the next episode. It must not
be treated as the terminal transition or paired with that transition's action.
`field_layout.deployment_state_fields` records the state names selected by the
bound Task observation plan. The Task trace retains every raw state field,
including Task-only diagnostics; comparisons require and measure the plan fields
only. UE's recorded raw-state field set must exactly match those deployment
requirements, with matching widths. Task-only fields are listed as diagnostic
fields on each pair and do not block comparison. A required field missing on
either side, or a non-finite required value, makes the pair not comparable.
Trace capture is off by default and allocates no per-step copies when disabled.
The `UERLPolicyTraceRecorder` also records control overruns, stale command
channels, policy faults, and explicit episode-boundary records while active.
UE trace files are written as UTF-8 without a BOM, so host-provided Unicode
reset reasons round-trip through the Python reader. Artifacts with no command
channels write `commands: []` as an empty YAML sequence.

The UE host trace uses the same YAML field names for decision inputs and action
outputs; it also records the artifact Task/Robot identity, map package, supplied
seed (or `null` when the host has none), solver/game clocks, and raw-state field
layout. The Task trace records its Run/checkpoint identity, Task, map, seed,
physics timing configuration, and observed field layout. Keep both trace files
with the Run and host evidence.

Pair rows by episode and policy-step only as candidate decision samples. Before
comparing values, check the Task/Robot and map identities, seed, command values,
the exact deployment-required raw-state fields and observation layouts, and dt
**with the phase stated**. Task input
observation dt corresponds to the dt used by the UE event's observation plan;
Task action `transition_dt` corresponds to the following UE event's elapsed
physics window, not the current event's elapsed window. Game and solver clocks
may differ. Report the first command, layout, phase, or dt mismatch with both
actual values and mark affected rows not comparable; do not interpolate or
silently shift them. A Task transition state can be compared with the next UE
decision input only when no reset/fault boundary intervened and the elapsed
window aligns. A numerical difference in a closed-loop state/action/target is a
diagnostic, not a parity failure threshold. Existing `2e-5` tolerances apply
only to their fixed-input numerical fixtures.

Overrun, stale-command, and policy-fault events carry the episode/step and
sequence they affect. UE policy faults and nonzero Task Worker fault codes make
the comparison `faulted`; `EndPlay` without an explicit successful `StopTrace`
writes `status: incomplete`. The comparator includes fault events in its
report and exits nonzero for a faulted trace; it rejects incomplete traces. A
failed or faulted rollout therefore cannot be presented as a completed
comparison.

Run the snapshot alignment regression on the UE host:

AC_019 replays the artifact observation plan from each captured frame's raw
state, command values, previous action, and control dt, then re-evaluates the
artifact network from that observation and compares the results with the
recorded observation and action. AC_020 calls `StopPolicy` and `SoftReset`
inside the public frame callback and checks the restart/bootstrap boundary.

```powershell
& $ueCmd $project '/Engine/Maps/Entry' `
  '-ExecCmds=Automation RunTests UERL.Integration.Policy.Component.AC_UE_INT_COMPONENT_019;Quit' `
  -unattended -nullrhi -nosound -NoSplash

& $ueCmd $project '/Engine/Maps/Entry' `
  '-ExecCmds=Automation RunTests UERL.Integration.Policy.Component.AC_UE_INT_COMPONENT_020;Quit' `
  -unattended -nullrhi -nosound -NoSplash

& $ueCmd $project '/Engine/Maps/Entry' `
  '-ExecCmds=Automation RunTests UERL.Integration.Policy.Component.AC_UE_INT_COMPONENT_021;Quit' `
  -unattended -nullrhi -nosound -NoSplash

& $ueCmd $project '/Engine/Maps/Entry' `
  '-ExecCmds=Automation RunTests UERL.Integration.Policy.Component.AC_UE_INT_COMPONENT_022;Quit' `
  -unattended -nullrhi -nosound -NoSplash
```

After both traces are saved, run the pair report. A `comparable` status means
at least one pair passed task/robot/map/seed/model identity, field-layout,
phase, command, and clock checks; it is not a learned-behavior verdict. A
`not_comparable` report prints the actual mismatched values and exits with
status 2. A `faulted` report retains per-frame fault events and also exits 2;
`incomplete` traces are rejected. Numerical differences remain diagnostics
without a rollout-quality threshold.

```powershell
$ueTrace = Join-Path (Split-Path $project) 'Saved/UERLPolicyTraces/target-scene-ue.yaml'
uv run uerl diagnose compare-traces $taskTrace $ueTrace
```

Use `GetRequiredCommandChannels` to obtain the channel names and widths rather
than assuming that another artifact uses PhantomX's `velocity` channel. With
`bClaimOwnerMesh=false`, the component owner's transform selects the spawn
placement and the measured ground clearance sets the initial root height. With
`bClaimOwnerMesh=true`, the component claims the matching authored SkeletalMesh
and detaches it for physics control. `GetRobotTransform` reports the live
controlled mesh transform; the Owner transform can remain at its authored
location while the mesh moves.

Deployment terrain scans accept blocking `WorldStatic` hits and ignore the
controlled Robot actor. Start-clearance and pose-reset traces ignore the
policy component's Owner actor. Other blocking `WorldStatic` geometry along a
downward probe can be selected, so ensure ceilings, platforms, and Owner
collision shells do not intersect the target map's probe paths. Training's
shared World query uses the Environment terrain-owner whitelist;
Slot-isolated training uses its terrain query channel. `StartPolicy` measures
current ground clearance; `ResetToReferencePose` uses current XY/yaw and traces
current ground again. `SoftReset` clears policy history and observation
caches while retaining pose.

The `AC_UE_INT_COMPONENT_017.SpawnedPoseResetIgnoresHostWorldStaticCollision`
Automation case checks that a spawned Robot reset selects ground below an
Owner collision shell:

```powershell
& $ueCmd $project '/Engine/Maps/Entry' `
  '-ExecCmds=Automation RunTests UERL.Integration.Policy.Component.AC_UE_INT_COMPONENT_017;Quit' `
  -unattended -nullrhi -nosound -NoSplash
```

Repeat the Task-side playback and the in-game policy run without changing the
map, artifact, seed, start, or command schedule. Keep separate evidence for:

| Phase | Record | Interpretation |
|---|---|---|
| Computation | command values, named raw state, network observation, previous action, raw action, actuator targets, `control_frame_dt`, last solver dt, and solver frame | Plan/network mismatch before physics |
| Fixed action | the action sequence and resulting joint/root state at matching completed solver times | Actuator, unit, or solver response mismatch |
| Closed loop | command sequence, reset/start pose, completed solver times, fall/base-contact events, speed error, and root-height trace | Accumulated policy/scene behavior difference |

Include the exact Run, map package/revision, artifact, seed, software versions,
and raw results with each comparison. Report throughput separately from
learning quality and behavior. The repository has no frozen held-out-scene
behavior threshold yet; select it only after pilot results and record the
rationale before release measurements. Do not infer learning quality from a
short smoke run or from numerical parity.

<a id="policy-deployment-validation-respond-to-timing-and-policy-faults"></a>
### Respond to timing and policy faults

`OnControlStepOverrun` reports game, physics, and observation seconds. Inspect
all three values. `OnCommandStale` reports one command channel and its age; the
latched value otherwise remains in use. Neither event changes the host command
or automatically pauses physics. The host must choose and test its response
for the target game. Component regressions exercise a host `StopPolicy`
fallback for overrun and stale-command callbacks, followed by explicit command
re-latching and restart; a game may choose another response.

`OnPolicyFault` stops policy inference and component ticks. The host must
choose a fallback before relying on a stopped controller. For a
component-owned spawned Robot, a host may bind `OnPolicyFault` to `StopPolicy`;
that releases and destroys the spawned Robot while the rest of the World
continues. For a claimed authored mesh, `StopPolicy` restores its captured
attachment and physics settings, which may include restoring a non-simulating
state. It is not a universal physical emergency stop.

After correcting the cause, set every required command channel again and call
`StartPolicy`. The
`AC_UE_INT_COMPONENT_016.HostFaultFallbackStopsOwnedRobotAndRestarts` Automation
case exercises a missing-ground fault, this spawned-Robot fallback, continued
unrelated Chaos motion, and restart after the ground and commands are restored:

```powershell
& $ueCmd $project '/Engine/Maps/Entry' `
  '-ExecCmds=Automation RunTests UERL.Integration.Policy.Component.AC_UE_INT_COMPONENT_016;Quit' `
  -unattended -nullrhi -nosound -NoSplash
```

The adjacent cases cover overrun clock reports, stale-channel rearming,
stop/reset from an overrun callback, and reset failure reporting. The stale
fallback case verifies that the host can stop, re-latch commands, and restart:

```powershell
& $ueCmd $project '/Engine/Maps/Entry' `
  '-ExecCmds=Automation RunTests UERL.Integration.Policy.Component.AC_UE_INT_COMPONENT_009+UERL.Integration.Policy.Component.AC_UE_INT_COMPONENT_010+UERL.Integration.Policy.Component.AC_UE_INT_COMPONENT_011+UERL.Integration.Policy.Component.AC_UE_INT_COMPONENT_012+UERL.Integration.Policy.Component.AC_UE_INT_COMPONENT_018;Quit' `
  -unattended -nullrhi -nosound -NoSplash
```

The case uses a real UE preview physics scene and bundled PhantomX assets. It
does not validate the target map or establish a physical safety guarantee for
another host's fallback.

<a id="policy-deployment-validation-evidence-boundary"></a>
### Evidence boundary

The UE Automation cases above exercise native plans, reset/query behavior,
fixed-action response, and component fault handling. Passing them does not
establish a held-out target-scene result. Record a target-scene run separately;
if the map, Robot assets, or Windows UE host is unavailable, mark that result
blocked and keep the behavioral release gate open. This procedure covers
static ground only.
