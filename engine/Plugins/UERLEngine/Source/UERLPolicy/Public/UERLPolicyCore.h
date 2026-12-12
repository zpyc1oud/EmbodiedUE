#pragma once

#include "CoreMinimal.h"
#include "UERLPolicyArtifact.h"
#include "UERLPolicyNetwork.h"
#include "UERLPolicyPlanRuntime.h"

/**
 * Host-supplied command channel values for one control step.
 *
 * Channels are declared by the observation plan's ``command`` operators.
 * Missing or wrong-width channels fail ``Evaluate``/``Step`` — never silent zero-fill.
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
 * Pure, UWorld-free policy execution core:
 * raw state + commands -> observation plan -> NNE -> action plan -> actuation targets.
 *
 * Keeps zero UWorld / AActor / USkeletalMeshComponent dependencies so host
 * controllers and pure in-memory unit tests share the exact same stepping engine.
 */
struct UERLPOLICY_API FUERLPolicyCore
{
	struct FStateCopySpan
	{
		int32 SrcOffset = 0;
		int32 DstOffset = 0;
		int32 Width = 0;
	};

	FUERLPolicyCore() = default;
	FUERLPolicyCore(FUERLPolicyCore&&) = default;
	FUERLPolicyCore& operator=(FUERLPolicyCore&&) = default;
	FUERLPolicyCore(const FUERLPolicyCore&) = delete;
	FUERLPolicyCore& operator=(const FUERLPolicyCore&) = delete;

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

	/** Load a .uerlpol artifact directly from memory without touching UE worlds or actors. */
	bool LoadArtifactFromBytes(TConstArrayView<uint8> ArtifactBytes, FString& OutError);

	/** Compile network, observation plan, and action plan against AvailableStateFields and ActuatorCount. */
	bool Compile(
		const TArray<FUERLFieldDescriptor>& AvailableStateFields,
		int32 ActuatorCount,
		FString& OutError,
		UNNEModelData* CookedModelData = nullptr);

	/**
	 * Execute observation plan -> network inference -> action plan using current RawState.
	 * Does not advance PreviousAction (call CommitActionHistory() once targets are accepted).
	 */
	bool Evaluate(
		const FUERLPolicyCommands& Commands,
		double ObservationDtSeconds,
		double EpisodeElapsedSeconds,
		bool bCaptureDiagnostics,
		TMap<FName, TArray<float>>& OutStepCommands,
		double& InOutInferenceMs,
		FString& OutError);

	/**
	 * Pure in-memory one-shot step: validates & copies InRawState, runs Evaluate(),
	 * and commits PreviousAction = Action on success.
	 */
	bool Step(
		TConstArrayView<float> InRawState,
		const FUERLPolicyCommands& Commands,
		double ObservationDtSeconds,
		double EpisodeElapsedSeconds,
		FString& OutError);

	/** Copy this core's selected state spans out of a union raw-state buffer (crossfade path). */
	void CopyStateFromUnion(TConstArrayView<float> UnionRawState);

	/** Commit the latest evaluated Action into PreviousAction for the next control step. */
	void CommitActionHistory();

	void ClearHistoryBuffers();
	void Reset();
};

/**
 * Pure, UWorld-free smoothstep scalar ramp shared by UERLPolicyRuntimeHost
 * for action-blend weight and actuator-strength scaling.
 */
struct UERLPOLICY_API FUERLScalarBlendRamp
{
	void Reset(float InitialValue);
	void BeginBlendIn(float TargetValue, float DurationSeconds);
	void SetTarget(float TargetValue, float DurationSeconds, float MinValue, float MaxValue);
	void SyncExternalProperty(float PropertyValue, float MinValue, float MaxValue);
	void Advance(float DeltaSeconds);

	float Value() const { return CurrentValue; }
	bool IsBlending() const { return BlendDuration > 0.0f; }

private:
	float CurrentValue = 1.0f;
	float StartValue = 1.0f;
	float TargetValue = 1.0f;
	float BlendElapsed = 0.0f;
	float BlendDuration = 0.0f;
	float LastSyncedProperty = 1.0f;
};

