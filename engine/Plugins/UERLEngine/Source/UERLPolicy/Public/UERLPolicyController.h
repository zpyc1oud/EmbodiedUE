#pragma once

#include "CoreMinimal.h"
#include "Templates/Function.h"
#include "Templates/UniquePtr.h"
#include "UERLPolicyArtifact.h"
#include "UERLPolicyNetwork.h"
#include "UERLPolicyPlanRuntime.h"
#include "UERLSkeletalMeshRobotRuntime.h"

/**
 * Host-supplied command channel values for one control step.
 *
 * Channels are declared by the observation plan's ``command`` operators.
 * Missing or wrong-width channels fail ``Step`` — never silent zero-fill.
 */
struct UERLPOLICY_API FUERLPolicyCommands
{
	void Set(FName Channel, TConstArrayView<float> Values);
	const TArray<float>* Find(FName Channel) const;
	void Reset();

private:
	TMap<FName, TArray<float>> Channels;
};

/** One required host command channel (name + width) derived from the artifact. */
struct UERLPOLICY_API FUERLPolicyCommandChannel
{
	FName Name;
	int32 Width = 0;
};

/**
 * Controller config: artifact + asset + world placement only.
 *
 * Intentionally has no actuator or observation enumeration fields — those are
 * derived from the artifact's plans and ``robot_runtime`` segment so misuse
 * cannot be expressed.
 */
struct UERLPOLICY_API FUERLPolicyControllerConfig
{
	FString ArtifactPath;
	FString AssetPath;
	FVector GroundOrigin = FVector::ZeroVector;
	FVector GroundNormal = FVector::UpVector;
	TArray<TWeakObjectPtr<AActor>> TerrainQueryActors;
	/** Host actor excluded from deployment pose-reset probes. */
	TWeakObjectPtr<AActor> GroundQueryIgnoreActor;
	double InitialRootHeightMeters = 0.0;
	/** When true, claim an authored SkeletalMesh on the owner. */
	bool bClaimAuthoredActor = false;
	/** Direct runtime owner mesh; null preserves provider search behavior. */
	USkeletalMeshComponent* ClaimedMesh = nullptr;
	/** Spawn placement supplied by a component owner. */
	FTransform PlacementTransform = FTransform::Identity;
	bool bHasPlacementTransform = false;
	ECollisionChannel GroundTraceChannel = ECC_WorldStatic;
	bool bPreserveAuthoredCollisionProfile = true;
};

/** Timing for one completed control window and its last solver sub-step. */
struct UERLPOLICY_API FUERLControlTiming
{
	/** Current completed-window duration, clamped only for policy observation. */
	double ObservationDtSeconds = 0.0;
	/** Completed solver dt for contact forces; zero for a pre-physics bootstrap. */
	double LastSolverStepSeconds = 0.0;

	bool IsValid(bool bBootstrap = false) const
	{
		return FMath::IsFinite(ObservationDtSeconds) && ObservationDtSeconds > 0.0
			&& FMath::IsFinite(LastSolverStepSeconds)
			&& (bBootstrap ? LastSolverStepSeconds == 0.0 : LastSolverStepSeconds > 0.0);
	}
};

#if WITH_DEV_AUTOMATION_TESTS || !UE_BUILD_SHIPPING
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
#endif

/**
 * Robot-agnostic policy control loop:
 * collect state -> observation plan -> NNE -> action plan -> apply commands.
 */
class UERLPOLICY_API FUERLPolicyController
{
public:
	FUERLPolicyController();
	~FUERLPolicyController();

	FUERLPolicyController(const FUERLPolicyController&) = delete;
	FUERLPolicyController& operator=(const FUERLPolicyController&) = delete;

	bool Initialize(UWorld& World, const FUERLPolicyControllerConfig& Config, FString& OutError);
	/** Initialize from cooked asset bytes; no source .uerlpol file is required. */
	bool InitializeFromBytes(
		UWorld& World,
		TConstArrayView<uint8> ArtifactBytes,
		const FUERLPolicyControllerConfig& Config,
		FString& OutError);

	/**
	 * Hot-swap to a new policy artifact on the live robot without resetting physics pose.
	 * When BlendDurationSeconds <= 0, swaps immediately; otherwise smoothstep-crossfades
	 * decoded targets while running both pipelines against the shared robot runtime.
	 */
	bool BeginHotSwap(
		UWorld& World,
		TConstArrayView<uint8> NewArtifactBytes,
		const FUERLPolicyControllerConfig& NewConfig,
		float BlendDurationSeconds,
		bool& bOutCompletedImmediately,
		FString& OutError);

	/** One control step. Missing command channels error; optionally retain snapshot-only inputs. */
	bool Step(
		const FUERLPolicyCommands& Commands,
		const FUERLControlTiming& Timing,
		FString& OutError,
		bool bCaptureDiagnostics = false,
		bool bBootstrap = false,
		const TFunctionRef<bool(TArray<float>&, FString&)>* TargetModifier = nullptr);

	/** Scale actuator gains/effort limits in [0, 2]; 1.0 bypasses, 0.0 is free ragdoll. */
	bool SetTorqueScale(float Scale, FString& OutError);
	float GetTorqueScale() const { return CurrentTorqueScale; }

	/** Clear previous-action / working buffers; robot pose is left to the host. */
	void Reset();
	/** Release spawned/claimed robot resources while retaining no running state. */
	void Shutdown();
	/** Reset the live robot pose to the runtime reference pose. */
	bool ResetToReferencePose(FString& OutError);

