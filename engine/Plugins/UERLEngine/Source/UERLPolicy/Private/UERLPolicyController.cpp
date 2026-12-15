#include "UERLPolicyController.h"

#include "UERLInterfaceTypes.h"
#include "UERLPolicyCore.h"
#include "UERLPolicyOperators.h"

#include "Engine/World.h"
#include "Misc/FileHelper.h"

namespace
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
	FString& OutError,
	UNNEModelData* CookedModelData)
{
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

	if (!ActivePipeline.Compile(Robot.SelectedStateFields(), Robot.ActuatorCount(), OutError, CookedModelData))
	{
		Robot.Reset();
		ActivePipeline.Reset();
		return false;
	}

	bInitialized = true;
	OutError.Reset();
	return true;
}

bool FUERLPolicyController::HotSwap(
	UWorld& World,
	TConstArrayView<uint8> NewArtifactBytes,
	const FUERLPolicyControllerConfig& NewConfig,
	FString& OutError,
	UNNEModelData* CookedModelData)
{
	(void)World;
	OutError.Reset();
	if (!bInitialized)
	{
		return ControllerFail(OutError, TEXT("HotSwapPolicy requires an initialized policy controller"));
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
	for (const FUERLPolicyRobotRuntimeActuator& ActiveActuator : ActiveActuators)
	{
		const FName JointName = ActiveActuator.JointName;
		const bool bHasJoint = NewActuators.ContainsByPredicate(
			[JointName](const FUERLPolicyRobotRuntimeActuator& Item)
			{
				return Item.JointName == JointName;
			});
		if (!bHasJoint)
		{
			return ControllerFail(
				OutError,
				FString::Printf(
					TEXT("HotSwapPolicy new artifact is missing active actuator joint '%s'"),
					*JointName.ToString()));
		}
	}

	FUERLSkeletalMeshRobotRuntimeConfig OldRuntimeConfig;
	FString OldConfigError;
	if (!BuildRuntimeConfigFromArtifact(ActivePipeline.Artifact, NewConfig, OldRuntimeConfig, OldConfigError))
	{
		return ControllerFail(
			OutError,
			FString::Printf(TEXT("HotSwapPolicy failed to build rollback config: %s"), *OldConfigError));
	}

	auto RollbackOrShutdown = [&](const FString& PrimaryError)
	{
		FString RollbackError;
		if (!Robot.ReconfigureInPlace(OldRuntimeConfig, RollbackError))
		{
			Shutdown();
			OutError = FString::Printf(
				TEXT("%s (rollback also failed; controller shut down: %s)"), *PrimaryError, *RollbackError);
		}
		else
		{
			OutError = PrimaryError;
		}
	};

	if (!Robot.ReconfigureInPlace(NewRuntimeConfig, OutError))
	{
		if (!Robot.IsLiveBindingValid())
		{
			Shutdown();
		}
		return false;
	}
	if (!Candidate->Compile(Robot.SelectedStateFields(), Robot.ActuatorCount(), OutError, CookedModelData))
	{
		RollbackOrShutdown(OutError);
		return false;
	}

	ActivePipeline = MoveTemp(*Candidate);
	bUseAppliedTargets = false;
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

	if (!Robot.CollectState(ActivePipeline.RawState, OutError))
	{
		return false;
	}
	if (!ActivePipeline.Evaluate(
		Commands,
		Timing.ObservationDtSeconds,
		EpisodeElapsedSeconds,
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
		if (!ValidateUERLFiniteValues(AppliedTargets, TEXT("post_processed_targets"), OutError))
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
	ActivePipeline.CommitActionHistory();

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
	for (float& Value : AppliedTargets) { Value = 0.0f; }
	bUseAppliedTargets = false;
	EpisodeElapsedSeconds = 0.0;
	LastTiming = FUERLControlTiming();
}

void FUERLPolicyController::Shutdown()
{
	bInitialized = false;
	CurrentTorqueScale = 1.0f;
	LastInferenceMilliseconds = 0.0;
	Robot.Reset();
	ActivePipeline.Reset();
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
