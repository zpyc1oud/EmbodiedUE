#include "UERLPolicyCore.h"

#include "HAL/PlatformTime.h"

namespace
{
	bool PolicyCoreFail(FString& OutError, const FString& Message)
	{
		OutError = Message;
		return false;
	}

	bool CollectCoreRequiredCommands(
		const FUERLObservationPlan& Plan,
		TArray<FUERLPolicyCommandChannel>& OutChannels,
		TMap<FName, int32>& OutWidths,
		FString& OutError)
	{
		OutChannels.Reset();
		OutWidths.Reset();
		for (int32 OpIndex = 0; OpIndex < Plan.Ops.Num(); ++OpIndex)
		{
			const FUERLPlanOp& Op = Plan.Ops[OpIndex];
			if (Op.Op != FName(TEXT("command")))
			{
				continue;
			}
			const FString* ChannelText = Op.Params.Strings.Find(TEXT("channel"));
			if (ChannelText == nullptr || ChannelText->IsEmpty())
			{
				return PolicyCoreFail(
					OutError,
					FString::Printf(TEXT("ops[%d] command missing params.channel"), OpIndex));
			}
			const FName Channel(*ChannelText);
			if (const int32* Existing = OutWidths.Find(Channel))
			{
				if (*Existing != Op.Width)
				{
					return PolicyCoreFail(
						OutError,
						FString::Printf(
							TEXT("command channel '%s' declared with conflicting widths %d and %d"),
							*Channel.ToString(),
							*Existing,
							Op.Width));
				}
				continue;
			}
			OutWidths.Add(Channel, Op.Width);
			FUERLPolicyCommandChannel& Entry = OutChannels.AddDefaulted_GetRef();
			Entry.Name = Channel;
			Entry.Width = Op.Width;
		}
		return true;
	}

