#include "UERLPolicyComponent.h"

#include "Components/SkeletalMeshComponent.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "GameFramework/WorldSettings.h"
#include "UERLPhysicsSnapshot.h"
#include "UERLPolicyLog.h"
#include "UERLPolicyPhysicsGate.h"
#if WITH_EDITOR
#include "Misc/DataValidation.h"
#endif

UUERLPolicyComponent::UUERLPolicyComponent()
{
	PrimaryComponentTick.bCanEverTick = true;
	PrimaryComponentTick.bStartWithTickEnabled = false;
	PrimaryComponentTick.TickGroup = TG_PostPhysics;
	PrimaryComponentTick.TickInterval = 0.0f;
	BootstrapTickFunction.bCanEverTick = true;
	BootstrapTickFunction.bStartWithTickEnabled = false;
	BootstrapTickFunction.TickGroup = TG_PrePhysics;
	SetComponentTickEnabled(false);
}

void UUERLPolicyComponent::OnRegister()
{
	Super::OnRegister();
	RefreshHookOverrideFlags();
}

void UUERLPolicyComponent::RegisterComponentTickFunctions(bool bRegister)
{
	Super::RegisterComponentTickFunctions(bRegister);
	if (bRegister)
	{
		if (SetupActorComponentTickFunction(&BootstrapTickFunction))
		{
			BootstrapTickFunction.Target = this;
		}
	}
	else if (BootstrapTickFunction.IsTickFunctionRegistered())
	{
		BootstrapTickFunction.UnRegisterTickFunction();
	}
}

void UUERLPolicyComponent::SetComponentTickEnabled(bool bEnabled)
{
	Super::SetComponentTickEnabled(bEnabled);
	BootstrapTickFunction.SetTickFunctionEnable(bEnabled
		&& (bBootstrapPending || (bAutoStart && !bRunning && !bFaulted)));
}

void UUERLPolicyComponent::BeginPlay()
{
	Super::BeginPlay();
	RefreshHookOverrideFlags();
	SetComponentTickEnabled(bAutoStart);
}

void UUERLPolicyComponent::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	StopPolicy();
	Super::EndPlay(EndPlayReason);
}

namespace
{
	bool SameSkeletalMesh(const USkeletalMesh* Left, const USkeletalMesh* Right)
	{
		return Left && Right && (Left == Right || Left->GetPathName() == Right->GetPathName());
	}

	FName ComponentBaseName(const UActorComponent& Component)
	{
		FString Name = Component.GetName();
		Name.RemoveFromEnd(TEXT("_GEN_VARIABLE"));
		return FName(*Name);
	}

	bool ComponentUsesRobotMesh(const USkeletalMeshComponent& Component, const USkeletalMesh& RobotMesh)
	{
		return SameSkeletalMesh(Component.GetSkeletalMeshAsset(), &RobotMesh);
	}

	bool IsLiveForeignMesh(const USkeletalMeshComponent& Mesh, const AActor& Owner)
	{
		const AActor* MeshOwner = Mesh.GetOwner();
		return MeshOwner && MeshOwner != &Owner && MeshOwner->GetWorld() != nullptr;
	}
}

void UUERLPolicyComponent::RefreshHookOverrideFlags()
{
	auto HasBlueprintOverride = [this](FName FnName) -> bool
	{
		const UFunction* Fn = GetClass()->FindFunctionByName(FnName);
		return Fn && Fn->GetOwnerClass() != UUERLPolicyComponent::StaticClass();
	};
	bHasBlueprintPostProcessOverride = HasBlueprintOverride(
		GET_FUNCTION_NAME_CHECKED(UUERLPolicyComponent, PostProcessActionTargets));
	bHasBlueprintFallOverride = HasBlueprintOverride(
		GET_FUNCTION_NAME_CHECKED(UUERLPolicyComponent, EvaluateFallCondition));

	UClass* NativeClass = GetClass();
	while (NativeClass && !NativeClass->HasAnyClassFlags(CLASS_Native))
	{
		NativeClass = NativeClass->GetSuperClass();
	}
	bHasNativeSubclass = (NativeClass != nullptr && NativeClass != UUERLPolicyComponent::StaticClass());
}

void UUERLPolicyComponent::RebuildStateFieldCaches()
{
	RootBodyPoseOffset = INDEX_NONE;
	RootLinVelOffset = INDEX_NONE;
	RootAngVelOffset = INDEX_NONE;
	RootGroundClearanceOffset = INDEX_NONE;
	CachedContactFields.Reset();

	const FName RootBodyName = Controller.GetRootBodyName();
	const TArray<FUERLFieldDescriptor>& Fields = Controller.GetSelectedStateFields();

	TMap<FName, int32> ContactByBody;
	TMap<FName, int32> ForceByBody;
	TArray<FName> ContactBodyOrder;
	TArray<FName> ForceBodyOrder;

	int32 Offset = 0;
	for (const FUERLFieldDescriptor& Field : Fields)
	{
		const EUERLObservationType ObsType = Field.Observation.Type;
		const FName BodyName = Field.Observation.BodyName;
		if (BodyName == RootBodyName)
		{
			if (ObsType == EUERLObservationType::BodyPose && Field.Width >= 7 && RootBodyPoseOffset == INDEX_NONE)
			{
				RootBodyPoseOffset = Offset;
			}
			else if (ObsType == EUERLObservationType::BodyLinearVelocity && Field.Width >= 3 && RootLinVelOffset == INDEX_NONE)
			{
				RootLinVelOffset = Offset;
			}
			else if (ObsType == EUERLObservationType::BodyAngularVelocity && Field.Width >= 3 && RootAngVelOffset == INDEX_NONE)
			{
				RootAngVelOffset = Offset;
			}
			else if (ObsType == EUERLObservationType::GroundClearance && Field.Width >= 1 && RootGroundClearanceOffset == INDEX_NONE)
			{
				RootGroundClearanceOffset = Offset;
			}
		}

		const bool bMatchesFilter = MonitoredContactFields.IsEmpty()
			|| MonitoredContactFields.Contains(Field.Name)
			|| (!BodyName.IsNone() && MonitoredContactFields.Contains(BodyName));
		if (bMatchesFilter)
		{
			const FName SourceKey = !BodyName.IsNone() ? BodyName : Field.Name;
			if (ObsType == EUERLObservationType::Contact && Field.Width >= 1 && !ContactByBody.Contains(SourceKey))
			{
				ContactByBody.Add(SourceKey, Offset);
				ContactBodyOrder.Add(SourceKey);
			}
			else if (ObsType == EUERLObservationType::ContactForce && Field.Width >= 1 && !ForceByBody.Contains(SourceKey))
			{
				ForceByBody.Add(SourceKey, Offset);
				ForceBodyOrder.Add(SourceKey);
			}
		}
		Offset += Field.Width;
	}

	if (!ContactBodyOrder.IsEmpty())
	{
		for (const FName SourceKey : ContactBodyOrder)
		{
			FCachedContactEntry& Entry = CachedContactFields.AddDefaulted_GetRef();
			Entry.SourceName = SourceKey;
			Entry.ContactOffset = ContactByBody.FindRef(SourceKey);
			Entry.ForceOffset = ForceByBody.Contains(SourceKey) ? ForceByBody.FindRef(SourceKey) : INDEX_NONE;
			Entry.bUseForceThreshold = false;
			Entry.bPreviousInContact = false;
		}
	}
	else
	{
		for (const FName SourceKey : ForceBodyOrder)
		{
			FCachedContactEntry& Entry = CachedContactFields.AddDefaulted_GetRef();
			Entry.SourceName = SourceKey;
			Entry.ContactOffset = INDEX_NONE;
			Entry.ForceOffset = ForceByBody.FindRef(SourceKey);
			Entry.bUseForceThreshold = true;
			Entry.bPreviousInContact = false;
		}
	}
}

