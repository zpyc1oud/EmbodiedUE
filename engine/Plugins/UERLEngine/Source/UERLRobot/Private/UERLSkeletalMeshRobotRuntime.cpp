#include "UERLSkeletalMeshRobotRuntime.h"

#include "UERLBatchBinding.h"
#include "UERLHostInputs.h"
#include "UERLGenericRobotProvider.h"
#include "UERLProvider.h"
#include "UERLPhysicsBackend.h"
#include "UERLSlotCollisionPlan.h"

#include "Engine/World.h"
#include "Components/SkeletalMeshComponent.h"

namespace
{
	const FUERLJointTopology* FindJoint(const FUERLRobotTopology& Topology, FName Name, int32& OutIndex)
	{
		for (int32 Index = 0; Index < Topology.Joints.Num(); ++Index)
		{
			if (Topology.Joints[Index].Name == Name)
			{
				OutIndex = Index;
				return &Topology.Joints[Index];
			}
		}
		OutIndex = INDEX_NONE;
		return nullptr;
	}

	const FUERLFieldDescriptor* FindObservation(
		const TArray<FUERLFieldDescriptor>& Fields,
		const FUERLRobotTopology& Topology,
		const FUERLSkeletalMeshRuntimeObservation& Request)
	{
		for (const FUERLFieldDescriptor& Field : Fields)
		{
			if (Field.Observation.Type != Request.Type)
			{
				continue;
			}
			if (Request.Type == EUERLObservationType::JointPosition
				|| Request.Type == EUERLObservationType::JointVelocity)
			{
				if (Topology.Joints.IsValidIndex(Field.Observation.JointIndex)
					&& Topology.Joints[Field.Observation.JointIndex].Name == Request.TargetName)
				{
					return &Field;
				}
			}
			else if (Field.Observation.BodyName == Request.TargetName)
			{
				return &Field;
			}
		}
		return nullptr;
	}

	FUERLResetBinding RootResetBinding(int32 Index, int32 RootBodyIndex, int32 ComponentIndex)
	{
		FUERLResetBinding Binding;
		Binding.Index = Index;
		Binding.Name = FName(*FString::Printf(TEXT("runtime.root_pose.%d"), ComponentIndex));
		Binding.TargetType = TEXT("root_pose");
		Binding.BodyIndex = RootBodyIndex;
		Binding.ComponentIndex = ComponentIndex;
		Binding.Unit = TEXT("m,quat_xyzw");
		return Binding;
	}
}

class FUERLSkeletalMeshRobotRuntime::FImpl
{
public:
	TUniquePtr<IUERLPhysicsBackend> PhysicsBackend;
	TUniquePtr<IUERLRobot> Robot;
	TWeakObjectPtr<UWorld> World;
	TWeakObjectPtr<USkeletalMeshComponent> ClaimedMesh;
	TWeakObjectPtr<AActor> GroundQueryIgnoreActor;
	FString AssetPath;
	FUERLRobotTopology Topology;
	FUERLSlotContext SlotContext;
	TArray<TWeakObjectPtr<AActor>> TerrainQueryActors;
	FUERLResetBatch ReferenceReset;
	bool bClaimAuthoredActor = false;
	bool bFixedBase = false;
	float CurrentTorqueScale = 1.0f;
	int32 LastSampledSolverFrame = INDEX_NONE;
	FUERLBatchBinding Binding;
	TUniquePtr<FUERLHostInputs> Inputs = MakeUnique<FUERLHostInputs>();
	int32 SourceWidth = 0;
	TArray<FUERLFieldDescriptor> SelectedStateFields;
	TArray<float> State;
	TArray<float> Actions;
	int32 StateWidth = 0;
	int32 ActuatorCount = 0;
};

FUERLSkeletalMeshRobotRuntime::FUERLSkeletalMeshRobotRuntime()
	: Impl(MakeUnique<FImpl>())
{
}

FUERLSkeletalMeshRobotRuntime::~FUERLSkeletalMeshRobotRuntime()
{
	Reset();
}

