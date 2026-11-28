#pragma once

#include "CoreMinimal.h"
#include "Components/ActorComponent.h"
#include "UERLPolicyArtifactAsset.h"
#include "UERLPolicyController.h"
#include "UERLPolicyComponent.generated.h"

class USkeletalMeshComponent;
#if WITH_EDITOR
class FDataValidationContext;
#endif

/** High-level lifecycle state of a UUERLPolicyComponent instance. */
UENUM(BlueprintType)
enum class EUERLPolicyRuntimeState : uint8
{
	Stopped,
	Bootstrapping,
	Active,
	Blending,
	Crossfading,
	Faulted
};

/** Blueprint-safe command channel description derived from the artifact plan. */
USTRUCT(BlueprintType)
struct UERLPOLICY_API FUERLPolicyCommandChannelInfo
{
	GENERATED_BODY()

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Policy")
	FName Name;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Policy")
	int32 Width = 0;
};

/** One named host command input captured at a completed policy control step. */
USTRUCT(BlueprintType)
struct UERLPOLICY_API FUERLPolicyCommandSample
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "Policy")
	FName Channel;

	UPROPERTY(BlueprintReadOnly, Category = "Policy")
	TArray<float> Values;

	UPROPERTY(BlueprintReadOnly, Category = "Policy")
	double AgeSeconds = 0.0;
};

/** Name and scalar width for one packed Robot raw-state segment. */
USTRUCT(BlueprintType)
struct UERLPOLICY_API FUERLPolicyStateFieldSample
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "Policy")
	FName Name;

	UPROPERTY(BlueprintReadOnly, Category = "Policy")
	int32 Width = 0;
};

/** Zero-allocation O(1) telemetry summary for HUDs, Blueprints, and hooks. */
USTRUCT(BlueprintType)
struct UERLPOLICY_API FUERLPolicyTelemetrySummary
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "Policy")
	EUERLPolicyRuntimeState State = EUERLPolicyRuntimeState::Stopped;

	UPROPERTY(BlueprintReadOnly, Category = "Policy")
	int64 ControlFrameSequence = 0;

	UPROPERTY(BlueprintReadOnly, Category = "Policy")
	float EffectiveActionWeight = 1.0f;

	UPROPERTY(BlueprintReadOnly, Category = "Policy")
	float EffectiveTorqueScale = 1.0f;

	UPROPERTY(BlueprintReadOnly, Category = "Policy")
	float ObservationDtSeconds = 0.0f;

	UPROPERTY(BlueprintReadOnly, Category = "Policy")
	float LastSolverStepSeconds = 0.0f;

	UPROPERTY(BlueprintReadOnly, Category = "Policy")
	int32 EffectiveDecimation = 0;

	UPROPERTY(BlueprintReadOnly, Category = "Policy")
	float LastInferenceTimeMs = 0.0f;

	UPROPERTY(BlueprintReadOnly, Category = "Policy")
	FVector RootLocation = FVector::ZeroVector;

	UPROPERTY(BlueprintReadOnly, Category = "Policy")
	FQuat RootRotation = FQuat::Identity;

	UPROPERTY(BlueprintReadOnly, Category = "Policy")
	FVector ActualRootVelocityMps = FVector::ZeroVector;

	UPROPERTY(BlueprintReadOnly, Category = "Policy")
	FVector ActualRootAngularVelocityRadPerSec = FVector::ZeroVector;

	UPROPERTY(BlueprintReadOnly, Category = "Policy")
	float ActualRootYawRateRadPerSec = 0.0f;

	UPROPERTY(BlueprintReadOnly, Category = "Policy")
	float RootHeightMeters = 0.0f;

	UPROPERTY(BlueprintReadOnly, Category = "Policy")
	float RootTiltDegrees = 0.0f;

	UPROPERTY(BlueprintReadOnly, Category = "Policy")
	float GroundClearanceMeters = 0.0f;

	UPROPERTY(BlueprintReadOnly, Category = "Policy")
	bool bHasGroundClearance = false;

	UPROPERTY(BlueprintReadOnly, Category = "Policy")
	int32 ActiveContactCount = 0;

	UPROPERTY(BlueprintReadOnly, Category = "Policy")
	bool bFallDetected = false;

	UPROPERTY(BlueprintReadOnly, Category = "Policy")
	FName ActiveTaskId;

	UPROPERTY(BlueprintReadOnly, Category = "Policy")
	FName ActiveRobotId;
};

