#include "UERLBoundRobotBatch.h"

#include "Chaos/KinematicTargets.h"
#include "Chaos/RigidParticles.h"
#include "Chaos/UERLChaosSlotRegistry.h"
#include "Chaos/UERLGroundQuery.h"
#include "Components/PrimitiveComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/World.h"
#include "PBDRigidsSolver.h"
#include "PhysicalMaterials/PhysicalMaterial.h"
#include "Physics/Experimental/PhysInterface_Chaos.h"
#include "Physics/Experimental/PhysScene_Chaos.h"
#include "PhysicsEngine/BodyInstance.h"
#include "PhysicsProxy/SingleParticlePhysicsProxy.h"
#include "UERLGenericRobotKinematics.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/WeakObjectPtr.h"

namespace
{
	bool ValidateLiveSlotIndices(
		TConstArrayView<int32> SlotIndices,
		const TArray<FUERLChaosSlotCache>& Slots,
		const TCHAR* Context,
		FString& OutError)
	{
		for (const int32 SlotIdx : SlotIndices)
		{
			if (!Slots.IsValidIndex(SlotIdx) || !Slots[SlotIdx].Component.IsValid())
			{
				OutError = FString::Printf(TEXT("Chaos batch %s invalid SlotIndex %d"), Context, SlotIdx);
				return false;
			}
		}
		return true;
	}

	bool ValidateFrictionValues(
		TConstArrayView<float> StaticFrictions,
		TConstArrayView<float> DynamicFrictions,
		TConstArrayView<float> Restitutions,
		FString& OutError)
	{
		for (int32 Row = 0; Row < StaticFrictions.Num(); ++Row)
		{
			const bool bRestitutionBad = !Restitutions.IsEmpty()
				&& (!FMath::IsFinite(Restitutions[Row]) || Restitutions[Row] < 0.0f);
			if (!FMath::IsFinite(StaticFrictions[Row]) || StaticFrictions[Row] < 0.0f
				|| !FMath::IsFinite(DynamicFrictions[Row]) || DynamicFrictions[Row] < 0.0f
				|| bRestitutionBad)
			{
				OutError = TEXT("Chaos batch SetSlotFriction requires finite non-negative material values");
				return false;
			}
		}
		return true;
	}

	bool ValidateResetEntry(
		const FUERLSlotResetEntry& Entry,
		const FUERLChaosSlotRegistry& Registry,
		int32 BodiesPerSlot,
		int32 ActuatorsPerSlot,
		TBitArray<TInlineAllocator<16>>& SeenSlots,
		FString& OutError)
	{
		const TArray<FUERLChaosSlotCache>& Slots = Registry.Slots();
		if (!Slots.IsValidIndex(Entry.SlotIndex))
		{
			OutError = FString::Printf(TEXT("Chaos batch ResetSlots invalid SlotIndex %d"), Entry.SlotIndex);
			return false;
		}
		if (SeenSlots[Entry.SlotIndex])
		{
			OutError = FString::Printf(TEXT("Chaos batch ResetSlots duplicate SlotIndex %d"), Entry.SlotIndex);
			return false;
		}
		SeenSlots[Entry.SlotIndex] = true;
		if (!Registry.ValidateSlotBinding(Entry.SlotIndex, TEXT("ResetSlots"), OutError))
		{
			return false;
		}
		const FUERLChaosSlotCache& Slot = Slots[Entry.SlotIndex];
		if (Entry.bUpdateSlotFrame
			&& (Entry.SlotFrame.OriginCm.ContainsNaN() || Entry.SlotFrame.GroundRotation.ContainsNaN()))
		{
			OutError = FString::Printf(TEXT("Chaos batch ResetSlots non-finite SlotFrame for Slot %d"), Entry.SlotIndex);
			return false;
		}
		if (Entry.bResetOwnerTransform)
		{
			if (!Slot.Owner.IsValid())
			{
				OutError = FString::Printf(TEXT("Chaos batch ResetSlots missing Owner for Slot %d"), Entry.SlotIndex);
				return false;
			}
			if (Entry.TargetOwnerWorld.ContainsNaN())
			{
				OutError = FString::Printf(TEXT("Chaos batch ResetSlots non-finite TargetOwnerWorld for Slot %d"), Entry.SlotIndex);
				return false;
			}
		}
		if (Entry.bResetComponentTransform && Entry.TargetComponentWorld.ContainsNaN())
		{
			OutError = FString::Printf(TEXT("Chaos batch ResetSlots non-finite TargetComponentWorld for Slot %d"), Entry.SlotIndex);
			return false;
		}
		const bool bHasBodyOverride = !Entry.BodyWorldTransforms.IsEmpty()
			|| !Entry.BodyLinVelMeters.IsEmpty()
			|| !Entry.BodyAngVelRad.IsEmpty();
		if (bHasBodyOverride)
		{
			if (Entry.BodyWorldTransforms.Num() != BodiesPerSlot
				|| Entry.BodyLinVelMeters.Num() != BodiesPerSlot
				|| Entry.BodyAngVelRad.Num() != BodiesPerSlot)
			{
				OutError = FString::Printf(
					TEXT("Chaos batch ResetSlots body array count mismatch for Slot %d"), Entry.SlotIndex);
				return false;
			}
			for (int32 BodyIdx = 0; BodyIdx < BodiesPerSlot; ++BodyIdx)
			{
				if (Entry.BodyWorldTransforms[BodyIdx].ContainsNaN()
					|| Entry.BodyLinVelMeters[BodyIdx].ContainsNaN()
					|| Entry.BodyAngVelRad[BodyIdx].ContainsNaN())
				{
					OutError = FString::Printf(
						TEXT("Chaos batch ResetSlots non-finite body override for Slot %d body %d"),
						Entry.SlotIndex, BodyIdx);
					return false;
				}
			}
		}
		if (!Entry.InitialActuatorTargets.IsEmpty())
		{
			if (Entry.InitialActuatorTargets.Num() != ActuatorsPerSlot)
			{
				OutError = FString::Printf(
					TEXT("Chaos batch ResetSlots InitialActuatorTargets count mismatch for Slot %d"), Entry.SlotIndex);
				return false;
			}
			for (int32 Idx = 0; Idx < ActuatorsPerSlot; ++Idx)
			{
				if (!FMath::IsFinite(Entry.InitialActuatorTargets[Idx]))
				{
					OutError = FString::Printf(
						TEXT("Chaos batch ResetSlots non-finite InitialActuatorTargets[%d] for Slot %d"),
						Idx, Entry.SlotIndex);
					return false;
				}
			}
		}
		return true;
	}