bool FUERLSkeletalMeshRobotRuntime::Initialize(
	UWorld& World,
	const FUERLSkeletalMeshRobotRuntimeConfig& Config,
	FString& OutError)
{
	Reset();
	if (Config.AssetPath.IsEmpty() || Config.Actuators.IsEmpty() || (Config.Observations.IsEmpty() && Config.StateFieldNames.IsEmpty())
		|| !Config.GroundNormal.IsNormalized() || !FMath::IsFinite(Config.InitialRootHeightMeters))
	{
		OutError = TEXT("in-game SkeletalMesh robot configuration is incomplete");
		return false;
	}

	const TSharedRef<IUERLRobotFactory> Factory = UERLGenericRobot::MakeFactory();
	FUERLProviderConfig ProviderConfig;
	ProviderConfig.AssetPath = Config.AssetPath;
	ProviderConfig.ClaimedMesh = Config.ClaimedMesh;
	ProviderConfig.PlacementTransform = Config.PlacementTransform;
	ProviderConfig.bHasPlacementTransform = Config.bHasPlacementTransform;
	ProviderConfig.Scalars.Add(UERLGenericRobot::ClaimAuthoredActor, Config.bClaimAuthoredActor ? 1.0 : 0.0);
	// Deployment runs several synchronous Chaos substeps per game frame.
	ProviderConfig.Scalars.Add(UERLGenericRobot::SolverStepCommands, 1.0);

	FUERLProviderConfig ReflectionConfig;
	if (!Factory->ValidateConfig(ProviderConfig, ReflectionConfig, OutError))
	{
		return false;
	}
	const FUERLRobotTopology& Topology = Factory->Describe().Topology;

	ProviderConfig.ResetBindings.Reserve((Topology.bFixedBase ? 0 : 7) + Config.Actuators.Num());
	if (!Topology.bFixedBase)
	{
		for (int32 ComponentIndex = 0; ComponentIndex < 7; ++ComponentIndex)
		{
			ProviderConfig.ResetBindings.Add(RootResetBinding(
				ProviderConfig.ResetBindings.Num(), Topology.RootBodyIndex, ComponentIndex));
		}
	}
	ProviderConfig.Actuators.Reserve(Config.Actuators.Num());
	for (int32 ActuatorIndex = 0; ActuatorIndex < Config.Actuators.Num(); ++ActuatorIndex)
	{
		const FUERLSkeletalMeshRuntimeActuator& Source = Config.Actuators[ActuatorIndex];
		int32 JointIndex = INDEX_NONE;
		const FUERLJointTopology* Joint = FindJoint(Topology, Source.JointName, JointIndex);
		if (!Joint || Joint->DegreesOfFreedom != 1)
		{
			OutError = FString::Printf(TEXT("in-game robot has no scalar joint '%s'"), *Source.JointName.ToString());
			return false;
		}
		FUERLActuatorConfig& Actuator = ProviderConfig.Actuators.AddDefaulted_GetRef();
		Actuator.Index = ActuatorIndex;
		Actuator.JointIndex = JointIndex;
		Actuator.JointName = Source.JointName;
		Actuator.CoordinateType = Joint->CoordinateType == EUERLJointCoordinateType::Revolute
			? TEXT("revolute") : TEXT("prismatic");
		Actuator.Coordinate = UERLJointCoordinateName(Joint->Coordinate);
		const bool bPositionTarget = Source.Stiffness > 0.0;
		Actuator.TargetMode = bPositionTarget ? TEXT("position") : TEXT("effort");
		Actuator.Unit = bPositionTarget
			? UERLJointCoordinateUnit(Joint->CoordinateType)
			: Joint->CoordinateType == EUERLJointCoordinateType::Prismatic ? TEXT("N") : TEXT("N*m");
		Actuator.Stiffness = Source.Stiffness;
		Actuator.Damping = Source.Damping;
		Actuator.EffortLimit = Source.EffortLimit;
		Actuator.DefaultPosition = Source.DefaultPosition;

		FUERLResetBinding& ResetBinding = ProviderConfig.ResetBindings.AddDefaulted_GetRef();
		ResetBinding.Index = ProviderConfig.ResetBindings.Num() - 1;
		ResetBinding.Name = FName(*FString::Printf(TEXT("runtime.joint.%s"), *Source.JointName.ToString()));
		ResetBinding.TargetType = TEXT("joint_position");
		ResetBinding.JointIndex = JointIndex;
		ResetBinding.BodyIndex = Joint->ChildBodyIndex;
		ResetBinding.Coordinate = UERLJointCoordinateName(Joint->Coordinate);
		ResetBinding.Unit = UERLJointCoordinateUnit(Joint->CoordinateType);
	}

	FUERLProviderConfig EffectiveConfig;
	if (!Factory->ValidateConfig(ProviderConfig, EffectiveConfig, OutError))
	{
		return false;
	}
	const FUERLRobotDescriptor& Descriptor = Factory->Describe();
	FUERLBatchSchema Schema;
	Schema.ActionFields.Add({ Descriptor.ActionFields[0], 0 });
	Schema.ActionWidth = Descriptor.ActionFields[0].Width;
	TArray<FUERLFieldDescriptor> SelectedStateFields;
	for (const FUERLSkeletalMeshRuntimeObservation& Request : Config.Observations)
	{
		const FUERLFieldDescriptor* Field = FindObservation(Descriptor.StateFields, Descriptor.Topology, Request);
		if (!Field)
		{
			OutError = FString::Printf(
				TEXT("in-game robot observation '%s' for '%s' is unavailable"),
				UERLObservationTypeName(Request.Type), *Request.TargetName.ToString());
			return false;
		}
		SelectedStateFields.Add(*Field);
	}
	TArray<FUERLResolvedInput> Inputs = Config.Inputs;
	if (!ResolveUERLHostInputs(Inputs, Descriptor.StateFields, OutError)) { return false; }
	TArray<FUERLFieldDescriptor> Available = Descriptor.StateFields;
	for (const auto& Input : Inputs)
	{
		for (const auto& Field : Input.Fields)
		{ if (!Available.ContainsByPredicate([&](const auto& F) { return F.Name == Field.Name; })) { Available.Add(Field); } }
	}
	for (FName Name : Config.StateFieldNames)
	{
		const auto* Field = Available.FindByPredicate([&](const auto& F) { return F.Name == Name; });
		if (!Field) { OutError = TEXT("in-game required input field is unavailable"); return false; }
		SelectedStateFields.Add(*Field);
	}
	TArray<FUERLFieldDescriptor> Sources = SelectedStateFields;
	if (!Inputs.IsEmpty())
	{
		if (!Impl->Inputs->Configure(Inputs, Descriptor.StateFields, SelectedStateFields, OutError)) { return false; }
		Sources = Impl->Inputs->SourceFields();
	}
	// The combined binding also owns actuator columns. With input-only observations,
	// bind the selected output schema while collecting no Robot state columns.
	for (const auto& Field : Sources.IsEmpty() ? SelectedStateFields : Sources)
	{ Schema.StateFields.Add({Field, Schema.StateWidth}); Schema.StateWidth += Field.Width; }
	if (!Impl->Binding.Compile(Schema, Descriptor.ActionFields, Available, OutError)) { Reset(); return false; }
	Impl->SourceWidth = 0;
	for (const auto& Field : Sources) { Impl->SourceWidth += Field.Width; }

	Impl->Robot = Factory->Create(EffectiveConfig);
	if (!Impl->Robot->PrepareState(Sources, OutError))
	{
		Reset();
		return false;
	}
	FUERLSlotCollisionPlan CollisionPlan;
	if (!CollisionPlan.Compile(1, EUERLEnvironmentCollisionScope::SharedWorld, OutError))
	{
		Reset();
		return false;
	}
	FUERLSlotContext Slot;
	Slot.SlotId = 0;
	Slot.Origin = Config.GroundOrigin;
	Slot.GroundHeight = Config.GroundOrigin.Z;
	Slot.GroundNormal = Config.GroundNormal;
	Slot.TerrainQueryActors = Config.TerrainQueryActors;
	Slot.TerrainQueryPurpose = EUERLTerrainQueryPurpose::DeploymentWorldStatic;
	Slot.GroundTraceChannel = Config.GroundTraceChannel;
	Slot.bPreserveAuthoredCollisionProfile = Config.bPreserveAuthoredCollisionProfile;
	Slot.CollisionProfile = CollisionPlan.Profile(0);
	if (!Impl->Robot->SpawnIntoSlots(World, { Slot }, OutError))
	{
		Reset();
		return false;
	}

	FUERLResetRow ResetRow;
	ResetRow.SlotId = 0;
	ResetRow.Origin = Config.GroundOrigin;
	ResetRow.GroundHeight = Config.GroundOrigin.Z;
	ResetRow.GroundNormal = Config.GroundNormal;
	if (!Topology.bFixedBase)
	{
		ResetRow.Values = {
			0.0, 0.0, Config.InitialRootHeightMeters,
			0.0, 0.0, 0.0, 1.0,
		};
	}
	for (const FUERLSkeletalMeshRuntimeActuator& Actuator : Config.Actuators)
	{
		ResetRow.Values.Add(Actuator.DefaultPosition);
	}
	FUERLResetBatch ResetBatch;
	ResetBatch.Rows.Add(MoveTemp(ResetRow));
	FUERLResetBatch InitialResetBatch = ResetBatch;
	const bool bClaimedRootIsActorRoot = Config.bClaimAuthoredActor
		&& Config.ClaimedMesh != nullptr
		&& Config.ClaimedMesh->GetOwner() != nullptr
		&& Config.ClaimedMesh->GetOwner()->GetRootComponent() == Config.ClaimedMesh;
	if (!Topology.bFixedBase && Config.bClaimAuthoredActor && Config.ClaimedMesh && !bClaimedRootIsActorRoot)
	{
		// Non-root claimed resets use the preserved Owner frame, not the ground frame.
		// Keep ReferenceReset ground-relative for later pose resets, but express
		// this initial world placement locally so clearance is not added twice.
		const AActor* Owner = Config.ClaimedMesh->GetOwner();
		const FQuat OwnerFrameRotation =
			FRotator(0.0f, Owner->GetActorRotation().Yaw, 0.0f).Quaternion();
		const FVector DesiredWorldLocation = Config.GroundOrigin
			+ Config.GroundNormal * (Config.InitialRootHeightMeters * 100.0);
		const FVector LocalPosition = OwnerFrameRotation.Inverse().RotateVector(
			DesiredWorldLocation - Owner->GetActorLocation());
		FUERLResetRow& InitialRow = InitialResetBatch.Rows[0];
		InitialRow.Values[0] = LocalPosition.X / 100.0;
		InitialRow.Values[1] = LocalPosition.Y / 100.0;
		InitialRow.Values[2] = LocalPosition.Z / 100.0;
	}
	else if (!Topology.bFixedBase && bClaimedRootIsActorRoot)
	{
		// Root-owned claimed Pawn: preserve its initial authored yaw on the measured ground plane.
		FUERLResetRow& InitialRow = InitialResetBatch.Rows[0];
		const FQuat AlignToGround = FQuat::FindBetweenNormals(
			FVector::UpVector, Config.GroundNormal.GetSafeNormal());
		const FQuat YawAroundGround(
			Config.GroundNormal.GetSafeNormal(),
			FMath::DegreesToRadians(Config.ClaimedMesh->GetComponentRotation().Yaw));
		InitialRow.GroundRotation = YawAroundGround * AlignToGround;
		InitialRow.bHasGroundRotation = true;
	}
	if (!Impl->Robot->ResetSlots(InitialResetBatch, OutError))
	{
		Reset();
		return false;
	}
	if (Impl->Inputs->IsActive())
	{
		FUERLInputSlotBinding InputBinding; InputBinding.World = &World; InputBinding.Slot = Slot;
		InputBinding.SceneBindings.Add(TEXT("ground"), Config.TerrainQueryActors);
		Impl->Robot->FillInputSlotBinding(0, InputBinding);
		if (!Impl->Inputs->Bind({InputBinding}, OutError)) { Reset(); return false; }
	}
	Impl->World = &World;
	Impl->PhysicsBackend = CreateUERLChaosPhysicsBackend(&World);
	Impl->ClaimedMesh = Config.ClaimedMesh;
	Impl->GroundQueryIgnoreActor = Config.GroundQueryIgnoreActor;
	Impl->AssetPath = Config.AssetPath;
	Impl->Topology = Topology;
	Impl->SlotContext = Slot;
	Impl->TerrainQueryActors = Config.TerrainQueryActors;
	Impl->bClaimAuthoredActor = Config.bClaimAuthoredActor;
	Impl->bFixedBase = Topology.bFixedBase;
	Impl->CurrentTorqueScale = 1.0f;
	Impl->ReferenceReset = ResetBatch;
	FUERLSolverClockSnapshot Clock;
	FString ClockError;
	if (ReadCompletedSolverClock(Clock, ClockError))
	{
		Impl->LastSampledSolverFrame = Clock.Frame;
	}

	Impl->StateWidth = 0;
	for (const auto& Field : SelectedStateFields) { Impl->StateWidth += Field.Width; }
	Impl->ActuatorCount = Schema.ActionWidth;
	Impl->SelectedStateFields = MoveTemp(SelectedStateFields);
	Impl->State.SetNumZeroed(Impl->SourceWidth);
	Impl->Actions.SetNumZeroed(Impl->ActuatorCount);
	return true;
}

