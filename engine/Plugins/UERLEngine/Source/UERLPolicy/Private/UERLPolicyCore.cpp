#include "UERLPolicyCore.h"

#include "HAL/PlatformTime.h"

namespace
{
	bool PolicyCoreFail(FString& OutError, const FString& Message)
	{
		OutError = Message;
		return false;
	}

	void BuildCoreBaselineTargets(
		const FUERLPolicyRobotRuntime& RobotRuntime,
		TArray<float>& OutBaseline)
	{
		OutBaseline.Reset(RobotRuntime.Actuators.Num());
		for (const FUERLPolicyRobotRuntimeActuator& Actuator : RobotRuntime.Actuators)
		{
			OutBaseline.Add(Actuator.TargetMode == TEXT("position")
				? static_cast<float>(Actuator.DefaultPosition)
				: 0.0f);
		}
	}
}

void FUERLPolicyCommands::Set(FName Channel, TConstArrayView<float> Values)
{
	TArray<float>& Slot = Channels.FindOrAdd(Channel);
	Slot.SetNumUninitialized(Values.Num());
	if (Values.Num() > 0)
	{
		FMemory::Memcpy(Slot.GetData(), Values.GetData(), Values.Num() * sizeof(float));
	}
}

const TArray<float>* FUERLPolicyCommands::Find(FName Channel) const
{
	return Channels.Find(Channel);
}

void FUERLPolicyCommands::Reset()
{
	Channels.Reset();
}

bool FUERLPolicyCore::LoadArtifactFromBytes(TConstArrayView<uint8> ArtifactBytes, FString& OutError)
{
	return Artifact.LoadFromBytes(ArtifactBytes, OutError);
}

bool FUERLPolicyCore::Compile(
	const TArray<FUERLFieldDescriptor>& AvailableStateFields,
	int32 ActuatorCount,
	FString& OutError,
	UNNEModelData* CookedModelData)
{
	if (!Network.Build(Artifact, OutError, CookedModelData))
	{
		return false;
	}
	if (Network.InputWidth() != Artifact.FrameWidth())
	{
		return PolicyCoreFail(
			OutError,
			FString::Printf(TEXT("frame_layout width %d != network input width %d"), Artifact.FrameWidth(), Network.InputWidth()));
	}
	if (Network.PolicyActionWidth() != Artifact.ActionPlan().PolicyWidth)
	{
		return PolicyCoreFail(
			OutError,
			FString::Printf(TEXT("policy_action width %d != policy_width %d"), Network.PolicyActionWidth(), Artifact.ActionPlan().PolicyWidth));
	}
	if (Network.ActuatorTargetsWidth() != ActuatorCount)
	{
		return PolicyCoreFail(
			OutError,
			FString::Printf(TEXT("actuator_targets width %d != actuator count %d"), Network.ActuatorTargetsWidth(), ActuatorCount));
	}

	SelectedStateFields.Reset();
	RequiredCommandChannels.Reset();
	FrameStateRawOffsets.Init(INDEX_NONE, Artifact.FrameLayout().Num());
	int32 RawWidth = 0;
	const TArray<FUERLFrameSlot>& Layout = Artifact.FrameLayout();
	for (int32 SlotIdx = 0; SlotIdx < Layout.Num(); ++SlotIdx)
	{
		const FUERLFrameSlot& Slot = Layout[SlotIdx];
		if (Slot.Kind == EUERLFrameSlotKind::State)
		{
			const FUERLFieldDescriptor* Found = AvailableStateFields.FindByPredicate(
				[&Slot](const FUERLFieldDescriptor& Candidate) { return Candidate.Name == Slot.Source; });
			if (!Found || Found->Width != Slot.Width)
			{
				return PolicyCoreFail(
					OutError,
					FString::Printf(TEXT("required state field '%s' missing or width mismatch"), *Slot.Source.ToString()));
			}
			FrameStateRawOffsets[SlotIdx] = RawWidth;
			SelectedStateFields.Add(*Found);
			RawWidth += Found->Width;
		}
		else if (Slot.Kind == EUERLFrameSlotKind::Command)
		{
			FUERLPolicyCommandChannel Ch;
			Ch.Name = Slot.Source;
			Ch.Width = Slot.Width;
			RequiredCommandChannels.Add(Ch);
		}
	}

	BuildCoreBaselineTargets(Artifact.RobotRuntime(), BaselineTargets);
	RawState.SetNumZeroed(RawWidth);
	Observation.SetNumZeroed(Artifact.FrameWidth());
	Action.SetNumZeroed(Network.PolicyActionWidth());
	Targets.SetNumZeroed(Network.ActuatorTargetsWidth());
	PreviousAction.SetNumZeroed(Network.PolicyActionWidth());
	return true;
}

