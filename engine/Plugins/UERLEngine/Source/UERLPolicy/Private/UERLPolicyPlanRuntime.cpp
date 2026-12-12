#include "UERLPolicyPlanRuntime.h"

namespace UERLPolicyPlanRuntimePrivate
{
	bool Fail(FString& OutError, const FString& Message)
	{
		OutError = Message;
		return false;
	}

	bool CheckArity(const FUERLPlanOperator& Op, int32 InputCount, int32 OpIndex, FString& OutError)
	{
		if (Op.Arity == -1)
		{
			return true;
		}
		if (InputCount != Op.Arity)
		{
			return Fail(
				OutError,
				FString::Printf(
					TEXT("ops[%d] operator '%s' expects arity %d, got %d"),
					OpIndex,
					*Op.Name.ToString(),
					Op.Arity,
					InputCount));
		}
		return true;
	}

	bool ParamWidthMatches(const FUERLPlanOp& PlanOp, int32 OpIndex, FString& OutError)
	{
		const double* WidthParam = PlanOp.Params.Scalars.Find(TEXT("width"));
		if (WidthParam == nullptr)
		{
			return Fail(
				OutError,
				FString::Printf(TEXT("ops[%d] %s missing params.width"), OpIndex, *PlanOp.Op.ToString()));
		}
		const int32 Derived = static_cast<int32>(*WidthParam);
		if (Derived != PlanOp.Width)
		{
			return Fail(
				OutError,
				FString::Printf(
					TEXT("ops[%d] operator '%s' derived width %d != declared %d"),
					OpIndex,
					*PlanOp.Op.ToString(),
					Derived,
					PlanOp.Width));
		}
		return true;
	}

	bool ControlFrameDtScaleValid(const FUERLPlanOp& PlanOp, int32 OpIndex, FString& OutError)
	{
		const double* Scale = PlanOp.Params.Scalars.Find(TEXT("scale"));
		if (Scale == nullptr || !FMath::IsFinite(*Scale) || *Scale == 0.0)
		{
			return Fail(
				OutError,
				FString::Printf(
					TEXT("ops[%d] control_frame_dt scale must be finite and non-zero"),
					OpIndex));
		}
		if (PlanOp.Width != 1)
		{
			return Fail(
				OutError,
				FString::Printf(
					TEXT("ops[%d] control_frame_dt width %d != declared 1"),
					OpIndex,
					PlanOp.Width));
		}
		return true;
	}

	bool PhaseClockFrequencyValid(const FUERLPlanOp& PlanOp, int32 OpIndex, FString& OutError)
	{
		const double* FrequencyHz = PlanOp.Params.Scalars.Find(TEXT("frequency_hz"));
		if (FrequencyHz == nullptr || !FMath::IsFinite(*FrequencyHz) || *FrequencyHz <= 0.0)
		{
			return Fail(
				OutError,
				FString::Printf(
					TEXT("ops[%d] phase_clock frequency_hz must be finite and positive"),
					OpIndex));
		}
		if (PlanOp.Width != 2)
		{
			return Fail(
				OutError,
				FString::Printf(
					TEXT("ops[%d] phase_clock width %d != declared 2"),
					OpIndex,
					PlanOp.Width));
		}
		return true;
	}

	bool BuildAvailableStateMaps(
		const TArray<FUERLFieldDescriptor>* AvailableState,
		TMap<FName, int32>& OutFieldOffsets,
		TMap<FName, int32>& OutFieldWidths,
		int32& OutExpectedRawStateWidth,
		FString& OutError)
	{
		int32 RawOffset = 0;
		if (AvailableState != nullptr)
		{
			for (const FUERLFieldDescriptor& Field : *AvailableState)
			{
				if (Field.Name.IsNone() || Field.Width <= 0)
				{
					return Fail(
						OutError,
						FString::Printf(
							TEXT("AvailableState entry '%s' has invalid name/width"),
							*Field.Name.ToString()));
				}
				if (OutFieldOffsets.Contains(Field.Name))
				{
					return Fail(
						OutError,
						FString::Printf(TEXT("duplicate AvailableState field '%s'"), *Field.Name.ToString()));
				}
				OutFieldOffsets.Add(Field.Name, RawOffset);
				OutFieldWidths.Add(Field.Name, Field.Width);
				RawOffset += Field.Width;
			}
		}
		OutExpectedRawStateWidth = RawOffset;
		return true;
	}

