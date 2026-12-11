#include "Chaos/UERLChaosStateReader.h"

#include "Chaos/Collision/PBDCollisionConstraint.h"
#include "Chaos/Collision/ParticleCollisions.h"
#include "Chaos/ParticleHandle.h"
#include "Chaos/UERLChaosSlotRegistry.h"
#include "Engine/World.h"
#include "PBDRigidsSolver.h"
#include "Physics/Experimental/PhysInterface_Chaos.h"
#include "Physics/Experimental/PhysScene_Chaos.h"
#include "PhysicsEngine/BodyInstance.h"
#include "PhysicsProxy/SingleParticlePhysicsProxy.h"
#include "UERLGenericRobotKinematics.h"

namespace
{
	constexpr float GroundSupportForceThresholdN = 1.0e-3f;
	constexpr double GroundSupportNormalCosThreshold = 0.5;

	bool IsChaosContactForceStateAccepted(
		EUERLCollisionIsolationMode Mode,
		Chaos::EObjectStateType OtherState)
	{
		if (Mode == EUERLCollisionIsolationMode::SlotIsolatedChannel)
		{
			return true;
		}
		return OtherState == Chaos::EObjectStateType::Static
			|| OtherState == Chaos::EObjectStateType::Kinematic;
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

namespace
{
	void CollectSlotBodyParticles(
		const FUERLChaosSlotCache& Slot,
		int32 BodiesPerSlot,
		TArray<Chaos::FGeometryParticleHandle*, TInlineAllocator<32>>& OutRobotParticles,
		TArray<Chaos::FPBDRigidParticleHandle*, TInlineAllocator<32>>& OutBodyParticles)
	{
		OutRobotParticles.Reset();
		OutBodyParticles.SetNumZeroed(BodiesPerSlot);
		for (int32 BodyIdx = 0; BodyIdx < BodiesPerSlot; ++BodyIdx)
		{
			FBodyInstance* Body = Slot.BodyInstances[BodyIdx];
			FPhysicsActorHandle Handle = Body ? Body->GetPhysicsActorHandle() : nullptr;
			Chaos::FGeometryParticleHandle* Particle = Handle ? Handle->GetHandle_LowLevel() : nullptr;
			if (!Particle)
			{
				continue;
			}
			OutRobotParticles.Add(Particle);
			OutBodyParticles[BodyIdx] = Particle->CastToRigidParticle();
		}
	}

	bool AccumulateBodyContactImpulse(
		Chaos::FPBDRigidParticleHandle* Particle,
		const TArray<Chaos::FGeometryParticleHandle*, TInlineAllocator<32>>& RobotParticles,
		EUERLCollisionIsolationMode Mode,
		FVector& OutNetImpulse)
	{
		OutNetImpulse = FVector::ZeroVector;
		if (!Particle)
		{
			return false;
		}
		bool bAnyValidContact = false;
		Particle->ParticleCollisions().VisitConstCollisions(
			[&](const Chaos::FPBDCollisionConstraint& Constraint)
			{
				Chaos::FGeometryParticleHandle* P0 = Constraint.GetParticle0();
				Chaos::FGeometryParticleHandle* P1 = Constraint.GetParticle1();
				if (P0 != Particle && P1 != Particle)
				{
					return Chaos::ECollisionVisitorResult::Continue;
				}
				Chaos::FGeometryParticleHandle* Other = (P0 == Particle) ? P1 : P0;
				if (!Other || RobotParticles.Contains(Other)
					|| !IsChaosContactForceStateAccepted(Mode, Other->ObjectState()))
				{
					return Chaos::ECollisionVisitorResult::Continue;
				}
				const double Sign = (P0 == Particle) ? 1.0 : -1.0;
				const Chaos::FVec3f& Imp = Constraint.AccumulatedImpulse;
				OutNetImpulse += FVector(
					Sign * static_cast<double>(Imp.X),
					Sign * static_cast<double>(Imp.Y),
					Sign * static_cast<double>(Imp.Z));
				bAnyValidContact = true;
				return Chaos::ECollisionVisitorResult::Continue;
			});
		return bAnyValidContact;
	}

	void WriteBodyContactOutputs(
		const FVector& NetImpulse,
		bool bAnyValidContact,
		double InvCmDt,
		const FVector& GroundUp,
		int32 Offset,
		int32& InOutAgeSteps,
		FUERLPhysicsContacts& OutContacts)
	{
		const FVector NetForce = NetImpulse * InvCmDt;
		const float ForceMag = static_cast<float>(NetForce.Size());
		const FVector WeightedNormal = (ForceMag > GroundSupportForceThresholdN)
			? (NetForce / static_cast<double>(ForceMag))
			: FVector::ZeroVector;
		const float NormalForce = static_cast<float>(FVector::DotProduct(NetForce, GroundUp));
		const bool bInContact = bAnyValidContact || ForceMag > GroundSupportForceThresholdN;
		const bool bSupported = NormalForce > GroundSupportForceThresholdN
			&& FVector::DotProduct(WeightedNormal, GroundUp) >= GroundSupportNormalCosThreshold;

		OutContacts.NetForceNewtons[Offset] = NetForce;
		OutContacts.NormalForceNewtons[Offset] = FMath::Max(0.0f, NormalForce);
		OutContacts.ContactNormal[Offset] = WeightedNormal;
		OutContacts.bInContact[Offset] = bInContact ? 1 : 0;
		OutContacts.bGroundSupported[Offset] = bSupported ? 1 : 0;

		InOutAgeSteps = bInContact ? (InOutAgeSteps + 1) : 0;
		OutContacts.ContactAgeSteps[Offset] = InOutAgeSteps;
	}
}

bool ReadChaosBatchContacts(
	const UWorld& World,
	FUERLChaosSlotRegistry& Registry,
	TConstArrayView<int32> SlotIndices,
	double SolverStepSeconds,
	FUERLPhysicsContacts& OutContacts,
	FString& OutError)
{
	if (!Registry.IsBound())
	{
		OutError = TEXT("Chaos backend ReadBatchContacts called before BindSlots");
		return false;
	}
	if (!FMath::IsFinite(SolverStepSeconds) || SolverStepSeconds <= 0.0)
	{
		OutError = TEXT("Chaos backend ReadBatchContacts requires a positive finite SolverStepSeconds");
		return false;
	}
	const FUERLPhysicsModel& Model = Registry.Model();
	TArray<FUERLChaosSlotCache>& Slots = Registry.Slots();
	for (const int32 SlotIdx : SlotIndices)
	{
		if (!Slots.IsValidIndex(SlotIdx))
		{
			OutError = FString::Printf(TEXT("Chaos backend ReadBatchContacts invalid SlotIndex %d"), SlotIdx);
			return false;
		}
	}

	OutContacts.Resize(Model.NumSlots, Model.BodiesPerSlot);

	FPhysScene* Scene = World.GetPhysicsScene();
	if (!Scene)
	{
		OutError = TEXT("Chaos backend ReadBatchContacts has no active physics scene");
		return false;
	}

	const double InvCmDt = 1.0 / (100.0 * SolverStepSeconds);

	FPhysicsCommand::ExecuteRead(Scene, [&]()
	{
		TArray<Chaos::FGeometryParticleHandle*, TInlineAllocator<32>> RobotParticles;
		TArray<Chaos::FPBDRigidParticleHandle*, TInlineAllocator<32>> BodyParticles;

		for (const int32 SlotIdx : SlotIndices)
		{
			OutContacts.ClearSlot(SlotIdx);
			FUERLChaosSlotCache& Slot = Slots[SlotIdx];
			const FVector GroundUp = Slot.Frame.GroundRotation.RotateVector(FVector::UpVector).GetSafeNormal();

			CollectSlotBodyParticles(Slot, Model.BodiesPerSlot, RobotParticles, BodyParticles);
			for (int32 BodyIdx = 0; BodyIdx < Model.BodiesPerSlot; ++BodyIdx)
			{
				FVector NetImpulse = FVector::ZeroVector;
				const bool bAnyValidContact = AccumulateBodyContactImpulse(
					BodyParticles[BodyIdx], RobotParticles, Slot.CollisionIsolation.Mode, NetImpulse);
				WriteBodyContactOutputs(
					NetImpulse,
					bAnyValidContact,
					InvCmDt,
					GroundUp,
					OutContacts.BodyOffset(SlotIdx, BodyIdx),
					Slot.ContactAgeSteps[BodyIdx],
					OutContacts);
			}
		}
	});

	OutError.Reset();
	return true;
}