	void ApplySlotBodyResets_AssumesLocked(
		const FUERLSlotResetEntry& Entry,
		FUERLChaosSlotCache& Slot,
		int32 BodiesPerSlot)
	{
		for (int32 BodyIdx = 0; BodyIdx < BodiesPerSlot; ++BodyIdx)
		{
			FBodyInstance* Body = Slot.BodyInstances[BodyIdx];
			FPhysicsActorHandle Handle = Body ? Body->GetPhysicsActorHandle() : nullptr;
			if (!Handle)
			{
				continue;
			}
			auto& Particle = Handle->GetGameThreadAPI();
			Particle.ClearForces();
			Particle.ClearTorques();
			if (Particle.ObjectState() == Chaos::EObjectStateType::Kinematic)
			{
				Particle.SetKinematicTarget(Chaos::FKinematicTarget());
			}
			FPhysicsInterface::SetGlobalPose_AssumesLocked(Handle, Entry.BodyWorldTransforms[BodyIdx], false);
			FPhysicsInterface::SetLinearVelocity_AssumesLocked(
				Handle, Entry.BodyLinVelMeters[BodyIdx] * UERLPhysicsUnits::MetersToCm, true);
			FPhysicsInterface::SetAngularVelocity_AssumesLocked(Handle, Entry.BodyAngVelRad[BodyIdx], true);
			FPhysicsInterface::WakeUp_AssumesLocked(Handle);
		}
	}