	bool ResolveOpInputs(
		const FUERLPlanOp& PlanOp,
		int32 OpIndex,
		const TMap<FName, int32>& SlotByName,
		const TArray<int32>& SlotWidths,
		TArray<int32>& OutInputSlots,
		TArray<int32>& OutInputWidths,
		FString& OutError)
	{
		OutInputWidths.Reserve(PlanOp.InputNames.Num());
		for (int32 InputIndex = 0; InputIndex < PlanOp.InputNames.Num(); ++InputIndex)
		{
			const FName InputName = PlanOp.InputNames[InputIndex];
			const int32* Slot = SlotByName.Find(InputName);
			if (Slot == nullptr)
			{
				return Fail(
					OutError,
					FString::Printf(
						TEXT("ops[%d].inputs[%d] references missing slot '%s'"),
						OpIndex,
						InputIndex,
						*InputName.ToString()));
			}
			OutInputSlots.Add(*Slot);
			OutInputWidths.Add(SlotWidths[*Slot]);
		}
		return true;
	}

	bool CompileSelectSource(
		const FUERLPlanOp& PlanOp,
		int32 OpIndex,
		const TMap<FName, int32>& FieldOffsets,
		const TMap<FName, int32>& FieldWidths,
		int32& OutStateOffset,
		FString& OutError)
	{
		const FString* FieldName = PlanOp.Params.Strings.Find(TEXT("field"));
		if (FieldName == nullptr || FieldName->IsEmpty())
		{
			return Fail(
				OutError,
				FString::Printf(TEXT("ops[%d] select missing params.field"), OpIndex));
		}
		const FName Field(*FieldName);
		const int32* Offset = FieldOffsets.Find(Field);
		if (Offset == nullptr)
		{
			return Fail(
				OutError,
				FString::Printf(
					TEXT("ops[%d] select field '%s' is not in AvailableState"),
					OpIndex,
					**FieldName));
		}
		const int32 AvailableWidth = FieldWidths.FindChecked(Field);
		if (AvailableWidth != PlanOp.Width)
		{
			return Fail(
				OutError,
				FString::Printf(
					TEXT("ops[%d] select field '%s' width %d != declared %d"),
					OpIndex,
					**FieldName,
					AvailableWidth,
					PlanOp.Width));
		}
		OutStateOffset = *Offset;
		return true;
	}

	bool CompileCommandSource(
		const FUERLPlanOp& PlanOp,
		int32 OpIndex,
		const TMap<FName, int32>* AvailableCommandsForCommandOps,
		FName& OutCommandChannel,
		FString& OutError)
	{
		if (!ParamWidthMatches(PlanOp, OpIndex, OutError))
		{
			return false;
		}
		const FString* ChannelName = PlanOp.Params.Strings.Find(TEXT("channel"));
		if (ChannelName == nullptr || ChannelName->IsEmpty())
		{
			return Fail(
				OutError,
				FString::Printf(TEXT("ops[%d] command missing params.channel"), OpIndex));
		}
		const FName Channel(*ChannelName);
		OutCommandChannel = Channel;
		if (AvailableCommandsForCommandOps != nullptr && AvailableCommandsForCommandOps->Num() > 0)
		{
			const int32* DeclaredWidth = AvailableCommandsForCommandOps->Find(Channel);
			if (DeclaredWidth == nullptr)
			{
				return Fail(
					OutError,
					FString::Printf(
						TEXT("ops[%d] command channel '%s' is not declared in AvailableCommands"),
						OpIndex,
						**ChannelName));
			}
			if (*DeclaredWidth != PlanOp.Width)
			{
				return Fail(
					OutError,
					FString::Printf(
						TEXT("ops[%d] command channel '%s' width %d != declared %d"),
						OpIndex,
						**ChannelName,
						*DeclaredWidth,
						PlanOp.Width));
			}
		}
		return true;
	}

	bool ValidateVectorOrScalarParam(
		const FUERLPlanOp& PlanOp,
		int32 OpIndex,
		int32 InputWidth,
		const TCHAR* OpName,
		const TCHAR* ParamName,
		FString& OutError)
	{
		if (const TArray<double>* Values = PlanOp.Params.Vectors.Find(ParamName))
		{
			if (Values->Num() != InputWidth)
			{
				return Fail(
					OutError,
					FString::Printf(
						TEXT("%s %s has %d entries but its input is %d wide"),
						OpName,
						ParamName,
						Values->Num(),
						InputWidth));
			}
		}
		else if (!PlanOp.Params.Scalars.Contains(ParamName))
		{
			return Fail(
				OutError,
				FString::Printf(TEXT("ops[%d] %s missing params.%s"), OpIndex, OpName, ParamName));
		}
		return true;
	}