	/** Current raw robot state for host command math (e.g. pursuit). */
	bool CollectState(TArray<float>& OutState, FString& OutError) const;
	/** Live robot Actor transform after Start (spawned Slot owner or claimed owner). */
	bool GetRobotTransform(FTransform& OutTransform, FString& OutError) const;
	/** Controlled mesh for explicit physics sync; null for the spawned path. */
	USkeletalMeshComponent* GetControlledMeshComponent() const
	{
		return Robot.GetControlledMeshComponent();
	}
	/** Read the World solver clock associated with the initialized Robot. */
	bool ReadCompletedSolverClock(FUERLSolverClockSnapshot& OutClock, FString& OutError) const
	{
		return Robot.ReadCompletedSolverClock(OutClock, OutError);
	}

	/** Artifact-required command channels and widths for host self-check. */
	const TArray<FUERLPolicyCommandChannel>& RequiredCommands() const;
	/** Union of active + pending required command channels during crossfade. */
	TArray<FUERLPolicyCommandChannel> EffectiveRequiredCommands() const;
	/** Timing consumed by the most recent successful control step. */
	const FUERLControlTiming& LastControlTiming() const { return LastTiming; }
	const FUERLPolicyArtifactTiming& ActiveTiming() const;
	const FUERLPolicyArtifact& ActiveArtifact() const;
	const TArray<float>& BaselineActuatorTargets() const;
	FName GetRootBodyName() const { return Robot.GetRootBodyName(); }
	bool IsFixedBase() const { return Robot.IsFixedBase(); }
	double LastInferenceTimeMs() const { return LastInferenceMilliseconds; }
	bool IsCrossfading() const { return PendingPipeline.IsValid(); }
	/** Returns true once on the Step that promoted a crossfading PendingPipeline to Active. */
	bool ConsumeHotSwapCompleted();

	/** State field layout matching ``CollectState`` (same order as observation plan requirements). */
	const TArray<FUERLFieldDescriptor>& GetSelectedStateFields() const;
	const TArray<float>& LastRawState() const;
	const TArray<float>& LastObservation() const;
	/** Empty after steps that did not request diagnostic capture. */
	const TArray<float>& LastPreviousAction() const { return LastPreviousActionInput; }
	const TArray<float>& LastAction() const;
	const TArray<float>& LastActuatorTargets() const;
	/** Empty after steps that did not request diagnostic capture. */
	const TMap<FName, TArray<float>>& LastCommands() const { return LastStepCommands; }

#if WITH_DEV_AUTOMATION_TESTS || !UE_BUILD_SHIPPING
	using FTraceStepCallback = TFunction<void(const FUERLPolicyStepTrace&)>;
	/** Attach or clear an internal C++ step trace probe (preserved across Reset, cleared on Shutdown). */
	void SetTraceStepCallback(FTraceStepCallback InCallback);
	bool HasTraceStepCallback() const { return static_cast<bool>(TraceStepCallback); }
#endif

	bool IsInitialized() const { return bInitialized; }

private:
#if WITH_DEV_AUTOMATION_TESTS
	friend class FUERLPolicyControllerResetBuffersTest;
#endif
	struct FStateCopySpan
	{
		int32 SrcOffset = 0;
		int32 DstOffset = 0;
		int32 Width = 0;
	};

	struct FPolicyPipeline
	{
		FUERLPolicyArtifact Artifact;
		FUERLPlanRuntime ObservationRuntime;
		FUERLPlanRuntime ActionRuntime;
		FUERLPolicyNetwork Network;
		TArray<FUERLFieldDescriptor> SelectedStateFields;
		TArray<FUERLPolicyCommandChannel> RequiredCommandChannels;
		TArray<float> BaselineTargets;
		TArray<float> RawState;
		TArray<float> Observation;
		TArray<float> Action;
		TArray<float> Targets;
		TArray<float> PreviousAction;
		TArray<FStateCopySpan> UnionStateCopyMap;
		TArray<int32> ActuatorRemap;

		void Reset();
		void ClearHistoryBuffers();
	};

	bool BuildRuntimeConfigFromArtifact(
		const FUERLPolicyArtifact& InArtifact,
		const FUERLPolicyControllerConfig& Config,
		FUERLSkeletalMeshRobotRuntimeConfig& OutRuntimeConfig,
		FString& OutError) const;
	bool CompilePipeline(
		FPolicyPipeline& Pipeline,
		const TArray<FUERLFieldDescriptor>& AvailableStateFields,
		int32 ActuatorCount,
		FString& OutError) const;
	bool EvaluatePipeline(
		FPolicyPipeline& Pipeline,
		const FUERLPolicyCommands& Commands,
		double ObservationDtSeconds,
		bool bCaptureDiagnostics,
		TMap<FName, TArray<float>>& OutStepCommands,
		double& InOutInferenceMs,
		FString& OutError);

	bool bInitialized = false;
	bool bHotSwapJustCompleted = false;
	float CurrentTorqueScale = 1.0f;
	double LastInferenceMilliseconds = 0.0;
	float CrossfadeDurationSeconds = 0.0f;
	float CrossfadeElapsedSeconds = 0.0f;
	double EpisodeElapsedSeconds = 0.0;
	FUERLControlTiming LastTiming;

	FUERLSkeletalMeshRobotRuntime Robot;
	FPolicyPipeline ActivePipeline;
	TUniquePtr<FPolicyPipeline> PendingPipeline;
	FUERLSkeletalMeshRobotRuntimeConfig PendingFinalRuntimeConfig;
	TArray<float> UnionRawState;
	TArray<float> AppliedTargets;
	bool bUseAppliedTargets = false;
	TArray<float> LastPreviousActionInput;
	TMap<FName, TArray<float>> LastStepCommands;
#if WITH_DEV_AUTOMATION_TESTS || !UE_BUILD_SHIPPING
	FTraceStepCallback TraceStepCallback;
#endif
};