void FUERLSkeletalMeshRobotRuntime::SamplePhysicsContacts(double SolverStepSeconds)
{
	if (Impl->Robot && FMath::IsFinite(SolverStepSeconds) && SolverStepSeconds > 0.0)
	{
		Impl->Robot->SamplePhysicsContacts(SolverStepSeconds);
	}
}

double FUERLSkeletalMeshRobotRuntime::GetLastSolverStepSeconds()
{
	FUERLSolverClockSnapshot Clock;
	FString Error;
	if (!ReadCompletedSolverClock(Clock, Error))
	{
		return 0.0;
	}
	if (Clock.Frame <= Impl->LastSampledSolverFrame)
	{
		return 0.0;
	}
	Impl->LastSampledSolverFrame = Clock.Frame;
	const double SolverStepSeconds = Clock.LastDt;
	return FMath::IsFinite(SolverStepSeconds) && SolverStepSeconds > 0.0
		? SolverStepSeconds : 0.0;
}

bool FUERLSkeletalMeshRobotRuntime::ReadCompletedSolverClock(
	FUERLSolverClockSnapshot& OutClock,
	FString& OutError) const
{
	if (!Impl->World.IsValid())
	{
		OutClock = FUERLSolverClockSnapshot();
		OutError = TEXT("in-game SkeletalMesh robot has no active World");
		return false;
	}
	int32 CompletedSteps = 0;
	double SolverTime = 0.0;
	double LastDt = 0.0;
	if (Impl->Robot && Impl->Robot->ReadSolverStepClock(CompletedSteps, SolverTime, LastDt))
	{
		OutClock.Frame = CompletedSteps;
		OutClock.SolverTime = SolverTime;
		OutClock.LastDt = LastDt;
		OutError.Reset();
		return true;
	}
	if (!Impl->PhysicsBackend.IsValid())
	{
		OutClock = FUERLSolverClockSnapshot();
		OutError = TEXT("in-game SkeletalMesh robot has no active physics backend");
		return false;
	}
	return Impl->PhysicsBackend->ReadSolverClock(OutClock, OutError);
}

