#pragma once

#include "CoreMinimal.h"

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
