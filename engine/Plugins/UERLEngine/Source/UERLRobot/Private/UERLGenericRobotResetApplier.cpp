#include "UERLGenericRobotResetApplier.h"

#include "UERLGenericRobotKinematics.h"
#include "UERLGenericRobotResetJoints.h"

#include "Components/SkeletalMeshComponent.h"
#include "GameFramework/Actor.h"

namespace
{

	bool ApplyRootResetInMemory(
		const FUERLRobotResetSlotRef& Slot,
		const FUERLRobotTopology& Topology,
		const FVector& SlotOrigin,
		const FQuat& SlotGroundRotation,
		const TArray<double>* RootPoseValues,
		const TArray<double>* RootVelocityValues,
		TArray<FUERLGenericBodyState>& InOutBodies,
		FTransform& OutRobotRootWorld,
		bool& bOutResetComponentTransform,
		FString& OutError)
	{
		if (!Topology.BodyNames.IsValidIndex(Topology.RootBodyIndex)
			|| !InOutBodies.IsValidIndex(Topology.RootBodyIndex))
		{
			OutError = TEXT("generic Robot root reset has no valid root body");
			return false;
		}
		const FUERLGenericBodyState CurrentRoot = InOutBodies[Topology.RootBodyIndex];
		FUERLGenericBodyState TargetRoot = CurrentRoot;
		if (RootPoseValues)
		{
			const TArray<double>& Values = *RootPoseValues;
			const FQuat LocalRotation(
				static_cast<float>(Values[3]),
				static_cast<float>(Values[4]),
				static_cast<float>(Values[5]),
				static_cast<float>(Values[6]));
			if (FMath::Abs(LocalRotation.SizeSquared() - 1.0f) > 1.0e-4f)
			{
				OutError = TEXT("generic Robot root_pose quaternion must be normalized");
				return false;
			}
			const FVector LocalPosition(
				static_cast<float>(Values[0] * 100.0),
				static_cast<float>(Values[1] * 100.0),
				static_cast<float>(Values[2] * 100.0));
			OutRobotRootWorld.SetLocation(SlotOrigin + SlotGroundRotation.RotateVector(LocalPosition));
			OutRobotRootWorld.SetRotation((SlotGroundRotation * LocalRotation).GetNormalized());
			bOutResetComponentTransform = true;
			checkf(
				Slot.CanonicalBodies && Slot.CanonicalBodies->IsValidIndex(Topology.RootBodyIndex),
				TEXT("generic Robot root reset has no canonical reference transform"));
			TargetRoot.Transform = ComposeGenericRootBodyWorld(
				(*Slot.CanonicalBodies)[Topology.RootBodyIndex].SlotTransform,
				OutRobotRootWorld);
		}
		if (RootVelocityValues)
		{
			const TArray<double>& Values = *RootVelocityValues;
			const FVector LocalLinear(
				static_cast<float>(Values[0] * 100.0),
				static_cast<float>(Values[1] * 100.0),
				static_cast<float>(Values[2] * 100.0));
			const FVector LocalAngular(
				static_cast<float>(Values[3]),
				static_cast<float>(Values[4]),
				static_cast<float>(Values[5]));
			// Root input is measured at the mesh origin; rebase operates at body transform origins.
			const FTransform MeshWorld = RecoverGenericRobotRootWorld(
				(*Slot.CanonicalBodies)[Topology.RootBodyIndex].SlotTransform, TargetRoot.Transform);
			TargetRoot.AngularVelocity = SlotGroundRotation.RotateVector(LocalAngular);
			TargetRoot.LinearVelocity = SlotGroundRotation.RotateVector(LocalLinear) + FVector::CrossProduct(
				TargetRoot.AngularVelocity, TargetRoot.Transform.GetLocation() - MeshWorld.GetLocation());
		}
		for (int32 BodyIndex = 0; BodyIndex < InOutBodies.Num(); ++BodyIndex)
		{
			InOutBodies[BodyIndex] = RebaseGenericBodyState(InOutBodies[BodyIndex], CurrentRoot, TargetRoot);
		}
		return true;
	}