/** Inputs, outputs, and clocks aligned to one completed policy control frame. */
USTRUCT(BlueprintType)
struct UERLPOLICY_API FUERLPolicyControlFrameSnapshot
{
	GENERATED_BODY()

	/** True when this is the first decision after StartPolicy or an explicit reset. */
	UPROPERTY(BlueprintReadOnly, Category = "Policy")
	bool bBootstrap = false;

	UPROPERTY(BlueprintReadOnly, Category = "Policy")
	int64 Sequence = 0;

	UPROPERTY(BlueprintReadOnly, Category = "Policy")
	int32 SolverFrame = INDEX_NONE;

	UPROPERTY(BlueprintReadOnly, Category = "Policy")
	double SolverTimeSeconds = 0.0;

	UPROPERTY(BlueprintReadOnly, Category = "Policy")
	double GameElapsedSeconds = 0.0;

	UPROPERTY(BlueprintReadOnly, Category = "Policy")
	double PhysicsElapsedSeconds = 0.0;

	UPROPERTY(BlueprintReadOnly, Category = "Policy")
	double ObservationDtSeconds = 0.0;

	UPROPERTY(BlueprintReadOnly, Category = "Policy")
	double LastSolverStepSeconds = 0.0;

	UPROPERTY(BlueprintReadOnly, Category = "Policy")
	TArray<FUERLPolicyStateFieldSample> RawStateFields;

	UPROPERTY(BlueprintReadOnly, Category = "Policy")
	TArray<float> RawState;

	/** Exact network input after observation-plan transforms, including history and timing features. */
	UPROPERTY(BlueprintReadOnly, Category = "Policy")
	TArray<float> Observation;

	/** previous_action value consumed by the observation/action plans in this frame. */
	UPROPERTY(BlueprintReadOnly, Category = "Policy")
	TArray<float> PreviousAction;

	/** Raw network output before action-plan decoding. */
	UPROPERTY(BlueprintReadOnly, Category = "Policy")
	TArray<float> Action;

	/** Decoded physical targets applied to the Robot actuators. */
	UPROPERTY(BlueprintReadOnly, Category = "Policy")
	TArray<float> ActuatorTargets;

	UPROPERTY(BlueprintReadOnly, Category = "Policy")
	TArray<FUERLPolicyCommandSample> Commands;
};

DECLARE_DYNAMIC_MULTICAST_DELEGATE_ThreeParams(
	FUERLPolicyControlStepOverrunSignature,
	float,
	GameSeconds,
	float,
	PhysicsSeconds,
	float,
	ObservationSeconds);
DECLARE_DYNAMIC_MULTICAST_DELEGATE_TwoParams(
	FUERLPolicyCommandStaleSignature,
	FName,
	Channel,
	float,
	StaleSeconds);
DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(
	FUERLPolicyControlFrameCompletedSignature,
	const FUERLPolicyControlFrameSnapshot&,
	Frame);
DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FUERLPolicyFaultSignature, FString, Reason);
DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(
	FUERLPolicyPhysicsBaselineMismatchSignature,
	FString,
	Report);
DECLARE_DYNAMIC_MULTICAST_DELEGATE(FUERLPolicyLifecycleSignature);
DECLARE_DYNAMIC_MULTICAST_DELEGATE_TwoParams(
	FUERLPolicyHotSwappedSignature,
	UUERLPolicyArtifactAsset*,
	OldArtifact,
	UUERLPolicyArtifactAsset*,
	NewArtifact);
DECLARE_DYNAMIC_MULTICAST_DELEGATE_ThreeParams(
	FUERLPolicyRobotFallenSignature,
	FString,
	Reason,
	float,
	TiltDegrees,
	float,
	GroundClearanceMeters);
DECLARE_DYNAMIC_MULTICAST_DELEGATE_ThreeParams(
	FUERLPolicyContactChangedSignature,
	FName,
	ContactSourceName,
	bool,
	bInContact,
	float,
	ForceNewtons);

