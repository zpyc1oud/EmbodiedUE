#include "Chaos/UERLChaosResetExecutor.h"

#include "Chaos/KinematicTargets.h"
#include "Chaos/UERLChaosSlotRegistry.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "Physics/Experimental/PhysInterface_Chaos.h"
#include "Physics/Experimental/PhysScene_Chaos.h"
#include "PhysicsEngine/BodyInstance.h"
#include "PhysicsProxy/SingleParticlePhysicsProxy.h"

namespace
{
	bool ValidateResetEntry(
		const FUERLSlotResetEntry& Entry,
		const TArray<FUERLChaosSlotCache>& Slots,
		int32 BodiesPerSlot,
		FString& OutError)
	{
		if (!Slots.IsValidIndex(Entry.SlotIndex))
		{
			OutError = FString::Printf(TEXT("Chaos backend ResetSlots invalid SlotIndex %d"), Entry.SlotIndex);
			return false;
		}
		const FUERLChaosSlotCache& Slot = Slots[Entry.SlotIndex];
		if (!Slot.Component.IsValid())
		{
			OutError = FString::Printf(TEXT("Chaos backend ResetSlots missing Component for Slot %d"), Entry.SlotIndex);
			return false;
		}
		if (Entry.bResetOwnerTransform && !Slot.Owner.IsValid())
		{
			OutError = FString::Printf(TEXT("Chaos backend ResetSlots missing Owner for Slot %d"), Entry.SlotIndex);
			return false;
		}
		const bool bHasBodyOverride = !Entry.BodyWorldTransforms.IsEmpty()
			|| !Entry.BodyLinVelMeters.IsEmpty()
			|| !Entry.BodyAngVelRad.IsEmpty();
		if (bHasBodyOverride
			&& (Entry.BodyWorldTransforms.Num() != BodiesPerSlot
				|| Entry.BodyLinVelMeters.Num() != BodiesPerSlot
				|| Entry.BodyAngVelRad.Num() != BodiesPerSlot))
		{
			OutError = FString::Printf(
				TEXT("Chaos backend ResetSlots body array count mismatch for Slot %d"), Entry.SlotIndex);
			return false;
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
				Handle, Entry.BodyLinVelMeters[BodyIdx] * UERLPhysicsUnits::MetersToCm, false);
			FPhysicsInterface::SetAngularVelocity_AssumesLocked(Handle, Entry.BodyAngVelRad[BodyIdx], false);
			FPhysicsInterface::WakeUp_AssumesLocked(Handle);
		}
	}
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
	const FUERLPhysicsModel& Model = Registry.Model();
	TArray<FUERLChaosSlotCache>& Slots = Registry.Slots();

	// Phase 1: Validate every entry before mutating any body.
	for (const FUERLSlotResetEntry& Entry : Batch.Entries)
	{
		if (!ValidateResetEntry(Entry, Slots, Model.BodiesPerSlot, OutError))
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
		if (FPhysScene* Scene = World.GetPhysicsScene())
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
	}

	Registry.SimCallback().MarkSlotsReset(ResetSlotIndices);
	if (bAnyTargetsUpdated)
	{
		Registry.SimCallback().PublishControl(Slots, Model.Actuators.Num(), false);
	}

	OutError.Reset();
	return true;
}