	bool CollectRootOverride(
		TConstArrayView<FUERLResetBinding> ResetBindings,
		const FUERLResetRow& Row,
		TArray<double>& OutRootPoseValues,
		TArray<bool>& OutRootPoseSet,
		TArray<double>& OutRootVelocityValues,
		TArray<bool>& OutRootVelocitySet,
		bool bValidateJoints,
		const FUERLRobotResetSlotRef* Slot,
		const FUERLRobotTopology* Topology,
		FString& OutError)
	{
		OutRootPoseValues.Reset();
		OutRootPoseSet.Reset();
		OutRootVelocityValues.Reset();
		OutRootVelocitySet.Reset();
		for (int32 BindingIndex = 0; BindingIndex < ResetBindings.Num(); ++BindingIndex)
		{
			const FUERLResetBinding& Binding = ResetBindings[BindingIndex];
			if (!Row.Values.IsValidIndex(Binding.Index) || !FMath::IsFinite(Row.Values[Binding.Index]))
			{
				OutError = FString::Printf(
					TEXT("generic Robot reset is missing finite value '%s'"), *Binding.Name.ToString());
				return false;
			}
			const double Value = Row.Values[Binding.Index];
			if (Binding.TargetType == TEXT("root_pose"))
			{
				if (!OutRootPoseValues.Num())
				{
					OutRootPoseValues.Init(0.0, 7);
					OutRootPoseSet.Init(false, 7);
				}
				if (!OutRootPoseValues.IsValidIndex(Binding.ComponentIndex)
					|| OutRootPoseSet[Binding.ComponentIndex])
				{
					OutError = FString::Printf(
						TEXT("generic Robot root_pose component '%s' is duplicated or invalid"),
						*Binding.Name.ToString());
					return false;
				}
				OutRootPoseValues[Binding.ComponentIndex] = Value;
				OutRootPoseSet[Binding.ComponentIndex] = true;
			}
			else if (Binding.TargetType == TEXT("root_velocity"))
			{
				if (!OutRootVelocityValues.Num())
				{
					OutRootVelocityValues.Init(0.0, 6);
					OutRootVelocitySet.Init(false, 6);
				}
				if (!OutRootVelocityValues.IsValidIndex(Binding.ComponentIndex)
					|| OutRootVelocitySet[Binding.ComponentIndex])
				{
					OutError = FString::Printf(
						TEXT("generic Robot root_velocity component '%s' is duplicated or invalid"),
						*Binding.Name.ToString());
					return false;
				}
				OutRootVelocityValues[Binding.ComponentIndex] = Value;
				OutRootVelocitySet[Binding.ComponentIndex] = true;
			}
			else if (bValidateJoints
				&& (Binding.TargetType == TEXT("joint_position")
					|| Binding.TargetType == TEXT("joint_velocity")))
			{
				checkf(Slot && Topology, TEXT("joint reset validation requires Slot and Topology"));
				if (!ValidateGenericRobotJointReset(*Slot, *Topology, Binding, Value, OutError))
				{
					return false;
				}
			}
		}
		return true;
	}

	bool RequireCompleteRootOverride(
		const TArray<double>& Values,
		const TArray<bool>& SetFlags,
		const TCHAR* IncompleteError,
		FString& OutError)
	{
		if (!Values.Num())
		{
			return true;
		}
		for (const bool bSet : SetFlags)
		{
			if (!bSet)
			{
				OutError = IncompleteError;
				return false;
			}
		}
		return true;
	}

	struct FComputedSlotReset
	{
		int32 SlotId = INDEX_NONE;
		FVector NewOrigin = FVector::ZeroVector;
		FQuat NewGroundRotation = FQuat::Identity;
		TArray<float> NewTargets;
		FUERLSlotResetEntry Entry;
	};

	bool ParseResetRowOverrides(
		const FUERLRobotResetSlotRef& Slot,
		const FUERLRobotTopology& Topology,
		TConstArrayView<FUERLResetBinding> ResetBindings,
		const FUERLResetRow& Row,
		TArray<double>& OutRootPoseValues,
		TArray<double>& OutRootVelocityValues,
		FString& OutError)
	{
		if (Row.Values.IsEmpty())
		{
			return true;
		}
		if (Row.Values.Num() != ResetBindings.Num())
		{
			OutError = TEXT("generic Robot reset override vector does not match the negotiated bindings");
			return false;
		}
		TArray<bool> RootPoseSet;
		TArray<bool> RootVelocitySet;
		return CollectRootOverride(
			ResetBindings, Row, OutRootPoseValues, RootPoseSet, OutRootVelocityValues, RootVelocitySet,
			true, &Slot, &Topology, OutError)
			&& RequireCompleteRootOverride(
				OutRootPoseValues, RootPoseSet, TEXT("generic Robot root_pose reset is incomplete"), OutError)
			&& RequireCompleteRootOverride(
				OutRootVelocityValues, RootVelocitySet,
				TEXT("generic Robot root_velocity reset is incomplete"), OutError);
	}

