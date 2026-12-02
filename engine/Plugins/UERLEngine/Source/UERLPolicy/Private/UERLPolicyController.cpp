#include "UERLPolicyController.h"

#include "UERLInterfaceTypes.h"
#include "UERLPolicyOperators.h"

#include "Engine/World.h"
#include "HAL/PlatformTime.h"
#include "Misc/FileHelper.h"

namespace
{
	bool ControllerFail(FString& OutError, const FString& Message)
	{
		OutError = Message;
		return false;
	}

	bool AssertFiniteValues(FString& OutError, const TCHAR* Label, TConstArrayView<float> Values)
	{
		for (int32 Index = 0; Index < Values.Num(); ++Index)
		{
			if (!FMath::IsFinite(Values[Index]))
			{
				return ControllerFail(
					OutError,
					FString::Printf(TEXT("%s[%d] is not finite"), Label, Index));
			}
		}
		return true;
	}

	bool ParseObservationType(const FString& Text, EUERLObservationType& OutType)
	{
		if (Text == TEXT("joint_position"))
		{
			OutType = EUERLObservationType::JointPosition;
			return true;
		}
		if (Text == TEXT("joint_velocity"))
		{
			OutType = EUERLObservationType::JointVelocity;
			return true;
		}
		if (Text == TEXT("body_pose"))
		{
			OutType = EUERLObservationType::BodyPose;
			return true;
		}
		if (Text == TEXT("body_linear_velocity"))
		{
			OutType = EUERLObservationType::BodyLinearVelocity;
			return true;
		}
		if (Text == TEXT("body_angular_velocity"))
		{
			OutType = EUERLObservationType::BodyAngularVelocity;
			return true;
		}
		if (Text == TEXT("ground_clearance"))
		{
			OutType = EUERLObservationType::GroundClearance;
			return true;
		}
		if (Text == TEXT("contact"))
		{
			OutType = EUERLObservationType::Contact;
			return true;
		}
		if (Text == TEXT("contact_force"))
		{
			OutType = EUERLObservationType::ContactForce;
			return true;
		}
		if (Text == TEXT("terrain_height"))
		{
			OutType = EUERLObservationType::TerrainHeight;
			return true;
		}
		return false;
	}

	/**
	 * Parse ``robot.<joint|body>.<part>.<type>`` into a runtime observation selector.
	 * The part name is used directly — no remapping table.
	 */
	bool ParseObservationSelector(
		FName FieldName,
		FUERLSkeletalMeshRuntimeObservation& Out,
		FString& OutError)
	{
		TArray<FString> Parts;
		FieldName.ToString().ParseIntoArray(Parts, TEXT("."), true);
		if (Parts.Num() != 4 || Parts[0] != TEXT("robot"))
		{
			return ControllerFail(
				OutError,
				FString::Printf(
					TEXT("observation field '%s' must be robot.<joint|body>.<part>.<type>"),
					*FieldName.ToString()));
		}

		EUERLObservationType Type = EUERLObservationType::None;
		if (!ParseObservationType(Parts[3], Type))
		{
			return ControllerFail(
				OutError,
				FString::Printf(TEXT("unknown observation type '%s' in '%s'"), *Parts[3], *FieldName.ToString()));
		}

		const bool bJoint = Parts[1] == TEXT("joint");
		const bool bBody = Parts[1] == TEXT("body");
		if (!bJoint && !bBody)
		{
			return ControllerFail(
				OutError,
				FString::Printf(
					TEXT("observation field '%s' kind must be joint or body"),
					*FieldName.ToString()));
		}
		const bool bJointType = Type == EUERLObservationType::JointPosition
			|| Type == EUERLObservationType::JointVelocity;
		if (bJoint != bJointType)
		{
			return ControllerFail(
				OutError,
				FString::Printf(
					TEXT("observation field '%s' kind/type mismatch"),
					*FieldName.ToString()));
		}

		Out.Type = Type;
		Out.TargetName = FName(*Parts[2]);
		return true;
	}