void FUERLSkeletalMeshRobotRuntime::ClearContactState()
{
	if (Impl->Robot)
	{
		Impl->Robot->ClearContactState();
	}
}

void FUERLSkeletalMeshRobotRuntime::ClearObservationCaches()
{
	if (Impl->Robot)
	{
		Impl->Robot->ClearObservationCaches();
		if (Impl->Inputs->IsActive())
		{ FString Error; ensureMsgf(Impl->Inputs->Reset(TArray<int32>{0}, Error), TEXT("%s"), *Error); }
	}
}

bool FUERLSkeletalMeshRobotRuntime::CollectState(TArray<float>& OutState, FString& OutError) const
{
	if (!Impl->Robot || Impl->StateWidth <= 0)
	{
		OutError = TEXT("in-game SkeletalMesh robot is not initialized");
		return false;
	}
	if (Impl->SourceWidth > 0)
	{
		FUERLNamedStateWriter Writer(Impl->Binding, {Impl->State.GetData(), 1, Impl->SourceWidth});
		if (!Impl->Robot->TryCollectState({0}, Writer, OutError)) { return false; }
	}
	if (Impl->Inputs->IsActive())
	{
		FUERLSolverClockSnapshot Clock;
		if (!ReadCompletedSolverClock(Clock, OutError)) { return false; }
		return Impl->Inputs->Publish(0, Clock.Frame, Clock.SolverTime, Impl->State, OutState, OutError);
	}
	OutState = Impl->State;
	return true;
}

