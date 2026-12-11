#include "Chaos/UERLChaosStateReader.h"

#include "Chaos/UERLChaosSlotRegistry.h"
#include "Engine/World.h"
#include "PBDRigidsSolver.h"
#include "Physics/Experimental/PhysInterface_Chaos.h"
#include "Physics/Experimental/PhysScene_Chaos.h"
#include "PhysicsEngine/BodyInstance.h"
#include "UERLGenericRobotKinematics.h"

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
	for (const int32 SlotIdx : SlotIndices)
	{
		if (!Slots.IsValidIndex(SlotIdx))
		{
			OutError = FString::Printf(TEXT("Chaos backend ReadBatchState invalid SlotIndex %d"), SlotIdx);
			return false;
		}
	}

	OutState.Resize(Model.NumSlots, Model.BodiesPerSlot, Model.JointsPerSlot);

	FPhysScene* Scene = World.GetPhysicsScene();
	if (!Scene || !Scene->GetSolver())
	{
		OutError = TEXT("Chaos backend ReadBatchState has no active physics scene or solver");
		return false;
	}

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
