#include "UERLPhysicsBackend.h"

#include "Chaos/UERLChaosSlotRegistry.h"
#include "Chaos/UERLGroundQuery.h"
#include "Components/PrimitiveComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/World.h"
#include "PBDRigidsSolver.h"
#include "PhysicalMaterials/PhysicalMaterial.h"
#include "Physics/Experimental/PhysScene_Chaos.h"
#include "Chaos/KinematicTargets.h"
#include "Chaos/RigidParticles.h"
#include "Physics/Experimental/PhysInterface_Chaos.h"
#include "PhysicsProxy/SingleParticlePhysicsProxy.h"
#include "UERLGenericRobotKinematics.h"
#include "PhysicsEngine/BodyInstance.h"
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
				OutError = FString::Printf(TEXT("Chaos backend %s invalid SlotIndex %d"), Context, SlotIdx);
				return false;
			}
		}
		return true;
	}

	bool ClearResetSlotControlCaches(FUERLChaosSlotCache& Slot)
	{
		const bool bHadPending = !Slot.CachedVelocityTargets.IsEmpty()
			|| !Slot.CachedFeedforwardEfforts.IsEmpty()
			|| !Slot.CachedBodyForcesN.IsEmpty()
			|| !Slot.CachedBodyTorquesNm.IsEmpty();
		Slot.CachedVelocityTargets.Reset();
		Slot.CachedFeedforwardEfforts.Reset();
		Slot.CachedBodyForcesN.Reset();
		Slot.CachedBodyTorquesNm.Reset();
		return bHadPending;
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
				OutError = TEXT("Chaos backend SetSlotFriction requires finite non-negative material values");
				return false;
			}
		}
		return true;
	}

	bool ValidateSlotBodyHandles(
		const FUERLChaosSlotCache& Slot,
		int32 SlotIdx,
		int32 BodiesPerSlot,
		const TCHAR* Context,
		FString& OutError)
	{
		if (!Slot.Component.IsValid() || !Slot.Component->IsPhysicsStateCreated())
		{
			OutError = FString::Printf(
				TEXT("Chaos backend %s Slot %d has no active physics state"), Context, SlotIdx);
			return false;
		}
		if (Slot.BodyInstances.Num() != BodiesPerSlot)
		{
			OutError = FString::Printf(
				TEXT("Chaos backend %s Slot %d body count mismatch (%d vs %d)"),
				Context, SlotIdx, Slot.BodyInstances.Num(), BodiesPerSlot);
			return false;
		}
		for (int32 BodyIdx = 0; BodyIdx < BodiesPerSlot; ++BodyIdx)
		{
			FBodyInstance* Body = Slot.BodyInstances[BodyIdx];
			if (!Body || !Body->GetPhysicsActorHandle())
			{
				OutError = FString::Printf(
					TEXT("Chaos backend %s Slot %d body %d has no valid physics handle"),
					Context, SlotIdx, BodyIdx);
				return false;
			}
		}
		return true;
	}

	bool ValidateResetEntry(
		const FUERLSlotResetEntry& Entry,
		const TArray<FUERLChaosSlotCache>& Slots,
		int32 BodiesPerSlot,
		int32 ActuatorsPerSlot,
		TBitArray<TInlineAllocator<16>>& SeenSlots,
		FString& OutError)
	{
		if (!Slots.IsValidIndex(Entry.SlotIndex))
		{
			OutError = FString::Printf(TEXT("Chaos backend ResetSlots invalid SlotIndex %d"), Entry.SlotIndex);
			return false;
		}
		if (SeenSlots[Entry.SlotIndex])
		{
			OutError = FString::Printf(TEXT("Chaos backend ResetSlots duplicate SlotIndex %d"), Entry.SlotIndex);
			return false;
		}
		SeenSlots[Entry.SlotIndex] = true;
		const FUERLChaosSlotCache& Slot = Slots[Entry.SlotIndex];
		if (!ValidateSlotBodyHandles(Slot, Entry.SlotIndex, BodiesPerSlot, TEXT("ResetSlots"), OutError))
		{
			return false;
		}
		if (Entry.bUpdateSlotFrame
			&& (Entry.SlotFrame.OriginCm.ContainsNaN() || Entry.SlotFrame.GroundRotation.ContainsNaN()))
		{
			OutError = FString::Printf(TEXT("Chaos backend ResetSlots non-finite SlotFrame for Slot %d"), Entry.SlotIndex);
			return false;
		}
		if (Entry.bResetOwnerTransform)
		{
			if (!Slot.Owner.IsValid())
			{
				OutError = FString::Printf(TEXT("Chaos backend ResetSlots missing Owner for Slot %d"), Entry.SlotIndex);
				return false;
			}
			if (Entry.TargetOwnerWorld.ContainsNaN())
			{
				OutError = FString::Printf(TEXT("Chaos backend ResetSlots non-finite TargetOwnerWorld for Slot %d"), Entry.SlotIndex);
				return false;
			}
		}
		if (Entry.bResetComponentTransform && Entry.TargetComponentWorld.ContainsNaN())
		{
			OutError = FString::Printf(TEXT("Chaos backend ResetSlots non-finite TargetComponentWorld for Slot %d"), Entry.SlotIndex);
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
					TEXT("Chaos backend ResetSlots body array count mismatch for Slot %d"), Entry.SlotIndex);
				return false;
			}
			for (int32 BodyIdx = 0; BodyIdx < BodiesPerSlot; ++BodyIdx)
			{
				if (Entry.BodyWorldTransforms[BodyIdx].ContainsNaN()
					|| Entry.BodyLinVelMeters[BodyIdx].ContainsNaN()
					|| Entry.BodyAngVelRad[BodyIdx].ContainsNaN())
				{
					OutError = FString::Printf(
						TEXT("Chaos backend ResetSlots non-finite body override for Slot %d body %d"),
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
					TEXT("Chaos backend ResetSlots InitialActuatorTargets count mismatch for Slot %d"), Entry.SlotIndex);
				return false;
			}
			for (int32 Idx = 0; Idx < ActuatorsPerSlot; ++Idx)
			{
				if (!FMath::IsFinite(Entry.InitialActuatorTargets[Idx]))
				{
					OutError = FString::Printf(
						TEXT("Chaos backend ResetSlots non-finite InitialActuatorTargets[%d] for Slot %d"),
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
			OutError = TEXT("Chaos backend ReadBatchState called before BindSlots");
			return false;
		}
		const FUERLPhysicsModel& Model = Registry.Model();
		const TArray<FUERLChaosSlotCache>& Slots = Registry.Slots();
		if (!ValidateLiveSlotIndices(SlotIndices, Slots, TEXT("ReadBatchState"), OutError))
		{
			return false;
		}

		FPhysScene* Scene = World.GetPhysicsScene();
		if (!Scene || !Scene->GetSolver())
		{
			OutError = TEXT("Chaos backend ReadBatchState has no active physics scene or solver");
			return false;
		}
		for (const int32 SlotIdx : SlotIndices)
		{
			if (!ValidateSlotBodyHandles(Slots[SlotIdx], SlotIdx, Model.BodiesPerSlot, TEXT("ReadBatchState"), OutError))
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


	bool ExecuteChaosResetSlots(
		UWorld& World,
		FUERLChaosSlotRegistry& Registry,
		const FUERLSlotResetBatch& Batch,
		FString& OutError)
	{
		if (!Registry.IsBound())
		{
			OutError = TEXT("Chaos backend ResetSlots called before BindSlots");
			return false;
		}
		FPhysScene* Scene = World.GetPhysicsScene();
		if (!Scene || !Scene->GetSolver())
		{
			OutError = TEXT("Chaos backend ResetSlots has no active physics scene or solver");
			return false;
		}
		const FUERLPhysicsModel& Model = Registry.Model();
		TArray<FUERLChaosSlotCache>& Slots = Registry.Slots();

		// Phase 1: Validate every entry and live physics handle before mutating any state.
		TBitArray<TInlineAllocator<16>> SeenSlots(false, Slots.Num());
		for (const FUERLSlotResetEntry& Entry : Batch.Entries)
		{
			if (!ValidateResetEntry(Entry, Slots, Model.BodiesPerSlot, Model.Actuators.Num(), SeenSlots, OutError))
			{
				return false;
			}
		}
	
		TArray<int32, TInlineAllocator<64>> ResetSlotIndices;
		ResetSlotIndices.Reserve(Batch.Entries.Num());
		bool bAnyTargetsUpdated = false;
		bool bAnyBodyOverride = false;
	
		// Phase 2: Commit Actor/Component transforms and slot metadata on GT.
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
			for (int32& Age : Slot.ContactAgeSteps)
			{
				Age = 0;
			}
			Slot.LastContactFrame = INDEX_NONE;
			bAnyTargetsUpdated |= ClearResetSlotControlCaches(Slot);
			bAnyBodyOverride |= !Entry.BodyWorldTransforms.IsEmpty();
			if (!Entry.InitialActuatorTargets.IsEmpty())
			{
				Slot.CachedTargets = Entry.InitialActuatorTargets;
				bAnyTargetsUpdated = true;
			}
		}
	
		// Phase 3: Apply all rigid-body pose/velocity/force resets under a single Chaos write lock.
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

		Registry.SimCallback().MarkSlotsReset(ResetSlotIndices, Slots);
		if (bAnyTargetsUpdated)
		{
			Registry.SimCallback().PublishControl(Slots, Model.Actuators.Num(), false);
		}
	
		OutError.Reset();
		return true;
	}


	bool ValidateOptionalControlBuffers(
		const FUERLPhysicsControl& Control,
		int32 BodiesPerSlot,
		FString& OutError)
	{
		const int32 ExpectedTargets = Control.NumSlots * Control.TargetsPerSlot;
		const int32 ExpectedBodies = Control.NumSlots * BodiesPerSlot;
		if ((!Control.JointVelocityTargets.IsEmpty() && Control.JointVelocityTargets.Num() < ExpectedTargets)
			|| (!Control.JointFeedforwardEfforts.IsEmpty() && Control.JointFeedforwardEfforts.Num() < ExpectedTargets))
		{
			OutError = TEXT("Chaos backend WriteControl velocity/feedforward buffer size mismatch");
			return false;
		}
		if ((!Control.BodyForceNewtons.IsEmpty() && Control.BodyForceNewtons.Num() < ExpectedBodies)
			|| (!Control.BodyTorqueNm.IsEmpty() && Control.BodyTorqueNm.Num() < ExpectedBodies))
		{
			OutError = TEXT("Chaos backend WriteControl body wrench buffer size mismatch");
			return false;
		}
		return true;
	}

	template <typename T>
	void CopySlotSlice(const TArray<T>& Src, int32 SlotIdx, int32 CountPerSlot, TArray<T>& Dst)
	{
		if (CountPerSlot <= 0 || Src.IsEmpty())
		{
			Dst.Reset();
			return;
		}
		Dst.SetNumUninitialized(CountPerSlot);
		FMemory::Memcpy(
			Dst.GetData(),
			Src.GetData() + SlotIdx * CountPerSlot,
			static_cast<SIZE_T>(CountPerSlot) * sizeof(T));
	}

	class FUERLChaosPhysicsBackend final : public IUERLPhysicsBackend
	{
	public:
		explicit FUERLChaosPhysicsBackend(UWorld* InWorld)
			: BoundWorld(InWorld)
		{
		}

		~FUERLChaosPhysicsBackend() override
		{
			UnbindSlots();
		}

		bool BindSlots(
			const FUERLPhysicsModel& Model,
			TConstArrayView<FUERLSlotRuntimeBinding> Bindings,
			FString& OutError) override
		{
			UWorld* World = BoundWorld.Get();
			if (!World)
			{
				OutError = TEXT("Chaos physics backend has no valid UWorld");
				return false;
			}
			return Registry.Bind(*World, Model, Bindings, OutError);
		}

		void UnbindSlots() override
		{
			Registry.Unbind();
		}

		bool NotifyModelChanged(
			EUERLPhysicsModelFlags Flags,
			const FUERLPhysicsModel& Model,
			FString& OutError) override
		{
			UWorld* World = BoundWorld.Get();
			if (!World)
			{
				OutError = TEXT("Chaos physics backend has no valid UWorld");
				return false;
			}
			return Registry.ApplyModelUpdate(*World, Flags, Model, OutError);
		}

		bool WriteControl(
			const FUERLPhysicsControl& Control,
			FString& OutError) override
		{
			if (!Registry.IsBound())
			{
				OutError = TEXT("Chaos backend WriteControl called before BindSlots");
				return false;
			}
			TArray<FUERLChaosSlotCache>& Slots = Registry.Slots();
			const int32 ExpectedActuators = Registry.Model().Actuators.Num();
			const int32 TargetsPerSlot = Control.TargetsPerSlot;
			const int32 BodiesPerSlot = Registry.Model().BodiesPerSlot;
			if (Control.NumSlots != Slots.Num())
			{
				OutError = TEXT("Chaos backend WriteControl NumSlots mismatch");
				return false;
			}
			if (TargetsPerSlot < 0
				|| (TargetsPerSlot > 0 && TargetsPerSlot != ExpectedActuators)
				|| Control.JointTargets.Num() < Control.NumSlots * TargetsPerSlot)
			{
				OutError = TEXT("Chaos backend WriteControl target buffer size mismatch");
				return false;
			}
			if (!ValidateOptionalControlBuffers(Control, BodiesPerSlot, OutError))
			{
				return false;
			}

			TArray<int32, TInlineAllocator<64>> SlotList;
			if (Control.DirtySlotIndices.IsEmpty())
			{
				SlotList.Reserve(Slots.Num());
				for (int32 Idx = 0; Idx < Slots.Num(); ++Idx)
				{
					SlotList.Add(Idx);
				}
			}
			else
			{
				for (const int32 SlotIdx : Control.DirtySlotIndices)
				{
					if (!Slots.IsValidIndex(SlotIdx))
					{
						OutError = FString::Printf(TEXT("Chaos backend WriteControl invalid SlotIndex %d"), SlotIdx);
						return false;
					}
				}
				SlotList.Append(Control.DirtySlotIndices.GetData(), Control.DirtySlotIndices.Num());
			}

			bool bAnyTorqueScaleChanged = false;
			for (const int32 SlotIdx : SlotList)
			{
				FUERLChaosSlotCache& Slot = Slots[SlotIdx];
				const float EffectiveScale = Control.SlotTorqueScale.IsValidIndex(SlotIdx)
					? FMath::Clamp(Control.SlotTorqueScale[SlotIdx], 0.0f, 2.0f)
					: 1.0f;
				if (!FMath::IsNearlyEqual(Slot.TorqueScale, EffectiveScale, 1.0e-5f))
				{
					Slot.TorqueScale = EffectiveScale;
					bAnyTorqueScaleChanged = true;
				}
				if (TargetsPerSlot > 0)
				{
					CopySlotSlice(Control.JointTargets, SlotIdx, TargetsPerSlot, Slot.CachedTargets);
					CopySlotSlice(Control.JointVelocityTargets, SlotIdx, TargetsPerSlot, Slot.CachedVelocityTargets);
					CopySlotSlice(Control.JointFeedforwardEfforts, SlotIdx, TargetsPerSlot, Slot.CachedFeedforwardEfforts);
				}
				CopySlotSlice(Control.BodyForceNewtons, SlotIdx, BodiesPerSlot, Slot.CachedBodyForcesN);
				CopySlotSlice(Control.BodyTorqueNm, SlotIdx, BodiesPerSlot, Slot.CachedBodyTorquesNm);
			}

			Registry.SimCallback().PublishControl(Slots, TargetsPerSlot, bAnyTorqueScaleChanged);
			OutError.Reset();
			return true;
		}

		bool ApplyRootImpulses(
			TConstArrayView<int32> SlotIndices,
			TConstArrayView<FVector> WorldVelocityDeltasMetersPerSec,
			FString& OutError) override
		{
			if (!Registry.IsBound())
			{
				OutError = TEXT("Chaos backend ApplyRootImpulses called before BindSlots");
				return false;
			}
			if (SlotIndices.Num() != WorldVelocityDeltasMetersPerSec.Num())
			{
				OutError = TEXT("Chaos backend ApplyRootImpulses array lengths do not match");
				return false;
			}
			const FUERLPhysicsModel& Model = Registry.Model();
			if (!Model.Topology.BodyMotionTypes.IsValidIndex(Model.RootBodyIndex)
				|| Model.Topology.BodyMotionTypes[Model.RootBodyIndex] != EUERLBodyMotionType::Simulated)
			{
				OutError = TEXT("Chaos backend ApplyRootImpulses requires a simulated root body");
				return false;
			}
			TArray<FUERLChaosSlotCache>& Slots = Registry.Slots();
			for (const int32 SlotIdx : SlotIndices)
			{
				if (!Slots.IsValidIndex(SlotIdx) || !Slots[SlotIdx].Component.IsValid())
				{
					OutError = FString::Printf(TEXT("Chaos backend ApplyRootImpulses invalid SlotIndex %d"), SlotIdx);
					return false;
				}
			}
			const FName RootBodyName = Model.BodyNames[Model.RootBodyIndex];
			for (int32 Row = 0; Row < SlotIndices.Num(); ++Row)
			{
				const FVector DeltaCm = WorldVelocityDeltasMetersPerSec[Row] * UERLPhysicsUnits::MetersToCm;
				Slots[SlotIndices[Row]].Component->AddImpulse(DeltaCm, RootBodyName, true);
			}
			OutError.Reset();
			return true;
		}

		bool SetSlotFriction(
			TConstArrayView<int32> SlotIndices,
			TConstArrayView<float> StaticFrictions,
			TConstArrayView<float> DynamicFrictions,
			FString& OutError,
			TConstArrayView<float> Restitutions = {}) override
		{
			if (!Registry.IsBound())
			{
				OutError = TEXT("Chaos backend SetSlotFriction called before BindSlots");
				return false;
			}
			if (SlotIndices.Num() != StaticFrictions.Num()
				|| SlotIndices.Num() != DynamicFrictions.Num()
				|| (!Restitutions.IsEmpty() && Restitutions.Num() != SlotIndices.Num()))
			{
				OutError = TEXT("Chaos backend SetSlotFriction array lengths do not match");
				return false;
			}
			TArray<FUERLChaosSlotCache>& Slots = Registry.Slots();
			if (!ValidateLiveSlotIndices(SlotIndices, Slots, TEXT("SetSlotFriction"), OutError)
				|| !ValidateFrictionValues(StaticFrictions, DynamicFrictions, Restitutions, OutError))
			{
				return false;
			}
			const FUERLPhysicsModel& Model = Registry.Model();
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

		bool ResetSlots(
			const FUERLSlotResetBatch& Batch,
			FString& OutError) override
		{
			UWorld* World = BoundWorld.Get();
			if (!World)
			{
				OutError = TEXT("Chaos physics backend has no valid UWorld");
				return false;
			}
			return ExecuteChaosResetSlots(*World, Registry, Batch, OutError);
		}

		bool StepSubsteps(
			int32 NumSubsteps,
			double DtSeconds,
			FString& OutError) override
		{
			if (NumSubsteps <= 0)
			{
				OutError.Reset();
				return true;
			}
			if (!FMath::IsFinite(DtSeconds) || DtSeconds <= 0.0)
			{
				OutError = TEXT("Chaos backend StepSubsteps requires a positive finite DtSeconds");
				return false;
			}
			UWorld* World = BoundWorld.Get();
			FPhysScene* Scene = World ? World->GetPhysicsScene() : nullptr;
			Chaos::FPhysicsSolver* Solver = Scene ? Scene->GetSolver() : nullptr;
			if (!Solver)
			{
				OutError = TEXT("Chaos physics backend has no active solver for StepSubsteps");
				return false;
			}
			// Cast through float to match FChaosScene::SetUpForFrame(float InDeltaSeconds) bit-for-bit.
			const Chaos::FReal StepDt = static_cast<Chaos::FReal>(static_cast<float>(DtSeconds));
			for (int32 Substep = 0; Substep < NumSubsteps; ++Substep)
			{
				Solver->AdvanceAndDispatch_External(StepDt);
			}
			OutError.Reset();
			return true;
		}

		bool ReadBatchState(
			TConstArrayView<int32> SlotIndices,
			FUERLPhysicsState& OutState,
			FString& OutError) const override
		{
			const UWorld* World = BoundWorld.Get();
			if (!World)
			{
				OutError = TEXT("Chaos physics backend has no valid UWorld");
				return false;
			}
			if (!ReadChaosBatchState(*World, Registry, SlotIndices, OutState, OutError))
			{
				return false;
			}
			Registry.SimCallback().ReadLatestJointTorques(SlotIndices, OutState.JointAppliedTorque);
			return true;
		}

		bool ReadBatchContacts(
			TConstArrayView<int32> SlotIndices,
			double SolverStepSeconds,
			FUERLPhysicsContacts& OutContacts,
			FString& OutError) override
		{
			if (!BoundWorld.IsValid())
			{
				OutError = TEXT("Chaos physics backend has no valid UWorld");
				return false;
			}
			if (!Registry.IsBound())
			{
				OutError = TEXT("Chaos backend ReadBatchContacts called before BindSlots");
				return false;
			}
			return Registry.SimCallback().ConsumeContacts(
				SlotIndices, SolverStepSeconds, Registry.Slots(), OutContacts, OutError);
		}

		bool QueryBatchTerrain(
			const FUERLTerrainQueryBatchRequest& Request,
			FUERLTerrainQueryBatchResult& OutResult,
			FString& OutError) const override
		{
			UWorld* World = BoundWorld.Get();
			if (!World)
			{
				OutError = TEXT("Chaos physics backend has no valid UWorld");
				return false;
			}
			return ExecuteChaosTerrainQuery(*World, Registry, Request, OutResult, OutError);
		}

		bool ReadStepClock(
			FUERLSolverClockSnapshot& OutClock,
			FString& OutError) const override
		{
			if (Registry.SimCallback().ReadCompletedClock(OutClock))
			{
				OutError.Reset();
				return true;
			}
			const UWorld* World = BoundWorld.Get();
			if (!World)
			{
				OutClock = FUERLSolverClockSnapshot();
				OutError = TEXT("Chaos physics backend has no valid UWorld");
				return false;
			}
			return ReadUERLSolverClock(*World, OutClock, OutError);
		}

	private:
		TWeakObjectPtr<UWorld> BoundWorld;
		FUERLChaosSlotRegistry Registry;
	};
}

TUniquePtr<IUERLPhysicsBackend> CreateUERLChaosPhysicsBackend(UWorld* World)
{
	return MakeUnique<FUERLChaosPhysicsBackend>(World);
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