bool FUERLSkeletalMeshRobotRuntime::GetPrimaryActorTransform(FTransform& OutTransform, FString& OutError) const
{
	if (!Impl->Robot)
	{
		OutTransform = FTransform::Identity;
		OutError = TEXT("in-game SkeletalMesh robot is not initialized");
		return false;
	}
	return Impl->Robot->GetPrimaryActorTransform(OutTransform, OutError);
}

USkeletalMeshComponent* FUERLSkeletalMeshRobotRuntime::GetControlledMeshComponent() const
{
	// The spawned robot owns a separate actor whose root body already drives its
	// component (SimulationUpatesComponentTransform), so only the claimed mesh
	// needs an explicit sync target.
	return Impl && Impl->ClaimedMesh.IsValid() ? Impl->ClaimedMesh.Get() : nullptr;
}

bool FUERLSkeletalMeshRobotRuntime::ApplyActuatorTargets(
	TConstArrayView<float> Targets,
	FString& OutError)
{
	if (!Impl->Robot || Targets.Num() != Impl->ActuatorCount)
	{
		OutError = TEXT("in-game SkeletalMesh robot target width does not match its actuators");
		return false;
	}
	Impl->Actions.SetNumUninitialized(Targets.Num());
	FMemory::Memcpy(Impl->Actions.GetData(), Targets.GetData(), Targets.Num() * sizeof(float));
	const FUERLNamedActionReader Reader(
		Impl->Binding,
		{ Impl->Actions.GetData(), 1, Impl->ActuatorCount });
	return Impl->Robot->ApplyCommands(Reader, OutError);
}

bool FUERLSkeletalMeshRobotRuntime::SetTorqueScale(float Scale, FString& OutError)
{
	OutError.Reset();
	if (!Impl->Robot)
	{
		OutError = TEXT("in-game SkeletalMesh robot is not initialized");
		return false;
	}
	if (!FMath::IsFinite(Scale))
	{
		OutError = TEXT("TorqueScale must be finite");
		return false;
	}
	const float Clamped = FMath::Clamp(Scale, 0.0f, 2.0f);
	if (!Impl->Robot->SetTorqueScale(Clamped, OutError))
	{
		return false;
	}
	Impl->CurrentTorqueScale = Clamped;
	return true;
}

float FUERLSkeletalMeshRobotRuntime::GetTorqueScale() const
{
	return Impl ? Impl->CurrentTorqueScale : 1.0f;
}

