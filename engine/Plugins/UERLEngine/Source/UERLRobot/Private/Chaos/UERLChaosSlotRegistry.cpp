#include "Chaos/UERLChaosSlotRegistry.h"

#include "Chaos/KinematicTargets.h"
#include "Chaos/PBDJointConstraintData.h"
#include "Chaos/RigidParticles.h"
#include "Chaos/UERLGroundQuery.h"
#include "Components/ActorComponent.h"
#include "Components/PrimitiveComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/World.h"
#include "PhysicalMaterials/PhysicalMaterial.h"
#include "GameFramework/Actor.h"
#include "PBDRigidsSolver.h"
#include "Physics/Experimental/PhysScene_Chaos.h"
#include "PhysicsEngine/BodyInstance.h"
#include "PhysicsEngine/ConstraintInstance.h"
#include "PhysicsProxy/JointConstraintProxy.h"
#include "PhysicsProxy/SingleParticlePhysicsProxy.h"
#include "ReferenceSkeleton.h"
#include "UERLGenericRobotAssetLoader.h"
#include "Chaos/ChaosConstraintSettings.h"
#include "UERLGenericRobotCommandApplier.h"
#include "UERLGenericRobotKinematics.h"

namespace
{
	bool ValidateNonNegativeFloatArray(
		TConstArrayView<float> Values,
		int32 ExpectedCount,
		bool bRequirePositive,
		const TCHAR* Name,
		FString& OutError)
	{
		if (Values.IsEmpty())
		{
			return true;
		}
		if (Values.Num() != ExpectedCount)
		{
			OutError = FString::Printf(
				TEXT("Chaos backend %s length %d does not match expected %d"), Name, Values.Num(), ExpectedCount);
			return false;
		}
		for (int32 Idx = 0; Idx < Values.Num(); ++Idx)
		{
			const float V = Values[Idx];
			if (!FMath::IsFinite(V) || (bRequirePositive ? (V <= 0.0f) : (V < 0.0f)))
			{
				OutError = FString::Printf(TEXT("Chaos backend %s[%d] has invalid value %f"), Name, Idx, V);
				return false;
			}
		}
		return true;
	}

	bool ValidateActuatorOverrides(const FUERLCompiledRobotModel& Model, FString& OutError)
	{
		const int32 Expected = Model.NumSlots * Model.Actuators.Num();
		return ValidateNonNegativeFloatArray(Model.ActuatorStiffness, Expected, false, TEXT("ActuatorStiffness"), OutError)
			&& ValidateNonNegativeFloatArray(Model.ActuatorDamping, Expected, false, TEXT("ActuatorDamping"), OutError)
			&& ValidateNonNegativeFloatArray(Model.ActuatorEffortLimit, Expected, false, TEXT("ActuatorEffortLimit"), OutError);
	}

	bool ValidateMassOverrides(const FUERLCompiledRobotModel& Model, FString& OutError)
	{
		const int32 Expected = Model.NumSlots * Model.BodiesPerSlot;
		if (!ValidateNonNegativeFloatArray(Model.BodyMassScales, Expected, true, TEXT("BodyMassScales"), OutError))
		{
			return false;
		}
		if (!Model.BodyComOffsetsMeters.IsEmpty())
		{
			if (Model.BodyComOffsetsMeters.Num() != Expected)
			{
				OutError = FString::Printf(
					TEXT("Chaos backend BodyComOffsetsMeters length %d does not match expected %d"),
					Model.BodyComOffsetsMeters.Num(), Expected);
				return false;
			}
			for (int32 Idx = 0; Idx < Expected; ++Idx)
			{
				if (Model.BodyComOffsetsMeters[Idx].ContainsNaN())
				{
					OutError = FString::Printf(TEXT("Chaos backend BodyComOffsetsMeters[%d] contains NaN"), Idx);
					return false;
				}
			}
		}
		return true;
	}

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

	const Chaos::FJointConstraintPhysicsProxy* ResolveJointProxyIdentity(const FConstraintInstance& Constraint)
	{
		const FPhysicsConstraintHandle& HandleRef = Constraint.ConstraintHandle;
		if (!HandleRef.IsValid() || !HandleRef.Constraint->IsType(Chaos::EConstraintType::JointConstraintType))
		{
			return nullptr;
		}
		Chaos::FJointConstraint* JointConstraint = static_cast<Chaos::FJointConstraint*>(HandleRef.Constraint);
		return JointConstraint->GetProxy<Chaos::FJointConstraintPhysicsProxy>();
	}