	bool ValidateSliceOpParams(
		const FUERLPlanOp& PlanOp,
		int32 OpIndex,
		int32 InputWidth,
		FString& OutError)
	{
		const double* StartParam = PlanOp.Params.Scalars.Find(TEXT("start"));
		const double* WidthParam = PlanOp.Params.Scalars.Find(TEXT("width"));
		if (StartParam == nullptr || WidthParam == nullptr)
		{
			return Fail(
				OutError,
				FString::Printf(TEXT("ops[%d] slice missing params.start or params.width"), OpIndex));
		}
		const int32 Start = static_cast<int32>(*StartParam);
		const int32 Width = static_cast<int32>(*WidthParam);
		if (*StartParam != Start || *WidthParam != Width || Start < 0 || Width <= 0)
		{
			return Fail(
				OutError,
				FString::Printf(
					TEXT("ops[%d] slice start/width must be non-negative integers with width > 0"),
					OpIndex));
		}
		if (Start + Width > InputWidth)
		{
			return Fail(
				OutError,
				FString::Printf(
					TEXT("slice start %d + width %d exceeds input width %d"),
					Start,
					Width,
					InputWidth));
		}
		return true;
	}

	bool ValidateTransformOpParams(
		const FUERLPlanOp& PlanOp,
		int32 OpIndex,
		const TArray<int32>& InputWidths,
		FString& OutError)
	{
		if (PlanOp.Op == FName(TEXT("joint_pos_rel")))
		{
			const TArray<double>* Default = PlanOp.Params.Vectors.Find(TEXT("default"));
			if (Default == nullptr)
			{
				return Fail(
					OutError,
					FString::Printf(TEXT("ops[%d] joint_pos_rel missing params.default"), OpIndex));
			}
			// Arity already enforced by CheckArity; only compare default vs input width.
			if (Default->Num() != InputWidths[0])
			{
				return Fail(
					OutError,
					FString::Printf(
						TEXT("joint_pos_rel default has %d entries but its input is %d wide"),
						Default->Num(),
						InputWidths[0]));
			}
		}
		else if (PlanOp.Op == FName(TEXT("scale")))
		{
			return ValidateVectorOrScalarParam(PlanOp, OpIndex, InputWidths[0], TEXT("scale"), TEXT("factor"), OutError);
		}
		else if (PlanOp.Op == FName(TEXT("offset")))
		{
			return ValidateVectorOrScalarParam(PlanOp, OpIndex, InputWidths[0], TEXT("offset"), TEXT("bias"), OutError);
		}
		else if (PlanOp.Op == FName(TEXT("clip")))
		{
			const double* Low = PlanOp.Params.Scalars.Find(TEXT("low"));
			const double* High = PlanOp.Params.Scalars.Find(TEXT("high"));
			if (Low == nullptr || High == nullptr)
			{
				return Fail(
					OutError,
					FString::Printf(TEXT("ops[%d] clip missing params.low or params.high"), OpIndex));
			}
			if (*Low > *High)
			{
				return Fail(
					OutError,
					FString::Printf(TEXT("clip low (%g) > high (%g)"), *Low, *High));
			}
		}
		else if (PlanOp.Op == FName(TEXT("slice")))
		{
			return ValidateSliceOpParams(PlanOp, OpIndex, InputWidths[0], OutError);
		}
		return true;
	}

	bool ExecuteCommandSource(
		const FUERLPlanInputs& Inputs,
		FName CommandChannel,
		int32 Width,
		TArrayView<float> OutputView,
		FString& OutError)
	{
		const TArray<float>* Channel = Inputs.Commands.Find(CommandChannel);
		if (Channel == nullptr)
		{
			return Fail(
				OutError,
				FString::Printf(
					TEXT("command channel '%s' was not supplied"),
					*CommandChannel.ToString()));
		}
		if (Channel->Num() != Width)
		{
			return Fail(
				OutError,
				FString::Printf(
					TEXT("command channel '%s' width %d != declared %d"),
					*CommandChannel.ToString(),
					Channel->Num(),
					Width));
		}
		for (int32 Index = 0; Index < Width; ++Index)
		{
			OutputView[Index] = (*Channel)[Index];
		}
		return true;
	}