	bool BuildSingleSlotResetPlan(
		const FUERLRobotResetSlotRef& Slot,
		const FUERLRobotTopology& Topology,
		TConstArrayView<int32> ParentBodyIndices,
		TConstArrayView<FUERLActuatorConfig> Actuators,
		TConstArrayView<FUERLResetBinding> ResetBindings,
		const FUERLResetRow& Row,
		FComputedSlotReset& OutPlan,
		FString& OutError)
	{
		const int32 NumBodies = Topology.BodyNames.Num();
		checkf(
			Slot.CanonicalBodies->Num() == NumBodies,
			TEXT("generic Robot canonical body state count does not match topology"));

		TArray<double> RootPoseValues;
		TArray<double> RootVelocityValues;
		if (!ParseResetRowOverrides(Slot, Topology, ResetBindings, Row, RootPoseValues, RootVelocityValues, OutError))
		{
			return false;
		}

		OutPlan.SlotId = Row.SlotId;
		if (Slot.bPreserveOwnerTransform)
		{
			const FTransform ExistingOwnerTransform = Slot.Owner->GetActorTransform();
			OutPlan.NewOrigin = ExistingOwnerTransform.GetLocation();
			OutPlan.NewGroundRotation = FRotator(0.0f, ExistingOwnerTransform.Rotator().Yaw, 0.0f).Quaternion();
		}
		else
		{
			OutPlan.NewOrigin = Row.Origin;
			OutPlan.NewGroundRotation = Row.bHasGroundRotation
				? Row.GroundRotation
				: FQuat::FindBetweenNormals(FVector::UpVector, Row.GroundNormal.GetSafeNormal());
		}

		const FTransform SlotFrame(OutPlan.NewGroundRotation, OutPlan.NewOrigin);
		TArray<FUERLGenericBodyState> WorkingBodies;
		WorkingBodies.SetNum(NumBodies);
		for (int32 BodyIndex = 0; BodyIndex < NumBodies; ++BodyIndex)
		{
			const FUERLGenericRobotCanonicalBody& Canonical = (*Slot.CanonicalBodies)[BodyIndex];
			WorkingBodies[BodyIndex].Transform = Canonical.SlotTransform * SlotFrame;
			WorkingBodies[BodyIndex].LinearVelocity = OutPlan.NewGroundRotation.RotateVector(Canonical.SlotLinearVelocity);
			WorkingBodies[BodyIndex].AngularVelocity = OutPlan.NewGroundRotation.RotateVector(Canonical.SlotAngularVelocity);
		}

		FTransform TargetComponentWorld = FTransform::Identity;
		bool bResetComponentTransform = false;
		if ((!RootPoseValues.IsEmpty()
			&& !ApplyRootResetInMemory(
				Slot, Topology, OutPlan.NewOrigin, OutPlan.NewGroundRotation, &RootPoseValues, nullptr,
				WorkingBodies, TargetComponentWorld, bResetComponentTransform, OutError))
			|| !ApplyGenericRobotJointResetBindings(
				Slot, Topology, ParentBodyIndices, ResetBindings, Row, TEXT("joint_position"), WorkingBodies, OutError)
			|| (!RootVelocityValues.IsEmpty()
				&& !ApplyRootResetInMemory(
					Slot, Topology, OutPlan.NewOrigin, OutPlan.NewGroundRotation, nullptr, &RootVelocityValues,
					WorkingBodies, TargetComponentWorld, bResetComponentTransform, OutError))
			|| !ApplyGenericRobotJointResetBindings(
				Slot, Topology, ParentBodyIndices, ResetBindings, Row, TEXT("joint_velocity"), WorkingBodies, OutError))
		{
			return false;
		}

		OutPlan.NewTargets.SetNum(Actuators.Num());
		for (int32 ActuatorIndex = 0; ActuatorIndex < Actuators.Num(); ++ActuatorIndex)
		{
			OutPlan.NewTargets[ActuatorIndex] = Actuators[ActuatorIndex].TargetMode == TEXT("position")
				? static_cast<float>(Actuators[ActuatorIndex].DefaultPosition) : 0.0f;
		}

		FUERLSlotResetEntry& Entry = OutPlan.Entry;
		Entry.SlotIndex = Row.SlotId;
		Entry.SlotFrame.OriginCm = OutPlan.NewOrigin;
		Entry.SlotFrame.GroundRotation = OutPlan.NewGroundRotation;
		Entry.bUpdateSlotFrame = true;
		Entry.bResetOwnerTransform = !Slot.bPreserveOwnerTransform;
		Entry.TargetOwnerWorld = SlotFrame;
		Entry.bResetComponentTransform = bResetComponentTransform;
		Entry.TargetComponentWorld = TargetComponentWorld;
		Entry.BodyWorldTransforms.SetNum(NumBodies);
		Entry.BodyLinVelMeters.SetNum(NumBodies);
		Entry.BodyAngVelRad.SetNum(NumBodies);
		for (int32 BodyIndex = 0; BodyIndex < NumBodies; ++BodyIndex)
		{
			Entry.BodyWorldTransforms[BodyIndex] = WorkingBodies[BodyIndex].Transform;
			Entry.BodyLinVelMeters[BodyIndex] = WorkingBodies[BodyIndex].LinearVelocity * UERLPhysicsUnits::CmToMeters;
			Entry.BodyAngVelRad[BodyIndex] = WorkingBodies[BodyIndex].AngularVelocity;
		}
		Entry.InitialActuatorTargets = OutPlan.NewTargets;
		return true;
	}
}