bool FUERLPolicyCore::Evaluate(
	const FUERLPolicyCommands& Commands,
	double ObservationDtSeconds,
	double EpisodeElapsedSeconds,
	bool bCaptureDiagnostics,
	TMap<FName, TArray<float>>& OutStepCommands,
	double& InOutInferenceMs,
	FString& OutError)
{
	if (!ValidateUERLFiniteValues(RawState, TEXT("raw_state"), OutError))
	{
		return false;
	}
	if (!FMath::IsFinite(ObservationDtSeconds) || ObservationDtSeconds <= 0.0)
	{
		return PolicyCoreFail(OutError, TEXT("observation dt must be finite and positive"));
	}
	if (!FMath::IsFinite(EpisodeElapsedSeconds) || EpisodeElapsedSeconds < 0.0)
	{
		return PolicyCoreFail(OutError, TEXT("episode elapsed seconds must be finite and non-negative"));
	}

	FMemory::Memzero(Observation.GetData(), Observation.Num() * sizeof(float));
	const TArray<FUERLFrameSlot>& Layout = Artifact.FrameLayout();
	for (int32 SlotIdx = 0; SlotIdx < Layout.Num(); ++SlotIdx)
	{
		const FUERLFrameSlot& Slot = Layout[SlotIdx];
		if (Slot.Kind == EUERLFrameSlotKind::State)
		{
			const int32 RawOffset = FrameStateRawOffsets[SlotIdx];
			FMemory::Memcpy(Observation.GetData() + Slot.Offset, RawState.GetData() + RawOffset, Slot.Width * sizeof(float));
		}
		else if (Slot.Kind == EUERLFrameSlotKind::Command)
		{
			const TArray<float>* Values = Commands.Find(Slot.Source);
			if (Values == nullptr || Values->Num() != Slot.Width)
			{
				return PolicyCoreFail(
					OutError,
					FString::Printf(TEXT("required command channel '%s' missing or width mismatch"), *Slot.Source.ToString()));
			}
			if (!ValidateUERLFiniteValues(*Values, *Slot.Source.ToString(), OutError))
			{
				return false;
			}
			FMemory::Memcpy(Observation.GetData() + Slot.Offset, Values->GetData(), Slot.Width * sizeof(float));
			if (bCaptureDiagnostics)
			{
				OutStepCommands.Add(Slot.Source, *Values);
			}
		}
		else if (Slot.Kind == EUERLFrameSlotKind::PreviousAction)
		{
			FMemory::Memcpy(Observation.GetData() + Slot.Offset, PreviousAction.GetData(), Slot.Width * sizeof(float));
		}
		else if (Slot.Kind == EUERLFrameSlotKind::ControlFrameDt)
		{
			Observation[Slot.Offset] = static_cast<float>(ObservationDtSeconds);
		}
		else if (Slot.Kind == EUERLFrameSlotKind::PhaseClock)
		{
			const double Cycles = FMath::Fmod(EpisodeElapsedSeconds * Slot.FrequencyHz, 1.0);
			const double Angle = Cycles * (2.0 * UE_DOUBLE_PI);
			Observation[Slot.Offset] = static_cast<float>(FMath::Sin(Angle));
			Observation[Slot.Offset + 1] = static_cast<float>(FMath::Cos(Angle));
		}
	}
	if (!ValidateUERLFiniteValues(Observation, TEXT("frame"), OutError))
	{
		return false;
	}
	const double StartSec = FPlatformTime::Seconds();
	const bool bEvaluated = Network.Evaluate(Observation, Action, Targets, OutError);
	InOutInferenceMs += (FPlatformTime::Seconds() - StartSec) * 1000.0;
	if (!bEvaluated)
	{
		return false;
	}
	return ValidateUERLFiniteValues(Action, TEXT("action"), OutError)
		&& ValidateUERLFiniteValues(Targets, TEXT("targets"), OutError);
}

bool FUERLPolicyCore::Step(
	TConstArrayView<float> InRawState,
	const FUERLPolicyCommands& Commands,
	double ObservationDtSeconds,
	double EpisodeElapsedSeconds,
	FString& OutError)
{
	if (InRawState.Num() != RawState.Num())
	{
		return PolicyCoreFail(
			OutError,
			FString::Printf(
				TEXT("raw_state width %d does not match compiled width %d"),
				InRawState.Num(),
				RawState.Num()));
	}
	if (InRawState.Num() > 0)
	{
		FMemory::Memcpy(RawState.GetData(), InRawState.GetData(), InRawState.Num() * sizeof(float));
	}
	TMap<FName, TArray<float>> UnusedCommands;
	double UnusedInferenceMs = 0.0;
	if (!Evaluate(
		Commands,
		ObservationDtSeconds,
		EpisodeElapsedSeconds,
		false,
		UnusedCommands,
		UnusedInferenceMs,
		OutError))
	{
		return false;
	}
	CommitActionHistory();
	return true;
}

void FUERLPolicyCore::CommitActionHistory()
{
	PreviousAction = Action;
}

void FUERLPolicyCore::ClearHistoryBuffers()
{
	for (float& Value : PreviousAction) { Value = 0.0f; }
	for (float& Value : RawState) { Value = 0.0f; }
	for (float& Value : Observation) { Value = 0.0f; }
	for (float& Value : Action) { Value = 0.0f; }
	for (float& Value : Targets) { Value = 0.0f; }
}

void FUERLPolicyCore::Reset()
{
	Artifact.Reset();
	Network.Reset();
	SelectedStateFields.Reset();
	RequiredCommandChannels.Reset();
	BaselineTargets.Reset();
	RawState.Reset();
	Observation.Reset();
	Action.Reset();
	Targets.Reset();
	PreviousAction.Reset();
	FrameStateRawOffsets.Reset();
}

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
	if (!FMath::IsFinite(ClockSolverTime))
	{
		return EClockAdvanceStatus::IgnoredStaleOrNonPositive;
	}
	const int32 PreviousFrame = LastSolverFrame;
	const double PhysicsSeconds = PreviousFrame == INDEX_NONE
		? ClockLastDt
		: ClockSolverTime - LastSolverTime;
	if (!FMath::IsFinite(PhysicsSeconds) || PhysicsSeconds <= 0.0)
	{
		return EClockAdvanceStatus::IgnoredStaleOrNonPositive;
	}
	if (!FMath::IsFinite(ClockLastDt) || ClockLastDt <= 0.0)
	{
		return EClockAdvanceStatus::InvalidLastDt;
	}
	LastSolverFrame = ClockFrame;
	LastSolverTime = ClockSolverTime;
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