	bool ExecuteControlFrameDtSource(
		const FUERLPlanInputs& Inputs,
		const FUERLPlanParams& Params,
		TArrayView<float> OutputView,
		FString& OutError)
	{
		if (!FMath::IsFinite(Inputs.ControlFrameDtSeconds) || Inputs.ControlFrameDtSeconds <= 0.0f)
		{
			return Fail(OutError, TEXT("control_frame_dt must be finite and positive"));
		}
		const double* Scale = Params.Scalars.Find(TEXT("scale"));
		if (Scale == nullptr || !FMath::IsFinite(*Scale) || *Scale == 0.0)
		{
			return Fail(OutError, TEXT("control_frame_dt scale must be finite and non-zero"));
		}
		OutputView[0] = Inputs.ControlFrameDtSeconds * static_cast<float>(*Scale);
		return true;
	}

	bool ExecutePhaseClockSource(
		const FUERLPlanInputs& Inputs,
		const FUERLPlanParams& Params,
		TArrayView<float> OutputView,
		FString& OutError)
	{
		if (!FMath::IsFinite(Inputs.EpisodeElapsedSeconds) || Inputs.EpisodeElapsedSeconds < 0.0)
		{
			return Fail(OutError, TEXT("phase_clock requires finite non-negative episode_elapsed_s"));
		}
		const double* FrequencyHz = Params.Scalars.Find(TEXT("frequency_hz"));
		if (FrequencyHz == nullptr || !FMath::IsFinite(*FrequencyHz) || *FrequencyHz <= 0.0)
		{
			return Fail(OutError, TEXT("phase_clock frequency_hz must be finite and positive"));
		}
		const double Cycles = FMath::Fmod(Inputs.EpisodeElapsedSeconds * (*FrequencyHz), 1.0);
		const double Angle = Cycles * (2.0 * UE_DOUBLE_PI);
		OutputView[0] = static_cast<float>(FMath::Sin(Angle));
		OutputView[1] = static_cast<float>(FMath::Cos(Angle));
		return true;
	}

	bool ExecuteActionVectorSource(
		TConstArrayView<float> Source,
		const TCHAR* Label,
		int32 Width,
		TArrayView<float> OutputView,
		FString& OutError)
	{
		if (Source.Num() == 0)
		{
			return Fail(
				OutError,
				FString::Printf(TEXT("plan requires %s but none was supplied"), Label));
		}
		if (Source.Num() != Width)
		{
			return Fail(
				OutError,
				FString::Printf(TEXT("%s width %d != declared %d"), Label, Source.Num(), Width));
		}
		for (int32 Index = 0; Index < Width; ++Index)
		{
			OutputView[Index] = Source[Index];
		}
		return true;
	}

	void CopySelectSource(
		TConstArrayView<float> RawState,
		int32 StateOffset,
		int32 Width,
		TArrayView<float> OutputView)
	{
		for (int32 Index = 0; Index < Width; ++Index)
		{
			OutputView[Index] = RawState[StateOffset + Index];
		}
	}

	void GatherOutputSlots(
		const TArray<int32>& OutputSlots,
		const TArray<int32>& SlotOffsets,
		const TArray<int32>& SlotWidths,
		const TArray<float>& SlotBuffer,
		int32 CachedOutputWidth,
		TArray<float>& OutValues)
	{
		OutValues.SetNumUninitialized(CachedOutputWidth);
		int32 Write = 0;
		for (const int32 Slot : OutputSlots)
		{
			const int32 Offset = SlotOffsets[Slot];
			const int32 Width = SlotWidths[Slot];
			for (int32 Index = 0; Index < Width; ++Index)
			{
				OutValues[Write++] = SlotBuffer[Offset + Index];
			}
		}
	}
}

void FUERLPlanRuntime::Reset()
{
	bCompiled = false;
	Ops.Reset();
	SlotBuffer.Reset();
	SlotOffsets.Reset();
	SlotWidths.Reset();
	OutputSlots.Reset();
	CachedOutputWidth = 0;
	ExpectedRawStateWidth = 0;
}

int32 FUERLPlanRuntime::OutputWidth() const
{
	return CachedOutputWidth;
}

