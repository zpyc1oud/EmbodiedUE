#include "Chaos/UERLChaosSlotRegistry.h"

#include "Chaos/KinematicTargets.h"
#include "Chaos/RigidParticles.h"
#include "Chaos/UERLGroundQuery.h"
#include "Components/PrimitiveComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "PBDRigidsSolver.h"
#include "Physics/Experimental/PhysScene_Chaos.h"
#include "PhysicsEngine/BodyInstance.h"
#include "PhysicsEngine/ConstraintInstance.h"
#include "PhysicsProxy/SingleParticlePhysicsProxy.h"
#include "ReferenceSkeleton.h"
#include "UERLGenericRobotAssetLoader.h"

#include <limits>

namespace
{
	FTransform ComputeRefBoneComponentTransformLocal(const FReferenceSkeleton& RefSkeleton, int32 BoneIndex)
	{
		FTransform Result = FTransform::Identity;
		const TArray<FTransform>& RefBonePose = RefSkeleton.GetRefBonePose();
		for (int32 Current = BoneIndex; Current != INDEX_NONE; Current = RefSkeleton.GetParentIndex(Current))
		{
			Result = Result * RefBonePose[Current];
		}
		return Result;
	}

	FUERLCollisionIsolation ResolveSlotCollisionIsolation(
		const FUERLPhysicsModel& Model,
		int32 SlotIdx,
		const FUERLSlotRuntimeBinding& Binding)
	{
		if (Model.SlotCollisionIsolation.IsValidIndex(SlotIdx))
		{
			return Model.SlotCollisionIsolation[SlotIdx];
		}
		FUERLCollisionIsolation Out;
		if (Binding.bPreserveAuthoredCollisionProfile)
		{
			Out.Mode = EUERLCollisionIsolationMode::PreserveAuthored;
		}
		else if (Binding.CollisionProfile.IsValid()
			&& Binding.CollisionProfile.Scope() == EUERLEnvironmentCollisionScope::SlotIsolated)
		{
			Out.Mode = EUERLCollisionIsolationMode::SlotIsolatedChannel;
			Out.Channel = Binding.CollisionProfile.Channel();
		}
		else if (Binding.CollisionProfile.IsValid())
		{
			Out.Mode = EUERLCollisionIsolationMode::SharedWorldGroup;
			Out.CollisionGroup = Binding.CollisionProfile.CollisionGroup();
		}
		return Out;
	}
}

void FUERLChaosSlotLease::CaptureAndApply(
	UWorld& World,
	USkeletalMeshComponent& InComponent,
	const TArray<FName>& BodyNames,
	const FUERLSolverIterationSpec& Iterations,
	bool bSaveOriginal)
{
	Component = &InComponent;
	if (bSaveOriginal && !bActive)
	{
		SavedSleepTypes.Reset();
		SavedIterations.Reset();
		bActive = true;
		for (const FName BodyName : BodyNames)
		{
			FBodyInstance* Body = InComponent.GetBodyInstance(BodyName);
			FPhysicsActorHandle Handle = Body ? Body->GetPhysicsActorHandle() : nullptr;
			if (!Body || !Handle)
			{
				continue;
			}
			auto& PhysicsBody = Handle->GetGameThreadAPI();
			SavedSleepTypes.Emplace(BodyName, static_cast<uint8>(PhysicsBody.SleepType()));
			const Chaos::EObjectStateType State = PhysicsBody.ObjectState();
			if (State == Chaos::EObjectStateType::Dynamic || State == Chaos::EObjectStateType::Sleeping)
			{
				SavedIterations.Add({
					BodyName,
					Body->PositionSolverIterationCount,
					Body->VelocitySolverIterationCount,
					Body->ProjectionSolverIterationCount,
					Body->GetPositionSolverIterationCount() >= 0,
				});
			}
		}
	}

	ApplyIterations(World, InComponent, BodyNames, Iterations);
}

