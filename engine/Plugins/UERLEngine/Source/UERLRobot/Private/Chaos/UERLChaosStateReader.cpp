#include "Chaos/UERLChaosStateReader.h"

#include "Chaos/Collision/PBDCollisionConstraint.h"
#include "Chaos/Collision/ParticleCollisions.h"
#include "Chaos/ParticleHandle.h"
#include "Chaos/UERLChaosSlotRegistry.h"
#include "CollisionQueryParams.h"
#include "Engine/HitResult.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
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

	struct FBodySupportProbe
	{
		int32 SlotIdx = 0;
		int32 BodyIdx = 0;
		FTransform BodyWorld = FTransform::Identity;
		FBox BodyBounds = FBox(EForceInit::ForceInitToZero);
	};

	bool TestFootSupportRay(
		const UWorld& World,
		const FVector& Start,
		const FVector& End,
		const FVector& GroundUp,
		bool bSharedWorldObjectTrace,
		ECollisionChannel TraceChannel,
		const FCollisionQueryParams& QueryParams,
		TArray<FHitResult>& ScratchHits)
	{
		auto IsSupportHit = [GroundUp](const FHitResult& Hit)
		{
			return Hit.bBlockingHit
				&& FVector::DotProduct(Hit.ImpactNormal, GroundUp) >= GroundSupportNormalCosThreshold;
		};
		if (!bSharedWorldObjectTrace)
		{
			FHitResult Hit;
			if (!World.LineTraceSingleByChannel(Hit, Start, End, TraceChannel, QueryParams))
			{
				return false;
			}
			if (IsSupportHit(Hit))
			{
				return true;
			}
			ScratchHits.Reset();
			if (!World.LineTraceMultiByChannel(ScratchHits, Start, End, TraceChannel, QueryParams))
			{
				return false;
			}
			for (const FHitResult& MultiHit : ScratchHits)
			{
				if (IsSupportHit(MultiHit))
				{
					return true;
				}
			}
			return false;
		}
		static const FCollisionObjectQueryParams SharedObjectParams(ECC_WorldStatic);
		FHitResult SingleHit;
		if (!World.LineTraceSingleByObjectType(SingleHit, Start, End, SharedObjectParams, QueryParams))
		{
			return false;
		}
		if (IsSupportHit(SingleHit))
		{
			return true;
		}
		ScratchHits.Reset();
		if (!World.LineTraceMultiByObjectType(ScratchHits, Start, End, SharedObjectParams, QueryParams))
		{
			return false;
		}
		for (const FHitResult& Hit : ScratchHits)
		{
			if (IsSupportHit(Hit))
			{
				return true;
			}
		}
		return false;
	}

	void CaptureBodySupportProbe_AssumesLocked(
		const FUERLPhysicsModel& Model,
		const FUERLChaosSlotCache& Slot,
		int32 SlotIdx,
		int32 BodyIdx,
		TArray<FBodySupportProbe, TInlineAllocator<64>>& OutProbes)
	{
		FBodyInstance* Body = Slot.BodyInstances[BodyIdx];
		if (!Body)
		{
			return;
		}
		FTransform BodyWorld = Body->GetUnrealWorldTransform_AssumesLocked(true, true);
		if (BodyIdx == Model.RootBodyIndex && Model.SlotRootCanonicalTransform.IsValidIndex(SlotIdx))
		{
			BodyWorld = RecoverGenericRobotRootWorld(Model.SlotRootCanonicalTransform[SlotIdx], BodyWorld);
		}
		const FPhysicsActorHandle ActorHandle = Body->GetPhysicsActorHandle();
		if (!ActorHandle)
		{
			return;
		}
		const FBox BodyBounds = FPhysicsInterface::GetBounds_AssumesLocked(ActorHandle);
		if (!BodyBounds.IsValid)
		{
			return;
		}
		OutProbes.Add({ SlotIdx, BodyIdx, BodyWorld, BodyBounds });
	}

	void ResolveBodySupportProbes(
		const UWorld& World,
		const TArray<FUERLChaosSlotCache>& Slots,
		TConstArrayView<FBodySupportProbe> SupportProbes,
		FUERLPhysicsContacts& OutContacts)
	{
		TArray<FHitResult> ScratchHits;
		static const FCollisionQueryParams BaseQueryParams(SCENE_QUERY_STAT(UERLRobotFootSupport), false);
		for (const FBodySupportProbe& Probe : SupportProbes)
		{
			if (!Probe.BodyBounds.IsValid)
			{
				continue;
			}
			const FUERLChaosSlotCache& Slot = Slots[Probe.SlotIdx];
			const FVector GroundUp = Slot.Frame.GroundRotation.RotateVector(FVector::UpVector).GetSafeNormal();
			const bool bDeploymentChannel =
				Slot.TerrainQueryPurpose == EUERLTerrainQueryPurpose::DeploymentWorldStatic;
			const bool bSharedWorldObjectTrace =
				!bDeploymentChannel && Slot.CollisionProfile.Scope() == EUERLEnvironmentCollisionScope::SharedWorld;
			const ECollisionChannel TraceChannel = bDeploymentChannel
				? Slot.GroundTraceChannel
				: (bSharedWorldObjectTrace ? ECC_WorldStatic : Slot.CollisionProfile.Channel());

			FCollisionQueryParams QueryParams(BaseQueryParams);
			if (AActor* Owner = Slot.Owner.Get())
			{
				QueryParams.AddIgnoredActor(Owner);
			}

			const FVector BodyLocation = Probe.BodyWorld.GetLocation();
			const FVector BoundsCenter = Probe.BodyBounds.GetCenter();
			const FVector BoundsExtent = Probe.BodyBounds.GetExtent();
			const double LowestBoundsProjection =
				FVector::DotProduct(BoundsCenter, GroundUp)
				- FMath::Abs(GroundUp.X) * BoundsExtent.X
				- FMath::Abs(GroundUp.Y) * BoundsExtent.Y
				- FMath::Abs(GroundUp.Z) * BoundsExtent.Z;
			const double BodyProjection = FVector::DotProduct(BodyLocation, GroundUp);
			const FVector BottomProbe = BodyLocation + GroundUp * (LowestBoundsProjection - BodyProjection);
			const FVector Start = BottomProbe + GroundUp * 4.0;
			const FVector End = BottomProbe - GroundUp * 3.0;

			if (TestFootSupportRay(
				World, Start, End, GroundUp, bSharedWorldObjectTrace, TraceChannel, QueryParams, ScratchHits))
			{
				const int32 Offset = OutContacts.BodyOffset(Probe.SlotIdx, Probe.BodyIdx);
				OutContacts.bGroundSupported[Offset] = 1;
				OutContacts.bInContact[Offset] = 1;
			}
		}
	}

	void UpdateSlotContactAges(
		TConstArrayView<int32> SlotIndices,
		int32 BodiesPerSlot,
		TArray<FUERLChaosSlotCache>& Slots,
		FUERLPhysicsContacts& OutContacts)
	{
		for (const int32 SlotIdx : SlotIndices)
		{
			FUERLChaosSlotCache& Slot = Slots[SlotIdx];
			for (int32 BodyIdx = 0; BodyIdx < BodiesPerSlot; ++BodyIdx)
			{
				const int32 Offset = OutContacts.BodyOffset(SlotIdx, BodyIdx);
				const bool bInContact = OutContacts.bInContact[Offset] != 0;
				Slot.ContactAgeSteps[BodyIdx] = bInContact ? (Slot.ContactAgeSteps[BodyIdx] + 1) : 0;
				OutContacts.ContactAgeSteps[Offset] = Slot.ContactAgeSteps[BodyIdx];
			}
		}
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
	TArray<FBodySupportProbe, TInlineAllocator<64>> SupportProbes;
	SupportProbes.Reserve(SlotIndices.Num() * Model.BodiesPerSlot);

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
				const int32 Offset = OutContacts.BodyOffset(SlotIdx, BodyIdx);
				WriteBodyContactOutputs(
					NetImpulse,
					bAnyValidContact,
					InvCmDt,
					GroundUp,
					Offset,
					OutContacts);

				if (OutContacts.bGroundSupported[Offset] == 0)
				{
					CaptureBodySupportProbe_AssumesLocked(Model, Slot, SlotIdx, BodyIdx, SupportProbes);
				}
			}
		}
	});

	ResolveBodySupportProbes(World, Slots, SupportProbes, OutContacts);
	UpdateSlotContactAges(SlotIndices, Model.BodiesPerSlot, Slots, OutContacts);

	OutError.Reset();
	return true;
}