	bool ReadChaosBatchState(
		const UWorld& World,
		const FUERLChaosSlotRegistry& Registry,
		TConstArrayView<int32> SlotIndices,
		FUERLPhysicsState& OutState,
		FString& OutError)
	{
		if (!Registry.IsBound())
		{
			OutError = TEXT("Chaos batch CaptureState called before Bind");
			return false;
		}
		const FUERLCompiledRobotModel& Model = Registry.Model();
		const TArray<FUERLChaosSlotCache>& Slots = Registry.Slots();
		if (!ValidateLiveSlotIndices(SlotIndices, Slots, TEXT("CaptureState"), OutError))
		{
			return false;
		}

		FPhysScene* Scene = World.GetPhysicsScene();
		if (!Scene || !Scene->GetSolver())
		{
			OutError = TEXT("Chaos batch CaptureState has no active physics scene or solver");
			return false;
		}
		for (const int32 SlotIdx : SlotIndices)
		{
			if (!Registry.ValidateSlotBinding(SlotIdx, TEXT("CaptureState"), OutError))
			{
				return false;
			}
		}

		OutState.Resize(Model.NumSlots, Model.BodiesPerSlot, Model.JointsPerSlot);

		FPhysicsCommand::ExecuteRead(Scene, [&]()
		{
			if (Chaos::FPhysicsSolver* Solver = Scene->GetSolver())
			{
				OutState.SolverFrame = Solver->GetCurrentFrame();
				OutState.SolverTimeSeconds = static_cast<double>(Solver->GetSolverTime());
				OutState.LastStepDtSeconds = static_cast<double>(Solver->GetLastDt());
			}

			TArray<FTransform, TInlineAllocator<32>> RawBodyTransforms;
			RawBodyTransforms.SetNum(Model.BodiesPerSlot);

			for (const int32 SlotIdx : SlotIndices)
			{
				const FUERLChaosSlotCache& Slot = Slots[SlotIdx];
				bool bRootValid = true;
				for (int32 BodyIdx = 0; BodyIdx < Model.BodiesPerSlot; ++BodyIdx)
				{
					FBodyInstance* Body = Slot.BodyInstances[BodyIdx];
					if (!Body)
					{
						RawBodyTransforms[BodyIdx] = FTransform::Identity;
						continue;
					}
					const FTransform RawTM = Body->GetUnrealWorldTransform_AssumesLocked(true, true);
					RawBodyTransforms[BodyIdx] = RawTM;

					FTransform ObservedTM = RawTM;
					if (BodyIdx == Model.RootBodyIndex)
					{
						bRootValid = !RawTM.ContainsNaN();
						if (Model.SlotRootCanonicalTransform.IsValidIndex(SlotIdx))
						{
							ObservedTM = RecoverGenericRobotRootWorld(Model.SlotRootCanonicalTransform[SlotIdx], RawTM);
						}
					}
					const int32 Offset = OutState.BodyOffset(SlotIdx, BodyIdx);
					OutState.BodyPosMeters[Offset] = ObservedTM.GetLocation() * UERLPhysicsUnits::CmToMeters;
					OutState.BodyRot[Offset] = ObservedTM.GetRotation();
					OutState.BodyLinVelMeters[Offset] = Body->GetUnrealWorldVelocity_AssumesLocked() * UERLPhysicsUnits::CmToMeters;
					OutState.BodyAngVelRad[Offset] = Body->GetUnrealWorldAngularVelocityInRadians_AssumesLocked();
				}
				OutState.RootTransformValid[SlotIdx] = bRootValid ? 1 : 0;
				OutState.SlotUpdatedFrame[SlotIdx] = OutState.SolverFrame;

				for (int32 JointIdx = 0; JointIdx < Model.JointsPerSlot; ++JointIdx)
				{
					const FUERLJointTopology& Joint = Model.Topology.Joints[JointIdx];
					const int32 ChildIdx = Joint.ChildBodyIndex;
					const int32 ParentIdx = Joint.ParentBodyIndex;
					if (!Slot.BodyInstances.IsValidIndex(ChildIdx) || !Slot.BodyInstances.IsValidIndex(ParentIdx)
						|| !Slot.BodyInstances[ChildIdx] || !Slot.BodyInstances[ParentIdx])
					{
						continue;
					}
					const FTransform ChildFrame = ComposeGenericConstraintFrameWorld(
						Model.JointChildRefFrame[JointIdx], RawBodyTransforms[ChildIdx]);
					const FTransform ParentFrame = ComposeGenericConstraintFrameWorld(
						Model.JointParentRefFrame[JointIdx], RawBodyTransforms[ParentIdx]);
					const EUERLJointCoordinate Coord = Joint.Coordinate;
					const FVector AxisWorld = ChildFrame.TransformVectorNoScale(
						GenericJointCoordinateAxis(Coord)).GetSafeNormal();
					const int32 JOffset = OutState.JointOffset(SlotIdx, JointIdx);
					OutState.JointPos[JOffset] = static_cast<float>(
						MeasureGenericJointPosition(ChildFrame, ParentFrame, Coord));
					if (AxisWorld.IsNearlyZero())
					{
						OutState.JointVel[JOffset] = 0.0f;
						continue;
					}
					if (!IsGenericAngularCoordinate(Coord))
					{
						const FVector RelVel = Slot.BodyInstances[ChildIdx]->GetUnrealWorldVelocityAtPoint_AssumesLocked(
								ChildFrame.GetLocation())
							- Slot.BodyInstances[ParentIdx]->GetUnrealWorldVelocityAtPoint_AssumesLocked(
								ParentFrame.GetLocation());
						OutState.JointVel[JOffset] = static_cast<float>(FVector::DotProduct(RelVel, AxisWorld) * UERLPhysicsUnits::CmToMeters);
					}
					else
					{
						const int32 ChildOffset = OutState.BodyOffset(SlotIdx, ChildIdx);
						const int32 ParentOffset = OutState.BodyOffset(SlotIdx, ParentIdx);
						const FVector RelAngVel = OutState.BodyAngVelRad[ChildOffset] - OutState.BodyAngVelRad[ParentOffset];
						OutState.JointVel[JOffset] = static_cast<float>(FVector::DotProduct(RelAngVel, AxisWorld));
					}
				}
			}
		});

		OutError.Reset();
		return true;
	}