void FUERLChaosSlotLease::ApplyIterations(
	UWorld& World,
	USkeletalMeshComponent& InComponent,
	const TArray<FName>& BodyNames,
	const FUERLSolverIterationSpec& Iterations)
{
	FPhysScene* Scene = World.GetPhysicsScene();
	const auto* Evolution = (Scene && Scene->GetSolver()) ? Scene->GetSolver()->GetEvolution() : nullptr;

	for (const FName BodyName : BodyNames)
	{
		FBodyInstance* Body = InComponent.GetBodyInstance(BodyName);
		FPhysicsActorHandle Handle = Body ? Body->GetPhysicsActorHandle() : nullptr;
		if (!Body || !Handle)
		{
			continue;
		}
		auto& PhysicsBody = Handle->GetGameThreadAPI();
		const Chaos::EObjectStateType State = PhysicsBody.ObjectState();
		if (State == Chaos::EObjectStateType::Dynamic || State == Chaos::EObjectStateType::Sleeping)
		{
			PhysicsBody.SetKinematicTarget(Chaos::FKinematicTarget());
			const bool bHasOverride = Body->GetPositionSolverIterationCount() >= 0;
			const int32 Pos = bHasOverride
				? Body->GetPositionSolverIterationCount()
				: (Evolution ? Evolution->GetNumPositionIterations() : Iterations.MinPositionIterations);
			const int32 Vel = bHasOverride
				? Body->GetVelocitySolverIterationCount()
				: (Evolution ? Evolution->GetNumVelocityIterations() : Iterations.MinVelocityIterations);
			const int32 Proj = bHasOverride
				? Body->GetProjectionSolverIterationCount()
				: (Evolution ? Evolution->GetNumProjectionIterations() : Iterations.MinProjectionIterations);
			Body->SetPositionSolverIterationCount(
				static_cast<uint8>(FMath::Clamp<int32>(Pos, Iterations.MinPositionIterations, 255)));
			Body->SetVelocitySolverIterationCount(
				static_cast<uint8>(FMath::Clamp<int32>(Vel, Iterations.MinVelocityIterations, 255)));
			Body->SetProjectionSolverIterationCount(
				static_cast<uint8>(FMath::Clamp<int32>(Proj, Iterations.MinProjectionIterations, 255)));
			Body->SetOverrideIterationCounts(true);
		}
		PhysicsBody.SetSleepType(Chaos::ESleepType::NeverSleep);
	}
}

void FUERLChaosSlotLease::Release()
{
	if (!bActive)
	{
		return;
	}
	bActive = false;
	USkeletalMeshComponent* Comp = Component.Get();
	if (!Comp)
	{
		SavedSleepTypes.Reset();
		SavedIterations.Reset();
		return;
	}
	for (const TPair<FName, uint8>& Entry : SavedSleepTypes)
	{
		const FBodyInstance* Body = Comp->GetBodyInstance(Entry.Key);
		if (FPhysicsActorHandle Handle = Body ? Body->GetPhysicsActorHandle() : nullptr)
		{
			Handle->GetGameThreadAPI().SetSleepType(static_cast<Chaos::ESleepType>(Entry.Value));
		}
	}
	for (const FSavedBodyIterations& Saved : SavedIterations)
	{
		if (FBodyInstance* Body = Comp->GetBodyInstance(Saved.BodyName))
		{
			Body->SetPositionSolverIterationCount(Saved.PositionIterations);
			Body->SetVelocitySolverIterationCount(Saved.VelocityIterations);
			Body->SetProjectionSolverIterationCount(Saved.ProjectionIterations);
			Body->SetOverrideIterationCounts(Saved.bOverrideIterations);
		}
	}
	SavedSleepTypes.Reset();
	SavedIterations.Reset();
}

FUERLChaosSlotRegistry::~FUERLChaosSlotRegistry()
{
	Unbind();
}