bool BuildGenericRobotResetBatch(
	TConstArrayView<FUERLRobotResetSlotRef> Slots,
	const FUERLRobotTopology& Topology,
	TConstArrayView<int32> ParentBodyIndices,
	TConstArrayView<FUERLActuatorConfig> Actuators,
	TConstArrayView<FUERLResetBinding> ResetBindings,
	const FUERLResetBatch& Reset,
	FUERLSlotResetBatch& OutBatch,
	TArray<FUERLStagedSlotResetCommit>& OutStagedCommits,
	FString& OutError)
{
	OutBatch.Entries.Reset(Reset.Rows.Num());
	OutStagedCommits.Reset(Reset.Rows.Num());
	TArray<FComputedSlotReset> Computed;
	Computed.Reserve(Reset.Rows.Num());
	TBitArray<TInlineAllocator<16>> SeenSlots(false, Slots.Num());

	for (const FUERLResetRow& Row : Reset.Rows)
	{
		const FUERLRobotResetSlotRef* Slot = Slots.IsValidIndex(Row.SlotId) ? &Slots[Row.SlotId] : nullptr;
		if (!Slot || !Slot->Owner || !Slot->Component || !Slot->CanonicalBodies)
		{
			OutError = FString::Printf(TEXT("missing generic Robot body for reset Slot %d"), Row.SlotId);
			return false;
		}
		if (SeenSlots[Row.SlotId])
		{
			OutError = FString::Printf(TEXT("duplicate generic Robot reset Slot %d"), Row.SlotId);
			return false;
		}
		SeenSlots[Row.SlotId] = true;
		FComputedSlotReset& Plan = Computed.AddDefaulted_GetRef();
		if (!BuildSingleSlotResetPlan(
			*Slot, Topology, ParentBodyIndices, Actuators, ResetBindings, Row, Plan, OutError))
		{
			return false;
		}
	}

	for (FComputedSlotReset& Plan : Computed)
	{
		FUERLStagedSlotResetCommit& Commit = OutStagedCommits.AddDefaulted_GetRef();
		Commit.SlotId = Plan.SlotId;
		Commit.NewOrigin = Plan.NewOrigin;
		Commit.NewGroundRotation = Plan.NewGroundRotation;
		Commit.NewTargets = MoveTemp(Plan.NewTargets);
		OutBatch.Entries.Add(MoveTemp(Plan.Entry));
	}

	OutError.Reset();
	return true;
}