	bool ResolveRequestedSlots(
		TConstArrayView<int32> DirtySlotIndices,
		int32 NumSlots,
		const TCHAR* Context,
		TArray<int32, TInlineAllocator<64>>& OutSlotList,
		FString& OutError)
	{
		OutSlotList.Reset();
		if (DirtySlotIndices.IsEmpty())
		{
			OutSlotList.Reserve(NumSlots);
			for (int32 Idx = 0; Idx < NumSlots; ++Idx)
			{
				OutSlotList.Add(Idx);
			}
			return true;
		}
		for (const int32 SlotIdx : DirtySlotIndices)
		{
			if (SlotIdx < 0 || SlotIdx >= NumSlots)
			{
				OutError = FString::Printf(TEXT("Chaos batch %s invalid SlotIndex %d"), Context, SlotIdx);
				return false;
			}
		}
		OutSlotList.Append(DirtySlotIndices.GetData(), DirtySlotIndices.Num());
		return true;
	}
}

class FUERLBoundRobotBatch::FImpl final
{
public:
	explicit FImpl(UWorld* InWorld)
		: BoundWorld(InWorld)
	{
	}

	~FImpl()
	{
		Registry.Unbind();
	}

	TWeakObjectPtr<UWorld> BoundWorld;
	FUERLChaosSlotRegistry Registry;
	FUERLPhysicsFrame PublishedFrame;
	int32 LastResetSolverFrame = INDEX_NONE;
};

FUERLBoundRobotBatch::FUERLBoundRobotBatch(UWorld* InWorld)
	: Impl(MakeUnique<FImpl>(InWorld))
{
}

FUERLBoundRobotBatch::~FUERLBoundRobotBatch() = default;
FUERLBoundRobotBatch::FUERLBoundRobotBatch(FUERLBoundRobotBatch&&) noexcept = default;
FUERLBoundRobotBatch& FUERLBoundRobotBatch::operator=(FUERLBoundRobotBatch&&) noexcept = default;

bool FUERLBoundRobotBatch::Bind(
	UWorld& World,
	const FUERLCompiledRobotModel& Model,
	TConstArrayView<FUERLSlotRuntimeBinding> Bindings,
	FString& OutError)
{
	Impl->PublishedFrame.Reset();
	Impl->LastResetSolverFrame = INDEX_NONE;
	Impl->BoundWorld = &World;
	if (!Impl->Registry.Bind(World, Model, Bindings, OutError))
	{
		return false;
	}
	Impl->PublishedFrame.Resize(Model.NumSlots, Model.BodiesPerSlot, Model.JointsPerSlot);
	Impl->PublishedFrame.Kind = EUERLPhysicsFrameKind::None;
	return true;
}

void FUERLBoundRobotBatch::Unbind()
{
	if (!Impl)
	{
		return;
	}
	Impl->Registry.Unbind();
	Impl->PublishedFrame.Reset();
	Impl->LastResetSolverFrame = INDEX_NONE;
}

bool FUERLBoundRobotBatch::IsBound() const
{
	return Impl && Impl->Registry.IsBound();
}

bool FUERLBoundRobotBatch::IsLiveBindingValid() const
{
	return Impl && Impl->Registry.AreSlotBindingsValid();
}

bool FUERLBoundRobotBatch::UpdateModel(
	EUERLPhysicsModelFlags Flags,
	const FUERLCompiledRobotModel& Model,
	FString& OutError)
{
	UWorld* World = Impl ? Impl->BoundWorld.Get() : nullptr;
	if (!World)
	{
		OutError = TEXT("Chaos batch has no valid UWorld");
		return false;
	}
	return Impl->Registry.ApplyModelUpdate(*World, Flags, Model, OutError);
}