bool FUERLChaosSlotRegistry::Bind(
	UWorld& World,
	const FUERLPhysicsModel& InModel,
	TConstArrayView<FUERLSlotRuntimeBinding> Bindings,
	FString& OutError)
{
	Unbind();
	if (InModel.NumSlots <= 0 || Bindings.Num() != InModel.NumSlots)
	{
		OutError = TEXT("Chaos backend BindSlots requires matching positive NumSlots and Bindings");
		return false;
	}
	if (InModel.BodiesPerSlot <= 0 || InModel.BodyNames.Num() != InModel.BodiesPerSlot)
	{
		OutError = TEXT("Chaos backend BindSlots requires valid BodyNames matching BodiesPerSlot");
		return false;
	}

	CachedModel = InModel;
	CachedModel.JointChildRefFrame.Init(FTransform::Identity, CachedModel.JointsPerSlot);
	CachedModel.JointParentRefFrame.Init(FTransform::Identity, CachedModel.JointsPerSlot);
	SlotCaches.SetNum(InModel.NumSlots);

	for (int32 SlotIdx = 0; SlotIdx < InModel.NumSlots; ++SlotIdx)
	{
		const FUERLSlotRuntimeBinding& Binding = Bindings[SlotIdx];
		if (!Binding.Owner || !Binding.Component)
		{
			Unbind();
			OutError = FString::Printf(TEXT("Chaos backend BindSlots missing Owner or Component for Slot %d"), SlotIdx);
			return false;
		}
		FUERLChaosSlotCache& Cache = SlotCaches[SlotIdx];
		Cache.Owner = Binding.Owner;
		Cache.Component = Binding.Component;
		Cache.ConstraintIndices = Binding.ConstraintIndices;
		Cache.Frame = Binding.InitialFrame;
		Cache.TerrainQueryActors = Binding.TerrainQueryActors;
		Cache.TerrainQueryPurpose = Binding.TerrainQueryPurpose;
		Cache.GroundTraceChannel = Binding.GroundTraceChannel;
		Cache.CollisionProfile = Binding.CollisionProfile;

		Cache.CollisionIsolation = ResolveSlotCollisionIsolation(CachedModel, SlotIdx, Binding);

		Cache.BodyInstances.SetNumZeroed(CachedModel.BodiesPerSlot);
		for (int32 BodyIdx = 0; BodyIdx < CachedModel.BodiesPerSlot; ++BodyIdx)
		{
			Cache.BodyInstances[BodyIdx] = Binding.Component->GetBodyInstance(CachedModel.BodyNames[BodyIdx]);
		}
		Cache.Constraints.SetNumZeroed(CachedModel.JointsPerSlot);
		for (int32 JointIdx = 0; JointIdx < CachedModel.JointsPerSlot; ++JointIdx)
		{
			const int32 ConstraintIdx = Cache.ConstraintIndices.IsValidIndex(JointIdx)
				? Cache.ConstraintIndices[JointIdx] : INDEX_NONE;
			FConstraintInstance* Constraint = (ConstraintIdx != INDEX_NONE)
				? Binding.Component->GetConstraintInstanceByIndex(ConstraintIdx)
				: nullptr;
			Cache.Constraints[JointIdx] = Constraint;
			if (SlotIdx == 0 && Constraint)
			{
				CachedModel.JointChildRefFrame[JointIdx] = Constraint->GetRefFrame(EConstraintFrame::Frame1);
				CachedModel.JointParentRefFrame[JointIdx] = Constraint->GetRefFrame(EConstraintFrame::Frame2);
			}
		}
		Cache.CachedTargets.Init(0.0f, CachedModel.Actuators.Num());
		Cache.LastAppliedDriveTargets.Init(std::numeric_limits<float>::quiet_NaN(), CachedModel.Actuators.Num());
		Cache.ContactAgeSteps.SetNumZeroed(CachedModel.BodiesPerSlot);

		Cache.Lease.CaptureAndApply(
			World, *Binding.Component, CachedModel.BodyNames, CachedModel.Iterations, Binding.bClaimedAuthoredActor);
		ApplySlotCollisionGroup(World, Cache);
		RefreshPermittedGroundComponents(Cache);

		if (CachedModel.bEnableSolverStepCallback && !CachedModel.Actuators.IsEmpty())
		{
			Cache.SolverStepCommands = MakeUnique<FUERLGenericRobotSolverStepCommands>();
			if (!Cache.SolverStepCommands->Register(
				World, MakeCommandView(Cache), CachedModel.Topology, CachedModel.Actuators, OutError))
			{
				Unbind();
				return false;
			}
		}
	}

	bBound = true;
	OutError.Reset();
	return true;
}

