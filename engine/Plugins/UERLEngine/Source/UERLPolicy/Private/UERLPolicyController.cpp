#include "UERLPolicyController.h"

#include "UERLInterfaceTypes.h"
#include "UERLPolicyCore.h"
#include "UERLPolicyOperators.h"

#include "Engine/World.h"
#include "Misc/FileHelper.h"

namespace UERLPolicyControllerDetail
{
	bool ControllerFail(FString& OutError, const FString& Message)
	{
		OutError = Message;
		return false;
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

	bool BuildHotSwapActuatorRemap(
		const TArray<FUERLPolicyRobotRuntimeActuator>& ActiveActuators,
		const TArray<FUERLPolicyRobotRuntimeActuator>& NewActuators,
		TArray<int32>& OutRemap,
		FString& OutError)
	{
		if (NewActuators.Num() != ActiveActuators.Num())
		{
			return ControllerFail(
				OutError,
				FString::Printf(
					TEXT("HotSwapPolicy actuator count mismatch (%d != %d)"),
					NewActuators.Num(),
					ActiveActuators.Num()));
		}

		OutRemap.SetNum(ActiveActuators.Num());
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
			OutRemap[ActiveIndex] = NewIndex;
		}
		return true;
	}

	bool BuildCrossfadeUnionRuntimeConfig(
		const FUERLPolicyArtifact& ActiveArtifact,
		const FUERLPolicyArtifact& CandidateArtifact,
		const FUERLSkeletalMeshRobotRuntimeConfig& NewRuntimeConfig,
		FUERLSkeletalMeshRobotRuntimeConfig& OutUnionConfig,
		FString& OutError)
	{
		const TArray<FUERLPolicyRobotRuntimeActuator>& ActiveActuators = ActiveArtifact.RobotRuntime().Actuators;
		OutUnionConfig = NewRuntimeConfig;
		OutUnionConfig.Actuators.Reset(ActiveActuators.Num());
		for (const FUERLPolicyRobotRuntimeActuator& Source : ActiveActuators)
		{
			FUERLSkeletalMeshRuntimeActuator& Actuator = OutUnionConfig.Actuators.AddDefaulted_GetRef();
			Actuator.JointName = Source.JointName;
			Actuator.Stiffness = Source.Stiffness;
			Actuator.Damping = Source.Damping;
			Actuator.EffortLimit = Source.EffortLimit;
			Actuator.DefaultPosition = Source.DefaultPosition;
		}

		OutUnionConfig.Inputs = ActiveArtifact.InputRequirements();
		for (const FUERLResolvedInput& NewInput : CandidateArtifact.InputRequirements())
		{
			const FUERLResolvedInput* Existing = OutUnionConfig.Inputs.FindByPredicate(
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
			OutUnionConfig.Inputs.Add(NewInput);
		}

		OutUnionConfig.Observations.Reset();
		OutUnionConfig.StateFieldNames.Reset();
		TArray<FName> UnionFieldNames;
		auto AppendFieldName = [&UnionFieldNames](FName Name)
		{
			if (!UnionFieldNames.Contains(Name))
			{
				UnionFieldNames.Add(Name);
			}
		};
		for (const FName Name : ActiveArtifact.ObservationPlan().StateRequirements)
		{
			AppendFieldName(Name);
		}
		for (const FName Name : CandidateArtifact.ObservationPlan().StateRequirements)
		{
			AppendFieldName(Name);
		}
		if (!OutUnionConfig.Inputs.IsEmpty())
		{
			OutUnionConfig.StateFieldNames = UnionFieldNames;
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
				OutUnionConfig.Observations.Add(Selector);
			}
		}
		return true;
	}