bool FUERLBoundRobotBatch::WriteTargets(
	TConstArrayView<float> FlatTargets,
	TConstArrayView<int32> DirtySlotIndices,
	FString& OutError)
{
	if (!Impl || !Impl->Registry.IsBound())
	{
		OutError = TEXT("Chaos batch WriteTargets called before Bind");
		return false;
	}
	const int32 NumSlots = Impl->Registry.Slots().Num();
	const int32 TargetsPerSlot = Impl->Registry.Model().Actuators.Num();
	if (TargetsPerSlot <= 0 || FlatTargets.Num() != NumSlots * TargetsPerSlot)
	{
		OutError = TEXT("Chaos batch WriteTargets target buffer size mismatch");
		return false;
	}

	TArray<int32, TInlineAllocator<64>> SlotList;
	if (!ResolveRequestedSlots(DirtySlotIndices, NumSlots, TEXT("WriteTargets"), SlotList, OutError))
	{
		return false;
	}
	for (const int32 SlotIdx : SlotList)
	{
		if (!Impl->Registry.ValidateSlotBinding(SlotIdx, TEXT("WriteTargets"), OutError))
		{
			Impl->Registry.Slots()[SlotIdx].bBindingInvalidated = true;
			Impl->Registry.SimCallback().InvalidateSlots({ SlotIdx });
			return false;
		}
	}

	TArray<float>& Dst = Impl->Registry.FlatTargets();
	Dst.SetNumUninitialized(NumSlots * TargetsPerSlot);
	if (DirtySlotIndices.IsEmpty())
	{
		FMemory::Memcpy(
			Dst.GetData(),
			FlatTargets.GetData(),
			static_cast<SIZE_T>(FlatTargets.Num()) * sizeof(float));
	}
	else
	{
		for (const int32 SlotIdx : SlotList)
		{
			FMemory::Memcpy(
				Dst.GetData() + SlotIdx * TargetsPerSlot,
				FlatTargets.GetData() + SlotIdx * TargetsPerSlot,
				static_cast<SIZE_T>(TargetsPerSlot) * sizeof(float));
		}
	}

	Impl->Registry.SimCallback().PublishTargets(Dst);
	OutError.Reset();
	return true;
}

bool FUERLBoundRobotBatch::SetTorqueScales(
	TConstArrayView<float> SlotTorqueScales,
	TConstArrayView<int32> DirtySlotIndices,
	FString& OutError)
{
	if (!Impl || !Impl->Registry.IsBound())
	{
		OutError = TEXT("Chaos batch SetTorqueScales called before Bind");
		return false;
	}
	const int32 NumSlots = Impl->Registry.Slots().Num();
	if (SlotTorqueScales.Num() != NumSlots)
	{
		OutError = TEXT("Chaos batch SetTorqueScales length mismatch");
		return false;
	}

	TArray<int32, TInlineAllocator<64>> SlotList;
	if (!ResolveRequestedSlots(DirtySlotIndices, NumSlots, TEXT("SetTorqueScales"), SlotList, OutError))
	{
		return false;
	}
	for (const int32 SlotIdx : SlotList)
	{
		if (!FMath::IsFinite(SlotTorqueScales[SlotIdx]))
		{
			OutError = FString::Printf(TEXT("Chaos batch SetTorqueScales non-finite value at Slot %d"), SlotIdx);
			return false;
		}
		if (!Impl->Registry.ValidateSlotBinding(SlotIdx, TEXT("SetTorqueScales"), OutError))
		{
			Impl->Registry.Slots()[SlotIdx].bBindingInvalidated = true;
			Impl->Registry.SimCallback().InvalidateSlots({ SlotIdx });
			return false;
		}
	}

	TArray<float>& Dst = Impl->Registry.FlatTorqueScales();
	if (Dst.Num() != NumSlots)
	{
		Dst.Init(1.0f, NumSlots);
	}
	bool bAnyChanged = false;
	for (const int32 SlotIdx : SlotList)
	{
		const float Clamped = FMath::Clamp(SlotTorqueScales[SlotIdx], 0.0f, 2.0f);
		if (!FMath::IsNearlyEqual(Dst[SlotIdx], Clamped, 1.0e-5f))
		{
			Dst[SlotIdx] = Clamped;
			bAnyChanged = true;
		}
	}
	if (bAnyChanged)
	{
		Impl->Registry.SimCallback().PublishTorqueScales(Dst);
	}
	OutError.Reset();
	return true;
}