	bool CollectRequiredCommands(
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
				return ControllerFail(
					OutError,
					FString::Printf(TEXT("ops[%d] command missing params.channel"), OpIndex));
			}
			const FName Channel(*ChannelText);
			if (const int32* Existing = OutWidths.Find(Channel))
			{
				if (*Existing != Op.Width)
				{
					return ControllerFail(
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

	void BuildBaselineTargets(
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

	bool SameDeclaredInput(const FUERLResolvedInput& A, const FUERLResolvedInput& B)
	{
		if (A.Spec.Name != B.Spec.Name
			|| A.Spec.ProviderId != B.Spec.ProviderId
			|| A.Spec.ProviderVersion != B.Spec.ProviderVersion
			|| A.Spec.ParametersJson != B.Spec.ParametersJson
			|| A.Spec.Attachment != B.Spec.Attachment
			|| A.Spec.SceneBindings != B.Spec.SceneBindings
			|| A.Fields.Num() != B.Fields.Num())
		{
			return false;
		}
		for (int32 Index = 0; Index < A.Fields.Num(); ++Index)
		{
			if (!SameUERLInputField(A.Fields[Index], B.Fields[Index]))
			{
				return false;
			}
		}
		return true;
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

void FUERLPolicyController::FPolicyPipeline::Reset()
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

void FUERLPolicyController::FPolicyPipeline::ClearHistoryBuffers()
{
	for (float& Value : PreviousAction) { Value = 0.0f; }
	for (float& Value : RawState) { Value = 0.0f; }
	for (float& Value : Observation) { Value = 0.0f; }
	for (float& Value : Action) { Value = 0.0f; }
	for (float& Value : Targets) { Value = 0.0f; }
}

FUERLPolicyController::FUERLPolicyController() = default;
FUERLPolicyController::~FUERLPolicyController() = default;

bool FUERLPolicyController::BuildRuntimeConfigFromArtifact(
	const FUERLPolicyArtifact& InArtifact,
	const FUERLPolicyControllerConfig& Config,
	FUERLSkeletalMeshRobotRuntimeConfig& OutRuntimeConfig,
	FString& OutError) const
{
	OutRuntimeConfig = FUERLSkeletalMeshRobotRuntimeConfig();
	OutRuntimeConfig.AssetPath = Config.AssetPath;
	OutRuntimeConfig.ClaimedMesh = Config.ClaimedMesh;
	OutRuntimeConfig.PlacementTransform = Config.PlacementTransform;
	OutRuntimeConfig.bHasPlacementTransform = Config.bHasPlacementTransform;
	OutRuntimeConfig.GroundOrigin = Config.GroundOrigin;
	OutRuntimeConfig.GroundNormal = Config.GroundNormal;
	OutRuntimeConfig.TerrainQueryActors = Config.TerrainQueryActors;
	OutRuntimeConfig.GroundQueryIgnoreActor = Config.GroundQueryIgnoreActor;
	OutRuntimeConfig.InitialRootHeightMeters = Config.InitialRootHeightMeters;
	OutRuntimeConfig.bClaimAuthoredActor = Config.bClaimAuthoredActor;
	OutRuntimeConfig.GroundTraceChannel = Config.GroundTraceChannel;
	OutRuntimeConfig.bPreserveAuthoredCollisionProfile = Config.bPreserveAuthoredCollisionProfile;

	OutRuntimeConfig.Inputs = InArtifact.InputRequirements();
	if (!OutRuntimeConfig.Inputs.IsEmpty())
	{
		OutRuntimeConfig.StateFieldNames = InArtifact.ObservationPlan().StateRequirements;
	}
	for (const FName FieldName : InArtifact.ObservationPlan().StateRequirements)
	{
		if (!OutRuntimeConfig.Inputs.IsEmpty())
		{
			continue;
		}
		FUERLSkeletalMeshRuntimeObservation ObservationSelector;
		if (!ParseObservationSelector(FieldName, ObservationSelector, OutError))
		{
			return false;
		}
		OutRuntimeConfig.Observations.Add(ObservationSelector);
	}
	if (OutRuntimeConfig.Observations.Num() == 0 && OutRuntimeConfig.StateFieldNames.IsEmpty())
	{
		return ControllerFail(OutError, TEXT("observation plan state_requirements is empty"));
	}

	const FUERLPolicyRobotRuntime& RobotRuntimeSegment = InArtifact.RobotRuntime();
	if (RobotRuntimeSegment.Actuators.Num() == 0)
	{
		return ControllerFail(OutError, TEXT("artifact robot_runtime.actuators is empty"));
	}
	OutRuntimeConfig.Actuators.Reserve(RobotRuntimeSegment.Actuators.Num());
	for (const FUERLPolicyRobotRuntimeActuator& Source : RobotRuntimeSegment.Actuators)
	{
		FUERLSkeletalMeshRuntimeActuator& Actuator = OutRuntimeConfig.Actuators.AddDefaulted_GetRef();
		Actuator.JointName = Source.JointName;
		Actuator.Stiffness = Source.Stiffness;
		Actuator.Damping = Source.Damping;
		Actuator.EffortLimit = Source.EffortLimit;
		Actuator.DefaultPosition = Source.DefaultPosition;
	}
	return true;
}

bool FUERLPolicyController::CompilePipeline(
	FPolicyPipeline& Pipeline,
	const TArray<FUERLFieldDescriptor>& AvailableStateFields,
	int32 ActuatorCount,
	FString& OutError) const
{
	if (!Pipeline.Network.Build(Pipeline.Artifact, OutError))
	{
		return false;
	}
	TMap<FName, int32> CommandWidths;
	if (!CollectRequiredCommands(
		Pipeline.Artifact.ObservationPlan(),
		Pipeline.RequiredCommandChannels,
		CommandWidths,
		OutError))
	{
		return false;
	}

	Pipeline.SelectedStateFields.Reset();
	int32 RawWidth = 0;
	for (const FName RequiredName : Pipeline.Artifact.ObservationPlan().StateRequirements)
	{
		const FUERLFieldDescriptor* Found = AvailableStateFields.FindByPredicate(
			[RequiredName](const FUERLFieldDescriptor& Candidate)
			{
				return Candidate.Name == RequiredName;
			});
		if (!Found)
		{
			return ControllerFail(
				OutError,
				FString::Printf(TEXT("required state field '%s' is unavailable"), *RequiredName.ToString()));
		}
		Pipeline.SelectedStateFields.Add(*Found);
		RawWidth += Found->Width;
	}

	if (!Pipeline.ObservationRuntime.Compile(
		Pipeline.Artifact.ObservationPlan(),
		Pipeline.SelectedStateFields,
		CommandWidths,
		OutError))
	{
		return false;
	}

	TMap<FName, int32> ActionCommandWidths;
	if (Pipeline.Artifact.ActionPlan().CommandFields.Num() == 1 && ActuatorCount > 0)
	{
		ActionCommandWidths.Add(Pipeline.Artifact.ActionPlan().CommandFields[0], ActuatorCount);
	}
	else if (Pipeline.Artifact.ActionPlan().CommandFields.Num() == ActuatorCount)
	{
		for (const FName FieldName : Pipeline.Artifact.ActionPlan().CommandFields)
		{
			ActionCommandWidths.Add(FieldName, 1);
		}
	}
	if (!Pipeline.ActionRuntime.Compile(Pipeline.Artifact.ActionPlan(), ActionCommandWidths, OutError))
	{
		return false;
	}
	if (Pipeline.ObservationRuntime.OutputWidth() != Pipeline.Network.InputWidth())
	{
		return ControllerFail(
			OutError,
			FString::Printf(
				TEXT("observation plan width %d != network input width %d"),
				Pipeline.ObservationRuntime.OutputWidth(),
				Pipeline.Network.InputWidth()));
	}
	if (Pipeline.ActionRuntime.OutputWidth() != ActuatorCount)
	{
		return ControllerFail(
			OutError,
			FString::Printf(
				TEXT("action plan output width %d != actuator count %d"),
				Pipeline.ActionRuntime.OutputWidth(),
				ActuatorCount));
	}
	if (Pipeline.Network.OutputWidth() != Pipeline.Artifact.ActionPlan().PolicyWidth)
	{
		return ControllerFail(
			OutError,
			FString::Printf(
				TEXT("network output width %d != action plan policy_width %d"),
				Pipeline.Network.OutputWidth(),
				Pipeline.Artifact.ActionPlan().PolicyWidth));
	}

	BuildBaselineTargets(Pipeline.Artifact.RobotRuntime(), Pipeline.BaselineTargets);
	Pipeline.RawState.SetNumZeroed(RawWidth);
	Pipeline.Observation.SetNumZeroed(Pipeline.ObservationRuntime.OutputWidth());
	Pipeline.Action.SetNumZeroed(Pipeline.Network.OutputWidth());
	Pipeline.Targets.SetNumZeroed(Pipeline.ActionRuntime.OutputWidth());
	Pipeline.PreviousAction.SetNumZeroed(Pipeline.Network.OutputWidth());
	return true;
}

bool FUERLPolicyController::Initialize(
	UWorld& World,
	const FUERLPolicyControllerConfig& Config,
	FString& OutError)
{
	TArray<uint8> ArtifactBytes;
	if (Config.ArtifactPath.IsEmpty()
		|| !FFileHelper::LoadFileToArray(ArtifactBytes, *Config.ArtifactPath))
	{
		return ControllerFail(
			OutError,
			FString::Printf(TEXT("could not load policy artifact '%s'"), *Config.ArtifactPath));
	}
	return InitializeFromBytes(World, ArtifactBytes, Config, OutError);
}

bool FUERLPolicyController::InitializeFromBytes(
	UWorld& World,
	TConstArrayView<uint8> ArtifactBytes,
	const FUERLPolicyControllerConfig& Config,
	FString& OutError)
{
	// Full teardown before (re)building — soft Reset() only clears history buffers.
	Shutdown();
	OutError.Reset();

	if (ArtifactBytes.IsEmpty() || Config.AssetPath.IsEmpty())
	{
		return ControllerFail(OutError, TEXT("policy controller requires artifact bytes and AssetPath"));
	}
	if (!Config.GroundNormal.IsNormalized() || !FMath::IsFinite(Config.InitialRootHeightMeters))
	{
		return ControllerFail(OutError, TEXT("policy controller world placement is invalid"));
	}

	if (!ActivePipeline.Artifact.LoadFromBytes(ArtifactBytes, OutError))
	{
		return false;
	}

	FUERLSkeletalMeshRobotRuntimeConfig RuntimeConfig;
	if (!BuildRuntimeConfigFromArtifact(ActivePipeline.Artifact, Config, RuntimeConfig, OutError))
	{
		ActivePipeline.Reset();
		return false;
	}

	if (!Robot.Initialize(World, RuntimeConfig, OutError))
	{
		ActivePipeline.Reset();
		return false;
	}

	if (!CompilePipeline(ActivePipeline, Robot.SelectedStateFields(), Robot.ActuatorCount(), OutError))
	{
		Robot.Reset();
		ActivePipeline.Reset();
		return false;
	}

	bInitialized = true;
	OutError.Reset();
	return true;
}

bool FUERLPolicyController::BeginHotSwap(
	UWorld& World,
	TConstArrayView<uint8> NewArtifactBytes,
	const FUERLPolicyControllerConfig& NewConfig,
	float BlendDurationSeconds,
	bool& bOutCompletedImmediately,
	FString& OutError)
{
	(void)World;
	bOutCompletedImmediately = false;
	OutError.Reset();
	if (!bInitialized)
	{
		return ControllerFail(OutError, TEXT("HotSwapPolicy requires an initialized policy controller"));
	}
	if (PendingPipeline.IsValid())
	{
		return ControllerFail(OutError, TEXT("HotSwapPolicy is already crossfading"));
	}
	if (NewArtifactBytes.IsEmpty() || NewConfig.AssetPath.IsEmpty())
	{
		return ControllerFail(OutError, TEXT("HotSwapPolicy requires valid artifact bytes and AssetPath"));
	}

	TUniquePtr<FPolicyPipeline> Candidate = MakeUnique<FPolicyPipeline>();
	if (!Candidate->Artifact.LoadFromBytes(NewArtifactBytes, OutError))
	{
		return false;
	}
	FUERLSkeletalMeshRobotRuntimeConfig NewRuntimeConfig;
	if (!BuildRuntimeConfigFromArtifact(Candidate->Artifact, NewConfig, NewRuntimeConfig, OutError))
	{
		return false;
	}

	// Validate actuator joint set compatibility against ActivePipeline.
	const TArray<FUERLPolicyRobotRuntimeActuator>& ActiveActuators = ActivePipeline.Artifact.RobotRuntime().Actuators;
	const TArray<FUERLPolicyRobotRuntimeActuator>& NewActuators = Candidate->Artifact.RobotRuntime().Actuators;
	if (NewActuators.Num() != ActiveActuators.Num())
	{
		return ControllerFail(
			OutError,
			FString::Printf(
				TEXT("HotSwapPolicy actuator count mismatch (%d != %d)"),
				NewActuators.Num(),
				ActiveActuators.Num()));
	}
	Candidate->ActuatorRemap.SetNum(ActiveActuators.Num());
	for (int32 ActiveIndex = 0; ActiveIndex < ActiveActuators.Num(); ++ActiveIndex)
	{
		const FName JointName = ActiveActuators[ActiveIndex].JointName;
		const int32 NewIndex = NewActuators.IndexOfByPredicate(
			[JointName](const FUERLPolicyRobotRuntimeActuator& Item)
			{
				return Item.JointName == JointName;
			});
		if (NewIndex == INDEX_NONE)
		{
			return ControllerFail(
				OutError,
				FString::Printf(
					TEXT("HotSwapPolicy new artifact is missing active actuator joint '%s'"),
					*JointName.ToString()));
		}
		Candidate->ActuatorRemap[ActiveIndex] = NewIndex;
	}

	if (!FMath::IsFinite(BlendDurationSeconds) || BlendDurationSeconds <= 0.0f)
	{
		// Build a dry-run copy of Robot's available state fields by reconfiguring in-place directly.
		// CompilePipeline validates the network/plans before mutating ActivePipeline; if anything fails
		// after Robot.ReconfigureInPlace, restore ActivePipeline's runtime config.
		FUERLSkeletalMeshRobotRuntimeConfig OldRuntimeConfig;
		FString OldConfigError;
		BuildRuntimeConfigFromArtifact(ActivePipeline.Artifact, NewConfig, OldRuntimeConfig, OldConfigError);

		if (!Robot.ReconfigureInPlace(NewRuntimeConfig, OutError))
		{
			return false;
		}
		if (!CompilePipeline(*Candidate, Robot.SelectedStateFields(), Robot.ActuatorCount(), OutError))
		{
			FString RollbackError;
			Robot.ReconfigureInPlace(OldRuntimeConfig, RollbackError);
			return false;
		}
		ActivePipeline = MoveTemp(*Candidate);
		ActivePipeline.UnionStateCopyMap.Reset();
		bUseAppliedTargets = false;
		bHotSwapJustCompleted = false;
		bOutCompletedImmediately = true;
		return true;
	}

	// Crossfade path: build union observation/input config on the live robot.
	FUERLSkeletalMeshRobotRuntimeConfig UnionConfig = NewRuntimeConfig;
	UnionConfig.Actuators.Reset(ActiveActuators.Num());
	for (const FUERLPolicyRobotRuntimeActuator& Source : ActiveActuators)
	{
		FUERLSkeletalMeshRuntimeActuator& Actuator = UnionConfig.Actuators.AddDefaulted_GetRef();
		Actuator.JointName = Source.JointName;
		Actuator.Stiffness = Source.Stiffness;
		Actuator.Damping = Source.Damping;
		Actuator.EffortLimit = Source.EffortLimit;
		Actuator.DefaultPosition = Source.DefaultPosition;
	}

	UnionConfig.Inputs = ActivePipeline.Artifact.InputRequirements();
	for (const FUERLResolvedInput& NewInput : Candidate->Artifact.InputRequirements())
	{
		const FUERLResolvedInput* Existing = UnionConfig.Inputs.FindByPredicate(
			[&NewInput](const FUERLResolvedInput& Item) { return Item.Spec.Name == NewInput.Spec.Name; });
		if (Existing)
		{
			if (!SameDeclaredInput(*Existing, NewInput))
			{
				return ControllerFail(
					OutError,
					FString::Printf(
						TEXT("HotSwapPolicy cannot crossfade conflicting declared input '%s'"),
						*NewInput.Spec.Name));
			}
			continue;
		}
		UnionConfig.Inputs.Add(NewInput);
	}

	UnionConfig.Observations.Reset();
	UnionConfig.StateFieldNames.Reset();
	TArray<FName> UnionFieldNames;
	auto AppendFieldName = [&](FName Name)
	{
		if (!UnionFieldNames.Contains(Name))
		{
			UnionFieldNames.Add(Name);
		}
	};
	for (const FName Name : ActivePipeline.Artifact.ObservationPlan().StateRequirements)
	{
		AppendFieldName(Name);
	}
	for (const FName Name : Candidate->Artifact.ObservationPlan().StateRequirements)
	{
		AppendFieldName(Name);
	}
	if (!UnionConfig.Inputs.IsEmpty())
	{
		UnionConfig.StateFieldNames = UnionFieldNames;
	}
	else
	{
		for (const FName FieldName : UnionFieldNames)
		{
			FUERLSkeletalMeshRuntimeObservation Selector;
			if (!ParseObservationSelector(FieldName, Selector, OutError))
			{
				return false;
			}
			UnionConfig.Observations.Add(Selector);
		}
	}

	FUERLSkeletalMeshRobotRuntimeConfig OldRuntimeConfig;
	FString OldConfigError;
	BuildRuntimeConfigFromArtifact(ActivePipeline.Artifact, NewConfig, OldRuntimeConfig, OldConfigError);

	if (!Robot.ReconfigureInPlace(UnionConfig, OutError))
	{
		return false;
	}
	const TArray<FUERLFieldDescriptor>& UnionFields = Robot.SelectedStateFields();
	if (!CompilePipeline(*Candidate, UnionFields, Robot.ActuatorCount(), OutError))
	{
		FString RollbackError;
		Robot.ReconfigureInPlace(OldRuntimeConfig, RollbackError);
		return false;
	}

	auto BuildCopyMap = [&UnionFields](FPolicyPipeline& Pipeline) -> bool
	{
		Pipeline.UnionStateCopyMap.Reset();
		int32 DstOffset = 0;
		for (const FUERLFieldDescriptor& Wanted : Pipeline.SelectedStateFields)
		{
			int32 SrcOffset = 0;
			bool bFound = false;
			for (const FUERLFieldDescriptor& UnionField : UnionFields)
			{
				if (UnionField.Name == Wanted.Name && UnionField.Width == Wanted.Width)
				{
					Pipeline.UnionStateCopyMap.Add({ SrcOffset, DstOffset, Wanted.Width });
					bFound = true;
					break;
				}
				SrcOffset += UnionField.Width;
			}
			if (!bFound)
			{
				return false;
			}
			DstOffset += Wanted.Width;
		}
		return true;
	};

	if (!BuildCopyMap(ActivePipeline) || !BuildCopyMap(*Candidate))
	{
		FString RollbackError;
		Robot.ReconfigureInPlace(OldRuntimeConfig, RollbackError);
		return ControllerFail(OutError, TEXT("HotSwapPolicy failed to map union observation state"));
	}

	UnionRawState.SetNumZeroed(Robot.StateWidth());
	AppliedTargets.SetNumZeroed(Robot.ActuatorCount());
	PendingFinalRuntimeConfig = MoveTemp(NewRuntimeConfig);
	PendingPipeline = MoveTemp(Candidate);
	CrossfadeDurationSeconds = BlendDurationSeconds;
	CrossfadeElapsedSeconds = 0.0f;
	bHotSwapJustCompleted = false;
	return true;
}

bool FUERLPolicyController::EvaluatePipeline(
	FPolicyPipeline& Pipeline,
	const FUERLPolicyCommands& Commands,
	double ObservationDtSeconds,
	bool bCaptureDiagnostics,
	TMap<FName, TArray<float>>& OutStepCommands,
	double& InOutInferenceMs,
	FString& OutError)
{
	if (!AssertFiniteValues(OutError, TEXT("raw_state"), Pipeline.RawState))
	{
		return false;
	}

	FUERLPlanInputs ObsInputs;
	ObsInputs.RawState = Pipeline.RawState;
	ObsInputs.PreviousAction = Pipeline.PreviousAction;
	ObsInputs.ControlFrameDtSeconds = static_cast<float>(ObservationDtSeconds);
	ObsInputs.EpisodeElapsedSeconds = EpisodeElapsedSeconds;
	for (const FUERLPolicyCommandChannel& Channel : Pipeline.RequiredCommandChannels)
	{
		const TArray<float>* Values = Commands.Find(Channel.Name);
		if (Values == nullptr)
		{
			return ControllerFail(
				OutError,
				FString::Printf(TEXT("required command channel '%s' is missing"), *Channel.Name.ToString()));
		}
		if (Values->Num() != Channel.Width)
		{
			return ControllerFail(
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

	if (!Pipeline.ObservationRuntime.Execute(ObsInputs, Pipeline.Observation, OutError))
	{
		return false;
	}
	const double StartSec = FPlatformTime::Seconds();
	const bool bEvaluated = Pipeline.Network.Evaluate(Pipeline.Observation, Pipeline.Action, OutError);
	InOutInferenceMs += (FPlatformTime::Seconds() - StartSec) * 1000.0;
	if (!bEvaluated)
	{
		return false;
	}
	if (!AssertFiniteValues(OutError, TEXT("observation"), Pipeline.Observation)
		|| !AssertFiniteValues(OutError, TEXT("action"), Pipeline.Action))
	{
		return false;
	}

	FUERLPlanInputs ActionInputs;
	ActionInputs.PolicyAction = Pipeline.Action;
	ActionInputs.PreviousAction = Pipeline.PreviousAction;
	if (!Pipeline.ActionRuntime.Execute(ActionInputs, Pipeline.Targets, OutError))
	{
		return false;
	}
	if (!AssertFiniteValues(OutError, TEXT("targets"), Pipeline.Targets))
	{
		return false;
	}
	return true;
}

bool FUERLPolicyController::Step(
	const FUERLPolicyCommands& Commands,
	const FUERLControlTiming& Timing,
	FString& OutError,
	bool bCaptureDiagnostics,
	bool bBootstrap,
	const TFunctionRef<bool(TArray<float>&, FString&)>* TargetModifier)
{
	OutError.Reset();
	bHotSwapJustCompleted = false;
	if (!bInitialized)
	{
		return ControllerFail(OutError, TEXT("policy controller is not initialized"));
	}
	if (!Timing.IsValid(bBootstrap))
	{
		return ControllerFail(
			OutError,
			TEXT("policy control timing requires positive observation dt and completed solver dt (zero at bootstrap)"));
	}

	if (!bBootstrap)
	{
		Robot.SamplePhysicsContacts(Timing.LastSolverStepSeconds);
		EpisodeElapsedSeconds += Timing.ObservationDtSeconds;
	}

	double StepInferenceMs = 0.0;
	TMap<FName, TArray<float>> StepCommands;
	TArray<float>* TargetsToApply = nullptr;
	bool bNeedStepCommands = bCaptureDiagnostics;
#if WITH_DEV_AUTOMATION_TESTS || !UE_BUILD_SHIPPING
	bNeedStepCommands = bNeedStepCommands || static_cast<bool>(TraceStepCallback);
#endif

	if (!PendingPipeline.IsValid())
	{
		if (!Robot.CollectState(ActivePipeline.RawState, OutError))
		{
			return false;
		}
		if (!EvaluatePipeline(
			ActivePipeline,
			Commands,
			Timing.ObservationDtSeconds,
			bNeedStepCommands,
			StepCommands,
			StepInferenceMs,
			OutError))
		{
			return false;
		}
		if (TargetModifier != nullptr)
		{
			AppliedTargets = ActivePipeline.Targets;
			if (!(*TargetModifier)(AppliedTargets, OutError))
			{
				return false;
			}
			if (!AssertFiniteValues(OutError, TEXT("post_processed_targets"), AppliedTargets))
			{
				return false;
			}
			bUseAppliedTargets = true;
			TargetsToApply = &AppliedTargets;
		}
		else
		{
			bUseAppliedTargets = false;
			TargetsToApply = &ActivePipeline.Targets;
		}
	}
	else
	{
		if (!Robot.CollectState(UnionRawState, OutError))
		{
			return false;
		}
		auto CopyFromUnion = [this](FPolicyPipeline& Pipeline)
		{
			for (const FStateCopySpan& Span : Pipeline.UnionStateCopyMap)
			{
				FMemory::Memcpy(
					Pipeline.RawState.GetData() + Span.DstOffset,
					UnionRawState.GetData() + Span.SrcOffset,
					Span.Width * sizeof(float));
			}
		};
		CopyFromUnion(ActivePipeline);
		CopyFromUnion(*PendingPipeline);

		const double ActiveObsDt = FMath::Clamp(
			Timing.ObservationDtSeconds,
			ActivePipeline.Artifact.Timing().DtMin(),
			ActivePipeline.Artifact.Timing().DtMax());
		const double PendingObsDt = FMath::Clamp(
			Timing.ObservationDtSeconds,
			PendingPipeline->Artifact.Timing().DtMin(),
			PendingPipeline->Artifact.Timing().DtMax());

		if (!EvaluatePipeline(
			ActivePipeline,
			Commands,
			ActiveObsDt,
			bNeedStepCommands,
			StepCommands,
			StepInferenceMs,
			OutError))
		{
			return false;
		}
		TMap<FName, TArray<float>> PendingStepCommands;
		if (!EvaluatePipeline(
			*PendingPipeline,
			Commands,
			PendingObsDt,
			bNeedStepCommands,
			PendingStepCommands,
			StepInferenceMs,
			OutError))
		{
			return false;
		}
		for (const TPair<FName, TArray<float>>& Pair : PendingStepCommands)
		{
			StepCommands.Add(Pair.Key, Pair.Value);
		}

		CrossfadeElapsedSeconds += static_cast<float>(Timing.ObservationDtSeconds);
		const float RawT = CrossfadeDurationSeconds > 0.0f
			? FMath::Clamp(CrossfadeElapsedSeconds / CrossfadeDurationSeconds, 0.0f, 1.0f)
			: 1.0f;
		const float Alpha = FMath::SmoothStep(0.0f, 1.0f, RawT);

		AppliedTargets.SetNumUninitialized(ActivePipeline.Targets.Num());
		for (int32 Index = 0; Index < ActivePipeline.Targets.Num(); ++Index)
		{
			const int32 PendingIdx = PendingPipeline->ActuatorRemap[Index];
			AppliedTargets[Index] = FMath::Lerp(
				ActivePipeline.Targets[Index],
				PendingPipeline->Targets[PendingIdx],
				Alpha);
		}
		if (TargetModifier != nullptr)
		{
			if (!(*TargetModifier)(AppliedTargets, OutError))
			{
				return false;
			}
		}
		if (!AssertFiniteValues(OutError, TEXT("crossfaded_targets"), AppliedTargets))
		{
			return false;
		}
		bUseAppliedTargets = true;
		TargetsToApply = &AppliedTargets;
	}

	if (!Robot.ApplyActuatorTargets(*TargetsToApply, OutError))
	{
		return false;
	}

	LastInferenceMilliseconds = StepInferenceMs;
#if WITH_DEV_AUTOMATION_TESTS || !UE_BUILD_SHIPPING
	if (TraceStepCallback)
	{
		FUERLPolicyStepTrace Trace;
		Trace.ObservationDtSeconds = Timing.ObservationDtSeconds;
		Trace.LastSolverStepSeconds = Timing.LastSolverStepSeconds;
		Trace.EpisodeElapsedSeconds = EpisodeElapsedSeconds;
		Trace.InferenceTimeMs = StepInferenceMs;
		Trace.bBootstrap = bBootstrap;
		Trace.RawState = ActivePipeline.RawState;
		Trace.Observation = ActivePipeline.Observation;
		Trace.PreviousAction = ActivePipeline.PreviousAction;
		Trace.Action = ActivePipeline.Action;
		Trace.ActuatorTargets = *TargetsToApply;
		Trace.Commands = &StepCommands;
		TraceStepCallback(Trace);
	}
#endif
	if (bCaptureDiagnostics)
	{
		LastPreviousActionInput = ActivePipeline.PreviousAction;
		LastStepCommands = MoveTemp(StepCommands);
	}
	else
	{
		LastPreviousActionInput.Reset();
		LastStepCommands.Reset();
	}
	ActivePipeline.PreviousAction = ActivePipeline.Action;
	if (PendingPipeline.IsValid())
	{
		PendingPipeline->PreviousAction = PendingPipeline->Action;
		if (CrossfadeElapsedSeconds >= CrossfadeDurationSeconds)
		{
			FString ReconfError;
			if (!Robot.ReconfigureInPlace(PendingFinalRuntimeConfig, ReconfError))
			{
				return ControllerFail(OutError, ReconfError);
			}
			ActivePipeline = MoveTemp(*PendingPipeline);
			ActivePipeline.UnionStateCopyMap.Reset();
			PendingPipeline.Reset();
			PendingFinalRuntimeConfig = FUERLSkeletalMeshRobotRuntimeConfig();
			CrossfadeDurationSeconds = 0.0f;
			CrossfadeElapsedSeconds = 0.0f;
			bHotSwapJustCompleted = true;
		}
	}

	LastTiming = Timing;
	OutError.Reset();
	return true;
}

bool FUERLPolicyController::SetTorqueScale(float Scale, FString& OutError)
{
	OutError.Reset();
	if (!bInitialized)
	{
		return ControllerFail(OutError, TEXT("policy controller is not initialized"));
	}
	if (!Robot.SetTorqueScale(Scale, OutError))
	{
		return false;
	}
	CurrentTorqueScale = Robot.GetTorqueScale();
	return true;
}

bool FUERLPolicyController::ConsumeHotSwapCompleted()
{
	const bool bCompleted = bHotSwapJustCompleted;
	bHotSwapJustCompleted = false;
	return bCompleted;
}

bool FUERLPolicyController::CollectState(TArray<float>& OutState, FString& OutError) const
{
	OutError.Reset();
	if (!bInitialized)
	{
		return ControllerFail(OutError, TEXT("policy controller is not initialized"));
	}
	return Robot.CollectState(OutState, OutError);
}

bool FUERLPolicyController::GetRobotTransform(FTransform& OutTransform, FString& OutError) const
{
	OutError.Reset();
	if (!bInitialized)
	{
		OutTransform = FTransform::Identity;
		return ControllerFail(OutError, TEXT("policy controller is not initialized"));
	}
	return Robot.GetPrimaryActorTransform(OutTransform, OutError);
}

const TArray<FUERLPolicyCommandChannel>& FUERLPolicyController::RequiredCommands() const
{
	return ActivePipeline.RequiredCommandChannels;
}

TArray<FUERLPolicyCommandChannel> FUERLPolicyController::EffectiveRequiredCommands() const
{
	TArray<FUERLPolicyCommandChannel> Result = ActivePipeline.RequiredCommandChannels;
	if (PendingPipeline.IsValid())
	{
		for (const FUERLPolicyCommandChannel& PendingChannel : PendingPipeline->RequiredCommandChannels)
		{
			if (!Result.ContainsByPredicate(
				[&PendingChannel](const FUERLPolicyCommandChannel& Item)
				{
					return Item.Name == PendingChannel.Name;
				}))
			{
				Result.Add(PendingChannel);
			}
		}
	}
	return Result;
}

const FUERLPolicyArtifactTiming& FUERLPolicyController::ActiveTiming() const
{
	return ActivePipeline.Artifact.Timing();
}

const FUERLPolicyArtifact& FUERLPolicyController::ActiveArtifact() const
{
	return ActivePipeline.Artifact;
}

const TArray<float>& FUERLPolicyController::BaselineActuatorTargets() const
{
	return ActivePipeline.BaselineTargets;
}

const TArray<FUERLFieldDescriptor>& FUERLPolicyController::GetSelectedStateFields() const
{
	return ActivePipeline.SelectedStateFields;
}

const TArray<float>& FUERLPolicyController::LastRawState() const
{
	return ActivePipeline.RawState;
}

const TArray<float>& FUERLPolicyController::LastObservation() const
{
	return ActivePipeline.Observation;
}

const TArray<float>& FUERLPolicyController::LastAction() const
{
	return ActivePipeline.Action;
}

const TArray<float>& FUERLPolicyController::LastActuatorTargets() const
{
	return bUseAppliedTargets ? AppliedTargets : ActivePipeline.Targets;
}

void FUERLPolicyController::Reset()
{
	Robot.ClearObservationCaches();
	ActivePipeline.ClearHistoryBuffers();
	if (PendingPipeline.IsValid())
	{
		PendingPipeline->ClearHistoryBuffers();
	}
	for (float& Value : UnionRawState) { Value = 0.0f; }
	for (float& Value : AppliedTargets) { Value = 0.0f; }
	bUseAppliedTargets = false;
	EpisodeElapsedSeconds = 0.0;
	LastTiming = FUERLControlTiming();
}

void FUERLPolicyController::Shutdown()
{
	bInitialized = false;
	bHotSwapJustCompleted = false;
	CurrentTorqueScale = 1.0f;
	LastInferenceMilliseconds = 0.0;
	CrossfadeDurationSeconds = 0.0f;
	CrossfadeElapsedSeconds = 0.0f;
	Robot.Reset();
	ActivePipeline.Reset();
	PendingPipeline.Reset();
	PendingFinalRuntimeConfig = FUERLSkeletalMeshRobotRuntimeConfig();
	UnionRawState.Reset();
	AppliedTargets.Reset();
	bUseAppliedTargets = false;
	LastPreviousActionInput.Reset();
	LastStepCommands.Reset();
	EpisodeElapsedSeconds = 0.0;
	LastTiming = FUERLControlTiming();
#if WITH_DEV_AUTOMATION_TESTS || !UE_BUILD_SHIPPING
	TraceStepCallback = nullptr;
#endif
}

#if WITH_DEV_AUTOMATION_TESTS || !UE_BUILD_SHIPPING
void FUERLPolicyController::SetTraceStepCallback(FTraceStepCallback InCallback)
{
	TraceStepCallback = MoveTemp(InCallback);
}
#endif

bool FUERLPolicyController::ResetToReferencePose(FString& OutError)
{
	OutError.Reset();
	if (!bInitialized)
	{
		return ControllerFail(OutError, TEXT("policy controller is not initialized"));
	}
	if (!Robot.ResetToReferencePose(OutError))
	{
		return false;
	}
	Reset();
	return true;
}
