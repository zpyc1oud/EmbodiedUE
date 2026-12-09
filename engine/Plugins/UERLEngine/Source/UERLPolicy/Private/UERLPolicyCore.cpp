#include "UERLPolicyCore.h"

void FUERLScalarBlendRamp::Reset(float InitialValue)
{
	CurrentValue = InitialValue;
	StartValue = InitialValue;
	TargetValue = InitialValue;
	BlendElapsed = 0.0f;
	BlendDuration = 0.0f;
	LastSyncedProperty = InitialValue;
}

void FUERLScalarBlendRamp::BeginBlendIn(float InTargetValue, float DurationSeconds)
{
	if (FMath::IsFinite(DurationSeconds) && DurationSeconds > 0.0f)
	{
		StartValue = 0.0f;
		TargetValue = InTargetValue;
		CurrentValue = 0.0f;
		BlendElapsed = 0.0f;
		BlendDuration = DurationSeconds;
		LastSyncedProperty = InTargetValue;
	}
	else
	{
		Reset(InTargetValue);
	}
}

void FUERLScalarBlendRamp::SetTarget(float InTargetValue, float DurationSeconds, float MinValue, float MaxValue)
{
	const float Clamped = FMath::Clamp(InTargetValue, MinValue, MaxValue);
	LastSyncedProperty = Clamped;
	if (!FMath::IsFinite(DurationSeconds) || DurationSeconds <= 0.0f)
	{
		StartValue = Clamped;
		TargetValue = Clamped;
		CurrentValue = Clamped;
		BlendElapsed = 0.0f;
		BlendDuration = 0.0f;
	}
	else
	{
		StartValue = CurrentValue;
		TargetValue = Clamped;
		BlendElapsed = 0.0f;
		BlendDuration = DurationSeconds;
	}
}

void FUERLScalarBlendRamp::SyncExternalProperty(float PropertyValue, float MinValue, float MaxValue)
{
	const float Clamped = FMath::Clamp(PropertyValue, MinValue, MaxValue);
	// Ignore unchanged external property values (non-write-back callers) as well as
	// values written back from CurrentValue by component-property sync callers.
	if (Clamped == LastSyncedProperty || Clamped == CurrentValue)
	{
		return;
	}
	Reset(Clamped);
}

void FUERLScalarBlendRamp::Advance(float DeltaSeconds)
{
	if (BlendDuration <= 0.0f)
	{
		return;
	}
	BlendElapsed += FMath::Max(0.0f, DeltaSeconds);
	const float Alpha = FMath::Clamp(BlendElapsed / BlendDuration, 0.0f, 1.0f);
	CurrentValue = FMath::Lerp(StartValue, TargetValue, FMath::SmoothStep(0.0f, 1.0f, Alpha));
	if (Alpha >= 1.0f)
	{
		CurrentValue = TargetValue;
		BlendDuration = 0.0f;
		BlendElapsed = 0.0f;
	}
}

void FUERLCommandTimeoutTracker::Reset()
{
	CommandAges.Reset();
	TimedOutChannels.Reset();
}

void FUERLCommandTimeoutTracker::ResetAges()
{
	for (TPair<FName, double>& Pair : CommandAges)
	{
		Pair.Value = 0.0;
	}
	TimedOutChannels.Reset();
}

void FUERLCommandTimeoutTracker::TouchChannel(FName ChannelName)
{
	CommandAges.Add(ChannelName, 0.0);
	TimedOutChannels.Remove(ChannelName);
}

void FUERLCommandTimeoutTracker::RemoveChannel(FName ChannelName)
{
	CommandAges.Remove(ChannelName);
	TimedOutChannels.Remove(ChannelName);
}

TArray<TPair<FName, double>> FUERLCommandTimeoutTracker::Advance(double DeltaSeconds, float TimeoutSeconds)
{
	TArray<TPair<FName, double>> NewlyTimedOut;
	const double ClampedDelta = FMath::Max(0.0, DeltaSeconds);
	for (TPair<FName, double>& Age : CommandAges)
	{
		Age.Value += ClampedDelta;
		if (TimeoutSeconds > 0.0f
			&& Age.Value >= static_cast<double>(TimeoutSeconds)
			&& !TimedOutChannels.Contains(Age.Key))
		{
			TimedOutChannels.Add(Age.Key);
			NewlyTimedOut.Emplace(Age.Key, Age.Value);
		}
	}
	return NewlyTimedOut;
}

double FUERLCommandTimeoutTracker::GetAge(FName ChannelName) const
{
	const double* Found = CommandAges.Find(ChannelName);
	return Found ? *Found : 0.0;
}

bool FUERLCommandTimeoutTracker::IsTimedOut(FName ChannelName) const
{
	return TimedOutChannels.Contains(ChannelName);
}

void FUERLControlStepAccumulator::ResetAccumulators()
{
	AccumulatedPhysicsSeconds = 0.0;
	AccumulatedGameSeconds = 0.0;
}

void FUERLControlStepAccumulator::SetBaseline(int32 Frame, double SolverTime)
{
	LastSolverFrame = Frame;
	LastSolverTime = SolverTime;
	ResetAccumulators();
}

void FUERLControlStepAccumulator::AddGameDelta(double GameDeltaSeconds)
{
	AccumulatedGameSeconds += FMath::Max(0.0, GameDeltaSeconds);
}