/** Stable in-game policy component. Start/Stop are explicit and per-instance. */
UCLASS(ClassGroup = (UERL), BlueprintType, Blueprintable, meta = (BlueprintSpawnableComponent))
class UERLPOLICY_API UUERLPolicyComponent : public UActorComponent
{
	GENERATED_BODY()

public:
	UUERLPolicyComponent();

	// === Top-level gameplay properties ===

	/** Cooked policy bytes and the explicit mesh dependency used by this instance. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Policy")
	TObjectPtr<UUERLPolicyArtifactAsset> Artifact = nullptr;

	/** Start on the first tick after BeginPlay. Turn off to bind events and SetCommand, then call StartPolicy. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Policy")
	bool bAutoStart = true;

	/** Optional 2D linear speed cap for SetPlanarVelocityCommand (<= 0 disables clamping; raw SetCommand is untouched). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Policy", meta = (ClampMin = "0.0"))
	float MaxLinearSpeedMps = 0.0f;

	/** Toggle lightweight runtime debug HUD presentation when paired with a HUD overlay widget. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Policy")
	bool bShowDebugHUD = false;

	// === Advanced binding & runtime setup ===

	/** Claim one authored mesh on the owner instead of spawning a new Actor. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Policy", meta = (AdvancedDisplay))
	bool bClaimOwnerMesh = true;

	/** Optional explicit owner mesh; required when an owner has multiple matching meshes. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Policy", meta = (AdvancedDisplay))
	TObjectPtr<USkeletalMeshComponent> OwnerMesh = nullptr;

	/** Explicit actors for the declared input's logical "ground" binding. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Policy|Inputs", meta = (AdvancedDisplay))
	TArray<TObjectPtr<AActor>> InputGroundActors;

	/** Trace channel used for ground, support, clearance, and pose-reset queries when InputGroundActors is empty. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Policy|Inputs")
	TEnumAsByte<ETraceTypeQuery> GroundTraceChannel = TraceTypeQuery1;

	/** Zero disables stale-command diagnostics. This is not a control-period setting. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Policy", meta = (ClampMin = "0.0", AdvancedDisplay))
	double CommandStalenessSeconds = 0.0;

	/** When true, promote physics timing warnings/instability risks to hard StartPolicy/HotSwapPolicy failures. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Policy", meta = (AdvancedDisplay))
	bool bStrictPhysicsTimingCheck = false;

	// === Tier 2: Blending, torque scaling & hot-swap ===

	/** Physical target blend weight between reference baseline (0) and policy target (1). 1.0 bypasses interpolation. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Policy|Blending", meta = (ClampMin = "0.0", ClampMax = "1.0", AdvancedDisplay))
	float ActionWeight = 1.0f;

	/** Actuator gain & effort multiplier in [0, 2]. 1.0 bypasses scaling; 0.0 releases joints into free ragdoll. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Policy|Blending", meta = (ClampMin = "0.0", ClampMax = "2.0", AdvancedDisplay))
	float TorqueScale = 1.0f;

	/** Optional ramp-in duration from baseline pose to ActionWeight after StartPolicy. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Policy|Blending", meta = (ClampMin = "0.0", AdvancedDisplay))
	float BlendInSeconds = 0.0f;

	/** Default crossfade duration used when calling HotSwapPolicy with negative duration or UI helpers. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Policy|Blending", meta = (ClampMin = "0.0", AdvancedDisplay))
	float HotSwapCrossfadeSeconds = 0.25f;

	// === Tier 3: Safety & contact monitoring ===

	/** Enable automatic fall evaluation and OnRobotFallen event emission. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Policy|Safety", meta = (AdvancedDisplay))
	bool bEnableFallDetection = false;

	/** Root up-vector tilt angle threshold (degrees) for default fall detection. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Policy|Safety", meta = (ClampMin = "1.0", ClampMax = "179.0", EditCondition = "bEnableFallDetection", AdvancedDisplay))
	float FallTiltAngleDegrees = 70.0f;

	/** Minimum ground clearance (meters) for default fall detection when clearance is observed (<= 0 disables). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Policy|Safety", meta = (ClampMin = "0.0", EditCondition = "bEnableFallDetection", AdvancedDisplay))
	float FallMinClearanceMeters = 0.0f;

	/** Force threshold (Newtons) used when a contact source only exposes ContactForce without geometric Contact. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Policy|Safety", meta = (ClampMin = "0.0", AdvancedDisplay))
	float ContactForceThresholdNewtons = 1.0f;

	/** When empty, automatically tracks all Contact / ContactForce fields in the artifact observation plan. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Policy|Safety", meta = (AdvancedDisplay))
	TArray<FName> MonitoredContactFields;

	// === Events ===

	UPROPERTY(BlueprintAssignable, Category = "Policy|Events")
	FUERLPolicyControlStepOverrunSignature OnControlStepOverrun;

	/** Fires after a successful reset-input or completed-window policy decision when bound. */
	UPROPERTY(BlueprintAssignable, Category = "Policy|Events")
	FUERLPolicyControlFrameCompletedSignature OnControlStepCompleted;