	FUERLCollisionIsolation ResolveSlotCollisionIsolation(
		const FUERLCompiledRobotModel& Model,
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

TSharedPtr<const FProxyTimestampBase, ESPMode::ThreadSafe> GetUERLChaosJointLifetime(const FConstraintInstance& Constraint)
{
	const auto* Proxy = ResolveJointProxyIdentity(Constraint);
	return Proxy ? Proxy->GetSyncTimestamp() : nullptr;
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
		SavedBodies.Reset();
		SavedPhysMaterialOverride.Reset(InComponent.GetPhysicsMaterialOverride());
		bHasSavedPhysMaterialOverride = true;
		bActive = true;
		TArray<TPair<int32, FPhysicsActorHandle>, TInlineAllocator<16>> GroupHandles;
		for (const FName BodyName : BodyNames)
		{
			FBodyInstance* Body = InComponent.GetBodyInstance(BodyName);
			FPhysicsActorHandle Handle = Body ? Body->GetPhysicsActorHandle() : nullptr;
			if (!Body || !Handle)
			{
				continue;
			}
			FSavedBodyState& Saved = SavedBodies.AddDefaulted_GetRef();
			Saved.BodyName = BodyName;
			Saved.BodyLifetime = Handle->GetSyncTimestamp();
			auto& PhysicsBody = Handle->GetGameThreadAPI();
			Saved.SleepType = static_cast<uint8>(PhysicsBody.SleepType());
			Saved.MassScale = Body->MassScale;
			Saved.COMNudge = Body->COMNudge;
			const Chaos::EObjectStateType State = PhysicsBody.ObjectState();
			if (State == Chaos::EObjectStateType::Dynamic || State == Chaos::EObjectStateType::Sleeping)
			{
				Saved.bHasIterations = true;
				Saved.PositionIterations = Body->PositionSolverIterationCount;
				Saved.VelocityIterations = Body->VelocitySolverIterationCount;
				Saved.ProjectionIterations = Body->ProjectionSolverIterationCount;
				Saved.bOverrideIterations = Body->GetPositionSolverIterationCount() >= 0;
			}
			GroupHandles.Emplace(SavedBodies.Num() - 1, Handle);
		}
		if (!GroupHandles.IsEmpty())
		{
			if (FPhysScene* Scene = World.GetPhysicsScene())
			{
				FPhysicsCommand::ExecuteRead(Scene, [&]()
				{
					for (const TPair<int32, FPhysicsActorHandle>& Entry : GroupHandles)
					{
						Chaos::FGeometryParticle* ParticleBase = Entry.Value->GetParticle_LowLevel();
						if (Chaos::FPBDRigidParticle* Particle = ParticleBase ? ParticleBase->CastToRigidParticle() : nullptr)
						{
							SavedBodies[Entry.Key].bHasCollisionGroup = true;
							SavedBodies[Entry.Key].CollisionGroup = Particle->CollisionGroup();
						}
					}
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
		SavedBodies.Reset();
		SavedPhysMaterialOverride.Reset();
		bHasSavedPhysMaterialOverride = false;
		return;
	}
	TArray<TPair<FPhysicsActorHandle, int32>, TInlineAllocator<16>> RestoreGroups;
	for (const FSavedBodyState& Saved : SavedBodies)
	{
		FBodyInstance* Body = Comp->GetBodyInstance(Saved.BodyName);
		FPhysicsActorHandle Handle = Body ? Body->GetPhysicsActorHandle() : nullptr;
		if (!Body || !Handle || !Saved.BodyLifetime || Saved.BodyLifetime != Handle->GetSyncTimestamp())
		{
			continue;
		}
		Handle->GetGameThreadAPI().SetSleepType(static_cast<Chaos::ESleepType>(Saved.SleepType));
		if (Saved.bHasIterations)
		{
			Body->SetPositionSolverIterationCount(Saved.PositionIterations);
			Body->SetVelocitySolverIterationCount(Saved.VelocityIterations);
			Body->SetProjectionSolverIterationCount(Saved.ProjectionIterations);
			Body->SetOverrideIterationCounts(Saved.bOverrideIterations);
		}
		if (!FMath::IsNearlyEqual(Body->MassScale, Saved.MassScale, 1.0e-5f)
			|| !Body->COMNudge.Equals(Saved.COMNudge, 1.0e-4))
		{
			Body->MassScale = Saved.MassScale;
			Body->COMNudge = Saved.COMNudge;
			Body->UpdateMassProperties();
		}
		if (Saved.bHasCollisionGroup)
		{
			RestoreGroups.Emplace(Handle, Saved.CollisionGroup);
		}
	}
	if (!RestoreGroups.IsEmpty())
	{
		if (FPhysScene* Scene = Comp->GetWorld() ? Comp->GetWorld()->GetPhysicsScene() : nullptr)
		{
			FPhysicsCommand::ExecuteWrite(Scene, [&]()
			{
				for (const TPair<FPhysicsActorHandle, int32>& Entry : RestoreGroups)
				{
					Chaos::FGeometryParticle* ParticleBase = Entry.Key->GetParticle_LowLevel();
					if (Chaos::FPBDRigidParticle* Particle = ParticleBase ? ParticleBase->CastToRigidParticle() : nullptr)
					{
						if (Particle->CollisionGroup() != Entry.Value)
						{
							Particle->SetCollisionGroup(Entry.Value);
						}
					}
				}
			});
		}
	}
	if (bHasSavedPhysMaterialOverride
		&& Comp->GetPhysicsMaterialOverride() != SavedPhysMaterialOverride.Get())
	{
		Comp->SetPhysMaterialOverride(SavedPhysMaterialOverride.Get());
	}
	SavedBodies.Reset();
	SavedPhysMaterialOverride.Reset();
	bHasSavedPhysMaterialOverride = false;
}

FUERLChaosSlotRegistry::~FUERLChaosSlotRegistry()
{
	Unbind();
}

bool FUERLChaosSlotRegistry::Bind(
	UWorld& World,
	const FUERLCompiledRobotModel& InModel,
	TConstArrayView<FUERLSlotRuntimeBinding> Bindings,
	FString& OutError)
{
	Unbind();
	if (InModel.NumSlots <= 0 || Bindings.Num() != InModel.NumSlots)
	{
		OutError = TEXT("Chaos batch Bind requires matching positive NumSlots and Bindings");
		return false;
	}
	if (InModel.BodiesPerSlot <= 0 || InModel.BodyNames.Num() != InModel.BodiesPerSlot)
	{
		OutError = TEXT("Chaos batch Bind requires valid BodyNames matching BodiesPerSlot");
		return false;
	}

	CachedModel = InModel;
	CachedModel.JointChildRefFrame.Init(FTransform::Identity, CachedModel.JointsPerSlot);
	CachedModel.JointParentRefFrame.Init(FTransform::Identity, CachedModel.JointsPerSlot);
	SlotCaches.SetNum(InModel.NumSlots);
	FlatTargetsBuffer.Init(0.0f, InModel.NumSlots * CachedModel.Actuators.Num());
	FlatTorqueScalesBuffer.Init(1.0f, InModel.NumSlots);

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
		Cache.BoundBodyHandles.SetNumZeroed(CachedModel.BodiesPerSlot);
		Cache.BoundBodyUniqueIds.Init(INDEX_NONE, CachedModel.BodiesPerSlot);
		Cache.InitialMassScales.Init(1.0f, CachedModel.BodiesPerSlot);
		Cache.InitialComNudgesCm.Init(FVector::ZeroVector, CachedModel.BodiesPerSlot);
		for (int32 BodyIdx = 0; BodyIdx < CachedModel.BodiesPerSlot; ++BodyIdx)
		{
			FBodyInstance* Body = Binding.Component->GetBodyInstance(CachedModel.BodyNames[BodyIdx]);
			Cache.BodyInstances[BodyIdx] = Body;
			if (Body)
			{
				if (FPhysicsActorHandle Handle = Body->GetPhysicsActorHandle())
				{
					Cache.BoundBodyHandles[BodyIdx] = static_cast<const void*>(Handle);
					Cache.BoundBodyUniqueIds[BodyIdx] = Handle->GetGameThreadAPI().UniqueIdx().Idx;
				}
				Cache.InitialMassScales[BodyIdx] = Body->MassScale;
				Cache.InitialComNudgesCm[BodyIdx] = Body->COMNudge;
			}
		}
		Cache.Constraints.SetNumZeroed(CachedModel.JointsPerSlot);
		Cache.BoundJointProxies.SetNumZeroed(CachedModel.JointsPerSlot);
		for (int32 JointIdx = 0; JointIdx < CachedModel.JointsPerSlot; ++JointIdx)
		{
			const int32 ConstraintIdx = Cache.ConstraintIndices.IsValidIndex(JointIdx)
				? Cache.ConstraintIndices[JointIdx] : INDEX_NONE;
			FConstraintInstance* Constraint = (ConstraintIdx != INDEX_NONE)
				? Binding.Component->GetConstraintInstanceByIndex(ConstraintIdx)
				: nullptr;
			if (!Constraint)
			{
				OutError = FString::Printf(
					TEXT("Chaos backend BindSlots missing constraint for Slot %d Joint %d (index %d)"),
					SlotIdx, JointIdx, ConstraintIdx);
				Unbind();
				return false;
			}
			Cache.Constraints[JointIdx] = Constraint;
			Cache.BoundJointProxies[JointIdx] = ResolveJointProxyIdentity(*Constraint);
			const FTransform ChildRefFrame = Constraint->GetRefFrame(EConstraintFrame::Frame1);
			const FTransform ParentRefFrame = Constraint->GetRefFrame(EConstraintFrame::Frame2);
			if (SlotIdx == 0)
			{
				CachedModel.JointChildRefFrame[JointIdx] = ChildRefFrame;
				CachedModel.JointParentRefFrame[JointIdx] = ParentRefFrame;
			}
			else if (!ChildRefFrame.Equals(CachedModel.JointChildRefFrame[JointIdx], 1.0e-3)
				|| !ParentRefFrame.Equals(CachedModel.JointParentRefFrame[JointIdx], 1.0e-3))
			{
				OutError = FString::Printf(
					TEXT("Chaos backend BindSlots detected reference frame mismatch on Slot %d Joint %d"),
					SlotIdx, JointIdx);
				Unbind();
				return false;
			}
		}
		RefreshPermittedGroundComponents(Cache);
	}

	for (int32 SlotIdx = 0; SlotIdx < InModel.NumSlots; ++SlotIdx)
	{
		const FUERLSlotRuntimeBinding& Binding = Bindings[SlotIdx];
		SlotCaches[SlotIdx].Lease.CaptureAndApply(
			World, *Binding.Component, CachedModel.BodyNames, CachedModel.Iterations, Binding.bClaimedAuthoredActor);
	}

	const bool bHasInitialMassOverrides = !CachedModel.BodyMassScales.IsEmpty()
		|| !CachedModel.BodyComOffsetsMeters.IsEmpty();
	if (!ValidateActuatorOverrides(CachedModel, OutError)
		|| (bHasInitialMassOverrides && !ApplyMassProperties(CachedModel, OutError))
		|| !SimCallbackHost.Register(
			World, CachedModel, SlotCaches, FlatTargetsBuffer, FlatTorqueScalesBuffer, OutError))
	{
		Unbind();
		return false;
	}

	for (FUERLChaosSlotCache& Cache : SlotCaches)
	{
		if (Cache.CollisionIsolation.Mode == EUERLCollisionIsolationMode::SharedWorldGroup)
		{
			ApplySlotCollisionGroup(World, Cache);
		}
	}
	bBound = true;
	BoundWorld = &World;
	DestroyPhysicsDelegateHandle = UActorComponent::GlobalDestroyPhysicsDelegate.AddLambda(
		[this](UActorComponent* DestroyedComp)
		{
			if (!bBound || !DestroyedComp)
			{
				return;
			}
			TArray<int32, TInlineAllocator<8>> StaleSlots;
			for (int32 SlotIdx = 0; SlotIdx < SlotCaches.Num(); ++SlotIdx)
			{
				if (SlotCaches[SlotIdx].Component.Get() == DestroyedComp && !SlotCaches[SlotIdx].bBindingInvalidated)
				{
					SlotCaches[SlotIdx].bBindingInvalidated = true;
					StaleSlots.Add(SlotIdx);
				}
			}
			if (!StaleSlots.IsEmpty())
			{
				SimCallbackHost.InvalidateSlots(StaleSlots);
			}
		});
	if (FPhysScene* Scene = World.GetPhysicsScene())
	{
		PhysScenePreTickHandle = Scene->OnPhysScenePreTick.AddLambda(
			[this](FPhysScene_Chaos*, float)
			{
				InvalidateStaleSlots();
			});
	}
	OutError.Reset();
	return true;
}

void FUERLChaosSlotRegistry::Unbind()
{
	if (DestroyPhysicsDelegateHandle.IsValid())
	{
		UActorComponent::GlobalDestroyPhysicsDelegate.Remove(DestroyPhysicsDelegateHandle);
		DestroyPhysicsDelegateHandle.Reset();
	}
	if (PhysScenePreTickHandle.IsValid())
	{
		if (UWorld* World = BoundWorld.Get())
		{
			if (FPhysScene* Scene = World->GetPhysicsScene())
			{
				Scene->OnPhysScenePreTick.Remove(PhysScenePreTickHandle);
			}
		}
		PhysScenePreTickHandle.Reset();
	}
	BoundWorld.Reset();
	SimCallbackHost.Unregister();
	for (FUERLChaosSlotCache& Cache : SlotCaches)
	{
		Cache.Lease.Release();
		Cache.FrictionMaterial.Reset();
	}
	SlotCaches.Reset();
	FlatTargetsBuffer.Reset();
	FlatTorqueScalesBuffer.Reset();
	CachedModel = FUERLCompiledRobotModel();
	bBound = false;
}

bool FUERLChaosSlotRegistry::ValidateSlotBinding(
	int32 SlotIdx,
	const TCHAR* Context,
	FString& OutError) const
{
	if (!SlotCaches.IsValidIndex(SlotIdx))
	{
		OutError = FString::Printf(TEXT("Chaos backend %s invalid SlotIndex %d"), Context, SlotIdx);
		return false;
	}
	const FUERLChaosSlotCache& Slot = SlotCaches[SlotIdx];
	USkeletalMeshComponent* Comp = Slot.Component.Get();
	if (Slot.bBindingInvalidated || !Comp || !Comp->IsPhysicsStateCreated())
	{
		OutError = FString::Printf(
			TEXT("Chaos backend %s Slot %d physics binding is stale or inactive; rebind required"),
			Context, SlotIdx);
		return false;
	}
	if (Slot.BodyInstances.Num() != CachedModel.BodiesPerSlot
		|| Slot.BoundBodyHandles.Num() != CachedModel.BodiesPerSlot
		|| Slot.BoundBodyUniqueIds.Num() != CachedModel.BodiesPerSlot
		|| Slot.Constraints.Num() != CachedModel.JointsPerSlot
		|| Slot.BoundJointProxies.Num() != CachedModel.JointsPerSlot)
	{
		OutError = FString::Printf(
			TEXT("Chaos backend %s Slot %d cached binding layout mismatch"), Context, SlotIdx);
		return false;
	}
	for (int32 BodyIdx = 0; BodyIdx < CachedModel.BodiesPerSlot; ++BodyIdx)
	{
		FBodyInstance* LiveBody = Comp->GetBodyInstance(CachedModel.BodyNames[BodyIdx]);
		if (!LiveBody || LiveBody != Slot.BodyInstances[BodyIdx])
		{
			OutError = FString::Printf(
				TEXT("Chaos backend %s Slot %d body %d binding is stale (physics state rebuilt or destroyed); rebind required"),
				Context, SlotIdx, BodyIdx);
			return false;
		}
		FPhysicsActorHandle LiveHandle = LiveBody->GetPhysicsActorHandle();
		if (!LiveHandle
			|| static_cast<const void*>(LiveHandle) != Slot.BoundBodyHandles[BodyIdx]
			|| LiveHandle->GetGameThreadAPI().UniqueIdx().Idx != Slot.BoundBodyUniqueIds[BodyIdx])
		{
			OutError = FString::Printf(
				TEXT("Chaos backend %s Slot %d body %d physics handle is stale; rebind required"),
				Context, SlotIdx, BodyIdx);
			return false;
		}
	}
	for (int32 JointIdx = 0; JointIdx < CachedModel.JointsPerSlot; ++JointIdx)
	{
		const int32 ConstraintIdx = Slot.ConstraintIndices.IsValidIndex(JointIdx)
			? Slot.ConstraintIndices[JointIdx] : INDEX_NONE;
		FConstraintInstance* LiveConstraint = (ConstraintIdx != INDEX_NONE)
			? Comp->GetConstraintInstanceByIndex(ConstraintIdx) : nullptr;
		if (LiveConstraint != Slot.Constraints[JointIdx])
		{
			OutError = FString::Printf(
				TEXT("Chaos backend %s Slot %d joint %d constraint binding is stale; rebind required"),
				Context, SlotIdx, JointIdx);
			return false;
		}
		if (LiveConstraint && ResolveJointProxyIdentity(*LiveConstraint) != Slot.BoundJointProxies[JointIdx])
		{
			OutError = FString::Printf(
				TEXT("Chaos backend %s Slot %d joint %d proxy binding is stale; rebind required"),
				Context, SlotIdx, JointIdx);
			return false;
		}
	}
	return true;
}

bool FUERLChaosSlotRegistry::AreSlotBindingsValid() const
{
	if (!bBound)
	{
		return false;
	}
	FString IgnoredError;
	for (int32 SlotIdx = 0; SlotIdx < SlotCaches.Num(); ++SlotIdx)
	{
		if (SlotCaches[SlotIdx].bBindingInvalidated
			|| !ValidateSlotBinding(SlotIdx, TEXT("AreSlotBindingsValid"), IgnoredError))
		{
			return false;
		}
	}
	return true;
}

void FUERLChaosSlotRegistry::InvalidateStaleSlots()
{
	if (!bBound)
	{
		return;
	}
	TArray<int32, TInlineAllocator<16>> NewlyInvalidated;
	FString IgnoredError;
	for (int32 SlotIdx = 0; SlotIdx < SlotCaches.Num(); ++SlotIdx)
	{
		if (SlotCaches[SlotIdx].bBindingInvalidated)
		{
			continue;
		}
		if (!ValidateSlotBinding(SlotIdx, TEXT("PreTick"), IgnoredError))
		{
			SlotCaches[SlotIdx].bBindingInvalidated = true;
			NewlyInvalidated.Add(SlotIdx);
		}
	}
	if (!NewlyInvalidated.IsEmpty())
	{
		SimCallbackHost.InvalidateSlots(NewlyInvalidated);
	}
}

namespace
{
	void ResizeFlatTargetBuffer(TArray<float>& Buffer, int32 NumSlots, int32 OldActuatorCount, int32 NewActuatorCount)
	{
		if (OldActuatorCount == NewActuatorCount)
		{
			return;
		}
		TArray<float> Resized;
		Resized.SetNumZeroed(FMath::Max(0, NumSlots * NewActuatorCount));
		const int32 CopyCount = FMath::Min(OldActuatorCount, NewActuatorCount);
		if (CopyCount > 0)
		{
			for (int32 SlotIdx = 0; SlotIdx < NumSlots; ++SlotIdx)
			{
				FMemory::Memcpy(
					Resized.GetData() + SlotIdx * NewActuatorCount,
					Buffer.GetData() + SlotIdx * OldActuatorCount,
					static_cast<SIZE_T>(CopyCount) * sizeof(float));
			}
		}
		Buffer = MoveTemp(Resized);
	}
}

bool FUERLChaosSlotRegistry::ApplyModelUpdate(
	UWorld& World,
	EUERLPhysicsModelFlags Flags,
	const FUERLCompiledRobotModel& NewModel,
	FString& OutError)
{
	if (!bBound)
	{
		OutError = TEXT("Chaos batch UpdateModel called before Bind");
		return false;
	}
	for (int32 SlotIdx = 0; SlotIdx < SlotCaches.Num(); ++SlotIdx)
	{
		if (!ValidateSlotBinding(SlotIdx, TEXT("UpdateModel"), OutError))
		{
			SlotCaches[SlotIdx].bBindingInvalidated = true;
			SimCallbackHost.InvalidateSlots({ SlotIdx });
			return false;
		}
	}
	FUERLCompiledRobotModel StagedModel = CachedModel;
	bool bCallbackTopologyDirty = false;
	if (EnumHasAnyFlags(Flags, EUERLPhysicsModelFlags::Actuators))
	{
		StagedModel.Actuators = NewModel.Actuators;
		StagedModel.ActuatorStiffness = NewModel.ActuatorStiffness;
		StagedModel.ActuatorDamping = NewModel.ActuatorDamping;
		StagedModel.ActuatorEffortLimit = NewModel.ActuatorEffortLimit;
		if (!ValidateActuatorOverrides(StagedModel, OutError))
		{
			return false;
		}
		bCallbackTopologyDirty = true;
	}
	if (EnumHasAnyFlags(Flags, EUERLPhysicsModelFlags::Mass))
	{
		StagedModel.BodyMassScales = NewModel.BodyMassScales;
		StagedModel.BodyComOffsetsMeters = NewModel.BodyComOffsetsMeters;
		if (!ValidateMassOverrides(StagedModel, OutError))
		{
			return false;
		}
	}
	if (EnumHasAnyFlags(Flags, EUERLPhysicsModelFlags::Solver))
	{
		StagedModel.Iterations = NewModel.Iterations;
	}
	TArray<bool> WasSharedWorldGroup;
	if (EnumHasAnyFlags(Flags, EUERLPhysicsModelFlags::Collision))
	{
		StagedModel.SlotCollisionIsolation = NewModel.SlotCollisionIsolation;
		WasSharedWorldGroup.SetNumZeroed(SlotCaches.Num());
		for (int32 SlotIdx = 0; SlotIdx < SlotCaches.Num(); ++SlotIdx)
		{
			WasSharedWorldGroup[SlotIdx] =
				SlotCaches[SlotIdx].CollisionIsolation.Mode == EUERLCollisionIsolationMode::SharedWorldGroup;
			if (StagedModel.SlotCollisionIsolation.IsValidIndex(SlotIdx))
			{
				SlotCaches[SlotIdx].CollisionIsolation = StagedModel.SlotCollisionIsolation[SlotIdx];
			}
		}
		bCallbackTopologyDirty = true;
	}
	TArray<float> StagedTargets = FlatTargetsBuffer;
	if (EnumHasAnyFlags(Flags, EUERLPhysicsModelFlags::Actuators))
	{
		ResizeFlatTargetBuffer(StagedTargets, SlotCaches.Num(), CachedModel.Actuators.Num(), StagedModel.Actuators.Num());
	}
	if (bCallbackTopologyDirty)
	{
		if (!SimCallbackHost.UpdateTopology(
			World, StagedModel, SlotCaches, StagedTargets, FlatTorqueScalesBuffer, OutError))
		{
			return false;
		}
	}
	if (EnumHasAnyFlags(Flags, EUERLPhysicsModelFlags::Actuators))
	{
		FlatTargetsBuffer = MoveTemp(StagedTargets);
	}
	if (EnumHasAnyFlags(Flags, EUERLPhysicsModelFlags::Mass))
	{
		if (!ApplyMassProperties(StagedModel, OutError))
		{
			return false;
		}
	}
	if (EnumHasAnyFlags(Flags, EUERLPhysicsModelFlags::Solver))
	{
		for (FUERLChaosSlotCache& Cache : SlotCaches)
		{
			if (USkeletalMeshComponent* Comp = Cache.Component.Get())
			{
				Cache.Lease.ApplyIterations(World, *Comp, StagedModel.BodyNames, StagedModel.Iterations);
			}
		}
	}
	if (EnumHasAnyFlags(Flags, EUERLPhysicsModelFlags::Collision))
	{
		for (int32 SlotIdx = 0; SlotIdx < SlotCaches.Num(); ++SlotIdx)
		{
			if (!StagedModel.SlotCollisionIsolation.IsValidIndex(SlotIdx))
			{
				continue;
			}
			const bool bIsSharedWorldGroup =
				SlotCaches[SlotIdx].CollisionIsolation.Mode == EUERLCollisionIsolationMode::SharedWorldGroup;
			if (bIsSharedWorldGroup || WasSharedWorldGroup[SlotIdx])
			{
				ApplySlotCollisionGroup(World, SlotCaches[SlotIdx]);
			}
		}
	}
	CachedModel = MoveTemp(StagedModel);
	OutError.Reset();
	return true;
}

void FUERLChaosSlotRegistry::ApplySlotCollisionGroup(UWorld& World, FUERLChaosSlotCache& Slot) const
{
	if (!Slot.Component.IsValid())
	{
		return;
	}
	FPhysScene* Scene = World.GetPhysicsScene();
	if (!Scene)
	{
		return;
	}
	const int32 GroupValue = Slot.CollisionIsolation.Mode == EUERLCollisionIsolationMode::SharedWorldGroup
		? Slot.CollisionIsolation.CollisionGroup
		: 0;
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

bool FUERLChaosSlotRegistry::ApplyMassProperties(const FUERLCompiledRobotModel& Model, FString& OutError)
{
	if (!ValidateMassOverrides(Model, OutError))
	{
		return false;
	}
	const bool bHasScale = !Model.BodyMassScales.IsEmpty();
	const bool bHasCom = !Model.BodyComOffsetsMeters.IsEmpty();
	for (int32 SlotIdx = 0; SlotIdx < SlotCaches.Num(); ++SlotIdx)
	{
		FUERLChaosSlotCache& Slot = SlotCaches[SlotIdx];
		if (!Slot.Component.IsValid())
		{
			continue;
		}
		for (int32 BodyIdx = 0; BodyIdx < Model.BodiesPerSlot; ++BodyIdx)
		{
			FBodyInstance* Body = Slot.BodyInstances.IsValidIndex(BodyIdx) ? Slot.BodyInstances[BodyIdx] : nullptr;
			if (!Body)
			{
				continue;
			}
			const int32 FlatIdx = SlotIdx * Model.BodiesPerSlot + BodyIdx;
			const float DefaultScale = Slot.InitialMassScales.IsValidIndex(BodyIdx)
				? Slot.InitialMassScales[BodyIdx] : 1.0f;
			const FVector DefaultComCm = Slot.InitialComNudgesCm.IsValidIndex(BodyIdx)
				? Slot.InitialComNudgesCm[BodyIdx] : FVector::ZeroVector;
			const float TargetScale = bHasScale ? Model.BodyMassScales[FlatIdx] : DefaultScale;
			const FVector TargetComCm = bHasCom
				? (Model.BodyComOffsetsMeters[FlatIdx] * UERLPhysicsUnits::MetersToCm)
				: DefaultComCm;
			if (!FMath::IsNearlyEqual(Body->MassScale, TargetScale, 1.0e-5f)
				|| !Body->COMNudge.Equals(TargetComCm, 1.0e-4))
			{
				Body->MassScale = TargetScale;
				Body->COMNudge = TargetComCm;
				Body->UpdateMassProperties();
			}
		}
	}
	return true;
}

void FUERLChaosSlotRegistry::RefreshPermittedGroundComponents(FUERLChaosSlotCache& Slot) const
{
	Slot.PermittedGroundComponents.Reset();
	Slot.PermittedContactGroundComponents.Reset();
	FUERLGroundQueryContext Query;
	Query.IgnoredActor = Slot.Owner.Get();
	Query.CollisionProfile = Slot.CollisionProfile;
	Query.PermittedActors = &Slot.TerrainQueryActors;
	Query.Purpose = Slot.TerrainQueryPurpose;
	Query.GroundTraceChannel = Slot.GroundTraceChannel;
	TArray<UPrimitiveComponent*, TInlineAllocator<8>> Components;
	ResolveUERLPermittedGroundComponents(Query, Components);
	for (UPrimitiveComponent* Comp : Components)
	{
		Slot.PermittedGroundComponents.Add(Comp);
	}

	const bool bUseContactWhitelist =
		Slot.TerrainQueryPurpose == EUERLTerrainQueryPurpose::ExplicitBinding
		|| (Slot.CollisionProfile.Scope() == EUERLEnvironmentCollisionScope::SharedWorld
			&& Slot.TerrainQueryPurpose != EUERLTerrainQueryPurpose::DeploymentWorldStatic);
	if (bUseContactWhitelist)
	{
		const AActor* IgnoredActor = Slot.Owner.Get();
		const ECollisionChannel RobotChannel =
			(Slot.CollisionIsolation.Mode == EUERLCollisionIsolationMode::SlotIsolatedChannel)
				? Slot.CollisionIsolation.Channel
				: (Slot.Component.IsValid() ? Slot.Component->GetCollisionObjectType() : ECC_PhysicsBody);
		for (const TWeakObjectPtr<AActor>& WeakActor : Slot.TerrainQueryActors)
		{
			AActor* Actor = WeakActor.Get();
			if (!Actor || Actor == IgnoredActor || !IsValid(Actor))
			{
				continue;
			}
			for (UActorComponent* Component : Actor->GetComponents())
			{
				UPrimitiveComponent* PrimComp = Cast<UPrimitiveComponent>(Component);
				if (!PrimComp
					|| !PrimComp->IsRegistered()
					|| !PrimComp->IsPhysicsCollisionEnabled()
					|| PrimComp->GetCollisionResponseToChannel(RobotChannel) != ECR_Block)
				{
					continue;
				}
				FBodyInstance* BI = PrimComp->GetBodyInstance();
				if (BI && BI->GetPhysicsActorHandle() != nullptr)
				{
					Slot.PermittedContactGroundComponents.AddUnique(PrimComp);
				}
			}
		}
	}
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

	TArray<FBodyInstance*, TInlineAllocator<32>> BodyInstances;
	BodyInstances.Reserve(Topology.BodyNames.Num());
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
		if (Body->GetPhysicsActorHandle() == nullptr)
		{
			OutError = FString::Printf(
				TEXT("generic Robot body '%s' has no initialized physics actor for Slot %d"),
				*BodyName.ToString(), SlotId);
			return false;
		}
		(void)bPreserveAuthoredCollisionProfile;
		(void)CollisionProfile;
		BodyInstances.Add(Body);
	}

	OutCanonicalBodies.Reset(Topology.BodyNames.Num());
	const FQuat InvGroundRot = SlotGroundRotation.Inverse();
	for (int32 BodyIndex = 0; BodyIndex < Topology.BodyNames.Num(); ++BodyIndex)
	{
		FBodyInstance* Body = BodyInstances[BodyIndex];
		FUERLGenericRobotCanonicalBody& Canonical = OutCanonicalBodies.AddDefaulted_GetRef();
		const FTransform BodyWorld = Body->GetUnrealWorldTransform();
		Canonical.SlotTransform = BodyWorld.GetRelativeTransform(CanonicalFrame);
		Canonical.SlotLinearVelocity = InvGroundRot.RotateVector(
			Body->GetUnrealWorldVelocityAtPoint(BodyWorld.GetLocation()));
		Canonical.SlotAngularVelocity = InvGroundRot.RotateVector(Body->GetUnrealWorldAngularVelocityInRadians());
	}
	return true;
}

void FinalizeUERLChaosHeadlessBodyBlend(USkeletalMeshComponent& Component)
{
	Component.SetAllBodiesPhysicsBlendWeight(0.0f);
}

FUERLChaosAngularDriveGains ComputeUERLChaosAngularDriveGains(
	double StiffnessSI,
	double DampingSI,
	double EffortLimitSI,
	float TorqueScale)
{
	const double StiffnessScale = Chaos::ConstraintSettings::AngularDriveStiffnessScale();
	const double DampingScale = Chaos::ConstraintSettings::AngularDriveDampingScale();
	checkf(FMath::IsFinite(StiffnessScale) && StiffnessScale > 0.0
		&& FMath::IsFinite(DampingScale) && DampingScale > 0.0,
		TEXT("generic Robot SI angular drive gains require positive finite Chaos gain scales"));
	FUERLChaosAngularDriveGains Gains;
	Gains.StiffnessScale = StiffnessScale;
	Gains.DampingScale = DampingScale;
	if (TorqueScale <= 0.0f)
	{
		return Gains;
	}
	const double Scale = (TorqueScale == 1.0f) ? 1.0 : static_cast<double>(TorqueScale);
	Gains.StiffnessGT = static_cast<float>((StiffnessSI * Scale) * 10000.0 / StiffnessScale);
	Gains.DampingGT = static_cast<float>((DampingSI * Scale) * 10000.0 / DampingScale);
	Gains.MaxTorqueGT = static_cast<float>((EffortLimitSI * Scale) * 10000.0);
	return Gains;
}

bool IsGenericRobotDriveActuator(const FUERLActuatorConfig& Actuator)
{
	return Actuator.TargetMode == TEXT("position") && Actuator.CoordinateType == TEXT("revolute");
}

void ConfigureGenericRobotRevoluteAngularDrive(
	FConstraintInstance& Constraint,
	const FUERLActuatorConfig& Actuator,
	float TorqueScale)
{
	const bool bTwist = Actuator.Coordinate == UERLJointCoordinateName(EUERLJointCoordinate::Twist);
	Constraint.SetAngularDriveMode(EAngularDriveMode::TwistAndSwing);
	if (TorqueScale <= 0.0f)
	{
		Constraint.SetOrientationDriveTwistAndSwing(false, false);
		Constraint.SetAngularVelocityDriveTwistAndSwing(false, false);
		Constraint.SetAngularDriveParams(0.0f, 0.0f, 0.0f);
		Constraint.SetAngularDriveAccelerationMode(false);
		return;
	}
	Constraint.SetOrientationDriveTwistAndSwing(bTwist, !bTwist);
	Constraint.SetAngularVelocityDriveTwistAndSwing(bTwist, !bTwist);
	const FUERLChaosAngularDriveGains Gains = ComputeUERLChaosAngularDriveGains(
		Actuator.Stiffness, Actuator.Damping, Actuator.EffortLimit, TorqueScale);
	Constraint.SetAngularDriveParams(Gains.StiffnessGT, Gains.DampingGT, Gains.MaxTorqueGT);
	Constraint.SetAngularDriveAccelerationMode(false);
}