bool FUERLPlanRuntime::CompileOps(
	const TArray<FUERLPlanOp>& PlanOps,
	const TArray<FUERLFieldDescriptor>* AvailableState,
	const TMap<FName, int32>* AvailableCommandsForCommandOps,
	TMap<FName, int32>& OutSlotByName,
	FString& OutError)
{
	using namespace UERLPolicyPlanRuntimePrivate;
	TMap<FName, int32> FieldOffsets;
	TMap<FName, int32> FieldWidths;
	if (!BuildAvailableStateMaps(AvailableState, FieldOffsets, FieldWidths, ExpectedRawStateWidth, OutError))
	{
		return false;
	}

	OutSlotByName.Reset();
	Ops.Reserve(PlanOps.Num());
	SlotOffsets.Reserve(PlanOps.Num());
	SlotWidths.Reserve(PlanOps.Num());

	int32 NextSlotOffset = 0;
	for (int32 OpIndex = 0; OpIndex < PlanOps.Num(); ++OpIndex)
	{
		const FUERLPlanOp& PlanOp = PlanOps[OpIndex];
		const FUERLPlanOperator* Operator = FindPlanOperator(PlanOp.Op);
		if (Operator == nullptr)
		{
			return Fail(
				OutError,
				FString::Printf(
					TEXT("unregistered plan operator '%s'"),
					*PlanOp.Op.ToString()));
		}
		if (!CheckArity(*Operator, PlanOp.InputNames.Num(), OpIndex, OutError))
		{
			return false;
		}

		FCompiledOp Compiled;
		Compiled.Operator = Operator;
		Compiled.Width = PlanOp.Width;
		Compiled.Params = PlanOp.Params;
		Compiled.bIsSource = (Operator->Evaluate == nullptr);

		TArray<int32> InputWidths;
		if (!ResolveOpInputs(PlanOp, OpIndex, OutSlotByName, SlotWidths, Compiled.InputSlots, InputWidths, OutError))
		{
			return false;
		}

		if (Compiled.bIsSource)
		{
			bool bSourceValid = false;
			if (PlanOp.Op == FName(TEXT("select")))
			{
				Compiled.SourceKind = ESourceKind::Select;
				bSourceValid = CompileSelectSource(PlanOp, OpIndex, FieldOffsets, FieldWidths, Compiled.StateOffset, OutError);
			}
			else if (PlanOp.Op == FName(TEXT("command")))
			{
				Compiled.SourceKind = ESourceKind::Command;
				bSourceValid = CompileCommandSource(PlanOp, OpIndex, AvailableCommandsForCommandOps, Compiled.CommandChannel, OutError);
			}
			else if (PlanOp.Op == FName(TEXT("control_frame_dt")))
			{
				Compiled.SourceKind = ESourceKind::ControlFrameDt;
				bSourceValid = ControlFrameDtScaleValid(PlanOp, OpIndex, OutError);
			}
			else if (PlanOp.Op == FName(TEXT("phase_clock")))
			{
				Compiled.SourceKind = ESourceKind::PhaseClock;
				bSourceValid = PhaseClockFrequencyValid(PlanOp, OpIndex, OutError);
			}
			else if (PlanOp.Op == FName(TEXT("previous_action")))
			{
				Compiled.SourceKind = ESourceKind::PreviousAction;
				bSourceValid = ParamWidthMatches(PlanOp, OpIndex, OutError);
			}
			else if (PlanOp.Op == FName(TEXT("policy_action")))
			{
				Compiled.SourceKind = ESourceKind::PolicyAction;
				bSourceValid = ParamWidthMatches(PlanOp, OpIndex, OutError);
			}
			else
			{
				return Fail(
					OutError,
					FString::Printf(
						TEXT("ops[%d] unhandled source operator '%s'"),
						OpIndex,
						*PlanOp.Op.ToString()));
			}
			if (!bSourceValid)
			{
				return false;
			}
		}
		else
		{
			if (!ValidateTransformOpParams(PlanOp, OpIndex, InputWidths, OutError))
			{
				return false;
			}
			const int32 Derived = Operator->OutputWidth(InputWidths, PlanOp.Params);
			if (Derived != PlanOp.Width)
			{
				return Fail(
					OutError,
					FString::Printf(
						TEXT("ops[%d] operator '%s' derived width %d != declared %d"),
						OpIndex,
						*PlanOp.Op.ToString(),
						Derived,
						PlanOp.Width));
			}
		}

		Compiled.OutputSlot = Ops.Num();
		OutSlotByName.Add(PlanOp.OutputName, Compiled.OutputSlot);
		SlotOffsets.Add(NextSlotOffset);
		SlotWidths.Add(PlanOp.Width);
		NextSlotOffset += PlanOp.Width;
		Ops.Add(MoveTemp(Compiled));
	}

	SlotBuffer.SetNumZeroed(NextSlotOffset);
	return true;
}