bool FUERLBoundRobotBatch::ApplyRootDeltaVelocity(
	TConstArrayView<int32> SlotIndices,
	TConstArrayView<FVector> WorldVelocityDeltasMetersPerSec,
	FString& OutError)
{
	if (!Impl || !Impl->Registry.IsBound())
	{
		OutError = TEXT("Chaos batch ApplyRootDeltaVelocity called before Bind");
		return false;
	}
	if (SlotIndices.Num() != WorldVelocityDeltasMetersPerSec.Num())
	{
		OutError = TEXT("Chaos batch ApplyRootDeltaVelocity array lengths do not match");
		return false;
	}
	const FUERLCompiledRobotModel& Model = Impl->Registry.Model();
	if (!Model.Topology.BodyMotionTypes.IsValidIndex(Model.RootBodyIndex)
		|| Model.Topology.BodyMotionTypes[Model.RootBodyIndex] != EUERLBodyMotionType::Simulated)
	{
		OutError = TEXT("Chaos batch ApplyRootDeltaVelocity requires a simulated root body");
		return false;
	}
	for (const int32 SlotIdx : SlotIndices)
	{
		if (!Impl->Registry.ValidateSlotBinding(SlotIdx, TEXT("ApplyRootDeltaVelocity"), OutError))
		{
			return false;
		}
	}
	TArray<FUERLChaosSlotCache>& Slots = Impl->Registry.Slots();
	const FName RootBodyName = Model.BodyNames[Model.RootBodyIndex];
	for (int32 Row = 0; Row < SlotIndices.Num(); ++Row)
	{
		const FVector DeltaCm = WorldVelocityDeltasMetersPerSec[Row] * UERLPhysicsUnits::MetersToCm;
		Slots[SlotIndices[Row]].Component->AddImpulse(DeltaCm, RootBodyName, true);
	}
	OutError.Reset();
	return true;
}

bool FUERLBoundRobotBatch::SetSlotFriction(
	TConstArrayView<int32> SlotIndices,
	TConstArrayView<float> StaticFrictions,
	TConstArrayView<float> DynamicFrictions,
	FString& OutError,
	TConstArrayView<float> Restitutions)
{
	if (!Impl || !Impl->Registry.IsBound())
	{
		OutError = TEXT("Chaos batch SetSlotFriction called before Bind");
		return false;
	}
	if (SlotIndices.Num() != StaticFrictions.Num()
		|| SlotIndices.Num() != DynamicFrictions.Num()
		|| (!Restitutions.IsEmpty() && Restitutions.Num() != SlotIndices.Num()))
	{
		OutError = TEXT("Chaos batch SetSlotFriction array lengths do not match");
		return false;
	}
	TArray<FUERLChaosSlotCache>& Slots = Impl->Registry.Slots();
	if (!ValidateLiveSlotIndices(SlotIndices, Slots, TEXT("SetSlotFriction"), OutError)
		|| !ValidateFrictionValues(StaticFrictions, DynamicFrictions, Restitutions, OutError))
	{
		return false;
	}
	for (const int32 SlotIdx : SlotIndices)
	{
		if (!Impl->Registry.ValidateSlotBinding(SlotIdx, TEXT("SetSlotFriction"), OutError))
		{
			return false;
		}
	}
	const FUERLCompiledRobotModel& Model = Impl->Registry.Model();
	for (int32 Row = 0; Row < SlotIndices.Num(); ++Row)
	{
		FUERLChaosSlotCache& Slot = Slots[SlotIndices[Row]];
		USkeletalMeshComponent* Comp = Slot.Component.Get();
		if (!Slot.FrictionMaterial.IsValid())
		{
			const FBodyInstance* RootBody = Slot.BodyInstances.IsValidIndex(Model.RootBodyIndex)
				? Slot.BodyInstances[Model.RootBodyIndex] : nullptr;
			Slot.FrictionMaterial.Reset(NewObject<UPhysicalMaterial>(
				Comp,
				NAME_None,
				RF_Transient,
				RootBody ? RootBody->GetSimplePhysicalMaterial() : nullptr));
		}
		UPhysicalMaterial* Material = Slot.FrictionMaterial.Get();
		Material->StaticFriction = StaticFrictions[Row];
		Material->Friction = DynamicFrictions[Row];
		if (!Restitutions.IsEmpty())
		{
			Material->Restitution = FMath::Clamp(Restitutions[Row], 0.0f, 1.0f);
		}
		Material->FrictionCombineMode = EFrictionCombineMode::Multiply;
		Material->bOverrideFrictionCombineMode = true;
		Comp->SetPhysMaterialOverride(Material);
	}
	OutError.Reset();
	return true;
}