FUERLControlStepAccumulator::EClockAdvanceStatus FUERLControlStepAccumulator::AdvanceSolverClock(
	int32 ClockFrame,
	double ClockSolverTime,
	double ClockLastDt)
{
	if (LastSolverFrame != INDEX_NONE && ClockFrame <= LastSolverFrame)
	{
		return EClockAdvanceStatus::IgnoredStaleOrNonPositive;
	}
	const int32 PreviousFrame = LastSolverFrame;
	const double PhysicsSeconds = PreviousFrame == INDEX_NONE
		? ClockLastDt
		: ClockSolverTime - LastSolverTime;
	LastSolverFrame = ClockFrame;
	LastSolverTime = ClockSolverTime;
	if (!FMath::IsFinite(PhysicsSeconds) || PhysicsSeconds <= 0.0)
	{
		return EClockAdvanceStatus::IgnoredStaleOrNonPositive;
	}
	if (!FMath::IsFinite(ClockLastDt) || ClockLastDt <= 0.0)
	{
		return EClockAdvanceStatus::InvalidLastDt;
	}
	AccumulatedPhysicsSeconds += PhysicsSeconds;
	return EClockAdvanceStatus::Advanced;
}

FUERLControlStepAccumulator::FStepDecision FUERLControlStepAccumulator::EvaluateStep(
	bool bBootstrapPending,
	double MinimumWindow,
	double MaximumWindow) const
{
	FStepDecision Decision;
	Decision.GameSeconds = AccumulatedGameSeconds;
	Decision.PhysicsSeconds = AccumulatedPhysicsSeconds;
	const double TimingTolerance = FMath::Max(1.0e-7, MaximumWindow * 1.0e-5);
	if (!bBootstrapPending && AccumulatedPhysicsSeconds < MinimumWindow - TimingTolerance)
	{
		return Decision;
	}

	Decision.bShouldStep = true;
	Decision.ObservationSeconds = bBootstrapPending
		? MinimumWindow
		: FMath::Clamp(AccumulatedPhysicsSeconds, MinimumWindow, MaximumWindow);
	Decision.bOverrun = !bBootstrapPending
		&& (AccumulatedPhysicsSeconds > MaximumWindow + TimingTolerance
			|| AccumulatedGameSeconds > MaximumWindow + TimingTolerance);
	return Decision;
}

float ConvertUERLValueUEToSI(float ValueUE, FName SIUnit)
{
	static const FName UnitMetersPerSec(TEXT("m/s"));
	static const FName UnitRadPerSec(TEXT("rad/s"));
	static const FName UnitMeters(TEXT("m"));
	static const FName UnitRadians(TEXT("rad"));

	if (SIUnit == UnitMetersPerSec || SIUnit == UnitMeters)
	{
		return ValueUE / 100.0f;
	}
	if (SIUnit == UnitRadPerSec || SIUnit == UnitRadians)
	{
		return FMath::DegreesToRadians(ValueUE);
	}
	return ValueUE;
}

bool EvaluateUERLDefaultFallCondition(
	bool bHasRootPose,
	bool bHasGroundClearance,
	float TiltAngleDegrees,
	float BodyClearanceCm,
	float FallTiltAngleDegrees,
	float MinBodyClearanceCm,
	FString& OutReason)
{
	if (bHasRootPose && TiltAngleDegrees > FallTiltAngleDegrees)
	{
		OutReason = FString::Printf(
			TEXT("Tilt angle %.1f deg exceeded %.1f deg"),
			TiltAngleDegrees,
			FallTiltAngleDegrees);
		return true;
	}
	if (MinBodyClearanceCm > 0.0f
		&& bHasGroundClearance
		&& BodyClearanceCm < MinBodyClearanceCm)
	{
		OutReason = FString::Printf(
			TEXT("Body clearance %.1f cm dropped below %.1f cm"),
			BodyClearanceCm,
			MinBodyClearanceCm);
		return true;
	}
	return false;
}

bool ValidateUERLFiniteValues(
	TConstArrayView<float> Values,
	const TCHAR* Label,
	FString& OutError)
{
	for (int32 Index = 0; Index < Values.Num(); ++Index)
	{
		if (!FMath::IsFinite(Values[Index]))
		{
			OutError = FString::Printf(TEXT("%s[%d] is not finite"), Label, Index);
			return false;
		}
	}
	return true;
}

float ComputeUERLCrossfadeAlpha(float ElapsedSeconds, float DurationSeconds)
{
	const float RawT = DurationSeconds > 0.0f
		? FMath::Clamp(ElapsedSeconds / DurationSeconds, 0.0f, 1.0f)
		: 1.0f;
	return FMath::SmoothStep(0.0f, 1.0f, RawT);
}

void BlendUERLActuatorTargets(
	TConstArrayView<float> ActiveTargets,
	TConstArrayView<float> PendingTargets,
	TConstArrayView<int32> PendingRemap,
	float Alpha,
	TArray<float>& OutBlended)
{
	OutBlended.SetNumUninitialized(ActiveTargets.Num());
	for (int32 Index = 0; Index < ActiveTargets.Num(); ++Index)
	{
		const int32 PendingIdx = PendingRemap[Index];
		OutBlended[Index] = FMath::Lerp(ActiveTargets[Index], PendingTargets[PendingIdx], Alpha);
	}
}

void BlendUERLTargetsWithBaseline(
	TConstArrayView<float> Baseline,
	TArrayView<float> InOutTargets,
	float ActionWeight)
{
	const int32 Count = FMath::Min(InOutTargets.Num(), Baseline.Num());
	for (int32 Index = 0; Index < Count; ++Index)
	{
		InOutTargets[Index] = FMath::Lerp(Baseline[Index], InOutTargets[Index], ActionWeight);
	}
}