bool FUERLPlanRuntime::Compile(
	const FUERLObservationPlan& Plan,
	const TArray<FUERLFieldDescriptor>& AvailableState,
	FString& OutError)
{
	static const TMap<FName, int32> EmptyCommands;
	return Compile(Plan, AvailableState, EmptyCommands, OutError);
}

bool FUERLPlanRuntime::Compile(
	const FUERLObservationPlan& Plan,
	const TArray<FUERLFieldDescriptor>& AvailableState,
	const TMap<FName, int32>& AvailableCommands,
	FString& OutError)
{
	using namespace UERLPolicyPlanRuntimePrivate;
	Reset();
	RegisterBuiltinPlanOperators();

	if (!Plan.Validate(OutError))
	{
		return false;
	}

	for (const FName Requirement : Plan.StateRequirements)
	{
		bool bFound = false;
		for (const FUERLFieldDescriptor& Field : AvailableState)
		{
			if (Field.Name == Requirement)
			{
				bFound = true;
				break;
			}
		}
		if (!bFound)
		{
			return Fail(
				OutError,
				FString::Printf(
					TEXT("state requirement '%s' is not in AvailableState"),
					*Requirement.ToString()));
		}
	}

	TMap<FName, int32> SlotByName;
	if (!CompileOps(Plan.Ops, &AvailableState, &AvailableCommands, SlotByName, OutError))
	{
		Reset();
		return false;
	}

	const TArray<FName>* PolicyMembers = Plan.Groups.Find(TEXT("policy"));
	if (PolicyMembers == nullptr)
	{
		Reset();
		return Fail(OutError, TEXT("observation plan is missing required 'policy' group"));
	}
	const int32* DeclaredPolicyWidth = Plan.GroupWidths.Find(TEXT("policy"));
	if (DeclaredPolicyWidth == nullptr)
	{
		Reset();
		return Fail(OutError, TEXT("observation plan is missing group_widths.policy"));
	}

	OutputSlots.Reset();
	int32 PolicyWidth = 0;
	for (int32 MemberIndex = 0; MemberIndex < PolicyMembers->Num(); ++MemberIndex)
	{
		const FName Member = (*PolicyMembers)[MemberIndex];
		const int32* Slot = SlotByName.Find(Member);
		if (Slot == nullptr)
		{
			Reset();
			return Fail(
				OutError,
				FString::Printf(
					TEXT("policy group member '%s' is not produced by any op"),
					*Member.ToString()));
		}
		OutputSlots.Add(*Slot);
		PolicyWidth += SlotWidths[*Slot];
	}
	if (PolicyWidth != *DeclaredPolicyWidth)
	{
		Reset();
		return Fail(
			OutError,
			FString::Printf(
				TEXT("policy group width %d != declared %d"),
				PolicyWidth,
				*DeclaredPolicyWidth));
	}

	CachedOutputWidth = PolicyWidth;
	bCompiled = true;
	OutError.Reset();
	return true;
}