bool FUERLBoundRobotBatch::ResetSlots(
	const FUERLSlotResetBatch& Batch,
	FString& OutError)
{
	UWorld* World = Impl ? Impl->BoundWorld.Get() : nullptr;
	if (!World)
	{
		OutError = TEXT("Chaos batch has no valid UWorld");
		return false;
	}
	if (!Impl->Registry.IsBound())
	{
		OutError = TEXT("Chaos batch ResetSlots called before Bind");
		return false;
	}
	FPhysScene* Scene = World->GetPhysicsScene();
	Chaos::FPhysicsSolver* Solver = Scene ? Scene->GetSolver() : nullptr;
	if (!Scene || !Solver)
	{
		OutError = TEXT("Chaos batch ResetSlots has no active physics scene or solver");
		return false;
	}
	const FUERLCompiledRobotModel& Model = Impl->Registry.Model();
	TArray<FUERLChaosSlotCache>& Slots = Impl->Registry.Slots();
	const int32 TargetsPerSlot = Model.Actuators.Num();

	TBitArray<TInlineAllocator<16>> SeenSlots(false, Slots.Num());
	for (const FUERLSlotResetEntry& Entry : Batch.Entries)
	{
		if (!ValidateResetEntry(Entry, Impl->Registry, Model.BodiesPerSlot, TargetsPerSlot, SeenSlots, OutError))
		{
			return false;
		}
	}

	TArray<int32, TInlineAllocator<64>> ResetSlotIndices;
	ResetSlotIndices.Reserve(Batch.Entries.Num());
	bool bAnyTargetsUpdated = false;
	bool bAnyBodyOverride = false;
	TArray<float>& FlatTargets = Impl->Registry.FlatTargets();

	for (const FUERLSlotResetEntry& Entry : Batch.Entries)
	{
		ResetSlotIndices.Add(Entry.SlotIndex);
		FUERLChaosSlotCache& Slot = Slots[Entry.SlotIndex];
		if (Entry.bUpdateSlotFrame)
		{
			Slot.Frame = Entry.SlotFrame;
		}
		if (Entry.bResetOwnerTransform)
		{
			if (AActor* Owner = Slot.Owner.Get())
			{
				Owner->SetActorLocationAndRotation(
					Entry.TargetOwnerWorld.GetLocation(),
					Entry.TargetOwnerWorld.GetRotation().Rotator(),
					false,
					nullptr,
					ETeleportType::TeleportPhysics);
			}
		}
		if (Entry.bResetComponentTransform)
		{
			if (USkeletalMeshComponent* Comp = Slot.Component.Get())
			{
				Comp->SetWorldLocationAndRotation(
					Entry.TargetComponentWorld.GetLocation(),
					Entry.TargetComponentWorld.GetRotation().Rotator(),
					false,
					nullptr,
					ETeleportType::TeleportPhysics);
			}
		}
		bAnyBodyOverride |= !Entry.BodyWorldTransforms.IsEmpty();
		if (!Entry.InitialActuatorTargets.IsEmpty()
			&& TargetsPerSlot > 0
			&& FlatTargets.Num() >= (Entry.SlotIndex + 1) * TargetsPerSlot)
		{
			FMemory::Memcpy(
				FlatTargets.GetData() + Entry.SlotIndex * TargetsPerSlot,
				Entry.InitialActuatorTargets.GetData(),
				static_cast<SIZE_T>(TargetsPerSlot) * sizeof(float));
			bAnyTargetsUpdated = true;
		}
		Impl->PublishedFrame.Contacts.ClearSlot(Entry.SlotIndex);
		if (Impl->PublishedFrame.State.SlotUpdatedFrame.IsValidIndex(Entry.SlotIndex))
		{
			Impl->PublishedFrame.State.SlotUpdatedFrame[Entry.SlotIndex] = -1;
		}
	}

	if (bAnyBodyOverride)
	{
		FPhysicsCommand::ExecuteWrite(Scene, [&]()
		{
			for (const FUERLSlotResetEntry& Entry : Batch.Entries)
			{
				if (!Entry.BodyWorldTransforms.IsEmpty())
				{
					ApplySlotBodyResets_AssumesLocked(Entry, Slots[Entry.SlotIndex], Model.BodiesPerSlot);
				}
			}
		});
	}

	Impl->Registry.SimCallback().MarkSlotsReset(ResetSlotIndices, Slots);
	if (bAnyTargetsUpdated)
	{
		Impl->Registry.SimCallback().PublishTargets(FlatTargets);
	}
	Impl->LastResetSolverFrame = Solver->GetCurrentFrame();
	Impl->PublishedFrame.Kind = EUERLPhysicsFrameKind::Reset;

	OutError.Reset();
	return true;
}

