#include "Chaos/UERLChaosResetExecutor.h"

#include "Chaos/UERLChaosSlotRegistry.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "PhysicsEngine/BodyInstance.h"

#include <limits>

namespace
{
	constexpr double MetersToCm = 100.0;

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
}

bool ExecuteChaosResetSlots(
	UWorld& World,
	FUERLChaosSlotRegistry& Registry,
	const FUERLSlotResetBatch& Batch,
	FString& OutError)
{
	(void)World;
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

	// Phase 2: Commit validated slot resets (single-track Chaos body & frame mutation).
	for (const FUERLSlotResetEntry& Entry : Batch.Entries)
	{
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
		USkeletalMeshComponent* Comp = Slot.Component.Get();
		if (Entry.bResetComponentTransform && Comp)
		{
			Comp->SetWorldLocationAndRotation(
				Entry.TargetComponentWorld.GetLocation(),
				Entry.TargetComponentWorld.GetRotation().Rotator(),
				false,
				nullptr,
				ETeleportType::TeleportPhysics);
		}
		const bool bApplyBodies = !Entry.BodyWorldTransforms.IsEmpty();
		for (int32 BodyIdx = 0; BodyIdx < Model.BodiesPerSlot; ++BodyIdx)
		{
			if (bApplyBodies)
			{
				if (FBodyInstance* Body = Slot.BodyInstances[BodyIdx])
				{
					Body->ClearForces();
					Body->ClearTorques();
					Body->SetBodyTransform(Entry.BodyWorldTransforms[BodyIdx], ETeleportType::TeleportPhysics, false);
					Body->SetLinearVelocity(Entry.BodyLinVelMeters[BodyIdx] * MetersToCm, false);
					Body->SetAngularVelocityInRadians(Entry.BodyAngVelRad[BodyIdx], false);
				}
			}
			Slot.ContactAgeSteps[BodyIdx] = 0;
		}
		if (bApplyBodies && Comp)
		{
			Comp->WakeAllRigidBodies();
		}
		for (float& CachedDriveTarget : Slot.LastAppliedDriveTargets)
		{
			CachedDriveTarget = std::numeric_limits<float>::quiet_NaN();
		}
		if (!Entry.InitialActuatorTargets.IsEmpty())
		{
			Slot.CachedTargets = Entry.InitialActuatorTargets;
			if (Slot.SolverStepCommands && Slot.SolverStepCommands->HasActiveCallback())
			{
				Slot.SolverStepCommands->PublishTargets(Slot.CachedTargets, Slot.TorqueScale);
			}
		}
	}

	OutError.Reset();
	return true;
}