bool FUERLPlanRuntime::Compile(
	const FUERLActionPlan& Plan,
	const TMap<FName, int32>& AvailableCommands,
	FString& OutError)
{
	using namespace UERLPolicyPlanRuntimePrivate;
	Reset();
	RegisterBuiltinPlanOperators();

	if (!Plan.Validate(OutError))
	{
		return false;
	}

	TMap<FName, int32> SlotByName;
	if (!CompileOps(Plan.Ops, nullptr, nullptr, SlotByName, OutError))
	{
		Reset();
		return false;
	}

	for (int32 OpIndex = 0; OpIndex < Plan.Ops.Num(); ++OpIndex)
	{
		const FUERLPlanOp& PlanOp = Plan.Ops[OpIndex];
		if (PlanOp.Op == FName(TEXT("policy_action")) && PlanOp.Width != Plan.PolicyWidth)
		{
			Reset();
			return Fail(
				OutError,
				FString::Printf(
					TEXT("ops[%d] policy_action width %d != plan policy_width %d"),
					OpIndex,
					PlanOp.Width,
					Plan.PolicyWidth));
		}
	}

	OutputSlots.Reset();
	int32 TotalWidth = 0;
	for (int32 FieldIndex = 0; FieldIndex < Plan.CommandFields.Num(); ++FieldIndex)
	{
		const FName FieldName = Plan.CommandFields[FieldIndex];
		const int32* Slot = SlotByName.Find(FieldName);
		if (Slot == nullptr)
		{
			Reset();
			return Fail(
				OutError,
				FString::Printf(
					TEXT("command_fields[%d] references unknown slot '%s'"),
					FieldIndex,
					*FieldName.ToString()));
		}
		const int32 ActualWidth = SlotWidths[*Slot];
		if (AvailableCommands.Num() > 0)
		{
			const int32* DeclaredWidth = AvailableCommands.Find(FieldName);
			if (DeclaredWidth == nullptr)
			{
				Reset();
				return Fail(
					OutError,
					FString::Printf(
						TEXT("command field '%s' is not declared in AvailableCommands"),
						*FieldName.ToString()));
			}
			if (*DeclaredWidth != ActualWidth)
			{
				Reset();
				return Fail(
					OutError,
					FString::Printf(
						TEXT("command field '%s' width %d != declared %d"),
						*FieldName.ToString(),
						ActualWidth,
						*DeclaredWidth));
			}
		}
		OutputSlots.Add(*Slot);
		TotalWidth += ActualWidth;
	}

	CachedOutputWidth = TotalWidth;
	bCompiled = true;
	OutError.Reset();
	return true;
}

bool FUERLPlanRuntime::Execute(const FUERLPlanInputs& Inputs, TArray<float>& OutValues, FString& OutError)
{
	using namespace UERLPolicyPlanRuntimePrivate;
	if (!bCompiled)
	{
		return Fail(OutError, TEXT("plan runtime is not compiled"));
	}
	if (Inputs.RawState.Num() != ExpectedRawStateWidth)
	{
		return Fail(
			OutError,
			FString::Printf(
				TEXT("RawState width %d != compiled AvailableState width %d"),
				Inputs.RawState.Num(),
				ExpectedRawStateWidth));
	}

	for (FCompiledOp& Op : Ops)
	{
		const int32 OutOffset = SlotOffsets[Op.OutputSlot];
		TArrayView<float> OutputView(SlotBuffer.GetData() + OutOffset, Op.Width);

		if (Op.bIsSource)
		{
			bool bSourceOk = true;
			switch (Op.SourceKind)
			{
			case ESourceKind::Select:
				CopySelectSource(Inputs.RawState, Op.StateOffset, Op.Width, OutputView);
				break;
			case ESourceKind::Command:
				bSourceOk = ExecuteCommandSource(Inputs, Op.CommandChannel, Op.Width, OutputView, OutError);
				break;
			case ESourceKind::ControlFrameDt:
				bSourceOk = ExecuteControlFrameDtSource(Inputs, Op.Params, OutputView, OutError);
				break;
			case ESourceKind::PhaseClock:
				bSourceOk = ExecutePhaseClockSource(Inputs, Op.Params, OutputView, OutError);
				break;
			case ESourceKind::PreviousAction:
				bSourceOk = ExecuteActionVectorSource(Inputs.PreviousAction, TEXT("previous_action"), Op.Width, OutputView, OutError);
				break;
			case ESourceKind::PolicyAction:
				bSourceOk = ExecuteActionVectorSource(Inputs.PolicyAction, TEXT("policy_action"), Op.Width, OutputView, OutError);
				break;
			default:
				return Fail(OutError, TEXT("compiled source op has unknown SourceKind"));
			}
			if (!bSourceOk)
			{
				return false;
			}
			continue;
		}

		FUERLPlanOpContext Context;
		Context.Params = &Op.Params;
		Context.Output = OutputView;
		Context.Inputs.Reserve(Op.InputSlots.Num());
		for (const int32 InputSlot : Op.InputSlots)
		{
			const int32 InOffset = SlotOffsets[InputSlot];
			Context.Inputs.Add(TConstArrayView<float>(SlotBuffer.GetData() + InOffset, SlotWidths[InputSlot]));
		}
		check(Op.Operator != nullptr && Op.Operator->Evaluate != nullptr);
		Op.Operator->Evaluate(Context);
	}

	GatherOutputSlots(OutputSlots, SlotOffsets, SlotWidths, SlotBuffer, CachedOutputWidth, OutValues);
	OutError.Reset();
	return true;
}