bool FUERLBoundRobotBatch::CaptureState(
	TConstArrayView<int32> SlotIndices,
	FString& OutError)
{
	const UWorld* World = Impl ? Impl->BoundWorld.Get() : nullptr;
	if (!World)
	{
		OutError = TEXT("Chaos batch has no valid UWorld");
		return false;
	}
	if (!ReadChaosBatchState(*World, Impl->Registry, SlotIndices, Impl->PublishedFrame.State, OutError))
	{
		return false;
	}
	Impl->Registry.SimCallback().ReadLatestJointTorques(SlotIndices, Impl->PublishedFrame.State.JointAppliedTorque);
	if (Impl->PublishedFrame.Kind != EUERLPhysicsFrameKind::Reset
		|| Impl->PublishedFrame.State.SolverFrame != Impl->LastResetSolverFrame)
	{
		Impl->LastResetSolverFrame = INDEX_NONE;
		Impl->PublishedFrame.Kind = EUERLPhysicsFrameKind::Solved;
	}
	return true;
}

bool FUERLBoundRobotBatch::SampleContacts(
	TConstArrayView<int32> SlotIndices,
	double SolverStepSeconds,
	FString& OutError)
{
	if (!Impl || !Impl->BoundWorld.IsValid())
	{
		OutError = TEXT("Chaos batch has no valid UWorld");
		return false;
	}
	if (!Impl->Registry.IsBound())
	{
		OutError = TEXT("Chaos batch SampleContacts called before Bind");
		return false;
	}
	if (!Impl->Registry.SimCallback().ConsumeContacts(
		SlotIndices, SolverStepSeconds, Impl->Registry.Slots(), Impl->PublishedFrame.Contacts, OutError))
	{
		return false;
	}
	Impl->LastResetSolverFrame = INDEX_NONE;
	Impl->PublishedFrame.Kind = EUERLPhysicsFrameKind::Solved;
	return true;
}

void FUERLBoundRobotBatch::ClearContacts()
{
	if (Impl)
	{
		Impl->PublishedFrame.Contacts.ClearStep();
	}
}

const FUERLPhysicsFrame& FUERLBoundRobotBatch::LatestFrame() const
{
	if (Impl)
	{
		return Impl->PublishedFrame;
	}
	static const FUERLPhysicsFrame EmptyFrame;
	return EmptyFrame;
}

bool FUERLBoundRobotBatch::QueryBatchTerrain(
	const FUERLTerrainQueryBatchRequest& Request,
	FUERLTerrainQueryBatchResult& OutResult,
	FString& OutError) const
{
	UWorld* World = Impl ? Impl->BoundWorld.Get() : nullptr;
	if (!World)
	{
		OutError = TEXT("Chaos batch has no valid UWorld");
		return false;
	}
	return ExecuteChaosTerrainQuery(*World, Impl->Registry, Request, OutResult, OutError);
}

bool FUERLBoundRobotBatch::ReadStepClock(
	FUERLSolverClockSnapshot& OutClock,
	FString& OutError) const
{
	if (Impl && Impl->Registry.SimCallback().ReadCompletedClock(OutClock))
	{
		OutError.Reset();
		return true;
	}
	const UWorld* World = Impl ? Impl->BoundWorld.Get() : nullptr;
	if (!World)
	{
		OutClock = FUERLSolverClockSnapshot();
		OutError = TEXT("Chaos batch has no valid UWorld");
		return false;
	}
	return ReadUERLSolverClock(*World, OutClock, OutError);
}

void NeutralizeUERLGroundFriction(UPrimitiveComponent& Ground)
{
	FBodyInstance* BodyInstance = Ground.GetBodyInstance();
	UPhysicalMaterial* Current = BodyInstance ? BodyInstance->GetSimplePhysicalMaterial() : nullptr;
	if (Current && Current->Friction == 1.0f && Current->StaticFriction == 1.0f
		&& Current->FrictionCombineMode == EFrictionCombineMode::Multiply)
	{
		return;
	}
	UPhysicalMaterial* Neutral = NewObject<UPhysicalMaterial>(&Ground, NAME_None, RF_Transient, Current);
	Neutral->Friction = 1.0f;
	Neutral->StaticFriction = 1.0f;
	Neutral->FrictionCombineMode = EFrictionCombineMode::Multiply;
	Neutral->bOverrideFrictionCombineMode = true;
	Ground.SetPhysMaterialOverride(Neutral);
}

bool IsUERLValidPhysicsPrimitive(const UPrimitiveComponent* Component)
{
	const FBodyInstance* BodyInstance = Component ? Component->GetBodyInstance() : nullptr;
	return BodyInstance != nullptr && BodyInstance->IsValidBodyInstance();
}
