#include "UERLGenericRobotResetJoints.h"

#include "Components/SkeletalMeshComponent.h"
#include "PhysicsEngine/ConstraintInstance.h"

namespace
{
	bool IsBodyInSubtree(
		TConstArrayView<int32> ParentBodyIndices,
		int32 BodyIndex,
		int32 SubtreeRootBodyIndex)
	{
		for (int32 Current = BodyIndex; Current != INDEX_NONE; Current = ParentBodyIndices[Current])
		{
			if (Current == SubtreeRootBodyIndex)
			{
				return true;
			}
		}
		return false;
	}

	FVector ComputeBodyVelocityAtPoint(const FUERLGenericBodyState& Body, const FVector& WorldPoint)
	{
		return Body.LinearVelocity
			+ FVector::CrossProduct(Body.AngularVelocity, WorldPoint - Body.Transform.GetLocation());
	}

	void RebaseJointSubtreeInPlace(
		TConstArrayView<int32> ParentBodyIndices,
		int32 SubtreeRootBodyIndex,
		const FUERLGenericBodyState& TargetRoot,
		TArray<FUERLGenericBodyState>& InOutBodies)
	{
		const FUERLGenericBodyState CurrentRoot = InOutBodies[SubtreeRootBodyIndex];
		for (int32 BodyIndex = 0; BodyIndex < InOutBodies.Num(); ++BodyIndex)
		{
			if (!IsBodyInSubtree(ParentBodyIndices, BodyIndex, SubtreeRootBodyIndex))
			{
				continue;
			}
			InOutBodies[BodyIndex] = RebaseGenericBodyState(InOutBodies[BodyIndex], CurrentRoot, TargetRoot);
		}
	}

	bool ApplyOneJointReset(
		const FUERLRobotResetSlotRef& Slot,
		const FUERLRobotTopology& Topology,
		TConstArrayView<int32> ParentBodyIndices,
		const FUERLResetBinding& Binding,
		double Value,
		TArray<FUERLGenericBodyState>& InOutBodies,
		FString& OutError)
	{
		if (!ValidateGenericRobotJointReset(Slot, Topology, Binding, Value, OutError))
		{
			return false;
		}
		const FUERLJointTopology& Joint = Topology.Joints[Binding.JointIndex];
		FConstraintInstance* Constraint = Slot.Component->GetConstraintInstanceByIndex(
			(*Slot.ConstraintIndices)[Binding.JointIndex]);
		const FUERLGenericBodyState& ChildBody = InOutBodies[Joint.ChildBodyIndex];
		const FUERLGenericBodyState& ParentBody = InOutBodies[Joint.ParentBodyIndex];

		const FTransform ChildFrame = ComposeGenericConstraintFrameWorld(
			Constraint->GetRefFrame(EConstraintFrame::Frame1),
			ChildBody.Transform);
		const FTransform ParentFrame = ComposeGenericConstraintFrameWorld(
			Constraint->GetRefFrame(EConstraintFrame::Frame2),
			ParentBody.Transform);
		const FVector AxisWorld = ChildFrame.TransformVectorNoScale(
			GenericJointCoordinateAxis(Joint.Coordinate)).GetSafeNormal();
		if (AxisWorld.IsNearlyZero())
		{
			OutError = FString::Printf(
				TEXT("generic Robot reset '%s' has a zero constraint axis"), *Binding.Name.ToString());
			return false;
		}

		if (Binding.TargetType == TEXT("joint_position"))
		{
			FTransform TargetFrame = ParentFrame;
			if (Joint.CoordinateType == EUERLJointCoordinateType::Prismatic)
			{
				TargetFrame.AddToTranslation(AxisWorld * static_cast<float>(Value * 100.0));
			}
			else if (Joint.CoordinateType == EUERLJointCoordinateType::Revolute)
			{
				const FTransform CoordinateRotation(
					FQuat(GenericJointCoordinateAxis(Joint.Coordinate), static_cast<float>(Value)));
				TargetFrame = CoordinateRotation * ParentFrame;
			}
			else
			{
				OutError = FString::Printf(
					TEXT("generic Robot reset '%s' has an unknown coordinate type"), *Binding.Name.ToString());
				return false;
			}
			const FTransform TargetBody = RecoverGenericBodyWorldFromConstraintFrame(
				Constraint->GetRefFrame(EConstraintFrame::Frame1),
				TargetFrame);
			FUERLGenericBodyState TargetChild;
			TargetChild.Transform = TargetBody;
			TargetChild.LinearVelocity = ChildBody.LinearVelocity;
			TargetChild.AngularVelocity = ChildBody.AngularVelocity;
			RebaseJointSubtreeInPlace(ParentBodyIndices, Joint.ChildBodyIndex, TargetChild, InOutBodies);
			return true;
		}

		if (Binding.TargetType == TEXT("joint_velocity"))
		{
			FUERLGenericBodyState TargetChild;
			TargetChild.Transform = ChildBody.Transform;
			const FVector Anchor = (ChildFrame.GetLocation() + ParentFrame.GetLocation()) * 0.5;
			const FVector ParentAnchorVel = ComputeBodyVelocityAtPoint(ParentBody, Anchor);
			if (Joint.CoordinateType == EUERLJointCoordinateType::Revolute)
			{
				TargetChild.AngularVelocity = ParentBody.AngularVelocity + AxisWorld * static_cast<float>(Value);
				TargetChild.LinearVelocity = ParentAnchorVel
					+ FVector::CrossProduct(
						TargetChild.AngularVelocity,
						TargetChild.Transform.GetLocation() - Anchor);
			}
			else
			{
				TargetChild.AngularVelocity = ParentBody.AngularVelocity;
				const FVector AnchorVelocity = ParentAnchorVel + AxisWorld * static_cast<float>(Value * 100.0);
				TargetChild.LinearVelocity = AnchorVelocity
					+ FVector::CrossProduct(
						TargetChild.AngularVelocity,
						TargetChild.Transform.GetLocation() - Anchor);
			}
			RebaseJointSubtreeInPlace(ParentBodyIndices, Joint.ChildBodyIndex, TargetChild, InOutBodies);
			return true;
		}

		OutError = FString::Printf(
			TEXT("generic Robot reset '%s' has an unknown target type"), *Binding.Name.ToString());
		return false;
	}
}

