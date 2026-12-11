#include "Chaos/UERLChaosSlotRegistry.h"

#include "Chaos/KinematicTargets.h"
#include "Chaos/RigidParticles.h"
#include "Chaos/UERLGroundQuery.h"
#include "Components/PrimitiveComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "PBDRigidsSolver.h"
#include "Physics/Experimental/PhysScene_Chaos.h"
#include "PhysicsEngine/BodyInstance.h"
#include "PhysicsEngine/ConstraintInstance.h"
#include "PhysicsProxy/SingleParticlePhysicsProxy.h"

#include <limits>

void FUERLChaosSlotLease::CaptureAndApply(
	UWorld& World,
	USkeletalMeshComponent& InComponent,
	const TArray<FName>& BodyNames,
	const FUERLSolverIterationSpec& Iterations,
	bool bSaveOriginal)
{
	Component = &InComponent;
	SavedSleepTypes.Reset();
	SavedIterations.Reset();
	bActive = bSaveOriginal;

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
		if (bSaveOriginal)
		{
			SavedSleepTypes.Emplace(BodyName, static_cast<uint8>(PhysicsBody.SleepType()));
		}
		const Chaos::EObjectStateType State = PhysicsBody.ObjectState();
		if (State == Chaos::EObjectStateType::Dynamic || State == Chaos::EObjectStateType::Sleeping)
		{
			PhysicsBody.SetKinematicTarget(Chaos::FKinematicTarget());
			if (bSaveOriginal)
			{
				SavedIterations.Add({
					BodyName,
					Body->PositionSolverIterationCount,
					Body->VelocitySolverIterationCount,
					Body->ProjectionSolverIterationCount,
					Body->GetPositionSolverIterationCount() >= 0,
				});
			}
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
		Cache.TerrainQueryActors = Binding.TerrainQueryActors;
		Cache.TerrainQueryPurpose = Binding.TerrainQueryPurpose;
		Cache.GroundTraceChannel = Binding.GroundTraceChannel;
		Cache.ProbeCeilingOffsetMeters = Binding.ProbeCeilingOffsetMeters;
		Cache.ProbeFloorDepthMeters = Binding.ProbeFloorDepthMeters;
		if (CachedModel.SlotCollisionProfiles.IsValidIndex(SlotIdx))
		{
			Cache.CollisionProfile = CachedModel.SlotCollisionProfiles[SlotIdx];
		}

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
				if (CachedModel.JointChildRefFrame.IsValidIndex(JointIdx))
				{
					CachedModel.JointChildRefFrame[JointIdx] = Constraint->GetRefFrame(EConstraintFrame::Frame1);
				}
				if (CachedModel.JointParentRefFrame.IsValidIndex(JointIdx))
				{
					CachedModel.JointParentRefFrame[JointIdx] = Constraint->GetRefFrame(EConstraintFrame::Frame2);
				}
			}
		}
		Cache.CachedTargets.Init(0.0f, CachedModel.RawActuators.Num());
		Cache.LastAppliedDriveTargets.Init(std::numeric_limits<float>::quiet_NaN(), CachedModel.RawActuators.Num());
		Cache.ContactAgeSteps.SetNumZeroed(CachedModel.BodiesPerSlot);

		Cache.Lease.CaptureAndApply(
			World, *Binding.Component, CachedModel.BodyNames, CachedModel.Iterations, Binding.bClaimedAuthoredActor);
		ApplySlotCollisionGroup(Cache);
		RefreshPermittedGroundComponents(Cache);

		if (CachedModel.bEnableSolverStepCallback && !CachedModel.RawActuators.IsEmpty())
		{
			Cache.SolverStepCommands = MakeUnique<FUERLGenericRobotSolverStepCommands>();
			if (!Cache.SolverStepCommands->Register(
				World, MakeCommandView(Cache), CachedModel.Topology, CachedModel.RawActuators, OutError))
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
		CachedModel.RawActuators = NewModel.RawActuators;
		CachedModel.bEnableSolverStepCallback = NewModel.bEnableSolverStepCallback;

		TArray<FUERLActuatorConfig> DriveActuators;
		for (const FUERLActuatorConfig& Act : CachedModel.RawActuators)
		{
			if (IsGenericRobotDriveActuator(Act))
			{
				DriveActuators.Add(Act);
			}
		}
		for (FUERLChaosSlotCache& Cache : SlotCaches)
		{
			Cache.CachedTargets.SetNumZeroed(CachedModel.RawActuators.Num());
			Cache.LastAppliedDriveTargets.Init(std::numeric_limits<float>::quiet_NaN(), CachedModel.RawActuators.Num());
			if (CachedModel.bEnableSolverStepCallback && !CachedModel.RawActuators.IsEmpty())
			{
				if (!Cache.SolverStepCommands)
				{
					Cache.SolverStepCommands = MakeUnique<FUERLGenericRobotSolverStepCommands>();
				}
				if (!Cache.SolverStepCommands->UpdateActuators(
					World, MakeCommandView(Cache), CachedModel.Topology, CachedModel.RawActuators, OutError))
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
						World, MakeCommandView(Cache), CachedModel.Topology, CachedModel.RawActuators, OutError);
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
				Cache.Lease.CaptureAndApply(World, *Comp, CachedModel.BodyNames, CachedModel.Iterations, false);
			}
		}
	}
	if (EnumHasAnyFlags(Flags, EUERLPhysicsModelFlags::Collision))
	{
		CachedModel.SlotCollisionProfiles = NewModel.SlotCollisionProfiles;
		for (int32 SlotIdx = 0; SlotIdx < SlotCaches.Num(); ++SlotIdx)
		{
			if (CachedModel.SlotCollisionProfiles.IsValidIndex(SlotIdx))
			{
				SlotCaches[SlotIdx].CollisionProfile = CachedModel.SlotCollisionProfiles[SlotIdx];
				ApplySlotCollisionGroup(SlotCaches[SlotIdx]);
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

void FUERLChaosSlotRegistry::ApplySlotCollisionGroup(FUERLChaosSlotCache& Slot) const
{
	if (!Slot.CollisionProfile.IsValid()
		|| Slot.CollisionProfile.Scope() != EUERLEnvironmentCollisionScope::SharedWorld)
	{
		return;
	}
	const int32 GroupValue = Slot.CollisionProfile.CollisionGroup();
	for (FBodyInstance* Body : Slot.BodyInstances)
	{
		FPhysicsActorHandle Handle = Body ? Body->GetPhysicsActorHandle() : nullptr;
		if (!Handle)
		{
			continue;
		}
		if (Chaos::FPBDRigidParticle* Particle = Handle->GetParticle_LowLevel()->CastToRigidParticle())
		{
			Particle->SetCollisionGroup(GroupValue);
		}
	}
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