void UUERLPolicyComponent::UpdateTelemetryFromController(bool bUpdateFallState)
{
	LatestTelemetry.State = RuntimeState;
	LatestTelemetry.ControlFrameSequence = ControlFrameSequence;
	LatestTelemetry.EffectiveActionWeight = EffectiveActionWeight;
	LatestTelemetry.EffectiveTorqueScale = EffectiveTorqueScale;
	LatestTelemetry.ObservationDtSeconds = static_cast<float>(Controller.LastControlTiming().ObservationDtSeconds);
	LatestTelemetry.LastSolverStepSeconds = static_cast<float>(Controller.LastControlTiming().LastSolverStepSeconds);
	LatestTelemetry.EffectiveDecimation = (CachedTiming.PhysicsDt > 0.0 && LatestTelemetry.ObservationDtSeconds > 0.0f)
		? FMath::Max(1, FMath::RoundToInt(LatestTelemetry.ObservationDtSeconds / static_cast<float>(CachedTiming.PhysicsDt)))
		: 0;
	LatestTelemetry.LastInferenceTimeMs = static_cast<float>(Controller.LastInferenceTimeMs());
	if (Controller.IsInitialized())
	{
		LatestTelemetry.ActiveTaskId = Controller.ActiveArtifact().TaskId();
		LatestTelemetry.ActiveRobotId = Controller.ActiveArtifact().RobotId();
	}
	else if (Artifact)
	{
		LatestTelemetry.ActiveTaskId = Artifact->Summary.TaskId;
		LatestTelemetry.ActiveRobotId = Artifact->Summary.RobotId;
	}

	const TArray<float>& RawState = Controller.LastRawState();
	FTransform LiveTransform = FTransform::Identity;
	const bool bHasTransform = Controller.IsInitialized() && GetRobotTransform(LiveTransform);

	if (RootBodyPoseOffset != INDEX_NONE && RootBodyPoseOffset + 7 <= RawState.Num())
	{
		LatestTelemetry.RootLocation = FVector(
			RawState[RootBodyPoseOffset + 0],
			RawState[RootBodyPoseOffset + 1],
			RawState[RootBodyPoseOffset + 2]);
		LatestTelemetry.RootRotation = FQuat(
			RawState[RootBodyPoseOffset + 3],
			RawState[RootBodyPoseOffset + 4],
			RawState[RootBodyPoseOffset + 5],
			RawState[RootBodyPoseOffset + 6]).GetNormalized();
		LatestTelemetry.RootHeightMeters = static_cast<float>(LatestTelemetry.RootLocation.Z);
	}
	else if (bHasTransform)
	{
		LatestTelemetry.RootLocation = LiveTransform.GetLocation() * 0.01;
		LatestTelemetry.RootRotation = LiveTransform.GetRotation().GetNormalized();
		LatestTelemetry.RootHeightMeters = static_cast<float>(LatestTelemetry.RootLocation.Z);
	}

	const double UpZ = FMath::Clamp(LatestTelemetry.RootRotation.GetUpVector().Z, -1.0, 1.0);
	LatestTelemetry.RootTiltDegrees = static_cast<float>(FMath::RadiansToDegrees(FMath::Acos(UpZ)));

	if (RootLinVelOffset != INDEX_NONE && RootLinVelOffset + 3 <= RawState.Num())
	{
		LatestTelemetry.ActualRootVelocityMps = FVector(
			RawState[RootLinVelOffset + 0],
			RawState[RootLinVelOffset + 1],
			RawState[RootLinVelOffset + 2]);
	}
	else
	{
		LatestTelemetry.ActualRootVelocityMps = FVector::ZeroVector;
	}

	if (RootAngVelOffset != INDEX_NONE && RootAngVelOffset + 3 <= RawState.Num())
	{
		LatestTelemetry.ActualRootAngularVelocityRadPerSec = FVector(
			RawState[RootAngVelOffset + 0],
			RawState[RootAngVelOffset + 1],
			RawState[RootAngVelOffset + 2]);
		LatestTelemetry.ActualRootYawRateRadPerSec = static_cast<float>(LatestTelemetry.ActualRootAngularVelocityRadPerSec.Z);
	}
	else
	{
		LatestTelemetry.ActualRootAngularVelocityRadPerSec = FVector::ZeroVector;
		LatestTelemetry.ActualRootYawRateRadPerSec = 0.0f;
	}

	if (RootGroundClearanceOffset != INDEX_NONE && RootGroundClearanceOffset < RawState.Num())
	{
		LatestTelemetry.bHasGroundClearance = true;
		LatestTelemetry.GroundClearanceMeters = RawState[RootGroundClearanceOffset];
	}
	else
	{
		LatestTelemetry.bHasGroundClearance = false;
		LatestTelemetry.GroundClearanceMeters = 0.0f;
	}

	int32 ContactCount = 0;
	for (const FCachedContactEntry& Entry : CachedContactFields)
	{
		if (Entry.bPreviousInContact)
		{
			++ContactCount;
		}
	}
	LatestTelemetry.ActiveContactCount = ContactCount;
	if (bUpdateFallState)
	{
		LatestTelemetry.bFallDetected = bFallDetected;
	}
}

bool UUERLPolicyComponent::EvaluateDefaultFallCondition(
	const FUERLPolicyTelemetrySummary& Telemetry,
	FString& OutReason) const
{
	if (Controller.IsFixedBase())
	{
		return false;
	}
	if (FallTiltAngleDegrees > 0.0f && Telemetry.RootTiltDegrees > FallTiltAngleDegrees)
	{
		OutReason = FString::Printf(
			TEXT("root tilt %.1f deg exceeded threshold %.1f deg"),
			Telemetry.RootTiltDegrees,
			FallTiltAngleDegrees);
		return true;
	}
	if (FallMinClearanceMeters > 0.0f
		&& Telemetry.bHasGroundClearance
		&& Telemetry.GroundClearanceMeters < FallMinClearanceMeters)
	{
		OutReason = FString::Printf(
			TEXT("ground clearance %.3f m fell below threshold %.3f m"),
			Telemetry.GroundClearanceMeters,
			FallMinClearanceMeters);
		return true;
	}
	return false;
}

bool UUERLPolicyComponent::EvaluateFallCondition_Implementation(
	const FUERLPolicyTelemetrySummary& Telemetry,
	FString& OutReason) const
{
	return EvaluateDefaultFallCondition(Telemetry, OutReason);
}

void UUERLPolicyComponent::PostProcessActionTargets_Implementation(
	const FUERLPolicyTelemetrySummary& Telemetry,
	TArray<float>& InOutTargets)
{
	(void)Telemetry;
	(void)InOutTargets;
}

void UUERLPolicyComponent::AdvanceBlendRamps(float DeltaSeconds)
{
	const float ClampedActionProp = FMath::Clamp(ActionWeight, 0.0f, 1.0f);
	if (ClampedActionProp != LastSyncedActionWeightProp)
	{
		ActionWeight = ClampedActionProp;
		LastSyncedActionWeightProp = ClampedActionProp;
		StartActionWeight = ClampedActionProp;
		TargetActionWeight = ClampedActionProp;
		EffectiveActionWeight = ClampedActionProp;
		ActionWeightBlendElapsed = 0.0f;
		ActionWeightBlendDuration = 0.0f;
	}
	if (ActionWeightBlendDuration > 0.0f)
	{
		ActionWeightBlendElapsed += FMath::Max(0.0f, DeltaSeconds);
		const float Alpha = FMath::Clamp(ActionWeightBlendElapsed / ActionWeightBlendDuration, 0.0f, 1.0f);
		EffectiveActionWeight = FMath::Lerp(StartActionWeight, TargetActionWeight, FMath::SmoothStep(0.0f, 1.0f, Alpha));
		if (Alpha >= 1.0f)
		{
			EffectiveActionWeight = TargetActionWeight;
			ActionWeightBlendDuration = 0.0f;
			ActionWeightBlendElapsed = 0.0f;
		}
		ActionWeight = EffectiveActionWeight;
		LastSyncedActionWeightProp = EffectiveActionWeight;
	}

	const float ClampedTorqueProp = FMath::Clamp(TorqueScale, 0.0f, 2.0f);
	if (ClampedTorqueProp != LastSyncedTorqueScaleProp)
	{
		TorqueScale = ClampedTorqueProp;
		LastSyncedTorqueScaleProp = ClampedTorqueProp;
		StartTorqueScale = ClampedTorqueProp;
		TargetTorqueScale = ClampedTorqueProp;
		EffectiveTorqueScale = ClampedTorqueProp;
		TorqueScaleBlendElapsed = 0.0f;
		TorqueScaleBlendDuration = 0.0f;
	}
	if (TorqueScaleBlendDuration > 0.0f)
	{
		TorqueScaleBlendElapsed += FMath::Max(0.0f, DeltaSeconds);
		const float Alpha = FMath::Clamp(TorqueScaleBlendElapsed / TorqueScaleBlendDuration, 0.0f, 1.0f);
		EffectiveTorqueScale = FMath::Lerp(StartTorqueScale, TargetTorqueScale, FMath::SmoothStep(0.0f, 1.0f, Alpha));
		if (Alpha >= 1.0f)
		{
			EffectiveTorqueScale = TargetTorqueScale;
			TorqueScaleBlendDuration = 0.0f;
			TorqueScaleBlendElapsed = 0.0f;
		}
		TorqueScale = EffectiveTorqueScale;
		LastSyncedTorqueScaleProp = EffectiveTorqueScale;
	}
}