	bool BuildUnionStateCopyMap(
		const TArray<FUERLFieldDescriptor>& UnionFields,
		FUERLPolicyCore& Core)
	{
		Core.UnionStateCopyMap.Reset();
		int32 DstOffset = 0;
		for (const FUERLFieldDescriptor& Wanted : Core.SelectedStateFields)
		{
			int32 SrcOffset = 0;
			bool bFound = false;
			for (const FUERLFieldDescriptor& UnionField : UnionFields)
			{
				if (UnionField.Name == Wanted.Name && UnionField.Width == Wanted.Width)
				{
					Core.UnionStateCopyMap.Add({ SrcOffset, DstOffset, Wanted.Width });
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
	}

	struct FStepEvalRequest
	{
		const FUERLPolicyCommands& Commands;
		const FUERLControlTiming& Timing;
		double EpisodeElapsedSeconds = 0.0;
		bool bNeedStepCommands = false;
		const TFunctionRef<bool(TArray<float>&, FString&)>* TargetModifier = nullptr;
	};

	struct FStepEvalResult
	{
		TMap<FName, TArray<float>> StepCommands;
		double StepInferenceMs = 0.0;
		TArray<float>* TargetsToApply = nullptr;
	};

	bool EvaluateSinglePipelineStep(
		FUERLSkeletalMeshRobotRuntime& Robot,
		FUERLPolicyCore& ActivePipeline,
		const FStepEvalRequest& Request,
		TArray<float>& AppliedTargets,
		bool& bUseAppliedTargets,
		FStepEvalResult& OutResult,
		FString& OutError)
	{
		if (!Robot.CollectState(ActivePipeline.RawState, OutError))
		{
			return false;
		}
		if (!ActivePipeline.Evaluate(
			Request.Commands,
			Request.Timing.ObservationDtSeconds,
			Request.EpisodeElapsedSeconds,
			Request.bNeedStepCommands,
			OutResult.StepCommands,
			OutResult.StepInferenceMs,
			OutError))
		{
			return false;
		}
		if (Request.TargetModifier != nullptr)
		{
			AppliedTargets = ActivePipeline.Targets;
			if (!(*Request.TargetModifier)(AppliedTargets, OutError))
			{
				return false;
			}
			if (!ValidateUERLFiniteValues(AppliedTargets, TEXT("post_processed_targets"), OutError))
			{
				return false;
			}
			bUseAppliedTargets = true;
			OutResult.TargetsToApply = &AppliedTargets;
		}
		else
		{
			bUseAppliedTargets = false;
			OutResult.TargetsToApply = &ActivePipeline.Targets;
		}
		return true;
	}

	bool EvaluateCrossfadeStep(
		FUERLSkeletalMeshRobotRuntime& Robot,
		FUERLPolicyCore& ActivePipeline,
		FUERLPolicyCore& PendingPipeline,
		const FStepEvalRequest& Request,
		TArray<float>& UnionRawState,
		TArray<float>& AppliedTargets,
		float& InOutCrossfadeElapsedSeconds,
		float CrossfadeDurationSeconds,
		bool& bUseAppliedTargets,
		FStepEvalResult& OutResult,
		FString& OutError)
	{
		if (!Robot.CollectState(UnionRawState, OutError))
		{
			return false;
		}
		ActivePipeline.CopyStateFromUnion(UnionRawState);
		PendingPipeline.CopyStateFromUnion(UnionRawState);

		const double ActiveObsDt = FMath::Clamp(
			Request.Timing.ObservationDtSeconds,
			ActivePipeline.Artifact.Timing().DtMin(),
			ActivePipeline.Artifact.Timing().DtMax());
		const double PendingObsDt = FMath::Clamp(
			Request.Timing.ObservationDtSeconds,
			PendingPipeline.Artifact.Timing().DtMin(),
			PendingPipeline.Artifact.Timing().DtMax());

		if (!ActivePipeline.Evaluate(
			Request.Commands,
			ActiveObsDt,
			Request.EpisodeElapsedSeconds,
			Request.bNeedStepCommands,
			OutResult.StepCommands,
			OutResult.StepInferenceMs,
			OutError))
		{
			return false;
		}
		TMap<FName, TArray<float>> PendingStepCommands;
		if (!PendingPipeline.Evaluate(
			Request.Commands,
			PendingObsDt,
			Request.EpisodeElapsedSeconds,
			Request.bNeedStepCommands,
			PendingStepCommands,
			OutResult.StepInferenceMs,
			OutError))
		{
			return false;
		}
		for (const TPair<FName, TArray<float>>& Pair : PendingStepCommands)
		{
			OutResult.StepCommands.Add(Pair.Key, Pair.Value);
		}

		InOutCrossfadeElapsedSeconds += static_cast<float>(Request.Timing.ObservationDtSeconds);
		const float Alpha = ComputeUERLCrossfadeAlpha(InOutCrossfadeElapsedSeconds, CrossfadeDurationSeconds);
		BlendUERLActuatorTargets(
			ActivePipeline.Targets,
			PendingPipeline.Targets,
			PendingPipeline.ActuatorRemap,
			Alpha,
			AppliedTargets);
		if (Request.TargetModifier != nullptr)
		{
			if (!(*Request.TargetModifier)(AppliedTargets, OutError))
			{
				return false;
			}
		}
		if (!ValidateUERLFiniteValues(AppliedTargets, TEXT("crossfaded_targets"), OutError))
		{
			return false;
		}
		bUseAppliedTargets = true;
		OutResult.TargetsToApply = &AppliedTargets;
		return true;
	}
}

FUERLPolicyController::FUERLPolicyController() = default;
FUERLPolicyController::~FUERLPolicyController() = default;

bool FUERLPolicyController::BuildRuntimeConfigFromArtifact(
	const FUERLPolicyArtifact& InArtifact,
	const FUERLPolicyControllerConfig& Config,
	FUERLSkeletalMeshRobotRuntimeConfig& OutRuntimeConfig,
	FString& OutError) const
{
	using namespace UERLPolicyControllerDetail;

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

bool FUERLPolicyController::Initialize(
	UWorld& World,
	const FUERLPolicyControllerConfig& Config,
	FString& OutError)
{
	using namespace UERLPolicyControllerDetail;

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
	using namespace UERLPolicyControllerDetail;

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

	if (!ActivePipeline.LoadArtifactFromBytes(ArtifactBytes, OutError))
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

	if (!ActivePipeline.Compile(Robot.SelectedStateFields(), Robot.ActuatorCount(), OutError))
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
	using namespace UERLPolicyControllerDetail;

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

	TUniquePtr<FUERLPolicyCore> Candidate = MakeUnique<FUERLPolicyCore>();
	if (!Candidate->LoadArtifactFromBytes(NewArtifactBytes, OutError))
	{
		return false;
	}
	FUERLSkeletalMeshRobotRuntimeConfig NewRuntimeConfig;
	if (!BuildRuntimeConfigFromArtifact(Candidate->Artifact, NewConfig, NewRuntimeConfig, OutError))
	{
		return false;
	}

	if (!BuildHotSwapActuatorRemap(
		ActivePipeline.Artifact.RobotRuntime().Actuators,
		Candidate->Artifact.RobotRuntime().Actuators,
		Candidate->ActuatorRemap,
		OutError))
	{
		return false;
	}

	FUERLSkeletalMeshRobotRuntimeConfig OldRuntimeConfig;
	FString OldConfigError;
	BuildRuntimeConfigFromArtifact(ActivePipeline.Artifact, NewConfig, OldRuntimeConfig, OldConfigError);

	if (!FMath::IsFinite(BlendDurationSeconds) || BlendDurationSeconds <= 0.0f)
	{
		if (!Robot.ReconfigureInPlace(NewRuntimeConfig, OutError))
		{
			return false;
		}
		if (!Candidate->Compile(Robot.SelectedStateFields(), Robot.ActuatorCount(), OutError))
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

	FUERLSkeletalMeshRobotRuntimeConfig UnionConfig;
	if (!BuildCrossfadeUnionRuntimeConfig(
		ActivePipeline.Artifact,
		Candidate->Artifact,
		NewRuntimeConfig,
		UnionConfig,
		OutError))
	{
		return false;
	}

	if (!Robot.ReconfigureInPlace(UnionConfig, OutError))
	{
		return false;
	}
	const TArray<FUERLFieldDescriptor>& UnionFields = Robot.SelectedStateFields();
	if (!Candidate->Compile(UnionFields, Robot.ActuatorCount(), OutError))
	{
		FString RollbackError;
		Robot.ReconfigureInPlace(OldRuntimeConfig, RollbackError);
		return false;
	}

	if (!BuildUnionStateCopyMap(UnionFields, ActivePipeline) || !BuildUnionStateCopyMap(UnionFields, *Candidate))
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

bool FUERLPolicyController::Step(
	const FUERLPolicyCommands& Commands,
	const FUERLControlTiming& Timing,
	FString& OutError,
	bool bCaptureDiagnostics,
	bool bBootstrap,
	const TFunctionRef<bool(TArray<float>&, FString&)>* TargetModifier)
{
	using namespace UERLPolicyControllerDetail;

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

	bool bNeedStepCommands = bCaptureDiagnostics;
#if WITH_DEV_AUTOMATION_TESTS || !UE_BUILD_SHIPPING
	bNeedStepCommands = bNeedStepCommands || static_cast<bool>(TraceStepCallback);
#endif

	const FStepEvalRequest EvalRequest{
		Commands,
		Timing,
		EpisodeElapsedSeconds,
		bNeedStepCommands,
		TargetModifier
	};
	FStepEvalResult EvalResult;

	const bool bEvaluated = !PendingPipeline.IsValid()
		? EvaluateSinglePipelineStep(
			Robot,
			ActivePipeline,
			EvalRequest,
			AppliedTargets,
			bUseAppliedTargets,
			EvalResult,
			OutError)
		: EvaluateCrossfadeStep(
			Robot,
			ActivePipeline,
			*PendingPipeline,
			EvalRequest,
			UnionRawState,
			AppliedTargets,
			CrossfadeElapsedSeconds,
			CrossfadeDurationSeconds,
			bUseAppliedTargets,
			EvalResult,
			OutError);
	if (!bEvaluated)
	{
		return false;
	}

	if (!Robot.ApplyActuatorTargets(*EvalResult.TargetsToApply, OutError))
	{
		return false;
	}

	LastInferenceMilliseconds = EvalResult.StepInferenceMs;
#if WITH_DEV_AUTOMATION_TESTS || !UE_BUILD_SHIPPING
	if (TraceStepCallback)
	{
		FUERLPolicyStepTrace Trace;
		Trace.ObservationDtSeconds = Timing.ObservationDtSeconds;
		Trace.LastSolverStepSeconds = Timing.LastSolverStepSeconds;
		Trace.EpisodeElapsedSeconds = EpisodeElapsedSeconds;
		Trace.InferenceTimeMs = EvalResult.StepInferenceMs;
		Trace.bBootstrap = bBootstrap;
		Trace.RawState = ActivePipeline.RawState;
		Trace.Observation = ActivePipeline.Observation;
		Trace.PreviousAction = ActivePipeline.PreviousAction;
		Trace.Action = ActivePipeline.Action;
		Trace.ActuatorTargets = *EvalResult.TargetsToApply;
		Trace.Commands = &EvalResult.StepCommands;
		TraceStepCallback(Trace);
	}
#endif
	if (bCaptureDiagnostics)
	{
		LastPreviousActionInput = ActivePipeline.PreviousAction;
		LastStepCommands = MoveTemp(EvalResult.StepCommands);
	}
	else
	{
		LastPreviousActionInput.Reset();
		LastStepCommands.Reset();
	}
	ActivePipeline.CommitActionHistory();
	if (PendingPipeline.IsValid())
	{
		PendingPipeline->CommitActionHistory();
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
	using namespace UERLPolicyControllerDetail;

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
	using namespace UERLPolicyControllerDetail;

	OutError.Reset();
	if (!bInitialized)
	{
		return ControllerFail(OutError, TEXT("policy controller is not initialized"));
	}
	return Robot.CollectState(OutState, OutError);
}

bool FUERLPolicyController::GetRobotTransform(FTransform& OutTransform, FString& OutError) const
{
	using namespace UERLPolicyControllerDetail;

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
		CrossfadeElapsedSeconds = 0.0f;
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
	using namespace UERLPolicyControllerDetail;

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