/**
 * Pure, UWorld-free per-channel command age tracker and one-shot timeout detector.
 */
struct UERLPOLICY_API FUERLCommandTimeoutTracker
{
	void Reset();
	void ResetAges();
	void TouchChannel(FName ChannelName);
	void RemoveChannel(FName ChannelName);

	/** Advance all tracked channel ages and return channels newly exceeding TimeoutSeconds. */
	TArray<TPair<FName, double>> Advance(double DeltaSeconds, float TimeoutSeconds);

	double GetAge(FName ChannelName) const;
	bool IsTimedOut(FName ChannelName) const;

private:
	TMap<FName, double> CommandAges;
	TSet<FName> TimedOutChannels;
};

/**
 * Pure, UWorld-free solver-clock accumulator and decimation-window gate.
 */
struct UERLPOLICY_API FUERLControlStepAccumulator
{
	enum class EClockAdvanceStatus : uint8
	{
		IgnoredStaleOrNonPositive,
		InvalidLastDt,
		Advanced,
	};

	struct FStepDecision
	{
		bool bShouldStep = false;
		double ObservationSeconds = 0.0;
		bool bOverrun = false;
		double GameSeconds = 0.0;
		double PhysicsSeconds = 0.0;
	};

	void ResetAccumulators();
	void SetBaseline(int32 Frame, double SolverTime);
	void AddGameDelta(double GameDeltaSeconds);

	EClockAdvanceStatus AdvanceSolverClock(int32 ClockFrame, double ClockSolverTime, double ClockLastDt);
	FStepDecision EvaluateStep(bool bBootstrapPending, double MinimumWindow, double MaximumWindow) const;

	double GetPhysicsSeconds() const { return AccumulatedPhysicsSeconds; }
	double GetGameSeconds() const { return AccumulatedGameSeconds; }
	int32 GetLastSolverFrame() const { return LastSolverFrame; }
	double GetLastSolverTime() const { return LastSolverTime; }

private:
	int32 LastSolverFrame = INDEX_NONE;
	double LastSolverTime = 0.0;
	double AccumulatedPhysicsSeconds = 0.0;
	double AccumulatedGameSeconds = 0.0;
};

/** Convert a UE-unit scalar command value (cm, cm/s, deg, deg/s) into SI units (m, m/s, rad, rad/s). */
UERLPOLICY_API float ConvertUERLValueUEToSI(float ValueUE, FName SIUnit);

/** Evaluate default tilt-angle and ground-clearance fall conditions without UWorld/UObject dependencies. */
UERLPOLICY_API bool EvaluateUERLDefaultFallCondition(
	bool bHasRootPose,
	bool bHasGroundClearance,
	float TiltAngleDegrees,
	float BodyClearanceCm,
	float FallTiltAngleDegrees,
	float MinBodyClearanceCm,
	FString& OutReason);

/** Validate that every element in Values is finite (neither NaN nor Inf). */
UERLPOLICY_API bool ValidateUERLFiniteValues(
	TConstArrayView<float> Values,
	const TCHAR* Label,
	FString& OutError);

/** Compute smoothstep crossfade alpha in [0, 1] for a hot-swap transition. */
UERLPOLICY_API float ComputeUERLCrossfadeAlpha(float ElapsedSeconds, float DurationSeconds);

/** Blend ActiveTargets toward remapped PendingTargets by Alpha in [0, 1]. */
UERLPOLICY_API void BlendUERLActuatorTargets(
	TConstArrayView<float> ActiveTargets,
	TConstArrayView<float> PendingTargets,
	TConstArrayView<int32> PendingRemap,
	float Alpha,
	TArray<float>& OutBlended);

/** Lerp InOutTargets from Baseline toward InOutTargets by ActionWeight. */
UERLPOLICY_API void BlendUERLTargetsWithBaseline(
	TConstArrayView<float> Baseline,
	TArrayView<float> InOutTargets,
	float ActionWeight);