void UUERLPolicyComponent::SyncTorqueScaleToController()
{
	if (!Controller.IsInitialized())
	{
		return;
	}
	const float Desired = FMath::Clamp(EffectiveTorqueScale, 0.0f, 2.0f);
	const bool bExactBoundarySnap = (Desired == 1.0f && AppliedTorqueScale != 1.0f)
		|| (Desired == 0.0f && AppliedTorqueScale != 0.0f);
	if (!bExactBoundarySnap && FMath::Abs(Desired - AppliedTorqueScale) <= 1.0e-4f)
	{
		return;
	}
	FString Error;
	if (!Controller.SetTorqueScale(Desired, Error))
	{
		Fault(Error);
		return;
	}
	AppliedTorqueScale = Desired;
}

void UUERLPolicyComponent::RefreshRuntimeState()
{
	if (bFaulted)
	{
		RuntimeState = EUERLPolicyRuntimeState::Faulted;
	}
	else if (!bRunning)
	{
		RuntimeState = EUERLPolicyRuntimeState::Stopped;
	}
	else if (bBootstrapPending)
	{
		RuntimeState = EUERLPolicyRuntimeState::Bootstrapping;
	}
	else if (Controller.IsCrossfading())
	{
		RuntimeState = EUERLPolicyRuntimeState::Crossfading;
	}
	else if (ActionWeightBlendDuration > 0.0f || TorqueScaleBlendDuration > 0.0f)
	{
		RuntimeState = EUERLPolicyRuntimeState::Blending;
	}
	else
	{
		RuntimeState = EUERLPolicyRuntimeState::Active;
	}
	LatestTelemetry.State = RuntimeState;
}

bool UUERLPolicyComponent::ResolveOwnerMesh(USkeletalMeshComponent*& OutMesh, FString& OutError) const
{
	OutMesh = nullptr;
	OutError.Reset();
	if (!Artifact || !Artifact->RobotMesh)
	{
		OutError = TEXT("policy component requires an Artifact with RobotMesh");
		return false;
	}
	if (!bClaimOwnerMesh)
	{
		return true;
	}
	AActor* Owner = GetOwner();
	if (!Owner)
	{
		OutError = TEXT("policy component has no owning Actor for mesh claim");
		return false;
	}
	if (OwnerMesh)
	{
		if (IsLiveForeignMesh(*OwnerMesh, *Owner))
		{
			OutError = FString::Printf(
				TEXT("explicit OwnerMesh does not belong to the owner (ownerMesh=%s meshOwner=%s owner=%s)"),
				*GetNameSafe(OwnerMesh),
				*GetNameSafe(OwnerMesh->GetOwner()),
				*GetNameSafe(Owner));
			return false;
		}
		USkeletalMeshComponent* Resolved = nullptr;
		if (OwnerMesh->GetOwner() == Owner && ComponentUsesRobotMesh(*OwnerMesh, *Artifact->RobotMesh))
		{
			Resolved = OwnerMesh;
		}
		else
		{
			const FName WantedName = ComponentBaseName(*OwnerMesh);
			TInlineComponentArray<USkeletalMeshComponent*> Candidates(Owner);
			USkeletalMeshComponent* ByName = nullptr;
			USkeletalMeshComponent* UniqueMatch = nullptr;
			int32 MatchCount = 0;
			for (USkeletalMeshComponent* Candidate : Candidates)
			{
				if (!Candidate)
				{
					continue;
				}
				if (ComponentBaseName(*Candidate) == WantedName)
				{
					ByName = Candidate;
				}
				if (ComponentUsesRobotMesh(*Candidate, *Artifact->RobotMesh))
				{
					++MatchCount;
					UniqueMatch = Candidate;
				}
			}
			if (ByName && ComponentUsesRobotMesh(*ByName, *Artifact->RobotMesh))
			{
				Resolved = ByName;
			}
			else if (MatchCount == 1)
			{
				Resolved = UniqueMatch;
			}
		}
		if (!Resolved || Resolved->GetOwner() != Owner)
		{
			OutError = FString::Printf(
				TEXT("explicit OwnerMesh does not belong to the owner (ownerMesh=%s meshOwner=%s owner=%s)"),
				*GetNameSafe(OwnerMesh),
				*GetNameSafe(OwnerMesh->GetOwner()),
				*GetNameSafe(Owner));
			return false;
		}
		if (!ComponentUsesRobotMesh(*Resolved, *Artifact->RobotMesh))
		{
			OutError = FString::Printf(
				TEXT("explicit OwnerMesh skeletal mesh does not match Artifact RobotMesh (mesh=%s artifact=%s)"),
				*GetPathNameSafe(Resolved->GetSkeletalMeshAsset()),
				*GetPathNameSafe(Artifact->RobotMesh));
			return false;
		}
		OutMesh = Resolved;
		return true;
	}
	TInlineComponentArray<USkeletalMeshComponent*> Candidates(Owner);
	for (USkeletalMeshComponent* Candidate : Candidates)
	{
		if (Candidate && ComponentUsesRobotMesh(*Candidate, *Artifact->RobotMesh))
		{
			if (OutMesh)
			{
				OutError = TEXT("owner has multiple matching SkeletalMesh components; set OwnerMesh explicitly");
				return false;
			}
			OutMesh = Candidate;
		}
	}
	if (!OutMesh)
	{
		OutError = TEXT("owner has no SkeletalMesh component matching Artifact RobotMesh");
		return false;
	}
	return true;
}

bool UUERLPolicyComponent::StartFailure(const FString& Error, bool bPhysicsMismatch)
{
	LastError = Error;
	RuntimeState = EUERLPolicyRuntimeState::Faulted;
	LatestTelemetry.State = RuntimeState;
	UE_LOG(LogUERLPolicy, Error, TEXT("[UERLPolicyComponent] StartPolicy failed: %s"), *Error);
	if (bPhysicsMismatch)
	{
		OnPhysicsBaselineMismatch.Broadcast(Error);
	}
	OnPolicyFault.Broadcast(Error);
	return false;
}

void UUERLPolicyComponent::Fault(const FString& Error)
{
	if (bFaulted)
	{
		return;
	}
	bFaulted = true;
	bRunning = false;
	bBootstrapPending = false;
	RuntimeState = EUERLPolicyRuntimeState::Faulted;
	LatestTelemetry.State = RuntimeState;
	LastError = Error;
	SetComponentTickEnabled(false);
	OnPolicyFault.Broadcast(Error);
}