bool ValidateGenericRobotJointReset(
	const FUERLRobotResetSlotRef& Slot,
	const FUERLRobotTopology& Topology,
	const FUERLResetBinding& Binding,
	double Value,
	FString& OutError)
{
	checkf(Slot.Component && Slot.ConstraintIndices, TEXT("generic Robot joint reset Slot view is incomplete"));
	if (!Topology.Joints.IsValidIndex(Binding.JointIndex)
		|| !Slot.ConstraintIndices->IsValidIndex(Binding.JointIndex))
	{
		OutError = FString::Printf(
			TEXT("generic Robot reset '%s' has an invalid joint index"), *Binding.Name.ToString());
		return false;
	}
	const FUERLJointTopology& Joint = Topology.Joints[Binding.JointIndex];
	if (Binding.TargetType == TEXT("joint_position") && Joint.bHasPositionLimit
		&& (Value < Joint.LowerLimit || Value > Joint.UpperLimit))
	{
		OutError = FString::Printf(
			TEXT("generic Robot reset '%s' is outside the reflected joint limit"), *Binding.Name.ToString());
		return false;
	}
	FConstraintInstance* Constraint = Slot.Component->GetConstraintInstanceByIndex(
		(*Slot.ConstraintIndices)[Binding.JointIndex]);
	if (!Constraint || !Topology.BodyNames.IsValidIndex(Joint.ChildBodyIndex)
		|| !Topology.BodyNames.IsValidIndex(Joint.ParentBodyIndex))
	{
		OutError = FString::Printf(
			TEXT("generic Robot reset '%s' has no valid runtime joint"), *Binding.Name.ToString());
		return false;
	}
	if (Binding.TargetType != TEXT("joint_position") && Binding.TargetType != TEXT("joint_velocity"))
	{
		OutError = FString::Printf(
			TEXT("generic Robot reset '%s' has an unknown target type"), *Binding.Name.ToString());
		return false;
	}
	if (Binding.TargetType == TEXT("joint_position")
		&& Joint.CoordinateType != EUERLJointCoordinateType::Prismatic
		&& Joint.CoordinateType != EUERLJointCoordinateType::Revolute)
	{
		OutError = FString::Printf(
			TEXT("generic Robot reset '%s' has an unknown coordinate type"), *Binding.Name.ToString());
		return false;
	}
	return true;
}

bool ApplyGenericRobotJointResetBindings(
	const FUERLRobotResetSlotRef& Slot,
	const FUERLRobotTopology& Topology,
	TConstArrayView<int32> ParentBodyIndices,
	TConstArrayView<FUERLResetBinding> ResetBindings,
	const FUERLResetRow& Row,
	const FString& TargetType,
	TArray<FUERLGenericBodyState>& InOutBodies,
	FString& OutError)
{
	if (Row.Values.IsEmpty())
	{
		return true;
	}
	for (int32 JointIndex = 0; JointIndex < Topology.Joints.Num(); ++JointIndex)
	{
		for (const FUERLResetBinding& Binding : ResetBindings)
		{
			if (Binding.TargetType == TargetType && Binding.JointIndex == JointIndex
				&& !ApplyOneJointReset(
					Slot, Topology, ParentBodyIndices, Binding, Row.Values[Binding.Index], InOutBodies, OutError))
			{
				return false;
			}
		}
	}
	return true;
}