bool FUERLSkeletalMeshRobotRuntime::ReconfigureInPlace(
	const FUERLSkeletalMeshRobotRuntimeConfig& NewConfig,
	FString& OutError)
{
	OutError.Reset();
	if (!Impl->Robot || !Impl->World.IsValid())
	{
		OutError = TEXT("in-game SkeletalMesh robot is not initialized");
		return false;
	}
	if (NewConfig.AssetPath != Impl->AssetPath)
	{
		OutError = TEXT("in-place reconfiguration requires the same SkeletalMesh asset");
		return false;
	}
	if (NewConfig.Actuators.IsEmpty() || (NewConfig.Observations.IsEmpty() && NewConfig.StateFieldNames.IsEmpty()))
	{
		OutError = TEXT("in-place reconfiguration config is incomplete");
		return false;
	}

	const TSharedRef<IUERLRobotFactory> Factory = UERLGenericRobot::MakeFactory();
	FUERLProviderConfig ProviderConfig;
	ProviderConfig.AssetPath = Impl->AssetPath;
	ProviderConfig.ClaimedMesh = Impl->ClaimedMesh.Get();
	ProviderConfig.Scalars.Add(UERLGenericRobot::ClaimAuthoredActor, Impl->bClaimAuthoredActor ? 1.0 : 0.0);
	ProviderConfig.Scalars.Add(UERLGenericRobot::SolverStepCommands, 1.0);

	const FUERLRobotTopology& Topology = Impl->Topology;
	ProviderConfig.ResetBindings.Reserve((Topology.bFixedBase ? 0 : 7) + NewConfig.Actuators.Num());
	if (!Topology.bFixedBase)
	{
		for (int32 ComponentIndex = 0; ComponentIndex < 7; ++ComponentIndex)
		{
			ProviderConfig.ResetBindings.Add(RootResetBinding(
				ProviderConfig.ResetBindings.Num(), Topology.RootBodyIndex, ComponentIndex));
		}
	}
	ProviderConfig.Actuators.Reserve(NewConfig.Actuators.Num());
	for (int32 ActuatorIndex = 0; ActuatorIndex < NewConfig.Actuators.Num(); ++ActuatorIndex)
	{
		const FUERLSkeletalMeshRuntimeActuator& Source = NewConfig.Actuators[ActuatorIndex];
		int32 JointIndex = INDEX_NONE;
		const FUERLJointTopology* Joint = FindJoint(Topology, Source.JointName, JointIndex);
		if (!Joint || Joint->DegreesOfFreedom != 1)
		{
			OutError = FString::Printf(TEXT("in-game robot has no scalar joint '%s'"), *Source.JointName.ToString());
			return false;
		}
		FUERLActuatorConfig& Actuator = ProviderConfig.Actuators.AddDefaulted_GetRef();
		Actuator.Index = ActuatorIndex;
		Actuator.JointIndex = JointIndex;
		Actuator.JointName = Source.JointName;
		Actuator.CoordinateType = Joint->CoordinateType == EUERLJointCoordinateType::Revolute
			? TEXT("revolute") : TEXT("prismatic");
		Actuator.Coordinate = UERLJointCoordinateName(Joint->Coordinate);
		const bool bPositionTarget = Source.Stiffness > 0.0;
		Actuator.TargetMode = bPositionTarget ? TEXT("position") : TEXT("effort");
		Actuator.Unit = bPositionTarget
			? UERLJointCoordinateUnit(Joint->CoordinateType)
			: Joint->CoordinateType == EUERLJointCoordinateType::Prismatic ? TEXT("N") : TEXT("N*m");
		Actuator.Stiffness = Source.Stiffness;
		Actuator.Damping = Source.Damping;
		Actuator.EffortLimit = Source.EffortLimit;
		Actuator.DefaultPosition = Source.DefaultPosition;

		FUERLResetBinding& ResetBinding = ProviderConfig.ResetBindings.AddDefaulted_GetRef();
		ResetBinding.Index = ProviderConfig.ResetBindings.Num() - 1;
		ResetBinding.Name = FName(*FString::Printf(TEXT("runtime.joint.%s"), *Source.JointName.ToString()));
		ResetBinding.TargetType = TEXT("joint_position");
		ResetBinding.JointIndex = JointIndex;
		ResetBinding.BodyIndex = Joint->ChildBodyIndex;
		ResetBinding.Coordinate = UERLJointCoordinateName(Joint->Coordinate);
		ResetBinding.Unit = UERLJointCoordinateUnit(Joint->CoordinateType);
	}

	FUERLProviderConfig EffectiveConfig;
	if (!Factory->ValidateConfig(ProviderConfig, EffectiveConfig, OutError))
	{
		return false;
	}
	const FUERLRobotDescriptor& Descriptor = Factory->Describe();
	FUERLBatchSchema Schema;
	Schema.ActionFields.Add({ Descriptor.ActionFields[0], 0 });
	Schema.ActionWidth = Descriptor.ActionFields[0].Width;
	TArray<FUERLFieldDescriptor> SelectedStateFields;
	for (const FUERLSkeletalMeshRuntimeObservation& Request : NewConfig.Observations)
	{
		const FUERLFieldDescriptor* Field = FindObservation(Descriptor.StateFields, Descriptor.Topology, Request);
		if (!Field)
		{
			OutError = FString::Printf(
				TEXT("in-game robot observation '%s' for '%s' is unavailable"),
				UERLObservationTypeName(Request.Type), *Request.TargetName.ToString());
			return false;
		}
		SelectedStateFields.Add(*Field);
	}
	TArray<FUERLResolvedInput> Inputs = NewConfig.Inputs;
	if (!ResolveUERLHostInputs(Inputs, Descriptor.StateFields, OutError))
	{
		return false;
	}
	TArray<FUERLFieldDescriptor> Available = Descriptor.StateFields;
	for (const auto& Input : Inputs)
	{
		for (const auto& Field : Input.Fields)
		{
			if (!Available.ContainsByPredicate([&](const auto& F) { return F.Name == Field.Name; }))
			{
				Available.Add(Field);
			}
		}
	}
	for (FName Name : NewConfig.StateFieldNames)
	{
		const auto* Field = Available.FindByPredicate([&](const auto& F) { return F.Name == Name; });
		if (!Field)
		{
			OutError = FString::Printf(TEXT("in-game required input field '%s' is unavailable"), *Name.ToString());
			return false;
		}
		SelectedStateFields.Add(*Field);
	}

	TUniquePtr<FUERLHostInputs> NewHostInputs = MakeUnique<FUERLHostInputs>();
	TArray<FUERLFieldDescriptor> Sources = SelectedStateFields;
	if (!Inputs.IsEmpty())
	{
		if (!NewHostInputs->Configure(Inputs, Descriptor.StateFields, SelectedStateFields, OutError))
		{
			return false;
		}
		Sources = NewHostInputs->SourceFields();
	}
	for (const auto& Field : Sources.IsEmpty() ? SelectedStateFields : Sources)
	{
		Schema.StateFields.Add({ Field, Schema.StateWidth });
		Schema.StateWidth += Field.Width;
	}
	FUERLBatchBinding NewBinding;
	if (!NewBinding.Compile(Schema, Descriptor.ActionFields, Available, OutError))
	{
		return false;
	}
	if (NewHostInputs->IsActive())
	{
		FUERLInputSlotBinding InputBinding;
		InputBinding.World = Impl->World.Get();
		InputBinding.Slot = Impl->SlotContext;
		const TArray<TWeakObjectPtr<AActor>>& GroundActors =
			!NewConfig.TerrainQueryActors.IsEmpty() ? NewConfig.TerrainQueryActors : Impl->TerrainQueryActors;
		InputBinding.SceneBindings.Add(TEXT("ground"), GroundActors);
		Impl->Robot->FillInputSlotBinding(0, InputBinding);
		if (!NewHostInputs->Bind({ InputBinding }, OutError))
		{
			return false;
		}
	}
	if (!Impl->Robot->ReconfigureInPlace(Sources, EffectiveConfig.Actuators, OutError))
	{
		NewHostInputs->Release();
		return false;
	}

	Impl->Inputs->Release();
	Impl->Inputs = MoveTemp(NewHostInputs);
	Impl->Binding = MoveTemp(NewBinding);
	Impl->SourceWidth = 0;
	for (const auto& Field : Sources)
	{
		Impl->SourceWidth += Field.Width;
	}
	Impl->StateWidth = 0;
	for (const auto& Field : SelectedStateFields)
	{
		Impl->StateWidth += Field.Width;
	}
	Impl->ActuatorCount = Schema.ActionWidth;
	Impl->SelectedStateFields = MoveTemp(SelectedStateFields);
	Impl->State.SetNumZeroed(Impl->SourceWidth);
	Impl->Actions.SetNumZeroed(Impl->ActuatorCount);
	if (!Impl->ReferenceReset.Rows.IsEmpty())
	{
		FUERLResetRow& RefRow = Impl->ReferenceReset.Rows[0];
		const int32 RootValuesCount = Topology.bFixedBase ? 0 : 7;
		if (RefRow.Values.Num() >= RootValuesCount)
		{
			RefRow.Values.SetNum(RootValuesCount);
			for (const FUERLSkeletalMeshRuntimeActuator& Actuator : NewConfig.Actuators)
			{
				RefRow.Values.Add(Actuator.DefaultPosition);
			}
		}
	}
	OutError.Reset();
	return true;
}