void FUERLChaosSlotRegistry::Unbind()
{
	for (FUERLChaosSlotCache& Cache : SlotCaches)
	{
		Cache.SolverStepCommands.Reset();
		Cache.Lease.Release();
	}
	SlotCaches.Reset();
	CachedModel = FUERLPhysicsModel();
	bBound = false;
}

bool FUERLChaosSlotRegistry::ApplyModelUpdate(
	UWorld& World,
	EUERLPhysicsModelFlags Flags,
	const FUERLPhysicsModel& NewModel,
	FString& OutError)
{
	if (!bBound)
	{
		OutError = TEXT("Chaos backend NotifyModelChanged called before BindSlots");
		return false;
	}
	if (EnumHasAnyFlags(Flags, EUERLPhysicsModelFlags::Actuators))
	{
		CachedModel.Actuators = NewModel.Actuators;
		CachedModel.bEnableSolverStepCallback = NewModel.bEnableSolverStepCallback;

		TArray<FUERLActuatorConfig> DriveActuators;
		for (const FUERLActuatorConfig& Act : CachedModel.Actuators)
		{
			if (IsGenericRobotDriveActuator(Act))
			{
				DriveActuators.Add(Act);
			}
		}
		for (FUERLChaosSlotCache& Cache : SlotCaches)
		{
			Cache.CachedTargets.SetNumZeroed(CachedModel.Actuators.Num());
			Cache.LastAppliedDriveTargets.Init(std::numeric_limits<float>::quiet_NaN(), CachedModel.Actuators.Num());
			if (CachedModel.bEnableSolverStepCallback && !CachedModel.Actuators.IsEmpty())
			{
				if (!Cache.SolverStepCommands)
				{
					Cache.SolverStepCommands = MakeUnique<FUERLGenericRobotSolverStepCommands>();
				}
				if (!Cache.SolverStepCommands->UpdateActuators(
					World, MakeCommandView(Cache), CachedModel.Topology, CachedModel.Actuators, OutError))
				{
					return false;
				}
				Cache.SolverStepCommands->SetTorqueScale(Cache.TorqueScale);
			}
			else if (USkeletalMeshComponent* Comp = Cache.Component.Get())
			{
				if (Cache.SolverStepCommands)
				{
					Cache.SolverStepCommands->UpdateActuators(
						World, MakeCommandView(Cache), CachedModel.Topology, CachedModel.Actuators, OutError);
				}
				ConfigureGenericRobotRevoluteAngularDrives(*Comp, Cache.ConstraintIndices, DriveActuators, Cache.TorqueScale);
			}
		}
	}
	if (EnumHasAnyFlags(Flags, EUERLPhysicsModelFlags::Solver))
	{
		CachedModel.Iterations = NewModel.Iterations;
		for (FUERLChaosSlotCache& Cache : SlotCaches)
		{
			if (USkeletalMeshComponent* Comp = Cache.Component.Get())
			{
				Cache.Lease.ApplyIterations(World, *Comp, CachedModel.BodyNames, CachedModel.Iterations);
			}
		}
	}
	if (EnumHasAnyFlags(Flags, EUERLPhysicsModelFlags::Collision))
	{
		CachedModel.SlotCollisionIsolation = NewModel.SlotCollisionIsolation;
		for (int32 SlotIdx = 0; SlotIdx < SlotCaches.Num(); ++SlotIdx)
		{
			if (CachedModel.SlotCollisionIsolation.IsValidIndex(SlotIdx))
			{
				SlotCaches[SlotIdx].CollisionIsolation = CachedModel.SlotCollisionIsolation[SlotIdx];
				ApplySlotCollisionGroup(World, SlotCaches[SlotIdx]);
			}
		}
	}
	OutError.Reset();
	return true;
}