	void BuildCoreBaselineTargets(
		const FUERLPolicyRobotRuntime& RobotRuntime,
		TArray<float>& OutBaseline)
	{
		OutBaseline.Reset(RobotRuntime.Actuators.Num());
		for (const FUERLPolicyRobotRuntimeActuator& Actuator : RobotRuntime.Actuators)
		{
			OutBaseline.Add(Actuator.Stiffness > 0.0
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
	TMap<FName, int32> CommandWidths;
	if (!CollectCoreRequiredCommands(
		Artifact.ObservationPlan(),
		RequiredCommandChannels,
		CommandWidths,
		OutError))
	{
		return false;
	}

	SelectedStateFields.Reset();
	int32 RawWidth = 0;
	for (const FName RequiredName : Artifact.ObservationPlan().StateRequirements)
	{
		const FUERLFieldDescriptor* Found = AvailableStateFields.FindByPredicate(
			[RequiredName](const FUERLFieldDescriptor& Candidate)
			{
				return Candidate.Name == RequiredName;
			});
		if (!Found)
		{
			return PolicyCoreFail(
				OutError,
				FString::Printf(TEXT("required state field '%s' is unavailable"), *RequiredName.ToString()));
		}
		SelectedStateFields.Add(*Found);
		RawWidth += Found->Width;
	}

	if (!ObservationRuntime.Compile(
		Artifact.ObservationPlan(),
		SelectedStateFields,
		CommandWidths,
		OutError))
	{
		return false;
	}

	TMap<FName, int32> ActionCommandWidths;
	if (Artifact.ActionPlan().CommandFields.Num() == 1 && ActuatorCount > 0)
	{
		ActionCommandWidths.Add(Artifact.ActionPlan().CommandFields[0], ActuatorCount);
	}
	else if (Artifact.ActionPlan().CommandFields.Num() == ActuatorCount)
	{
		for (const FName FieldName : Artifact.ActionPlan().CommandFields)
		{
			ActionCommandWidths.Add(FieldName, 1);
		}
	}
	if (!ActionRuntime.Compile(Artifact.ActionPlan(), ActionCommandWidths, OutError))
	{
		return false;
	}
	if (ObservationRuntime.OutputWidth() != Network.InputWidth())
	{
		return PolicyCoreFail(
			OutError,
			FString::Printf(
				TEXT("observation plan width %d != network input width %d"),
				ObservationRuntime.OutputWidth(),
				Network.InputWidth()));
	}
	if (ActionRuntime.OutputWidth() != ActuatorCount)
	{
		return PolicyCoreFail(
			OutError,
			FString::Printf(
				TEXT("action plan output width %d != actuator count %d"),
				ActionRuntime.OutputWidth(),
				ActuatorCount));
	}
	if (Network.OutputWidth() != Artifact.ActionPlan().PolicyWidth)
	{
		return PolicyCoreFail(
			OutError,
			FString::Printf(
				TEXT("network output width %d != action plan policy_width %d"),
				Network.OutputWidth(),
				Artifact.ActionPlan().PolicyWidth));
	}

	BuildCoreBaselineTargets(Artifact.RobotRuntime(), BaselineTargets);
	RawState.SetNumZeroed(RawWidth);
	Observation.SetNumZeroed(ObservationRuntime.OutputWidth());
	Action.SetNumZeroed(Network.OutputWidth());
	Targets.SetNumZeroed(ActionRuntime.OutputWidth());
	PreviousAction.SetNumZeroed(Network.OutputWidth());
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

	FUERLPlanInputs ObsInputs;
	ObsInputs.RawState = RawState;
	ObsInputs.PreviousAction = PreviousAction;
	ObsInputs.ControlFrameDtSeconds = static_cast<float>(ObservationDtSeconds);
	ObsInputs.EpisodeElapsedSeconds = EpisodeElapsedSeconds;
	for (const FUERLPolicyCommandChannel& Channel : RequiredCommandChannels)
	{
		const TArray<float>* Values = Commands.Find(Channel.Name);
		if (Values == nullptr)
		{
			return PolicyCoreFail(
				OutError,
				FString::Printf(TEXT("required command channel '%s' is missing"), *Channel.Name.ToString()));
		}
		if (Values->Num() != Channel.Width)
		{
			return PolicyCoreFail(
				OutError,
				FString::Printf(
					TEXT("command channel '%s' width %d does not match required width %d"),
					*Channel.Name.ToString(),
					Values->Num(),
					Channel.Width));
		}
		ObsInputs.Commands.Add(Channel.Name, *Values);
		if (bCaptureDiagnostics)
		{
			OutStepCommands.Add(Channel.Name, *Values);
		}
	}

	if (!ObservationRuntime.Execute(ObsInputs, Observation, OutError))
	{
		return false;
	}
	if (!ValidateUERLFiniteValues(Observation, TEXT("observation"), OutError))
	{
		return false;
	}
	const double StartSec = FPlatformTime::Seconds();
	const bool bEvaluated = Network.Evaluate(Observation, Action, OutError);
	InOutInferenceMs += (FPlatformTime::Seconds() - StartSec) * 1000.0;
	if (!bEvaluated)
	{
		return false;
	}
	if (!ValidateUERLFiniteValues(Action, TEXT("action"), OutError))
	{
		return false;
	}

	FUERLPlanInputs ActionInputs;
	ActionInputs.PolicyAction = Action;
	ActionInputs.PreviousAction = PreviousAction;
	if (!ActionRuntime.Execute(ActionInputs, Targets, OutError))
	{
		return false;
	}
	if (!ValidateUERLFiniteValues(Targets, TEXT("targets"), OutError))
	{
		return false;
	}
	return true;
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

void FUERLPolicyCore::CopyStateFromUnion(TConstArrayView<float> UnionRawState)
{
	for (const FStateCopySpan& Span : UnionStateCopyMap)
	{
		FMemory::Memcpy(
			RawState.GetData() + Span.DstOffset,
			UnionRawState.GetData() + Span.SrcOffset,
			Span.Width * sizeof(float));
	}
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
	ObservationRuntime.Reset();
	ActionRuntime.Reset();
	Network.Reset();
	SelectedStateFields.Reset();
	RequiredCommandChannels.Reset();
	BaselineTargets.Reset();
	RawState.Reset();
	Observation.Reset();
	Action.Reset();
	Targets.Reset();
	PreviousAction.Reset();
	UnionStateCopyMap.Reset();
	ActuatorRemap.Reset();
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