	UPROPERTY(BlueprintAssignable, Category = "Policy|Events")
	FUERLPolicyCommandStaleSignature OnCommandStale;

	UPROPERTY(BlueprintAssignable, Category = "Policy|Events")
	FUERLPolicyFaultSignature OnPolicyFault;

	UPROPERTY(BlueprintAssignable, Category = "Policy|Events")
	FUERLPolicyPhysicsBaselineMismatchSignature OnPhysicsBaselineMismatch;

	UPROPERTY(BlueprintAssignable, Category = "Policy|Events")
	FUERLPolicyLifecycleSignature OnPolicyStarted;

	UPROPERTY(BlueprintAssignable, Category = "Policy|Events")
	FUERLPolicyLifecycleSignature OnPolicyStopped;

	UPROPERTY(BlueprintAssignable, Category = "Policy|Events")
	FUERLPolicyHotSwappedSignature OnPolicyHotSwapped;

	UPROPERTY(BlueprintAssignable, Category = "Policy|Events")
	FUERLPolicyRobotFallenSignature OnRobotFallen;

	UPROPERTY(BlueprintAssignable, Category = "Policy|Events")
	FUERLPolicyContactChangedSignature OnFootContactChanged;

	// === Lifecycle ===

	/** Load, validate, claim/spawn, and arm the first PrePhysics bootstrap. */
	UFUNCTION(BlueprintCallable, Category = "UERL|Policy")
	bool StartPolicy();

	/** Stop inference and release only resources owned by this component. */
	UFUNCTION(BlueprintCallable, Category = "UERL|Policy")
	void StopPolicy();

	/** Clear policy history, contacts, terrain caches, and solver accumulation. */
	UFUNCTION(BlueprintCallable, Category = "UERL|Policy")
	bool SoftReset();

	/** Reset the live robot pose without destroying a spawned Actor. */
	UFUNCTION(BlueprintCallable, Category = "UERL|Policy")
	bool ResetToReferencePose();

	// === Tier 1: Generic declarative command setters ===

	/** Latch one scalar command channel (required width 1). */
	UFUNCTION(BlueprintCallable, Category = "UERL|Policy|Commands")
	bool SetCommandScalar(FName Channel, float Value);

	/** Latch one 2D vector command channel (required width 2). */
	UFUNCTION(BlueprintCallable, Category = "UERL|Policy|Commands")
	bool SetCommandVector2D(FName Channel, FVector2D Value);

	/** Latch one 3D vector command channel (required width 3). */
	UFUNCTION(BlueprintCallable, Category = "UERL|Policy|Commands")
	bool SetCommandVector(FName Channel, FVector Value);

	/** Latch one host command channel; values are copied per component instance. */
	UFUNCTION(BlueprintCallable, Category = "UERL|Policy|Commands")
	bool SetCommand(FName Channel, const TArray<float>& Values);

	/** Convenience planar velocity packer (Forward, Lateral, YawRate) respecting MaxLinearSpeedMps. */
	UFUNCTION(BlueprintCallable, Category = "UERL|Policy|Commands", meta = (AdvancedDisplay = "Channel"))
	bool SetPlanarVelocityCommand(
		float ForwardMps,
		float LateralMps,
		float YawRateRadPerSec,
		FName Channel = TEXT("velocity"));