void UUERLPolicyComponent::RefreshSolverBaseline()
{
	LastSolverFrame = INDEX_NONE;
	LastSolverTime = 0.0;
	FUERLSolverClockSnapshot Clock;
	FString Error;
	if (Controller.IsInitialized() && Controller.ReadCompletedSolverClock(Clock, Error))
	{
		LastSolverFrame = Clock.Frame;
		LastSolverTime = Clock.SolverTime;
		return;
	}
	if (UWorld* World = GetWorld())
	{
		if (ReadUERLSolverClock(*World, Clock, Error))
		{
			LastSolverFrame = Clock.Frame;
			LastSolverTime = Clock.SolverTime;
		}
	}
}

void UUERLPolicyComponent::ResetCommandAges()
{
	for (const TPair<FName, TArray<float>>& Pair : LatchedCommands)
	{
		CommandAges.Add(Pair.Key, 0.0);
	}
	StaleChannels.Reset();
}

void UUERLPolicyComponent::BroadcastControlFrameSnapshot(
	double GameSeconds,
	double PhysicsSeconds,
	int32 SolverFrame,
	double SolverTimeSeconds)
{
	FUERLPolicyControlFrameSnapshot Snapshot;
	Snapshot.bBootstrap = bBootstrapPending;
	Snapshot.Sequence = ControlFrameSequence;
	Snapshot.SolverFrame = SolverFrame;
	Snapshot.SolverTimeSeconds = SolverTimeSeconds;
	Snapshot.GameElapsedSeconds = GameSeconds;
	Snapshot.PhysicsElapsedSeconds = PhysicsSeconds;
	Snapshot.ObservationDtSeconds = Controller.LastControlTiming().ObservationDtSeconds;
	Snapshot.LastSolverStepSeconds = Controller.LastControlTiming().LastSolverStepSeconds;
	Snapshot.RawState = Controller.LastRawState();
	Snapshot.Observation = Controller.LastObservation();
	Snapshot.PreviousAction = Controller.LastPreviousAction();
	Snapshot.Action = Controller.LastAction();
	Snapshot.ActuatorTargets = Controller.LastActuatorTargets();

	for (const FUERLFieldDescriptor& Field : Controller.GetSelectedStateFields())
	{
		FUERLPolicyStateFieldSample& StateField = Snapshot.RawStateFields.AddDefaulted_GetRef();
		StateField.Name = Field.Name;
		StateField.Width = Field.Width;
	}
	for (const FUERLPolicyCommandChannel& Channel : Controller.RequiredCommands())
	{
		const TArray<float>* Values = Controller.LastCommands().Find(Channel.Name);
		if (!Values)
		{
			continue;
		}
		FUERLPolicyCommandSample& Command = Snapshot.Commands.AddDefaulted_GetRef();
		Command.Channel = Channel.Name;
		Command.Values = *Values;
		Command.AgeSeconds = CommandAges.FindRef(Channel.Name);
	}

	OnControlStepCompleted.Broadcast(Snapshot);
}

void UUERLPolicyComponent::RearmPolicyLoop()
{
	++LifecycleGeneration;
	bRunning = true;
	bFaulted = false;
	bBootstrapPending = true;
	bFallDetected = false;
	for (FCachedContactEntry& Entry : CachedContactFields)
	{
		Entry.bPreviousInContact = false;
	}
	AccumulatedPhysicsSeconds = 0.0;
	AccumulatedGameSeconds = 0.0;
	RefreshSolverBaseline();
	ResetCommandAges();
	RefreshRuntimeState();
	SetComponentTickEnabled(true);
}

bool UUERLPolicyComponent::StartPolicy()
{
	if (bRunning)
	{
		return true;
	}
	LastError.Reset();
	bFaulted = false;
	RefreshHookOverrideFlags();
	USkeletalMeshComponent* ClaimedMesh = nullptr;
	FString Error;
	FUERLPolicyArtifact ParsedArtifact;
	if (!Artifact || !Artifact->LoadArtifact(ParsedArtifact, Error))
	{
		if (Error.IsEmpty())
		{
			Error = TEXT("policy Artifact is invalid");
		}
		return StartFailure(Error);
	}
	if (!Artifact->ValidateRobotMesh(Error))
	{
		return StartFailure(Error);
	}
	if (!ResolveOwnerMesh(ClaimedMesh, Error))
	{
		return StartFailure(Error);
	}
	UWorld* World = GetWorld();
	if (!World)
	{
		return StartFailure(TEXT("policy component has no World"));
	}
	FUERLPhysicsSnapshot Snapshot;
	if (!ReadUERLPhysicsSnapshot(*World, GetOwner(), Snapshot, Error))
	{
		return StartFailure(Error, true);
	}
	const FUERLPhysicsGateReport Gate = CheckDeployPhysicsRequirements(
		Snapshot, ParsedArtifact.Timing(), bStrictPhysicsTimingCheck);
	if (!Gate.bPassed)
	{
		return StartFailure(Gate.ToString(), true);
	}
	bWarnedOwnerTimeDilation = false;
	if (!Gate.Warnings.IsEmpty())
	{
		UE_LOG(LogUERLPolicy, Warning, TEXT("[UERLPolicyComponent] %s"), *Gate.ToString());
		if (Gate.FindWarning(TEXT("owner_time_dilation")) != nullptr)
		{
			bWarnedOwnerTimeDilation = true;
		}
	}

	const ECollisionChannel TraceChannel = UEngineTypes::ConvertToCollisionChannel(GroundTraceChannel);
	FUERLPolicyControllerConfig Config;
	for (AActor* Actor : InputGroundActors) { Config.TerrainQueryActors.Add(Actor); }
	Config.AssetPath = Artifact->RobotMesh->GetPathName();
	Config.GroundOrigin = GetOwner() ? GetOwner()->GetActorLocation() : FVector::ZeroVector;
	Config.GroundNormal = FVector::UpVector;
	Config.GroundQueryIgnoreActor = GetOwner();
	Config.bClaimAuthoredActor = bClaimOwnerMesh;
	Config.ClaimedMesh = ClaimedMesh;
	Config.PlacementTransform = GetOwner() ? GetOwner()->GetActorTransform() : FTransform::Identity;
	Config.bHasPlacementTransform = !bClaimOwnerMesh;
	Config.GroundTraceChannel = TraceChannel;
	Config.bPreserveAuthoredCollisionProfile = true;
	const FVector ProbeLocation = ClaimedMesh
		? ClaimedMesh->GetComponentLocation()
		: Config.PlacementTransform.GetLocation();
	if (!MeasureUERLWorldStaticClearanceMeters(
			*World,
			ProbeLocation,
			Config.GroundNormal,
			Config.InitialRootHeightMeters,
			Error,
			GetOwner(),
			TraceChannel))
	{
		return StartFailure(Error);
	}
	Config.GroundOrigin = ProbeLocation - Config.GroundNormal * (Config.InitialRootHeightMeters * 100.0);
	if (!Controller.InitializeFromBytes(*World, Artifact->ArtifactBytes, Config, Error))
	{
		return StartFailure(Error);
	}

	CachedArtifactPtr = Artifact;
	PendingHotSwapArtifact.Reset();
	CachedTiming = Controller.ActiveTiming();
	RebuildStateFieldCaches();

	const float ClampedActionWeight = FMath::Clamp(ActionWeight, 0.0f, 1.0f);
	ActionWeight = ClampedActionWeight;
	LastSyncedActionWeightProp = ClampedActionWeight;
	if (BlendInSeconds > 0.0f)
	{
		StartActionWeight = 0.0f;
		TargetActionWeight = ClampedActionWeight;
		EffectiveActionWeight = 0.0f;
		ActionWeightBlendElapsed = 0.0f;
		ActionWeightBlendDuration = BlendInSeconds;
	}
	else
	{
		StartActionWeight = ClampedActionWeight;
		TargetActionWeight = ClampedActionWeight;
		EffectiveActionWeight = ClampedActionWeight;
		ActionWeightBlendElapsed = 0.0f;
		ActionWeightBlendDuration = 0.0f;
	}

	const float ClampedTorqueScale = FMath::Clamp(TorqueScale, 0.0f, 2.0f);
	TorqueScale = ClampedTorqueScale;
	LastSyncedTorqueScaleProp = ClampedTorqueScale;
	StartTorqueScale = ClampedTorqueScale;
	TargetTorqueScale = ClampedTorqueScale;
	EffectiveTorqueScale = ClampedTorqueScale;
	TorqueScaleBlendElapsed = 0.0f;
	TorqueScaleBlendDuration = 0.0f;
	AppliedTorqueScale = 1.0f;
	if (EffectiveTorqueScale != 1.0f)
	{
		if (!Controller.SetTorqueScale(EffectiveTorqueScale, Error))
		{
			Controller.Shutdown();
			return StartFailure(Error);
		}
		AppliedTorqueScale = EffectiveTorqueScale;
	}

	RearmPolicyLoop();
	UpdateTelemetryFromController(true);
	UE_LOG(LogUERLPolicy, Display, TEXT("[UERLPolicyComponent] StartPolicy succeeded owner=%s artifact=%s"),
		GetOwner() ? *GetOwner()->GetName() : TEXT("<none>"), *Artifact->GetPathName());
	OnPolicyStarted.Broadcast();
	return true;
}