bool FUERLSkeletalMeshRobotRuntime::ResetToReferencePose(FString& OutError)
{
	OutError.Reset();
	if (!Impl->Robot || Impl->ReferenceReset.Rows.IsEmpty())
	{
		OutError = TEXT("in-game SkeletalMesh robot has no captured reference pose");
		return false;
	}
	FUERLResetBatch ResetBatch = Impl->ReferenceReset;
	if (!Impl->bFixedBase && Impl->World.IsValid())
	{
		FTransform CurrentTransform;
		if (!Impl->Robot->GetPrimaryActorTransform(CurrentTransform, OutError))
		{
			return false;
		}
		// Start just above the root like StartPolicy so a ceiling cannot become the ground.
		const FVector TraceStart = CurrentTransform.GetLocation() + FVector::UpVector * 10.0;
		const FVector TraceEnd = CurrentTransform.GetLocation() - FVector::UpVector * 10000.0;
		FCollisionQueryParams QueryParams(FCollisionQueryParams::DefaultQueryParam);
		QueryParams.bTraceComplex = false;
		if (AActor* GroundQueryIgnoreActor = Impl->GroundQueryIgnoreActor.Get())
		{
			QueryParams.AddIgnoredActor(GroundQueryIgnoreActor);
		}
		if (Impl->ClaimedMesh.IsValid())
		{
			if (AActor* ClaimedOwner = Impl->ClaimedMesh->GetOwner())
			{
				QueryParams.AddIgnoredActor(ClaimedOwner);
			}
		}
		if (AActor* PrimaryActor = Impl->Robot->GetPrimaryActor())
		{
			QueryParams.AddIgnoredActor(PrimaryActor);
		}
		FHitResult GroundHit;
		if (!Impl->World->LineTraceSingleByChannel(
			GroundHit,
			TraceStart,
			TraceEnd,
			Impl->SlotContext.GroundTraceChannel,
			QueryParams)
			|| !GroundHit.bBlockingHit)
		{
			OutError = TEXT("reference-pose reset found no valid ground at the current root XY");
			return false;
		}
		const FQuat AlignToGround = FQuat::FindBetweenNormals(
			FVector::UpVector, GroundHit.ImpactNormal.GetSafeNormal());
		const FQuat YawAroundGround(
			GroundHit.ImpactNormal.GetSafeNormal(),
			FMath::DegreesToRadians(CurrentTransform.Rotator().Yaw));
		const FQuat DesiredWorldRotation = YawAroundGround * AlignToGround;
		FUERLResetRow& Row = ResetBatch.Rows[0];
		const AActor* ClaimedOwner = Impl->ClaimedMesh.IsValid() ? Impl->ClaimedMesh->GetOwner() : nullptr;
		const bool bPreservesOwnerFrame = Impl->bClaimAuthoredActor
			&& (!ClaimedOwner || ClaimedOwner->GetRootComponent() != Impl->ClaimedMesh.Get());
		if (bPreservesOwnerFrame)
		{
			// A non-root claimed mesh keeps its Owner transform intact, so
			// express the desired world pose in the Owner slot frame instead.
			const AActor* Owner = ClaimedOwner;
			if (!Owner)
			{
				OutError = TEXT("reference-pose reset lost the claimed robot owner");
				return false;
			}
			const FTransform OwnerTransform = Owner->GetActorTransform();
			const FQuat OwnerFrameRotation =
				FRotator(0.0f, OwnerTransform.Rotator().Yaw, 0.0f).Quaternion();
			const FVector DesiredWorldLocation =
				FVector(CurrentTransform.GetLocation().X, CurrentTransform.GetLocation().Y, GroundHit.ImpactPoint.Z)
				+ DesiredWorldRotation.RotateVector(FVector(0.0, 0.0, Row.Values[2] * 100.0));
			const FVector LocalPosition = OwnerFrameRotation.Inverse().RotateVector(
				DesiredWorldLocation - OwnerTransform.GetLocation());
			const FQuat LocalRotation = (OwnerFrameRotation.Inverse() * DesiredWorldRotation).GetNormalized();
			Row.Values[0] = LocalPosition.X / 100.0;
			Row.Values[1] = LocalPosition.Y / 100.0;
			Row.Values[2] = LocalPosition.Z / 100.0;
			Row.Values[3] = LocalRotation.X;
			Row.Values[4] = LocalRotation.Y;
			Row.Values[5] = LocalRotation.Z;
			Row.Values[6] = LocalRotation.W;
		}
		else
		{
			Row.Origin = FVector(CurrentTransform.GetLocation().X, CurrentTransform.GetLocation().Y, GroundHit.ImpactPoint.Z);
			Row.GroundHeight = GroundHit.ImpactPoint.Z;
			Row.GroundNormal = GroundHit.ImpactNormal.GetSafeNormal();
			Row.GroundRotation = DesiredWorldRotation;
			Row.bHasGroundRotation = true;
		}
	}
	if (!Impl->Robot->ResetSlots(ResetBatch, OutError))
	{
		return false;
	}
	Impl->Robot->ClearObservationCaches();
	if (Impl->Inputs->IsActive() && !Impl->Inputs->Reset(TArray<int32>{0}, OutError)) { return false; }
	return true;
}