	/** Pre-latch a command channel declared by a target artifact prior to HotSwapPolicy. */
	UFUNCTION(BlueprintCallable, Category = "UERL|Policy|Commands")
	bool SetPendingCommand(
		UUERLPolicyArtifactAsset* TargetArtifact,
		FName Channel,
		const TArray<float>& Values);

	// === Tier 2: Blending, torque scaling, hot-swap & O(1) telemetry ===

	/** Smoothly or immediately update physical target ActionWeight in [0, 1]. */
	UFUNCTION(BlueprintCallable, Category = "UERL|Policy|Blending")
	bool SetActionWeight(float NewWeight, float BlendDurationSeconds = 0.0f);

	/** Smoothly or immediately update actuator TorqueScale in [0, 2] (0 = free ragdoll, 1 = nominal). */
	UFUNCTION(BlueprintCallable, Category = "UERL|Policy|Blending")
	bool SetTorqueScale(float NewScale, float BlendDurationSeconds = 0.0f);

	/** Hot-swap to another policy asset on the live robot without resetting pose. */
	UFUNCTION(BlueprintCallable, Category = "UERL|Policy")
	bool HotSwapPolicy(
		UUERLPolicyArtifactAsset* NewArtifact,
		float CrossfadeSeconds = 0.25f,
		bool bPreserveLatchedCommands = true);

	UFUNCTION(BlueprintPure, Category = "UERL|Policy")
	EUERLPolicyRuntimeState GetRuntimeState() const { return RuntimeState; }

	/** Read O(1) zero-allocation runtime telemetry from the latest completed step. */
	UFUNCTION(BlueprintPure, Category = "UERL|Policy")
	void GetTelemetrySummary(FUERLPolicyTelemetrySummary& OutSummary) const;

	// === Tier 3: Overridable Blueprint & C++ hooks ===

	/** Overridable fall predicate; default evaluates RootTiltDegrees and GroundClearanceMeters. */
	UFUNCTION(BlueprintNativeEvent, Category = "UERL|Policy|Hooks")
	bool EvaluateFallCondition(const FUERLPolicyTelemetrySummary& Telemetry, FString& OutReason) const;
	virtual bool EvaluateFallCondition_Implementation(
		const FUERLPolicyTelemetrySummary& Telemetry,
		FString& OutReason) const;

	/** Overridable physical target post-processor; outputs are validated for finiteness before applying. */
	UFUNCTION(BlueprintNativeEvent, Category = "UERL|Policy|Hooks")
	void PostProcessActionTargets(
		const FUERLPolicyTelemetrySummary& Telemetry,
		UPARAM(ref) TArray<float>& InOutTargets);
	virtual void PostProcessActionTargets_Implementation(
		const FUERLPolicyTelemetrySummary& Telemetry,
		TArray<float>& InOutTargets);

	// === Introspection ===

	/** Return command names and widths derived from the artifact observation plan. */
	UFUNCTION(BlueprintPure, Category = "UERL|Policy")
	TArray<FUERLPolicyCommandChannelInfo> GetRequiredCommandChannels() const;

	UFUNCTION(BlueprintPure, Category = "UERL|Policy")
	bool IsRunning() const { return bRunning; }

	/** True until the first policy step after StartPolicy, SoftReset, or pose reset. */
	UFUNCTION(BlueprintPure, Category = "UERL|Policy")
	bool IsBootstrapPending() const { return bBootstrapPending; }

	/** Last completed decision sequence; remains monotonic across policy restarts. */
	UFUNCTION(BlueprintPure, Category = "UERL|Policy")
	int64 GetControlFrameSequence() const { return ControlFrameSequence; }

	UFUNCTION(BlueprintPure, Category = "UERL|Policy")
	FString GetLastError() const { return LastError; }

	/** Live skeletal mesh transform after Start. Not the component owner. */
	UFUNCTION(BlueprintPure, Category = "UERL|Policy")
	bool GetRobotTransform(FTransform& OutTransform) const;

	/** Internal timing probe used by integration tests and diagnostics. */
	const FUERLControlTiming& GetLastControlTiming() const { return Controller.LastControlTiming(); }