bool UUERLPolicyComponent::GetRobotTransform(FTransform& OutTransform) const
{
	FString Error;
	if (!Controller.GetRobotTransform(OutTransform, Error))
	{
		OutTransform = FTransform::Identity;
		return false;
	}
	return true;
}

void UUERLPolicyComponent::StopPolicy()
{
	if (!bRunning && !Controller.IsInitialized())
	{
		RuntimeState = EUERLPolicyRuntimeState::Stopped;
		LatestTelemetry.State = RuntimeState;
		return;
	}
	const bool bWasRunning = bRunning;
	++LifecycleGeneration;
	bRunning = false;
	bBootstrapPending = false;
	bFaulted = false;
	bFallDetected = false;
	RuntimeState = EUERLPolicyRuntimeState::Stopped;
	LatestTelemetry.State = RuntimeState;
	AccumulatedPhysicsSeconds = 0.0;
	AccumulatedGameSeconds = 0.0;
	SetComponentTickEnabled(false);
	if (Controller.IsInitialized() && AppliedTorqueScale != 1.0f)
	{
		FString IgnoredError;
		Controller.SetTorqueScale(1.0f, IgnoredError);
	}
	AppliedTorqueScale = 1.0f;
	Controller.Shutdown();
	CachedArtifactPtr.Reset();
	PendingHotSwapArtifact.Reset();
	CachedTiming = FUERLPolicyArtifactTiming();
	CachedContactFields.Reset();
	LatchedCommands.Reset();
	CommandAges.Reset();
	StaleChannels.Reset();
	LastSolverFrame = INDEX_NONE;
	LastSolverTime = 0.0;
	if (bWasRunning)
	{
		OnPolicyStopped.Broadcast();
	}
}

bool UUERLPolicyComponent::SetCommandScalar(FName Channel, float Value)
{
	return SetCommand(Channel, { Value });
}

bool UUERLPolicyComponent::SetCommandVector2D(FName Channel, FVector2D Value)
{
	return SetCommand(Channel, { static_cast<float>(Value.X), static_cast<float>(Value.Y) });
}

bool UUERLPolicyComponent::SetCommandVector(FName Channel, FVector Value)
{
	return SetCommand(Channel, { static_cast<float>(Value.X), static_cast<float>(Value.Y), static_cast<float>(Value.Z) });
}

bool UUERLPolicyComponent::SetPlanarVelocityCommand(
	float ForwardMps,
	float LateralMps,
	float YawRateRadPerSec,
	FName Channel)
{
	if (!FMath::IsFinite(ForwardMps) || !FMath::IsFinite(LateralMps) || !FMath::IsFinite(YawRateRadPerSec))
	{
		LastError = FString::Printf(TEXT("command channel '%s' contains a non-finite value"), *Channel.ToString());
		return false;
	}
	float ClampedForward = ForwardMps;
	float ClampedLateral = LateralMps;
	if (MaxLinearSpeedMps > 0.0f)
	{
		const float Speed2D = FMath::Sqrt(ClampedForward * ClampedForward + ClampedLateral * ClampedLateral);
		if (Speed2D > MaxLinearSpeedMps && Speed2D > SMALL_NUMBER)
		{
			const float Scale = MaxLinearSpeedMps / Speed2D;
			ClampedForward *= Scale;
			ClampedLateral *= Scale;
		}
	}
	return SetCommand(Channel, { ClampedForward, ClampedLateral, YawRateRadPerSec });
}

bool UUERLPolicyComponent::SetPendingCommand(
	UUERLPolicyArtifactAsset* TargetArtifact,
	FName Channel,
	const TArray<float>& Values)
{
	if (!TargetArtifact)
	{
		LastError = TEXT("SetPendingCommand requires a valid TargetArtifact");
		return false;
	}
	const FUERLPolicyArtifactSummary& Summary = TargetArtifact->Summary;
	const int32 Index = Summary.CommandChannels.IndexOfByKey(Channel);
	if (Index == INDEX_NONE || !Summary.CommandWidths.IsValidIndex(Index))
	{
		LastError = FString::Printf(TEXT("unknown command channel '%s' for target artifact"), *Channel.ToString());
		return false;
	}
	if (Values.Num() != Summary.CommandWidths[Index])
	{
		LastError = FString::Printf(
			TEXT("command channel '%s' width %d does not match target artifact width %d"),
			*Channel.ToString(), Values.Num(), Summary.CommandWidths[Index]);
		return false;
	}
	for (const float Value : Values)
	{
		if (!FMath::IsFinite(Value))
		{
			LastError = FString::Printf(TEXT("command channel '%s' contains a non-finite value"), *Channel.ToString());
			return false;
		}
	}
	LatchedCommands.Add(Channel, Values);
	CommandAges.Add(Channel, 0.0);
	StaleChannels.Remove(Channel);
	LastError.Reset();
	return true;
}

bool UUERLPolicyComponent::SetCommand(FName Channel, const TArray<float>& Values)
{
	for (const FUERLPolicyCommandChannelInfo& Required : GetRequiredCommandChannels())
	{
		if (Required.Name != Channel)
		{
			continue;
		}
		if (Values.Num() != Required.Width)
		{
			LastError = FString::Printf(
				TEXT("command channel '%s' width %d does not match required width %d"),
				*Channel.ToString(), Values.Num(), Required.Width);
			if (LastLoggedSetCommandError != LastError)
			{
				LastLoggedSetCommandError = LastError;
				UE_LOG(LogUERLPolicy, Warning, TEXT("[UERLPolicyComponent] SetCommand failed: %s"), *LastError);
			}
			return false;
		}
		for (const float Value : Values)
		{
			if (!FMath::IsFinite(Value))
			{
				LastError = FString::Printf(TEXT("command channel '%s' contains a non-finite value"), *Channel.ToString());
				return false;
			}
		}
		LatchedCommands.Add(Channel, Values);
		CommandAges.Add(Channel, 0.0);
		StaleChannels.Remove(Channel);
		LastError.Reset();
		LastLoggedSetCommandError.Reset();
		return true;
	}
	LastError = FString::Printf(TEXT("unknown command channel '%s'"), *Channel.ToString());
	if (LastLoggedSetCommandError != LastError)
	{
		LastLoggedSetCommandError = LastError;
		UE_LOG(LogUERLPolicy, Warning, TEXT("[UERLPolicyComponent] SetCommand failed: %s"), *LastError);
	}
	return false;
}