void FUERLSkeletalMeshRobotRuntime::Reset()
{
	if (Impl) { Impl->Inputs->Release(); Impl->SourceWidth = 0; }
	if (Impl && Impl->Robot)
	{
		Impl->Robot->DestroySlots();
	}
	if (Impl)
	{
		Impl->Robot.Reset();
		Impl->PhysicsBackend.Reset();
		Impl->World.Reset();
		Impl->ClaimedMesh.Reset();
		Impl->AssetPath.Reset();
		Impl->Topology = FUERLRobotTopology();
		Impl->SlotContext = FUERLSlotContext();
		Impl->TerrainQueryActors.Reset();
		Impl->ReferenceReset = FUERLResetBatch();
		Impl->bClaimAuthoredActor = false;
		Impl->bFixedBase = false;
		Impl->CurrentTorqueScale = 1.0f;
		Impl->LastSampledSolverFrame = INDEX_NONE;
		Impl->Binding.Reset();
		Impl->SelectedStateFields.Reset();
		Impl->State.Reset();
		Impl->Actions.Reset();
		Impl->StateWidth = 0;
		Impl->ActuatorCount = 0;
	}
}

int32 FUERLSkeletalMeshRobotRuntime::StateWidth() const
{
	return Impl->StateWidth;
}

int32 FUERLSkeletalMeshRobotRuntime::ActuatorCount() const
{
	return Impl->ActuatorCount;
}

bool FUERLSkeletalMeshRobotRuntime::IsInitialized() const
{
	return Impl->Robot.IsValid();
}

FName FUERLSkeletalMeshRobotRuntime::GetRootBodyName() const
{
	if (Impl && Impl->Topology.BodyNames.IsValidIndex(Impl->Topology.RootBodyIndex))
	{
		return Impl->Topology.BodyNames[Impl->Topology.RootBodyIndex];
	}
	return NAME_None;
}

bool FUERLSkeletalMeshRobotRuntime::IsFixedBase() const
{
	return Impl ? Impl->bFixedBase : false;
}

const FUERLRobotTopology& FUERLSkeletalMeshRobotRuntime::GetTopology() const
{
	return Impl->Topology;
}

const TArray<FUERLFieldDescriptor>& FUERLSkeletalMeshRobotRuntime::SelectedStateFields() const
{
	return Impl->SelectedStateFields;
}