	virtual void OnRegister() override;
	virtual void SetComponentTickEnabled(bool bEnabled) override;
	virtual void BeginPlay() override;
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;
	virtual void TickComponent(
		float DeltaTime,
		ELevelTick TickType,
		FActorComponentTickFunction* ThisTickFunction) override;

#if WITH_EDITOR
	virtual EDataValidationResult IsDataValid(FDataValidationContext& Context) const override;
#endif

protected:
	virtual void RegisterComponentTickFunctions(bool bRegister) override;

private:
	struct FCachedContactEntry
	{
		FName SourceName;
		int32 ContactOffset = INDEX_NONE;
		int32 ForceOffset = INDEX_NONE;
		bool bUseForceThreshold = false;
		bool bPreviousInContact = false;
	};

	FActorComponentTickFunction BootstrapTickFunction;
	bool ResolveOwnerMesh(USkeletalMeshComponent*& OutMesh, FString& OutError) const;
	bool StartFailure(const FString& Error, bool bPhysicsMismatch = false);
	void Fault(const FString& Error);
	void RefreshSolverBaseline();
	void ResetCommandAges();
	void RefreshHookOverrideFlags();
	void RebuildStateFieldCaches();
	void UpdateTelemetryFromController(bool bUpdateFallState);
	bool EvaluateDefaultFallCondition(const FUERLPolicyTelemetrySummary& Telemetry, FString& OutReason) const;
	void AdvanceBlendRamps(float DeltaSeconds);
	void SyncTorqueScaleToController();
	void RefreshRuntimeState();
	void BroadcastControlFrameSnapshot(
		double GameSeconds,
		double PhysicsSeconds,
		int32 SolverFrame,
		double SolverTimeSeconds);
	/** Re-arm the running state after Start/SoftReset/ResetToReferencePose. */
	void RearmPolicyLoop();

	FUERLPolicyController Controller;
	TMap<FName, TArray<float>> LatchedCommands;
	TMap<FName, double> CommandAges;
	TSet<FName> StaleChannels;

	// Cached artifact timing so TickComponent never re-parses ArtifactBytes.
	TWeakObjectPtr<UUERLPolicyArtifactAsset> CachedArtifactPtr;
	TWeakObjectPtr<UUERLPolicyArtifactAsset> PendingHotSwapArtifact;
	FUERLPolicyArtifactTiming CachedTiming;

	// Blending & torque ramp state.
	float EffectiveActionWeight = 1.0f;
	float StartActionWeight = 1.0f;
	float TargetActionWeight = 1.0f;
	float ActionWeightBlendElapsed = 0.0f;
	float ActionWeightBlendDuration = 0.0f;
	float LastSyncedActionWeightProp = 1.0f;

	float EffectiveTorqueScale = 1.0f;
	float StartTorqueScale = 1.0f;
	float TargetTorqueScale = 1.0f;
	float TorqueScaleBlendElapsed = 0.0f;
	float TorqueScaleBlendDuration = 0.0f;
	float LastSyncedTorqueScaleProp = 1.0f;
	float AppliedTorqueScale = 1.0f;

	// O(1) cached RawState offsets & hook override flags.
	int32 RootBodyPoseOffset = INDEX_NONE;
	int32 RootLinVelOffset = INDEX_NONE;
	int32 RootAngVelOffset = INDEX_NONE;
	int32 RootGroundClearanceOffset = INDEX_NONE;
	TArray<FCachedContactEntry> CachedContactFields;
	bool bHasBlueprintPostProcessOverride = false;
	bool bHasBlueprintFallOverride = false;
	bool bHasNativeSubclass = false;
	bool bFallDetected = false;
	FUERLPolicyTelemetrySummary LatestTelemetry;

	EUERLPolicyRuntimeState RuntimeState = EUERLPolicyRuntimeState::Stopped;
	bool bRunning = false;
	bool bBootstrapPending = false;
	bool bFaulted = false;
	bool bWarnedOwnerTimeDilation = false;
	int32 LastSolverFrame = INDEX_NONE;
	double LastSolverTime = 0.0;
	double AccumulatedPhysicsSeconds = 0.0;
	double AccumulatedGameSeconds = 0.0;
	uint64 LifecycleGeneration = 0;
	int64 ControlFrameSequence = 0;
	FString LastError;
	FString LastLoggedSetCommandError;
};