bool UUERLPolicyComponent::SetActionWeight(float NewWeight, float BlendDurationSeconds)
{
	if (!FMath::IsFinite(NewWeight))
	{
		LastError = TEXT("ActionWeight must be finite");
		return false;
	}
	const float Clamped = FMath::Clamp(NewWeight, 0.0f, 1.0f);
	if (!FMath::IsFinite(BlendDurationSeconds) || BlendDurationSeconds <= 0.0f)
	{
		ActionWeight = Clamped;
		LastSyncedActionWeightProp = Clamped;
		StartActionWeight = Clamped;
		TargetActionWeight = Clamped;
		EffectiveActionWeight = Clamped;
		ActionWeightBlendElapsed = 0.0f;
		ActionWeightBlendDuration = 0.0f;
	}
	else
	{
		StartActionWeight = EffectiveActionWeight;
		TargetActionWeight = Clamped;
		ActionWeightBlendElapsed = 0.0f;
		ActionWeightBlendDuration = BlendDurationSeconds;
	}
	RefreshRuntimeState();
	LastError.Reset();
	return true;
}

bool UUERLPolicyComponent::SetTorqueScale(float NewScale, float BlendDurationSeconds)
{
	if (!FMath::IsFinite(NewScale))
	{
		LastError = TEXT("TorqueScale must be finite");
		return false;
	}
	const float Clamped = FMath::Clamp(NewScale, 0.0f, 2.0f);
	if (!FMath::IsFinite(BlendDurationSeconds) || BlendDurationSeconds <= 0.0f)
	{
		TorqueScale = Clamped;
		LastSyncedTorqueScaleProp = Clamped;
		StartTorqueScale = Clamped;
		TargetTorqueScale = Clamped;
		EffectiveTorqueScale = Clamped;
		TorqueScaleBlendElapsed = 0.0f;
		TorqueScaleBlendDuration = 0.0f;
		if (bRunning && Controller.IsInitialized())
		{
			SyncTorqueScaleToController();
		}
	}
	else
	{
		StartTorqueScale = EffectiveTorqueScale;
		TargetTorqueScale = Clamped;
		TorqueScaleBlendElapsed = 0.0f;
		TorqueScaleBlendDuration = BlendDurationSeconds;
	}
	RefreshRuntimeState();
	LastError.Reset();
	return true;
}

bool UUERLPolicyComponent::HotSwapPolicy(
	UUERLPolicyArtifactAsset* NewArtifact,
	float CrossfadeSeconds,
	bool bPreserveLatchedCommands)
{
	if (!bRunning || bFaulted || !Controller.IsInitialized())
	{
		LastError = TEXT("HotSwapPolicy requires a running policy");
		return false;
	}
	if (!NewArtifact)
	{
		LastError = TEXT("HotSwapPolicy requires a non-null NewArtifact");
		return false;
	}
	if (Controller.IsCrossfading())
	{
		LastError = TEXT("HotSwapPolicy is already crossfading");
		return false;
	}
	FString Error;
	FUERLPolicyArtifact NewParsed;
	if (!NewArtifact->LoadArtifact(NewParsed, Error))
	{
		LastError = Error;
		return false;
	}
	if (!NewArtifact->ValidateRobotMesh(Error))
	{
		LastError = Error;
		return false;
	}
	if (!Artifact || !SameSkeletalMesh(Artifact->RobotMesh, NewArtifact->RobotMesh))
	{
		LastError = TEXT("HotSwapPolicy requires NewArtifact to target the same RobotMesh as the active policy");
		return false;
	}
	UWorld* World = GetWorld();
	if (!World)
	{
		LastError = TEXT("policy component has no World");
		return false;
	}
	FUERLPhysicsSnapshot Snapshot;
	if (!ReadUERLPhysicsSnapshot(*World, GetOwner(), Snapshot, Error))
	{
		LastError = Error;
		return false;
	}
	const FUERLPhysicsGateReport Gate = CheckDeployPhysicsRequirements(
		Snapshot, NewParsed.Timing(), bStrictPhysicsTimingCheck);
	if (!Gate.bPassed)
	{
		LastError = Gate.ToString();
		return false;
	}
	if (!Gate.Warnings.IsEmpty())
	{
		UE_LOG(LogUERLPolicy, Warning, TEXT("[UERLPolicyComponent] HotSwapPolicy %s"), *Gate.ToString());
	}

	// Verify all channels required by NewArtifact are latched with matching widths.
	const FUERLPolicyArtifactSummary& NewSummary = NewArtifact->Summary;
	for (int32 Index = 0; Index < NewSummary.CommandChannels.Num(); ++Index)
	{
		const FName ChannelName = NewSummary.CommandChannels[Index];
		const int32 RequiredWidth = NewSummary.CommandWidths[Index];
		const TArray<float>* Existing = LatchedCommands.Find(ChannelName);
		if (!Existing || Existing->Num() != RequiredWidth)
		{
			LastError = FString::Printf(
				TEXT("HotSwapPolicy requires command channel '%s' (width %d) to be latched before swapping"),
				*ChannelName.ToString(),
				RequiredWidth);
			return false;
		}
	}

	FUERLPolicyControllerConfig NewConfig;
	for (AActor* Actor : InputGroundActors) { NewConfig.TerrainQueryActors.Add(Actor); }
	NewConfig.AssetPath = NewArtifact->RobotMesh->GetPathName();
	NewConfig.GroundQueryIgnoreActor = GetOwner();
	NewConfig.bClaimAuthoredActor = bClaimOwnerMesh;
	NewConfig.ClaimedMesh = Controller.GetControlledMeshComponent();
	NewConfig.GroundTraceChannel = UEngineTypes::ConvertToCollisionChannel(GroundTraceChannel);
	NewConfig.bPreserveAuthoredCollisionProfile = true;

	const float EffectiveCrossfade = CrossfadeSeconds < 0.0f ? HotSwapCrossfadeSeconds : CrossfadeSeconds;
	bool bCompletedImmediately = false;
	if (!Controller.BeginHotSwap(*World, NewArtifact->ArtifactBytes, NewConfig, EffectiveCrossfade, bCompletedImmediately, Error))
	{
		LastError = Error;
		return false;
	}

	if (!bPreserveLatchedCommands)
	{
		TSet<FName> KeepChannels;
		for (const FUERLPolicyCommandChannel& Chan : Controller.EffectiveRequiredCommands())
		{
			KeepChannels.Add(Chan.Name);
		}
		for (auto It = LatchedCommands.CreateIterator(); It; ++It)
		{
			if (!KeepChannels.Contains(It->Key))
			{
				CommandAges.Remove(It->Key);
				StaleChannels.Remove(It->Key);
				It.RemoveCurrent();
			}
		}
	}

	if (bCompletedImmediately)
	{
		UUERLPolicyArtifactAsset* OldArtifact = Artifact;
		Artifact = NewArtifact;
		CachedArtifactPtr = NewArtifact;
		PendingHotSwapArtifact.Reset();
		CachedTiming = Controller.ActiveTiming();
		RebuildStateFieldCaches();
		RefreshRuntimeState();
		UpdateTelemetryFromController(true);
		LastError.Reset();
		OnPolicyHotSwapped.Broadcast(OldArtifact, NewArtifact);
		return true;
	}

	PendingHotSwapArtifact = NewArtifact;
	RefreshRuntimeState();
	LastError.Reset();
	return true;
}

void UUERLPolicyComponent::GetTelemetrySummary(FUERLPolicyTelemetrySummary& OutSummary) const
{
	OutSummary = LatestTelemetry;
}

TArray<FUERLPolicyCommandChannelInfo> UUERLPolicyComponent::GetRequiredCommandChannels() const
{
	TArray<FUERLPolicyCommandChannelInfo> Result;
	for (const FUERLPolicyCommandChannel& Required : Controller.EffectiveRequiredCommands())
	{
		FUERLPolicyCommandChannelInfo& Info = Result.AddDefaulted_GetRef();
		Info.Name = Required.Name;
		Info.Width = Required.Width;
	}
	if (Result.Num() == 0 && Artifact)
	{
		const FUERLPolicyArtifactSummary& Summary = Artifact->Summary;
		for (int32 Index = 0; Index < Summary.CommandChannels.Num(); ++Index)
		{
			FUERLPolicyCommandChannelInfo& Info = Result.AddDefaulted_GetRef();
			Info.Name = Summary.CommandChannels[Index];
			Info.Width = Summary.CommandWidths[Index];
		}
	}
	return Result;
}