FUERLRobotCommandSlotView FUERLChaosSlotRegistry::MakeCommandView(FUERLChaosSlotCache& Slot) const
{
	FUERLRobotCommandSlotView View;
	View.Component = Slot.Component.Get();
	View.ConstraintIndices = &Slot.ConstraintIndices;
	View.Targets = &Slot.CachedTargets;
	View.BodyInstances = &Slot.BodyInstances;
	View.Constraints = &Slot.Constraints;
	View.LastAppliedDriveTargets = &Slot.LastAppliedDriveTargets;
	return View;
}

void FUERLChaosSlotRegistry::ApplySlotCollisionGroup(UWorld& World, FUERLChaosSlotCache& Slot) const
{
	if (Slot.CollisionIsolation.Mode != EUERLCollisionIsolationMode::SharedWorldGroup)
	{
		return;
	}
	FPhysScene* Scene = World.GetPhysicsScene();
	if (!Scene)
	{
		return;
	}
	const int32 GroupValue = Slot.CollisionIsolation.CollisionGroup;
	FPhysicsCommand::ExecuteWrite(Scene, [&]()
	{
		for (FBodyInstance* Body : Slot.BodyInstances)
		{
			FPhysicsActorHandle Handle = Body ? Body->GetPhysicsActorHandle() : nullptr;
			Chaos::FGeometryParticle* ParticleBase = Handle ? Handle->GetParticle_LowLevel() : nullptr;
			if (!ParticleBase)
			{
				continue;
			}
			if (Chaos::FPBDRigidParticle* Particle = ParticleBase->CastToRigidParticle())
			{
				Particle->SetCollisionGroup(GroupValue);
			}
		}
	});
}

void FUERLChaosSlotRegistry::RefreshPermittedGroundComponents(FUERLChaosSlotCache& Slot) const
{
	Slot.PermittedGroundComponents.Reset();
	FUERLGroundQueryContext Query;
	Query.IgnoredActor = Slot.Owner.Get();
	Query.CollisionProfile = Slot.CollisionProfile;
	Query.PermittedActors = &Slot.TerrainQueryActors;
	Query.Purpose = Slot.TerrainQueryPurpose;
	Query.GroundTraceChannel = Slot.GroundTraceChannel;
	TArray<UPrimitiveComponent*, TInlineAllocator<8>> Components;
	ResolveUERLPermittedGroundComponents(Query, Components);
	Slot.PermittedGroundComponents.Append(Components.GetData(), Components.Num());
}

bool ReadUERLChaosRootNotifyRigidBodyCollision(const USkeletalMeshComponent* Component)
{
	const FBodyInstance* RootBodyInstance = Component ? Component->GetBodyInstance() : nullptr;
	return RootBodyInstance ? RootBodyInstance->bNotifyRigidBodyCollision : false;
}

