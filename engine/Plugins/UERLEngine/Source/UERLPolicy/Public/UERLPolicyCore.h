#pragma once

#include "CoreMinimal.h"
#include "UERLPolicyArtifact.h"
#include "UERLPolicyNetwork.h"
#include "UERLPolicyPlanRuntime.h"

struct UERLPOLICY_API FUERLPolicyCommands
{
	void Set(FName Channel, TConstArrayView<float> Values);
	const TArray<float>* Find(FName Channel) const;
	void Reset();

private:
	TMap<FName, TArray<float>> Channels;
};

struct UERLPOLICY_API FUERLPolicyCommandChannel
{
	FName Name;
	int32 Width = 0;
};

struct UERLPOLICY_API FUERLPolicyCore
{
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

	bool LoadArtifactFromBytes(TConstArrayView<uint8> ArtifactBytes, FString& OutError);

	bool Compile(
		const TArray<FUERLFieldDescriptor>& AvailableStateFields,
		int32 ActuatorCount,
		FString& OutError,
		UNNEModelData* CookedModelData = nullptr);

	bool Evaluate(
		const FUERLPolicyCommands& Commands,
		double ObservationDtSeconds,
		double EpisodeElapsedSeconds,
		bool bCaptureDiagnostics,
		TMap<FName, TArray<float>>& OutStepCommands,
		double& InOutInferenceMs,
		FString& OutError);

	bool Step(
		TConstArrayView<float> InRawState,
		const FUERLPolicyCommands& Commands,
		double ObservationDtSeconds,
		double EpisodeElapsedSeconds,
		FString& OutError);

	void CommitActionHistory();

	void ClearHistoryBuffers();
	void Reset();
};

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

struct UERLPOLICY_API FUERLCommandTimeoutTracker
{
	void Reset();
	void ResetAges();
	void TouchChannel(FName ChannelName);
	void RemoveChannel(FName ChannelName);

	TArray<TPair<FName, double>> Advance(double DeltaSeconds, float TimeoutSeconds);

	double GetAge(FName ChannelName) const;
	bool IsTimedOut(FName ChannelName) const;

private:
	TMap<FName, double> CommandAges;
	TSet<FName> TimedOutChannels;
};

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

UERLPOLICY_API float ConvertUERLValueUEToSI(float ValueUE, FName SIUnit);

UERLPOLICY_API bool EvaluateUERLDefaultFallCondition(
	bool bHasRootPose,
	bool bHasGroundClearance,
	float TiltAngleDegrees,
	float BodyClearanceCm,
	float FallTiltAngleDegrees,
	float MinBodyClearanceCm,
	FString& OutReason);

UERLPOLICY_API bool ValidateUERLFiniteValues(
	TConstArrayView<float> Values,
	const TCHAR* Label,
	FString& OutError);

UERLPOLICY_API void BlendUERLTargetsWithBaseline(
	TConstArrayView<float> Baseline,
	TArrayView<float> InOutTargets,
	float ActionWeight);