bool UUERLPolicyComponent::SoftReset()
{
	if (!Controller.IsInitialized())
	{
		LastError = TEXT("policy component is not running");
		return false;
	}
	Controller.Reset();
	RearmPolicyLoop();
	LastError.Reset();
	return true;
}

bool UUERLPolicyComponent::ResetToReferencePose()
{
	if (!Controller.IsInitialized())
	{
		LastError = TEXT("policy component is not running");
		return false;
	}
	FString Error;
	if (!Controller.ResetToReferencePose(Error))
	{
		Fault(Error);
		return false;
	}
	RearmPolicyLoop();
	LastError.Reset();
	return true;
}

void UUERLPolicyComponent::TickComponent(
	float DeltaTime,
	ELevelTick TickType,
	FActorComponentTickFunction* ThisTickFunction)
{
	Super::TickComponent(DeltaTime, TickType, ThisTickFunction);
	// Enabling a tick from a post-physics callback can schedule it in the
	// same frame's NewlySpawned group. Bootstrap must wait for real PrePhysics.
	if (ThisTickFunction == &BootstrapTickFunction
		&& ThisTickFunction->GetActualTickGroup() != TG_PrePhysics)
	{
		return;
	}
	if (bAutoStart && !bRunning && !bFaulted)
	{
		if (!StartPolicy())
		{
			SetComponentTickEnabled(false);
			return;
		}
	}
	if (!bRunning || bFaulted || !Controller.IsInitialized())
	{
		return;
	}
	// A one-shot pre-physics tick applies the reset-state action before any
	// control window. The normal tick stays post-physics, including this frame.
	const bool bBootstrapTick = ThisTickFunction == &BootstrapTickFunction
		|| (ThisTickFunction == nullptr && bBootstrapPending);
	if ((bBootstrapTick && !bBootstrapPending) || (!bBootstrapTick && bBootstrapPending))
	{
		return;
	}
	// Sync the controlled mesh only; a class-wide lookup could grab an
	// unrelated mesh on a multi-mesh owner.
	if (USkeletalMeshComponent* Mesh = Controller.GetControlledMeshComponent())
	{
		Mesh->SyncComponentToRBPhysics();
	}

	if (!bBootstrapTick)
	{
		if (UWorld* World = GetWorld())
		{
			const AWorldSettings* WorldSettings = World->GetWorldSettings();
			if (World->IsPaused() || (WorldSettings && WorldSettings->GetEffectiveTimeDilation() <= 0.0f))
			{
				return;
			}
		}
		if (!bWarnedOwnerTimeDilation)
		{
			if (const AActor* OwnerActor = GetOwner())
			{
				if (!FMath::IsNearlyEqual(OwnerActor->CustomTimeDilation, 1.0f, 1.0e-5f))
				{
					bWarnedOwnerTimeDilation = true;
					UE_LOG(LogUERLPolicy, Warning,
						TEXT("[UERLPolicyComponent] Owner '%s' CustomTimeDilation=%.4f != 1.0; Chaos solver is unaffected by Actor CustomTimeDilation, so policy control remains anchored to SolverTime."),
						*OwnerActor->GetName(), OwnerActor->CustomTimeDilation);
				}
			}
		}
	}

	const double GameDeltaSeconds = bBootstrapTick
		? 0.0 : FMath::Max(0.0, static_cast<double>(DeltaTime));
	AdvanceBlendRamps(static_cast<float>(GameDeltaSeconds));
	SyncTorqueScaleToController();
	if (!bRunning || bFaulted || !Controller.IsInitialized())
	{
		return;
	}

	AccumulatedGameSeconds += GameDeltaSeconds;
	TArray<TPair<FName, double>> NewlyStaleChannels;
	for (TPair<FName, double>& Age : CommandAges)
	{
		Age.Value += GameDeltaSeconds;
		if (CommandStalenessSeconds > 0.0
			&& Age.Value >= CommandStalenessSeconds
			&& !StaleChannels.Contains(Age.Key))
		{
			StaleChannels.Add(Age.Key);
			NewlyStaleChannels.Emplace(Age.Key, Age.Value);
		}
	}
	for (const TPair<FName, double>& Stale : NewlyStaleChannels)
	{
		const uint64 CallbackGeneration = LifecycleGeneration;
		OnCommandStale.Broadcast(Stale.Key, static_cast<float>(Stale.Value));
		if (CallbackGeneration != LifecycleGeneration
			|| !bRunning || bFaulted || !Controller.IsInitialized())
		{
			return;
		}
	}

	FString Error;
	FUERLSolverClockSnapshot Clock;
	if (!Controller.ReadCompletedSolverClock(Clock, Error))
	{
		Fault(Error);
		return;
	}
	if (!bBootstrapTick)
	{
		if (LastSolverFrame != INDEX_NONE && Clock.Frame <= LastSolverFrame)
		{
			return;
		}
		const int32 PreviousFrame = LastSolverFrame;
		const double PhysicsSeconds = PreviousFrame == INDEX_NONE
			? Clock.LastDt
			: Clock.SolverTime - LastSolverTime;
		LastSolverFrame = Clock.Frame;
		LastSolverTime = Clock.SolverTime;
		if (!FMath::IsFinite(PhysicsSeconds) || PhysicsSeconds <= 0.0)
		{
			return;
		}
		if (!FMath::IsFinite(Clock.LastDt) || Clock.LastDt <= 0.0)
		{
			Fault(TEXT("completed solver clock has a non-positive last solver-step dt"));
			return;
		}
		AccumulatedPhysicsSeconds += PhysicsSeconds;
	}

	if (!Artifact)
	{
		Fault(TEXT("policy component lost its Artifact while running"));
		return;
	}
	if (CachedArtifactPtr.Get() != Artifact)
	{
		FUERLPolicyArtifact Parsed;
		if (!Artifact->LoadArtifact(Parsed, Error))
		{
			Fault(Error);
			return;
		}
		CachedArtifactPtr = Artifact;
		CachedTiming = Parsed.Timing();
	}
	const double MinimumWindow = CachedTiming.DtMin();
	const double MaximumWindow = CachedTiming.DtMax();
	const double TimingTolerance = FMath::Max(1.0e-7, MaximumWindow * 1.0e-5);
	if (!bBootstrapPending && AccumulatedPhysicsSeconds < MinimumWindow - TimingTolerance)
	{
		return;
	}

	const double ObservationSeconds = bBootstrapPending
		? MinimumWindow
		: FMath::Clamp(AccumulatedPhysicsSeconds, MinimumWindow, MaximumWindow);
	const bool bControlOverrun = !bBootstrapPending
		&& (AccumulatedPhysicsSeconds > MaximumWindow + TimingTolerance
			|| AccumulatedGameSeconds > MaximumWindow + TimingTolerance);
	if (bControlOverrun)
	{
		const uint64 CallbackGeneration = LifecycleGeneration;
		OnControlStepOverrun.Broadcast(
			static_cast<float>(AccumulatedGameSeconds),
			static_cast<float>(AccumulatedPhysicsSeconds),
			static_cast<float>(ObservationSeconds));
		if (CallbackGeneration != LifecycleGeneration
			|| !bRunning || bFaulted || !Controller.IsInitialized())
		{
			return;
		}
	}

	FUERLPolicyCommands Commands;
	for (const TPair<FName, TArray<float>>& Pair : LatchedCommands)
	{
		Commands.Set(Pair.Key, Pair.Value);
	}
	FUERLControlTiming ControlTiming;
	ControlTiming.ObservationDtSeconds = ObservationSeconds;
	ControlTiming.LastSolverStepSeconds = bBootstrapTick ? 0.0 : Clock.LastDt;

	const bool bHasTargetPostProcess = bHasBlueprintPostProcessOverride || bHasNativeSubclass;
	const bool bNeedsModifier = (EffectiveActionWeight != 1.0f) || bHasTargetPostProcess;

	const uint64 StepGeneration = LifecycleGeneration;
	bool bStepOk = false;
	if (bNeedsModifier)
	{
		auto ModifierLambda = [this](TArray<float>& InOutTargets, FString& ModifierError) -> bool
		{
			if (EffectiveActionWeight != 1.0f)
			{
				const TArray<float>& Baseline = Controller.BaselineActuatorTargets();
				const int32 Count = FMath::Min(InOutTargets.Num(), Baseline.Num());
				for (int32 Index = 0; Index < Count; ++Index)
				{
					InOutTargets[Index] = FMath::Lerp(Baseline[Index], InOutTargets[Index], EffectiveActionWeight);
				}
			}
			if (bHasBlueprintPostProcessOverride || bHasNativeSubclass)
			{
				UpdateTelemetryFromController(false);
				const int32 ExpectedCount = InOutTargets.Num();
				if (bHasBlueprintPostProcessOverride)
				{
					PostProcessActionTargets(LatestTelemetry, InOutTargets);
				}
				else
				{
					PostProcessActionTargets_Implementation(LatestTelemetry, InOutTargets);
				}
				if (InOutTargets.Num() != ExpectedCount)
				{
					ModifierError = FString::Printf(
						TEXT("PostProcessActionTargets resized targets from %d to %d"),
						ExpectedCount,
						InOutTargets.Num());
					return false;
				}
			}
			return true;
		};
		const TFunctionRef<bool(TArray<float>&, FString&)> ModifierRef(ModifierLambda);
		bStepOk = Controller.Step(
			Commands,
			ControlTiming,
			Error,
			OnControlStepCompleted.IsBound(),
			bBootstrapTick,
			&ModifierRef);
	}
	else
	{
		// Exact unmodified fast path for bitwise train/deploy parity.
		bStepOk = Controller.Step(
			Commands,
			ControlTiming,
			Error,
			OnControlStepCompleted.IsBound(),
			bBootstrapTick,
			nullptr);
	}

	if (!bStepOk)
	{
		Fault(Error);
		return;
	}
	if (bBootstrapPending)
	{
		UE_LOG(LogUERLPolicy, Display, TEXT("[UERLPolicyComponent] first control step frame=%d observation_dt=%.6f solver_dt=%.6f"),
			Clock.Frame, ObservationSeconds, ControlTiming.LastSolverStepSeconds);
	}
	if (StepGeneration != LifecycleGeneration || !bRunning || bFaulted)
	{
		return;
	}
	++ControlFrameSequence;

	const bool bHotSwapFinished = Controller.ConsumeHotSwapCompleted();
	UUERLPolicyArtifactAsset* CompletedOldArtifact = nullptr;
	UUERLPolicyArtifactAsset* CompletedNewArtifact = nullptr;
	if (bHotSwapFinished)
	{
		CompletedOldArtifact = Artifact;
		CompletedNewArtifact = PendingHotSwapArtifact.Get();
		if (CompletedNewArtifact)
		{
			Artifact = CompletedNewArtifact;
			CachedArtifactPtr = CompletedNewArtifact;
		}
		PendingHotSwapArtifact.Reset();
		CachedTiming = Controller.ActiveTiming();
		RebuildStateFieldCaches();
	}

	// Edge-triggered contact transitions (skipped during pre-physics bootstrap).
	if (!bBootstrapTick && !CachedContactFields.IsEmpty())
	{
		const TArray<float>& RawState = Controller.LastRawState();
		for (FCachedContactEntry& Entry : CachedContactFields)
		{
			bool bNowInContact = false;
			float ForceNewtons = 0.0f;
			if (Entry.ForceOffset != INDEX_NONE && Entry.ForceOffset < RawState.Num())
			{
				ForceNewtons = RawState[Entry.ForceOffset];
			}
			if (!Entry.bUseForceThreshold && Entry.ContactOffset != INDEX_NONE && Entry.ContactOffset < RawState.Num())
			{
				bNowInContact = RawState[Entry.ContactOffset] >= 0.5f;
			}
			else if (Entry.bUseForceThreshold && Entry.ForceOffset != INDEX_NONE && Entry.ForceOffset < RawState.Num())
			{
				bNowInContact = ForceNewtons > ContactForceThresholdNewtons;
			}
			if (bNowInContact != Entry.bPreviousInContact)
			{
				Entry.bPreviousInContact = bNowInContact;
				if (OnFootContactChanged.IsBound())
				{
					OnFootContactChanged.Broadcast(Entry.SourceName, bNowInContact, ForceNewtons);
					if (StepGeneration != LifecycleGeneration || !bRunning || bFaulted || !Controller.IsInitialized())
					{
						return;
					}
				}
			}
		}
	}

	const bool bCompletedBootstrap = bBootstrapPending;
	if (bHotSwapFinished && CompletedNewArtifact)
	{
		OnPolicyHotSwapped.Broadcast(CompletedOldArtifact, CompletedNewArtifact);
		if (StepGeneration != LifecycleGeneration || !bRunning || bFaulted || !Controller.IsInitialized())
		{
			return;
		}
	}

	if (OnControlStepCompleted.IsBound())
	{
		BroadcastControlFrameSnapshot(
			AccumulatedGameSeconds,
			AccumulatedPhysicsSeconds,
			Clock.Frame,
			Clock.SolverTime);
		if (StepGeneration != LifecycleGeneration || !bRunning || bFaulted || !Controller.IsInitialized())
		{
			return;
		}
	}

	bBootstrapPending = false;
	BootstrapTickFunction.SetTickFunctionEnable(false);
	RefreshRuntimeState();
	UpdateTelemetryFromController(true);

	// Edge-triggered fall detection.
	if (bEnableFallDetection && !bCompletedBootstrap)
	{
		FString FallReason;
		bool bNowFallen = false;
		if (bHasBlueprintFallOverride)
		{
			bNowFallen = EvaluateFallCondition(LatestTelemetry, FallReason);
		}
		else if (bHasNativeSubclass)
		{
			bNowFallen = EvaluateFallCondition_Implementation(LatestTelemetry, FallReason);
		}
		else
		{
			bNowFallen = EvaluateDefaultFallCondition(LatestTelemetry, FallReason);
		}
		const bool bWasFallen = bFallDetected;
		bFallDetected = bNowFallen;
		LatestTelemetry.bFallDetected = bNowFallen;
		if (!bWasFallen && bNowFallen)
		{
			OnRobotFallen.Broadcast(
				FallReason,
				LatestTelemetry.RootTiltDegrees,
				LatestTelemetry.GroundClearanceMeters);
			if (StepGeneration != LifecycleGeneration || !bRunning || bFaulted || !Controller.IsInitialized())
			{
				return;
			}
		}
	}
	AccumulatedPhysicsSeconds = 0.0;
	AccumulatedGameSeconds = 0.0;
}

#if WITH_EDITOR
EDataValidationResult UUERLPolicyComponent::IsDataValid(FDataValidationContext& Context) const
{
	EDataValidationResult Result = Super::IsDataValid(Context);
	if (!Artifact)
	{
		Context.AddWarning(FText::FromString(TEXT("UUERLPolicyComponent has no Artifact assigned.")));
		return Result == EDataValidationResult::Invalid ? Result : EDataValidationResult::Valid;
	}
	FString Error;
	if (!Artifact->ValidateForDeployment(Error))
	{
		Context.AddError(FText::FromString(FString::Printf(
			TEXT("Assigned policy Artifact '%s' failed deployment validation: %s"),
			*Artifact->GetPathName(),
			*Error)));
		Result = EDataValidationResult::Invalid;
	}
	if (bClaimOwnerMesh && GetOwner())
	{
		USkeletalMeshComponent* Resolved = nullptr;
		if (!ResolveOwnerMesh(Resolved, Error))
		{
			Context.AddError(FText::FromString(FString::Printf(
				TEXT("Policy component owner mesh binding error: %s"),
				*Error)));
			Result = EDataValidationResult::Invalid;
		}
	}
	return Result;
}
#endif