bool InitializeUERLChaosRobotBodies(
	USkeletalMeshComponent& Component,
	const FUERLRobotTopology& Topology,
	bool bOwnsActor,
	bool bPreserveAuthoredCollisionProfile,
	const FUERLSlotCollisionProfile& CollisionProfile,
	int32 SlotId,
	const FTransform& CanonicalFrame,
	const FQuat& SlotGroundRotation,
	TArray<FBodyInstance*>& OutBodyInstances,
	TArray<FUERLGenericRobotCanonicalBody>& OutCanonicalBodies,
	FString& OutError)
{
	Component.SetAllBodiesSimulatePhysics(false);
	const bool bFloatingRoot = Topology.BodyMotionTypes.IsValidIndex(Topology.RootBodyIndex)
		&& Topology.BodyMotionTypes[Topology.RootBodyIndex] == EUERLBodyMotionType::Simulated;
	if (bFloatingRoot)
	{
		Component.PhysicsTransformUpdateMode = EPhysicsTransformUpdateMode::SimulationUpatesComponentTransform;
	}
	Component.SetSimulatePhysics(bFloatingRoot);
	for (int32 BodyIndex = 0; BodyIndex < Topology.BodyNames.Num(); ++BodyIndex)
	{
		const bool bSimulated = Topology.BodyMotionTypes.IsValidIndex(BodyIndex)
			&& Topology.BodyMotionTypes[BodyIndex] == EUERLBodyMotionType::Simulated;
		Component.SetBodySimulatePhysics(Topology.BodyNames[BodyIndex], bSimulated);
	}
	if (!bOwnsActor)
	{
		if (USkeletalMesh* Mesh = Component.GetSkeletalMeshAsset())
		{
			const FReferenceSkeleton& RefSkeleton = Mesh->GetRefSkeleton();
			const FTransform ComponentWorld = Component.GetComponentTransform();
			for (const FName BodyName : Topology.BodyNames)
			{
				const int32 BoneIndex = RefSkeleton.FindBoneIndex(BodyName);
				FBodyInstance* Body = Component.GetBodyInstance(BodyName);
				if (Body && BoneIndex != INDEX_NONE)
				{
					const FTransform RefBoneWorld =
						ComputeRefBoneComponentTransformLocal(RefSkeleton, BoneIndex) * ComponentWorld;
					Body->SetBodyTransform(RefBoneWorld, ETeleportType::TeleportPhysics, false);
					Body->SetLinearVelocity(FVector::ZeroVector, false);
					Body->SetAngularVelocityInRadians(FVector::ZeroVector, false);
				}
			}
		}
	}

	OutBodyInstances.Reset(Topology.BodyNames.Num());
	for (const FName BodyName : Topology.BodyNames)
	{
		FBodyInstance* Body = Component.GetBodyInstance(BodyName);
		if (!Body)
		{
			OutError = FString::Printf(
				TEXT("generic Robot body '%s' has no runtime body instance for Slot %d"),
				*BodyName.ToString(), SlotId);
			return false;
		}
		if (bPreserveAuthoredCollisionProfile)
		{
			if (Body->GetPhysicsActorHandle() == nullptr)
			{
				OutError = FString::Printf(
					TEXT("generic Robot body '%s' has no initialized physics actor for Slot %d"),
					*BodyName.ToString(), SlotId);
				return false;
			}
		}
		else if (!CollisionProfile.ApplyRobotBody(*Body))
		{
			OutError = FString::Printf(
				TEXT("generic Robot body '%s' has no initialized physics actor for Slot %d"),
				*BodyName.ToString(), SlotId);
			return false;
		}
		OutBodyInstances.Add(Body);
	}

	OutCanonicalBodies.Reset(Topology.BodyNames.Num());
	const FQuat InvGroundRot = SlotGroundRotation.Inverse();
	for (int32 BodyIndex = 0; BodyIndex < Topology.BodyNames.Num(); ++BodyIndex)
	{
		FBodyInstance* Body = OutBodyInstances[BodyIndex];
		FUERLGenericRobotCanonicalBody& Canonical = OutCanonicalBodies.AddDefaulted_GetRef();
		Canonical.SlotTransform = Body->GetUnrealWorldTransform().GetRelativeTransform(CanonicalFrame);
		Canonical.SlotLinearVelocity = InvGroundRot.RotateVector(Body->GetUnrealWorldVelocity());
		Canonical.SlotAngularVelocity = InvGroundRot.RotateVector(Body->GetUnrealWorldAngularVelocityInRadians());
	}
	return true;
}

void FinalizeUERLChaosHeadlessBodyBlend(USkeletalMeshComponent& Component)
{
	Component.SetAllBodiesPhysicsBlendWeight(0.0f);
}
