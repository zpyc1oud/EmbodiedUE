#include "Chaos/UERLChaosSimCallback.h"

#include "Chaos/ChaosConstraintSettings.h"
#include "Chaos/ChaosEngineInterface.h"
#include "Chaos/Collision/PBDCollisionConstraint.h"
#include "Chaos/Collision/ParticleCollisions.h"
#include "Chaos/PBDJointConstraintData.h"
#include "Chaos/PBDJointConstraints.h"
#include "Chaos/ParticleHandle.h"
#include "Chaos/SimCallbackObject.h"
#include "Chaos/UERLChaosSlotRegistry.h"
#include "Components/PrimitiveComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/World.h"
#include "PBDRigidsSolver.h"
#include "Physics/Experimental/PhysScene_Chaos.h"
#include "PhysicsEngine/BodyInstance.h"
#include "PhysicsEngine/ConstraintInstance.h"
#include "PhysicsProxy/JointConstraintProxy.h"
#include "PhysicsProxy/SingleParticlePhysicsProxy.h"
#include "UERLActuatorLaw.h"
#include "UERLGenericRobotCommandApplier.h"
#include "UERLGenericRobotKinematics.h"

#include <limits>

namespace
{
	constexpr float GroundSupportForceThresholdN = 1.0e-3f;
	constexpr double GroundSupportNormalCosThreshold = 0.5;

	struct FSimDriveActuator
	{
		int32 SlotIdx = 0;
		int32 FlatJointIndex = INDEX_NONE;
		Chaos::FJointConstraintPhysicsProxy* JointProxy = nullptr;
		FPhysicsActorHandle Child = nullptr;
		FPhysicsActorHandle Parent = nullptr;
		FTransform ChildRefFrame = FTransform::Identity;
		FTransform ParentRefFrame = FTransform::Identity;
		EUERLJointCoordinate Coordinate = EUERLJointCoordinate::None;
		bool bTwist = false;
		double Stiffness = 0.0;
		double Damping = 0.0;
		double EffortLimit = 0.0;
		int32 FlatTargetIndex = INDEX_NONE;
	};

	struct FSimEffortActuator
	{
		int32 SlotIdx = 0;
		int32 FlatJointIndex = INDEX_NONE;
		FPhysicsActorHandle Child = nullptr;
		FPhysicsActorHandle Parent = nullptr;
		bool bParentSimulated = false;
		bool bPrismatic = false;
		FTransform ChildRefFrame = FTransform::Identity;
		FTransform ParentRefFrame = FTransform::Identity;
		EUERLJointCoordinate Coordinate = EUERLJointCoordinate::None;
		UERLRobot::FUERLActuatorLawConfig Law;
		int32 FlatTargetIndex = INDEX_NONE;
	};

	struct FSimInput : public Chaos::FSimCallbackInput
	{
		int32 NumSlots = 0;
		int32 BodiesPerSlot = 0;
		int32 JointsPerSlot = 0;
		int32 TargetsPerSlot = 0;
		int32 BaseSolverFrame = 0;
		double BaseSolverTime = 0.0;

		TArray<FPhysicsActorHandle> BodyProxies;
		TArray<Chaos::FUniqueIdx> FlatGroundUniqueIds;
		TArray<int32> SlotGroundOffsets;
		TArray<FVector> SlotGroundUps;
		TArray<uint8> SlotRequireGroundWhitelist;
		TArray<EUERLCollisionIsolationMode> SlotIsolationModes;
		TArray<FSimDriveActuator> DriveActuators;
		TArray<FSimEffortActuator> EffortActuators;

		TArray<float> Targets;
		TArray<float> VelocityTargets;
		TArray<float> FeedforwardEfforts;
		TArray<FVector> BodyForcesN;
		TArray<FVector> BodyTorquesNm;
		TArray<float> SlotTorqueScales;
		TArray<int32> ResetSlotIndices;
		TArray<int32> InvalidatedSlotIndices;

		bool bTopologyUpdated = false;
		bool bSlotGroundUpsUpdated = false;
		bool bTargetsUpdated = false;
		bool bWrenchesUpdated = false;
		bool bTorqueScalesUpdated = false;
		bool bUnregisterRequested = false;

		void Reset()
		{
			NumSlots = 0;
			BodiesPerSlot = 0;
			JointsPerSlot = 0;
			TargetsPerSlot = 0;
			BaseSolverFrame = 0;
			BaseSolverTime = 0.0;
			BodyProxies.Reset();
			FlatGroundUniqueIds.Reset();
			SlotGroundOffsets.Reset();
			SlotGroundUps.Reset();
			SlotRequireGroundWhitelist.Reset();
			SlotIsolationModes.Reset();
			DriveActuators.Reset();
			EffortActuators.Reset();
			Targets.Reset();
			VelocityTargets.Reset();
			FeedforwardEfforts.Reset();
			BodyForcesN.Reset();
			BodyTorquesNm.Reset();
			SlotTorqueScales.Reset();
			ResetSlotIndices.Reset();
			InvalidatedSlotIndices.Reset();
			bTopologyUpdated = false;
			bSlotGroundUpsUpdated = false;
			bTargetsUpdated = false;
			bWrenchesUpdated = false;
			bTorqueScalesUpdated = false;
			bUnregisterRequested = false;
		}
	};

	struct FSimOutput : public Chaos::FSimCallbackOutput
	{
		int32 SolverFrame = 0;
		double SolverTime = 0.0;
		double StepDt = 0.0;
		int32 NumSlots = 0;
		int32 BodiesPerSlot = 0;
		int32 JointsPerSlot = 0;
		TArray<FVector> BodyImpulses;
		TArray<FVector> BodyContactPointWeightedCm;
		TArray<double> BodyContactPointWeightSum;
		TArray<uint8> bBodyAnyContact;
		TArray<uint8> bBodyGroundContact;
		TArray<uint8> bBodyGroundSupported;
		TArray<float> JointAppliedTorque;

		void Reset()
		{
			SolverFrame = 0;
			SolverTime = 0.0;
			StepDt = 0.0;
			NumSlots = 0;
			BodiesPerSlot = 0;
			JointsPerSlot = 0;
			BodyImpulses.Reset();
			BodyContactPointWeightedCm.Reset();
			BodyContactPointWeightSum.Reset();
			bBodyAnyContact.Reset();
			bBodyGroundContact.Reset();
			bBodyGroundSupported.Reset();
			JointAppliedTorque.Reset();
		}
	};

	Chaos::FPhysicsSolver* ResolveWorldSolver(UWorld* World)
	{
		FPhysScene* Scene = World ? World->GetPhysicsScene() : nullptr;
		return Scene ? Scene->GetSolver() : nullptr;
	}

	UERLRobot::FUERLActuatorLawConfig MakeActuatorLawConfig(const FUERLActuatorConfig& Actuator)
	{
		const UERLRobot::EUERLActuatorLawMode Mode = Actuator.TargetMode == TEXT("effort")
			? UERLRobot::EUERLActuatorLawMode::Effort
			: UERLRobot::EUERLActuatorLawMode::Position;
		return { Actuator.Stiffness, Actuator.Damping, Actuator.EffortLimit, Mode };
	}

	bool IsDynamicBody(const Chaos::FRigidBodyHandle_Internal& Body)
	{
		const Chaos::EObjectStateType State = Body.ObjectState();
		return State == Chaos::EObjectStateType::Dynamic || State == Chaos::EObjectStateType::Sleeping;
	}

	bool IsContactStateAccepted(EUERLCollisionIsolationMode Mode, Chaos::EObjectStateType OtherState)
	{
		if (Mode == EUERLCollisionIsolationMode::SlotIsolatedChannel)
		{
			return true;
		}
		return OtherState == Chaos::EObjectStateType::Static
			|| OtherState == Chaos::EObjectStateType::Kinematic;
	}

	void ApplyDriveParamsPT(
		Chaos::FPBDJointConstraintHandle& HandlePT,
		const FSimDriveActuator& Drive,
		float TorqueScale)
	{
		Chaos::FPBDJointSettings Settings = HandlePT.GetSettings();
		Settings.bAngularSLerpPositionDriveEnabled = false;
		Settings.bAngularSLerpVelocityDriveEnabled = false;
		Settings.AngularDriveForceMode = Chaos::EJointForceMode::Force;
		if (TorqueScale <= 0.0f)
		{
			Settings.bAngularTwistPositionDriveEnabled = false;
			Settings.bAngularSwingPositionDriveEnabled = false;
			Settings.bAngularTwistVelocityDriveEnabled = false;
			Settings.bAngularSwingVelocityDriveEnabled = false;
			Settings.AngularDriveStiffness = Chaos::FVec3(0.0);
			Settings.AngularDriveDamping = Chaos::FVec3(0.0);
			Settings.AngularDriveMaxTorque = Chaos::FVec3(0.0);
		}
		else
		{
			Settings.bAngularTwistPositionDriveEnabled = Drive.bTwist;
			Settings.bAngularSwingPositionDriveEnabled = !Drive.bTwist;
			Settings.bAngularTwistVelocityDriveEnabled = Drive.bTwist;
			Settings.bAngularSwingVelocityDriveEnabled = !Drive.bTwist;
			const FUERLChaosAngularDriveGains Gains = ComputeUERLChaosAngularDriveGains(
				Drive.Stiffness, Drive.Damping, Drive.EffortLimit, TorqueScale);
			Settings.AngularDriveStiffness = Gains.StiffnessScale * Chaos::FVec3(Gains.StiffnessGT, Gains.StiffnessGT, Gains.StiffnessGT);
			Settings.AngularDriveDamping = Gains.DampingScale * Chaos::FVec3(Gains.DampingGT, Gains.DampingGT, Gains.DampingGT);
			Settings.AngularDriveMaxTorque = Chaos::FVec3(Gains.MaxTorqueGT, Gains.MaxTorqueGT, Gains.MaxTorqueGT);
		}
		HandlePT.SetSettings(Settings);
	}

	void ApplyDriveFeedforwardPT(const FSimDriveActuator& Drive, float FeedforwardNm, float TorqueScale)
	{
		if (TorqueScale <= 0.0f || !FMath::IsFinite(FeedforwardNm) || FMath::IsNearlyZero(FeedforwardNm)
			|| !Drive.Child || !Drive.Parent)
		{
			return;
		}
		Chaos::FRigidBodyHandle_Internal* Child = Drive.Child->GetPhysicsThreadAPI();
		Chaos::FRigidBodyHandle_Internal* Parent = Drive.Parent->GetPhysicsThreadAPI();
		if (!Child || !Parent)
		{
			return;
		}
		const FTransform ChildFrame = ComposeGenericConstraintFrameWorld(
			Drive.ChildRefFrame, FTransform(Child->R(), Child->X()));
		const FVector AxisWorld = ChildFrame.TransformVectorNoScale(
			GenericJointCoordinateAxis(Drive.Coordinate)).GetSafeNormal();
		if (AxisWorld.IsNearlyZero())
		{
			return;
		}
		const double Limit = FMath::Max(0.0, Drive.EffortLimit) * static_cast<double>(TorqueScale);
		const double Clamped = (Limit > 0.0)
			? FMath::Clamp(static_cast<double>(FeedforwardNm) * static_cast<double>(TorqueScale), -Limit, Limit)
			: static_cast<double>(FeedforwardNm) * static_cast<double>(TorqueScale);
		const FVector TorqueChaos = AxisWorld * static_cast<float>(ConvertGenericJointEffortToChaos(Clamped, Drive.Coordinate));
		if (IsDynamicBody(*Child))
		{
			FChaosEngineInterface::AddTorque_AssumesLocked(Drive.Child, TorqueChaos, true, false, true);
		}
		if (IsDynamicBody(*Parent))
		{
			FChaosEngineInterface::AddTorque_AssumesLocked(Drive.Parent, -TorqueChaos, true, false, true);
		}
	}

	float ComputeDriveAppliedTorquePT(
		const FSimDriveActuator& Drive,
		float Target,
		float VelTarget,
		float FeedforwardNm,
		float TorqueScale)
	{
		if (TorqueScale <= 0.0f || !FMath::IsFinite(Target) || !Drive.Child || !Drive.Parent)
		{
			return 0.0f;
		}
		Chaos::FRigidBodyHandle_Internal* Child = Drive.Child->GetPhysicsThreadAPI();
		Chaos::FRigidBodyHandle_Internal* Parent = Drive.Parent->GetPhysicsThreadAPI();
		if (!Child || !Parent)
		{
			return 0.0f;
		}
		const FTransform ChildFrame = ComposeGenericConstraintFrameWorld(
			Drive.ChildRefFrame, FTransform(Child->R(), Child->X()));
		const FTransform ParentFrame = ComposeGenericConstraintFrameWorld(
			Drive.ParentRefFrame, FTransform(Parent->R(), Parent->X()));
		const FVector AxisWorld = ChildFrame.TransformVectorNoScale(
			GenericJointCoordinateAxis(Drive.Coordinate)).GetSafeNormal();
		if (AxisWorld.IsNearlyZero())
		{
			return 0.0f;
		}
		const float Position = static_cast<float>(MeasureGenericJointPosition(ChildFrame, ParentFrame, Drive.Coordinate));
		const float Velocity = static_cast<float>(FVector::DotProduct(Child->W() - Parent->W(), AxisWorld));
		const float RelVel = Velocity - (FMath::IsFinite(VelTarget) ? VelTarget : 0.0f);
		const double FF = FMath::IsFinite(FeedforwardNm) ? static_cast<double>(FeedforwardNm) : 0.0;
		const double Raw = Drive.Stiffness * (static_cast<double>(Target) - static_cast<double>(Position))
			- Drive.Damping * static_cast<double>(RelVel) + FF;
		const double Limit = FMath::Max(0.0, Drive.EffortLimit);
		double Effort = (Limit > 0.0) ? FMath::Clamp(Raw, -Limit, Limit) : Raw;
		if (TorqueScale != 1.0f)
		{
			Effort *= static_cast<double>(TorqueScale);
		}
		return static_cast<float>(Effort);
	}

	float ApplyEffortActuatorPT(
		const FSimEffortActuator& Actuator,
		float Target,
		float VelTarget,
		float Feedforward,
		float TorqueScale)
	{
		if (TorqueScale <= 0.0f || !Actuator.Child || !Actuator.Parent)
		{
			return 0.0f;
		}
		Chaos::FRigidBodyHandle_Internal* Child = Actuator.Child->GetPhysicsThreadAPI();
		Chaos::FRigidBodyHandle_Internal* Parent = Actuator.Parent->GetPhysicsThreadAPI();
		if (!Child || !Parent)
		{
			return 0.0f;
		}
		const FTransform ChildFrame = ComposeGenericConstraintFrameWorld(
			Actuator.ChildRefFrame, FTransform(Child->R(), Child->X()));
		const FTransform ParentFrame = ComposeGenericConstraintFrameWorld(
			Actuator.ParentRefFrame, FTransform(Parent->R(), Parent->X()));
		const FVector AxisWorld = ChildFrame.TransformVectorNoScale(
			GenericJointCoordinateAxis(Actuator.Coordinate)).GetSafeNormal();
		if (AxisWorld.IsNearlyZero())
		{
			return 0.0f;
		}
		const float Position = static_cast<float>(MeasureGenericJointPosition(
			ChildFrame, ParentFrame, Actuator.Coordinate));
		const float Velocity = Actuator.bPrismatic
			? static_cast<float>(FVector::DotProduct(
				FChaosEngineInterface::GetWorldVelocityAtPoint_AssumesLocked(Child, ChildFrame.GetLocation())
				- FChaosEngineInterface::GetWorldVelocityAtPoint_AssumesLocked(Parent, ParentFrame.GetLocation()),
				AxisWorld) / 100.0)
			: static_cast<float>(FVector::DotProduct(Child->W() - Parent->W(), AxisWorld));
		const float EffVel = Velocity - (FMath::IsFinite(VelTarget) ? VelTarget : 0.0f);
		const double ValidFeedforward = FMath::IsFinite(Feedforward) ? static_cast<double>(Feedforward) : 0.0;
		double Effort = UERLRobot::ComputeUnifiedActuatorEffort(
			Actuator.Law, Target, Position, EffVel, ValidFeedforward);
		if (TorqueScale != 1.0f)
		{
			Effort *= static_cast<double>(TorqueScale);
		}
		const FVector Vector = AxisWorld * static_cast<float>(
			ConvertGenericJointEffortToChaos(Effort, Actuator.Coordinate));
		const bool bApplyParent = Actuator.bParentSimulated && IsDynamicBody(*Parent);
		if (Actuator.bPrismatic)
		{
			const FVector Anchor = (ChildFrame.GetLocation() + ParentFrame.GetLocation()) * 0.5;
			if (IsDynamicBody(*Child))
			{
				FChaosEngineInterface::AddForceAtPosition_AssumesLocked(Actuator.Child, Vector, Anchor, true, false, true);
			}
			if (bApplyParent)
			{
				FChaosEngineInterface::AddForceAtPosition_AssumesLocked(Actuator.Parent, -Vector, Anchor, true, false, true);
			}
		}
		else
		{
			if (IsDynamicBody(*Child))
			{
				FChaosEngineInterface::AddTorque_AssumesLocked(Actuator.Child, Vector, true, false, true);
			}
			if (bApplyParent)
			{
				FChaosEngineInterface::AddTorque_AssumesLocked(Actuator.Parent, -Vector, true, false, true);
			}
		}
		return static_cast<float>(Effort);
	}

	void AccumulateConstraintManifoldPointsPT(
		const Chaos::FPBDCollisionConstraint& Constraint,
		double ConstraintWeight,
		FVector& InOutWeightedPointCm,
		double& InOutWeightSum,
		FVector& InOutFallbackPointCm,
		int32& InOutFallbackCount)
	{
		const int32 NumPoints = Constraint.NumManifoldPoints();
		int32 ActiveCount = 0;
		FVector PointSumCm = FVector::ZeroVector;
		for (int32 Index = 0; Index < NumPoints; ++Index)
		{
			if (!Constraint.IsManifoldPointActive(Index))
			{
				continue;
			}
			const auto& Point = Constraint.GetManifoldPoint(Index).ContactPoint;
			const auto Pos0 = Constraint.GetShapeWorldTransform(0).TransformPositionNoScale(
				Chaos::FVec3(Point.ShapeContactPoints[0]));
			const auto Pos1 = Constraint.GetShapeWorldTransform(1).TransformPositionNoScale(
				Chaos::FVec3(Point.ShapeContactPoints[1]));
			PointSumCm += 0.5 * FVector(
				static_cast<double>(Pos0.X + Pos1.X),
				static_cast<double>(Pos0.Y + Pos1.Y),
				static_cast<double>(Pos0.Z + Pos1.Z));
			++ActiveCount;
		}
		if (ActiveCount > 0)
		{
			const FVector MeanPointCm = PointSumCm / static_cast<double>(ActiveCount);
			if (ConstraintWeight > 1.0e-6)
			{
				InOutWeightedPointCm += MeanPointCm * ConstraintWeight;
				InOutWeightSum += ConstraintWeight;
			}
			else
			{
				InOutFallbackPointCm += MeanPointCm;
				++InOutFallbackCount;
			}
		}
	}

	FVector ResolveSlotGroundUp(const FUERLChaosSlotCache& Slot)
	{
		const FVector Up = Slot.Frame.GroundRotation.RotateVector(FVector::UpVector).GetSafeNormal();
		return Up.IsNearlyZero() ? FVector::UpVector : Up;
	}

	bool SlotRequiresGroundWhitelist(const FUERLChaosSlotCache& Slot)
	{
		if (Slot.TerrainQueryPurpose == EUERLTerrainQueryPurpose::DeploymentWorldStatic)
		{
			return false;
		}
		if (Slot.TerrainQueryPurpose == EUERLTerrainQueryPurpose::ExplicitBinding)
		{
			return true;
		}
		const bool bSharedWorld = Slot.CollisionProfile.Scope() == EUERLEnvironmentCollisionScope::SharedWorld;
		return bSharedWorld && !Slot.TerrainQueryActors.IsEmpty();
	}

	bool AccumulateBodyCollisionsPT(
		Chaos::FPBDRigidParticleHandle* Particle,
		const TArray<Chaos::FGeometryParticleHandle*, TInlineAllocator<32>>& SlotParticles,
		TConstArrayView<Chaos::FUniqueIdx> SlotGroundIds,
		EUERLCollisionIsolationMode Mode,
		const FVector& GroundUp,
		bool bRequireGroundWhitelist,
		double InvCmDt,
		FVector& OutNetImpulse,
		FVector& OutWeightedPointCm,
		double& OutWeightSum,
		bool& bOutGroundContact,
		bool& bOutGroundSupported)
	{
		OutNetImpulse = FVector::ZeroVector;
		OutWeightedPointCm = FVector::ZeroVector;
		OutWeightSum = 0.0;
		bOutGroundContact = false;
		bOutGroundSupported = false;
		if (!Particle)
		{
			return false;
		}
		bool bAnyValidContact = false;
		FVector FallbackPointCm = FVector::ZeroVector;
		int32 FallbackCount = 0;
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
				if (!Other || SlotParticles.Contains(Other)
					|| !IsContactStateAccepted(Mode, Other->ObjectState()))
				{
					return Chaos::ECollisionVisitorResult::Continue;
				}
				const double Sign = (P0 == Particle) ? 1.0 : -1.0;
				const Chaos::FVec3f& Imp = Constraint.AccumulatedImpulse;
				const FVector ImpVec(
					Sign * static_cast<double>(Imp.X),
					Sign * static_cast<double>(Imp.Y),
					Sign * static_cast<double>(Imp.Z));
				OutNetImpulse += ImpVec;
				AccumulateConstraintManifoldPointsPT(
					Constraint, ImpVec.Size(), OutWeightedPointCm, OutWeightSum, FallbackPointCm, FallbackCount);
				const bool bPairIsGround = SlotGroundIds.Contains(Other->UniqueIdx());
				if (bPairIsGround)
				{
					bOutGroundContact = true;
				}
				if (!bRequireGroundWhitelist || bPairIsGround)
				{
					const FVector PairForce = ImpVec * InvCmDt;
					const double PairForceMag = PairForce.Size();
					const double PairNormalForce = FVector::DotProduct(PairForce, GroundUp);
					if (PairNormalForce > static_cast<double>(GroundSupportForceThresholdN)
						&& PairForceMag > static_cast<double>(GroundSupportForceThresholdN)
						&& (PairNormalForce / PairForceMag) >= GroundSupportNormalCosThreshold)
					{
						bOutGroundSupported = true;
					}
				}
				bAnyValidContact = true;
				return Chaos::ECollisionVisitorResult::Continue;
			});
		if (OutWeightSum <= 1.0e-6 && FallbackCount > 0)
		{
			OutWeightedPointCm = FallbackPointCm;
			OutWeightSum = static_cast<double>(FallbackCount);
		}
		return bAnyValidContact;
	}

	void ApplyExternalBodyWrenchesPT(
		TConstArrayView<FPhysicsActorHandle> BodyProxies,
		TConstArrayView<FVector> BodyForcesN,
		TConstArrayView<FVector> BodyTorquesNm)
	{
		if (BodyForcesN.IsEmpty() && BodyTorquesNm.IsEmpty())
		{
			return;
		}
		for (int32 Idx = 0; Idx < BodyProxies.Num(); ++Idx)
		{
			FPhysicsActorHandle Proxy = BodyProxies[Idx];
			Chaos::FRigidBodyHandle_Internal* Rigid = Proxy ? Proxy->GetPhysicsThreadAPI() : nullptr;
			if (!Rigid || !IsDynamicBody(*Rigid))
			{
				continue;
			}
			if (BodyForcesN.IsValidIndex(Idx) && !BodyForcesN[Idx].ContainsNaN() && !BodyForcesN[Idx].IsNearlyZero())
			{
				FChaosEngineInterface::AddForce_AssumesLocked(
					Proxy, BodyForcesN[Idx] * 100.0, true, false, true);
			}
			if (BodyTorquesNm.IsValidIndex(Idx) && !BodyTorquesNm[Idx].ContainsNaN() && !BodyTorquesNm[Idx].IsNearlyZero())
			{
				FChaosEngineInterface::AddTorque_AssumesLocked(
					Proxy, BodyTorquesNm[Idx] * 10000.0, true, false, true);
			}
		}
	}

	class FUERLChaosSimCallback final
		: public Chaos::TSimCallbackObject<
			FSimInput,
			FSimOutput,
			Chaos::ESimCallbackOptions::Presimulate
				| Chaos::ESimCallbackOptions::PostSolve
				| Chaos::ESimCallbackOptions::ParticleUnregister>
	{
	public:
		virtual FName GetFNameForStatId() const override
		{
			const static FLazyName StaticName("UERLChaosSimCallback");
			return StaticName;
		}

	private:
		void InvalidateSlotPT(int32 SlotIdx)
		{
			if (SlotIdx < 0 || SlotIdx >= NumSlots)
			{
				return;
			}
			if (!SlotInvalidatedPT.IsValidIndex(SlotIdx))
			{
				SlotInvalidatedPT.SetNumZeroed(NumSlots);
			}
			if (SlotInvalidatedPT[SlotIdx] != 0)
			{
				return;
			}
			SlotInvalidatedPT[SlotIdx] = 1;
			const int32 BodyBase = SlotIdx * BodiesPerSlot;
			for (int32 BodyIdx = 0; BodyIdx < BodiesPerSlot; ++BodyIdx)
			{
				const int32 FlatBody = BodyBase + BodyIdx;
				if (BodyProxies.IsValidIndex(FlatBody)) { BodyProxies[FlatBody] = nullptr; }
				if (BodyForcesN.IsValidIndex(FlatBody)) { BodyForcesN[FlatBody] = FVector::ZeroVector; }
				if (BodyTorquesNm.IsValidIndex(FlatBody)) { BodyTorquesNm[FlatBody] = FVector::ZeroVector; }
			}
			for (FSimDriveActuator& Drive : DriveActuators)
			{
				if (Drive.SlotIdx == SlotIdx)
				{
					Drive.JointProxy = nullptr;
					Drive.Child = nullptr;
					Drive.Parent = nullptr;
				}
			}
			for (FSimEffortActuator& Effort : EffortActuators)
			{
				if (Effort.SlotIdx == SlotIdx)
				{
					Effort.Child = nullptr;
					Effort.Parent = nullptr;
				}
			}
			const int32 JointBase = SlotIdx * JointsPerSlot;
			for (int32 JointIdx = 0; JointIdx < JointsPerSlot; ++JointIdx)
			{
				if (LatestJointTorques.IsValidIndex(JointBase + JointIdx))
				{
					LatestJointTorques[JointBase + JointIdx] = 0.0f;
				}
			}
		}

		void RetirePT()
		{
			bRetiredPT = true;
			NumSlots = 0;
			BodiesPerSlot = 0;
			JointsPerSlot = 0;
			TargetsPerSlot = 0;
			BodyProxies.Reset();
			FlatGroundUniqueIds.Reset();
			SlotGroundOffsets.Reset();
			SlotGroundUps.Reset();
			SlotRequireGroundWhitelist.Reset();
			SlotIsolationModes.Reset();
			DriveActuators.Reset();
			EffortActuators.Reset();
			LastAppliedDriveTargets.Reset();
			Targets.Reset();
			VelocityTargets.Reset();
			FeedforwardEfforts.Reset();
			BodyForcesN.Reset();
			BodyTorquesNm.Reset();
			SlotTorqueScales.Reset();
			LatestJointTorques.Reset();
			SlotInvalidatedPT.Reset();
			bDriveParamsDirty = false;
			bTargetsDirty = false;
		}

		void ConsumeInputPT(const FSimInput& Input)
		{
			if (Input.bUnregisterRequested)
			{
				RetirePT();
				return;
			}
			if (Input.bTopologyUpdated)
			{
				NumSlots = Input.NumSlots;
				BodiesPerSlot = Input.BodiesPerSlot;
				JointsPerSlot = Input.JointsPerSlot;
				TargetsPerSlot = Input.TargetsPerSlot;
				LatestJointTorques.SetNumZeroed(FMath::Max(0, NumSlots * JointsPerSlot));
				SlotInvalidatedPT.SetNumZeroed(FMath::Max(0, NumSlots));
				if (!bClockInitialized)
				{
					BaseSolverFrame = Input.BaseSolverFrame;
					BaseSolverTime = Input.BaseSolverTime;
					bClockInitialized = true;
				}
				BodyProxies = Input.BodyProxies;
				FlatGroundUniqueIds = Input.FlatGroundUniqueIds;
				SlotGroundOffsets = Input.SlotGroundOffsets;
				SlotGroundUps = Input.SlotGroundUps;
				SlotRequireGroundWhitelist = Input.SlotRequireGroundWhitelist;
				SlotIsolationModes = Input.SlotIsolationModes;
				DriveActuators = Input.DriveActuators;
				EffortActuators = Input.EffortActuators;
				LastAppliedDriveTargets.Init(std::numeric_limits<float>::quiet_NaN(), DriveActuators.Num());
				bDriveParamsDirty = true;
			}
			if (Input.bSlotGroundUpsUpdated && !Input.bTopologyUpdated)
			{
				SlotGroundUps = Input.SlotGroundUps;
			}
			if (!Input.InvalidatedSlotIndices.IsEmpty())
			{
				for (const int32 SlotIdx : Input.InvalidatedSlotIndices)
				{
					InvalidateSlotPT(SlotIdx);
				}
			}
			if (Input.bTorqueScalesUpdated || Input.bTopologyUpdated)
			{
				SlotTorqueScales = Input.SlotTorqueScales;
				for (float& Cached : LastAppliedDriveTargets)
				{
					Cached = std::numeric_limits<float>::quiet_NaN();
				}
				bDriveParamsDirty = true;
			}
			if (!Input.ResetSlotIndices.IsEmpty())
			{
				for (int32 DriveIdx = 0; DriveIdx < DriveActuators.Num(); ++DriveIdx)
				{
					if (Input.ResetSlotIndices.Contains(DriveActuators[DriveIdx].SlotIdx))
					{
						LastAppliedDriveTargets[DriveIdx] = std::numeric_limits<float>::quiet_NaN();
					}
				}
				for (const int32 ResetSlot : Input.ResetSlotIndices)
				{
					const int32 Base = ResetSlot * BodiesPerSlot;
					for (int32 B = 0; B < BodiesPerSlot; ++B)
					{
						if (BodyForcesN.IsValidIndex(Base + B)) { BodyForcesN[Base + B] = FVector::ZeroVector; }
						if (BodyTorquesNm.IsValidIndex(Base + B)) { BodyTorquesNm[Base + B] = FVector::ZeroVector; }
					}
					const int32 TargetBase = ResetSlot * TargetsPerSlot;
					for (int32 T = 0; T < TargetsPerSlot; ++T)
					{
						if (VelocityTargets.IsValidIndex(TargetBase + T)) { VelocityTargets[TargetBase + T] = 0.0f; }
						if (FeedforwardEfforts.IsValidIndex(TargetBase + T)) { FeedforwardEfforts[TargetBase + T] = 0.0f; }
					}
				}
				bTargetsDirty = true;
			}
			if (Input.bTargetsUpdated || Input.bTopologyUpdated)
			{
				Targets = Input.Targets;
				VelocityTargets = Input.VelocityTargets;
				FeedforwardEfforts = Input.FeedforwardEfforts;
				bTargetsDirty = true;
			}
			if (Input.bWrenchesUpdated || Input.bTopologyUpdated)
			{
				BodyForcesN = Input.BodyForcesN;
				BodyTorquesNm = Input.BodyTorquesNm;
			}
		}

		void ApplyDrivesPT()
		{
			bool bAllReady = true;
			for (int32 DriveIdx = 0; DriveIdx < DriveActuators.Num(); ++DriveIdx)
			{
				const FSimDriveActuator& Drive = DriveActuators[DriveIdx];
				if (SlotInvalidatedPT.IsValidIndex(Drive.SlotIdx) && SlotInvalidatedPT[Drive.SlotIdx] != 0)
				{
					continue;
				}
				Chaos::FPBDJointConstraintHandle* HandlePT = Drive.JointProxy ? Drive.JointProxy->GetHandle() : nullptr;
				if (!HandlePT)
				{
					bAllReady = false;
					continue;
				}
				const float TorqueScale = SlotTorqueScales.IsValidIndex(Drive.SlotIdx)
					? SlotTorqueScales[Drive.SlotIdx] : 1.0f;
				if (bDriveParamsDirty)
				{
					ApplyDriveParamsPT(*HandlePT, Drive, TorqueScale);
				}
				if (TorqueScale > 0.0f && Targets.IsValidIndex(Drive.FlatTargetIndex))
				{
					const float Target = Targets[Drive.FlatTargetIndex];
					const float VelTarget = VelocityTargets.IsValidIndex(Drive.FlatTargetIndex)
						? VelocityTargets[Drive.FlatTargetIndex] : 0.0f;
					const float Feedforward = FeedforwardEfforts.IsValidIndex(Drive.FlatTargetIndex)
						? FeedforwardEfforts[Drive.FlatTargetIndex] : 0.0f;
					if (FMath::IsFinite(Target))
					{
						float& Cached = LastAppliedDriveTargets[DriveIdx];
						if (bDriveParamsDirty || bTargetsDirty || !FMath::IsFinite(Cached) || Cached != Target)
						{
							Cached = Target;
							HandlePT->SetAngularDrivePositionTarget(
								FQuat(GenericJointCoordinateAxis(Drive.Coordinate), Target));
							HandlePT->SetAngularDriveVelocityTarget(
								GenericJointCoordinateAxis(Drive.Coordinate) * (FMath::IsFinite(VelTarget) ? VelTarget : 0.0f));
						}
						ApplyDriveFeedforwardPT(Drive, Feedforward, TorqueScale);
						if (LatestJointTorques.IsValidIndex(Drive.FlatJointIndex))
						{
							LatestJointTorques[Drive.FlatJointIndex] = ComputeDriveAppliedTorquePT(
								Drive, Target, VelTarget, Feedforward, TorqueScale);
						}
					}
				}
			}
			if (bAllReady)
			{
				bDriveParamsDirty = false;
				bTargetsDirty = false;
			}
		}

		virtual void OnPreSimulate_Internal() override
		{
			if (const FSimInput* Input = GetConsumerInput_Internal())
			{
				ConsumeInputPT(*Input);
			}
			if (bRetiredPT)
			{
				return;
			}
			for (float& Torque : LatestJointTorques)
			{
				Torque = 0.0f;
			}
			ApplyDrivesPT();
			for (const FSimEffortActuator& Actuator : EffortActuators)
			{
				if (SlotInvalidatedPT.IsValidIndex(Actuator.SlotIdx) && SlotInvalidatedPT[Actuator.SlotIdx] != 0)
				{
					continue;
				}
				const float TorqueScale = SlotTorqueScales.IsValidIndex(Actuator.SlotIdx)
					? SlotTorqueScales[Actuator.SlotIdx] : 1.0f;
				if (TorqueScale > 0.0f && Targets.IsValidIndex(Actuator.FlatTargetIndex))
				{
					const float VelTarget = VelocityTargets.IsValidIndex(Actuator.FlatTargetIndex)
						? VelocityTargets[Actuator.FlatTargetIndex] : 0.0f;
					const float Feedforward = FeedforwardEfforts.IsValidIndex(Actuator.FlatTargetIndex)
						? FeedforwardEfforts[Actuator.FlatTargetIndex] : 0.0f;
					const float Applied = ApplyEffortActuatorPT(
						Actuator, Targets[Actuator.FlatTargetIndex], VelTarget, Feedforward, TorqueScale);
					if (LatestJointTorques.IsValidIndex(Actuator.FlatJointIndex))
					{
						LatestJointTorques[Actuator.FlatJointIndex] = Applied;
					}
				}
			}
			ApplyExternalBodyWrenchesPT(BodyProxies, BodyForcesN, BodyTorquesNm);
		}

		virtual void OnParticleUnregistered_Internal(
			TArray<TTuple<Chaos::FUniqueIdx, Chaos::FSingleParticlePhysicsProxy*>>& UnregisteredProxies) override
		{
			if (bRetiredPT || UnregisteredProxies.IsEmpty() || BodyProxies.IsEmpty() || BodiesPerSlot <= 0 || NumSlots <= 0)
			{
				return;
			}
			TSet<Chaos::FSingleParticlePhysicsProxy*> UnregSet;
			UnregSet.Reserve(UnregisteredProxies.Num());
			for (const auto& Entry : UnregisteredProxies)
			{
				if (Chaos::FSingleParticlePhysicsProxy* Proxy = Entry.Get<1>())
				{
					UnregSet.Add(Proxy);
				}
			}
			for (int32 SlotIdx = 0; SlotIdx < NumSlots; ++SlotIdx)
			{
				if (SlotInvalidatedPT.IsValidIndex(SlotIdx) && SlotInvalidatedPT[SlotIdx] != 0)
				{
					continue;
				}
				const int32 SlotBase = SlotIdx * BodiesPerSlot;
				for (int32 BodyIdx = 0; BodyIdx < BodiesPerSlot; ++BodyIdx)
				{
					if (BodyProxies.IsValidIndex(SlotBase + BodyIdx)
						&& BodyProxies[SlotBase + BodyIdx]
						&& UnregSet.Contains(BodyProxies[SlotBase + BodyIdx]))
					{
						InvalidateSlotPT(SlotIdx);
						break;
					}
				}
			}
		}

		virtual void OnPostSolve_Internal() override
		{
			if (bRetiredPT)
			{
				return;
			}
			const double StepDt = static_cast<double>(GetDeltaTime_Internal());
			if (!FMath::IsFinite(StepDt) || StepDt <= 0.0)
			{
				return;
			}
			CompletedSteps += 1;
			AccumulatedSolverTime += StepDt;

			int32 Frame = BaseSolverFrame + CompletedSteps;
			double SolverTime = BaseSolverTime + AccumulatedSolverTime;
			if (Chaos::FPhysicsSolver* PhysicsSolver = static_cast<Chaos::FPhysicsSolver*>(GetSolver()))
			{
				Frame = FMath::Max(PhysicsSolver->GetCurrentFrame(), Frame);
				SolverTime = FMath::Max(static_cast<double>(PhysicsSolver->GetSolverTime()), SolverTime);
			}

			FSimOutput& Output = GetProducerOutputData_Internal();
			Output.SolverFrame = Frame;
			Output.SolverTime = SolverTime;
			Output.StepDt = StepDt;
			Output.NumSlots = NumSlots;
			Output.BodiesPerSlot = BodiesPerSlot;
			Output.JointsPerSlot = JointsPerSlot;
			Output.JointAppliedTorque = LatestJointTorques;

			const int32 TotalBodies = NumSlots * BodiesPerSlot;
			Output.BodyImpulses.SetNumZeroed(TotalBodies);
			Output.BodyContactPointWeightedCm.SetNumZeroed(TotalBodies);
			Output.BodyContactPointWeightSum.SetNumZeroed(TotalBodies);
			Output.bBodyAnyContact.SetNumZeroed(TotalBodies);
			Output.bBodyGroundContact.SetNumZeroed(TotalBodies);
			Output.bBodyGroundSupported.SetNumZeroed(TotalBodies);
			if (TotalBodies <= 0 || BodyProxies.Num() < TotalBodies)
			{
				return;
			}

			const double InvCmDt = 1.0 / (100.0 * StepDt);
			TArray<Chaos::FGeometryParticleHandle*, TInlineAllocator<32>> SlotParticles;
			for (int32 SlotIdx = 0; SlotIdx < NumSlots; ++SlotIdx)
			{
				if (SlotInvalidatedPT.IsValidIndex(SlotIdx) && SlotInvalidatedPT[SlotIdx] != 0)
				{
					continue;
				}
				const int32 SlotBase = SlotIdx * BodiesPerSlot;
				const EUERLCollisionIsolationMode Mode = SlotIsolationModes.IsValidIndex(SlotIdx)
					? SlotIsolationModes[SlotIdx]
					: EUERLCollisionIsolationMode::SharedWorldGroup;
				const FVector GroundUp = SlotGroundUps.IsValidIndex(SlotIdx)
					? SlotGroundUps[SlotIdx]
					: FVector::UpVector;
				const bool bRequireGroundWhitelist = SlotRequireGroundWhitelist.IsValidIndex(SlotIdx)
					&& SlotRequireGroundWhitelist[SlotIdx] != 0;
				SlotParticles.Reset();
				for (int32 BodyIdx = 0; BodyIdx < BodiesPerSlot; ++BodyIdx)
				{
					FPhysicsActorHandle Proxy = BodyProxies[SlotBase + BodyIdx];
					if (Chaos::FGeometryParticleHandle* Handle = Proxy ? Proxy->GetHandle_LowLevel() : nullptr)
					{
						SlotParticles.Add(Handle);
					}
				}
				TConstArrayView<Chaos::FUniqueIdx> SlotGroundIds;
				if (SlotGroundOffsets.IsValidIndex(SlotIdx + 1))
				{
					const int32 GroundStart = SlotGroundOffsets[SlotIdx];
					const int32 GroundEnd = SlotGroundOffsets[SlotIdx + 1];
					if (GroundStart >= 0 && GroundEnd >= GroundStart && GroundEnd <= FlatGroundUniqueIds.Num())
					{
						SlotGroundIds = MakeArrayView(
							FlatGroundUniqueIds.GetData() + GroundStart,
							GroundEnd - GroundStart);
					}
				}
				for (int32 BodyIdx = 0; BodyIdx < BodiesPerSlot; ++BodyIdx)
				{
					FPhysicsActorHandle Proxy = BodyProxies[SlotBase + BodyIdx];
					Chaos::FGeometryParticleHandle* Handle = Proxy ? Proxy->GetHandle_LowLevel() : nullptr;
					Chaos::FPBDRigidParticleHandle* Rigid = Handle ? Handle->CastToRigidParticle() : nullptr;
					FVector NetImpulse = FVector::ZeroVector;
					FVector WeightedPointCm = FVector::ZeroVector;
					double WeightSum = 0.0;
					bool bGroundHit = false;
					bool bGroundSupported = false;
					const bool bAnyContact = AccumulateBodyCollisionsPT(
						Rigid,
						SlotParticles,
						SlotGroundIds,
						Mode,
						GroundUp,
						bRequireGroundWhitelist,
						InvCmDt,
						NetImpulse,
						WeightedPointCm,
						WeightSum,
						bGroundHit,
						bGroundSupported);
					Output.BodyImpulses[SlotBase + BodyIdx] = NetImpulse;
					Output.BodyContactPointWeightedCm[SlotBase + BodyIdx] = WeightedPointCm;
					Output.BodyContactPointWeightSum[SlotBase + BodyIdx] = WeightSum;
					Output.bBodyAnyContact[SlotBase + BodyIdx] = bAnyContact ? 1 : 0;
					Output.bBodyGroundContact[SlotBase + BodyIdx] = bGroundHit ? 1 : 0;
					Output.bBodyGroundSupported[SlotBase + BodyIdx] = bGroundSupported ? 1 : 0;
				}
			}
		}

		int32 NumSlots = 0;
		int32 BodiesPerSlot = 0;
		int32 JointsPerSlot = 0;
		int32 TargetsPerSlot = 0;
		int32 BaseSolverFrame = 0;
		double BaseSolverTime = 0.0;
		bool bClockInitialized = false;
		int32 CompletedSteps = 0;
		double AccumulatedSolverTime = 0.0;

		TArray<FPhysicsActorHandle> BodyProxies;
		TArray<Chaos::FUniqueIdx> FlatGroundUniqueIds;
		TArray<int32> SlotGroundOffsets;
		TArray<FVector> SlotGroundUps;
		TArray<uint8> SlotRequireGroundWhitelist;
		TArray<EUERLCollisionIsolationMode> SlotIsolationModes;
		TArray<FSimDriveActuator> DriveActuators;
		TArray<FSimEffortActuator> EffortActuators;
		TArray<float> LastAppliedDriveTargets;
		TArray<float> Targets;
		TArray<float> VelocityTargets;
		TArray<float> FeedforwardEfforts;
		TArray<FVector> BodyForcesN;
		TArray<FVector> BodyTorquesNm;
		TArray<float> SlotTorqueScales;
		TArray<float> LatestJointTorques;
		TArray<uint8> SlotInvalidatedPT;
		bool bDriveParamsDirty = false;
		bool bTargetsDirty = false;
		bool bRetiredPT = false;
	};

	double ResolveActuatorOverride(TConstArrayView<float> Overrides, int32 FlatIndex, double Fallback)
	{
		return Overrides.IsValidIndex(FlatIndex) ? static_cast<double>(Overrides[FlatIndex]) : Fallback;
	}

	Chaos::FJointConstraintPhysicsProxy* ResolveJointProxy(FConstraintInstance& Constraint)
	{
		const FPhysicsConstraintHandle& HandleRef = Constraint.ConstraintHandle;
		if (!HandleRef.IsValid() || !HandleRef.Constraint->IsType(Chaos::EConstraintType::JointConstraintType))
		{
			return nullptr;
		}
		Chaos::FJointConstraint* JointConstraint = static_cast<Chaos::FJointConstraint*>(HandleRef.Constraint);
		return JointConstraint ? JointConstraint->GetProxy<Chaos::FJointConstraintPhysicsProxy>() : nullptr;
	}

	bool AppendSlotActuators(
		int32 SlotIdx,
		const FUERLPhysicsModel& Model,
		const FUERLChaosSlotCache& Slot,
		TArray<FSimDriveActuator>& OutDrives,
		TArray<FSimEffortActuator>& OutEfforts,
		FString& OutError)
	{
		const int32 TargetsPerSlot = Model.Actuators.Num();
		for (const FUERLActuatorConfig& Actuator : Model.Actuators)
		{
			const FUERLJointTopology* Joint = Model.Topology.Joints.IsValidIndex(Actuator.JointIndex)
				? &Model.Topology.Joints[Actuator.JointIndex] : nullptr;
			FConstraintInstance* Constraint = Joint && Slot.Constraints.IsValidIndex(Actuator.JointIndex)
				? Slot.Constraints[Actuator.JointIndex] : nullptr;
			if (!Constraint)
			{
				OutError = FString::Printf(
					TEXT("Chaos callback actuator '%s' on Slot %d has no runtime constraint"),
					*Actuator.JointName.ToString(), SlotIdx);
				return false;
			}
			const int32 FlatTargetIndex = SlotIdx * TargetsPerSlot + Actuator.Index;
			const int32 FlatJointIndex = SlotIdx * Model.JointsPerSlot + Actuator.JointIndex;
			const double EffStiffness = ResolveActuatorOverride(Model.ActuatorStiffness, FlatTargetIndex, Actuator.Stiffness);
			const double EffDamping = ResolveActuatorOverride(Model.ActuatorDamping, FlatTargetIndex, Actuator.Damping);
			const double EffLimit = ResolveActuatorOverride(Model.ActuatorEffortLimit, FlatTargetIndex, Actuator.EffortLimit);
			FBodyInstance* ChildBody = Slot.BodyInstances.IsValidIndex(Joint->ChildBodyIndex)
				? Slot.BodyInstances[Joint->ChildBodyIndex] : nullptr;
			FBodyInstance* ParentBody = Slot.BodyInstances.IsValidIndex(Joint->ParentBodyIndex)
				? Slot.BodyInstances[Joint->ParentBodyIndex] : nullptr;
			FPhysicsActorHandle ChildHandle = ChildBody ? ChildBody->GetPhysicsActorHandle() : nullptr;
			FPhysicsActorHandle ParentHandle = ParentBody ? ParentBody->GetPhysicsActorHandle() : nullptr;
			if (IsGenericRobotDriveActuator(Actuator))
			{
				Chaos::FJointConstraintPhysicsProxy* JointProxy = ResolveJointProxy(*Constraint);
				if (!JointProxy)
				{
					OutError = FString::Printf(
						TEXT("Chaos callback drive actuator '%s' on Slot %d has no Chaos joint proxy"),
						*Actuator.JointName.ToString(), SlotIdx);
					return false;
				}
				FSimDriveActuator& Drive = OutDrives.AddDefaulted_GetRef();
				Drive.SlotIdx = SlotIdx;
				Drive.FlatJointIndex = FlatJointIndex;
				Drive.JointProxy = JointProxy;
				Drive.Child = ChildHandle;
				Drive.Parent = ParentHandle;
				Drive.ChildRefFrame = Constraint->GetRefFrame(EConstraintFrame::Frame1);
				Drive.ParentRefFrame = Constraint->GetRefFrame(EConstraintFrame::Frame2);
				Drive.Coordinate = Joint->Coordinate;
				Drive.bTwist = Actuator.Coordinate == UERLJointCoordinateName(EUERLJointCoordinate::Twist);
				Drive.Stiffness = EffStiffness;
				Drive.Damping = EffDamping;
				Drive.EffortLimit = EffLimit;
				Drive.FlatTargetIndex = FlatTargetIndex;
				continue;
			}
			if (!ChildHandle || !ParentHandle)
			{
				OutError = FString::Printf(
					TEXT("Chaos callback effort actuator '%s' on Slot %d has no physics body handles"),
					*Actuator.JointName.ToString(), SlotIdx);
				return false;
			}
			FSimEffortActuator& Effort = OutEfforts.AddDefaulted_GetRef();
			Effort.SlotIdx = SlotIdx;
			Effort.FlatJointIndex = FlatJointIndex;
			Effort.Child = ChildHandle;
			Effort.Parent = ParentHandle;
			Effort.bParentSimulated = Model.Topology.BodyMotionTypes.IsValidIndex(Joint->ParentBodyIndex)
				&& Model.Topology.BodyMotionTypes[Joint->ParentBodyIndex] == EUERLBodyMotionType::Simulated;
			Effort.bPrismatic = Actuator.CoordinateType == TEXT("prismatic");
			Effort.ChildRefFrame = Constraint->GetRefFrame(EConstraintFrame::Frame1);
			Effort.ParentRefFrame = Constraint->GetRefFrame(EConstraintFrame::Frame2);
			Effort.Coordinate = Joint->Coordinate;
			Effort.Law = MakeActuatorLawConfig(Actuator);
			Effort.Law.Stiffness = EffStiffness;
			Effort.Law.Damping = EffDamping;
			Effort.Law.EffortLimit = EffLimit;
			Effort.FlatTargetIndex = FlatTargetIndex;
		}
		return true;
	}

	template <typename T>
	void PackSlotSlices(
		TConstArrayView<FUERLChaosSlotCache> InSlots,
		int32 CountPerSlot,
		const TArray<T> FUERLChaosSlotCache::* Member,
		TArray<T>& OutFlat)
	{
		const int32 SlotCount = InSlots.Num();
		bool bAny = false;
		for (int32 S = 0; S < SlotCount; ++S)
		{
			if ((InSlots[S].*Member).Num() >= CountPerSlot)
			{
				bAny = true;
				break;
			}
		}
		if (!bAny || CountPerSlot <= 0)
		{
			OutFlat.Reset();
			return;
		}
		OutFlat.SetNumZeroed(SlotCount * CountPerSlot);
		for (int32 S = 0; S < SlotCount; ++S)
		{
			const TArray<T>& Src = InSlots[S].*Member;
			if (Src.Num() >= CountPerSlot)
			{
				FMemory::Memcpy(
					OutFlat.GetData() + S * CountPerSlot,
					Src.GetData(),
					static_cast<SIZE_T>(CountPerSlot) * sizeof(T));
			}
		}
	}

	void WriteBodyContactEntry(
		const FVector& NetImpulse,
		const FVector& ContactPointWeightedCm,
		double ContactPointWeightSum,
		bool bAnyContact,
		bool bGroundContact,
		bool bGroundSupported,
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
		const bool bInContact = bAnyContact || ForceMag > GroundSupportForceThresholdN;

		OutContacts.NetForceNewtons[Offset] = NetForce;
		OutContacts.NormalForceNewtons[Offset] = FMath::Max(0.0f, NormalForce);
		OutContacts.ContactNormal[Offset] = WeightedNormal;
		OutContacts.ContactPointMeters[Offset] = (ContactPointWeightSum > 1.0e-6)
			? ((ContactPointWeightedCm / ContactPointWeightSum) * UERLPhysicsUnits::CmToMeters)
			: FVector::ZeroVector;
		OutContacts.bInContact[Offset] = bInContact ? 1 : 0;
		OutContacts.bGroundContact[Offset] = bGroundContact ? 1 : 0;
		OutContacts.bGroundSupported[Offset] = bGroundSupported ? 1 : 0;
	}
}

class FUERLChaosSimCallbackHost::FImpl
{
public:
	TWeakObjectPtr<UWorld> World;
	FUERLChaosSimCallback* Callback = nullptr;

	int32 NumSlots = 0;
	int32 BodiesPerSlot = 0;
	int32 JointsPerSlot = 0;
	int32 TargetsPerSlot = 0;

	mutable bool bHasCompletedClock = false;
	mutable FUERLSolverClockSnapshot CachedClock;
	mutable TArray<FVector> LatestImpulses;
	mutable TArray<FVector> LatestPointWeightedCm;
	mutable TArray<double> LatestPointWeightSum;
	mutable TArray<uint8> LatestAnyContact;
	mutable TArray<uint8> LatestGroundContact;
	mutable TArray<uint8> LatestGroundSupported;
	mutable double LatestContactDt = 0.0;
	mutable TArray<float> LatestJointTorques;

	void ResetContactBuffers(int32 InNumSlots, int32 InBodiesPerSlot, int32 InJointsPerSlot)
	{
		const int32 Total = FMath::Max(0, InNumSlots * InBodiesPerSlot);
		LatestImpulses.SetNumZeroed(Total);
		LatestPointWeightedCm.SetNumZeroed(Total);
		LatestPointWeightSum.SetNumZeroed(Total);
		LatestAnyContact.SetNumZeroed(Total);
		LatestGroundContact.SetNumZeroed(Total);
		LatestGroundSupported.SetNumZeroed(Total);
		LatestContactDt = 0.0;
		LatestJointTorques.SetNumZeroed(FMath::Max(0, InNumSlots * InJointsPerSlot));
	}

	bool PopulateTopologyInput(
		Chaos::FPhysicsSolver& Solver,
		const FUERLPhysicsModel& Model,
		TConstArrayView<FUERLChaosSlotCache> Slots,
		FSimInput& Input,
		FString& OutError) const
	{
		const int32 TotalBodies = Model.NumSlots * Model.BodiesPerSlot;
		const int32 TargetsCount = Model.Actuators.Num();
		Input.NumSlots = Model.NumSlots;
		Input.BodiesPerSlot = Model.BodiesPerSlot;
		Input.JointsPerSlot = Model.JointsPerSlot;
		Input.TargetsPerSlot = TargetsCount;
		Input.BaseSolverFrame = Solver.GetCurrentFrame();
		Input.BaseSolverTime = static_cast<double>(Solver.GetSolverTime());
		Input.BodyProxies.SetNumZeroed(TotalBodies);
		Input.FlatGroundUniqueIds.Reset();
		Input.SlotGroundOffsets.SetNum(Model.NumSlots + 1);
		Input.SlotGroundUps.SetNum(Model.NumSlots);
		Input.SlotRequireGroundWhitelist.SetNum(Model.NumSlots);
		Input.SlotIsolationModes.SetNum(Model.NumSlots);
		Input.DriveActuators.Reset();
		Input.EffortActuators.Reset();
		Input.Targets.SetNumZeroed(Model.NumSlots * TargetsCount);
		Input.SlotTorqueScales.SetNum(Model.NumSlots);

		for (int32 SlotIdx = 0; SlotIdx < Model.NumSlots; ++SlotIdx)
		{
			const FUERLChaosSlotCache& Slot = Slots[SlotIdx];
			Input.SlotGroundOffsets[SlotIdx] = Input.FlatGroundUniqueIds.Num();
			Input.SlotGroundUps[SlotIdx] = ResolveSlotGroundUp(Slot);
			Input.SlotRequireGroundWhitelist[SlotIdx] = SlotRequiresGroundWhitelist(Slot) ? 1 : 0;
			Input.SlotIsolationModes[SlotIdx] = Slot.CollisionIsolation.Mode;
			Input.SlotTorqueScales[SlotIdx] = Slot.TorqueScale;
			for (int32 BodyIdx = 0; BodyIdx < Model.BodiesPerSlot; ++BodyIdx)
			{
				FBodyInstance* Body = Slot.BodyInstances.IsValidIndex(BodyIdx) ? Slot.BodyInstances[BodyIdx] : nullptr;
				Input.BodyProxies[SlotIdx * Model.BodiesPerSlot + BodyIdx] =
					Body ? Body->GetPhysicsActorHandle() : nullptr;
			}
			for (const TWeakObjectPtr<UPrimitiveComponent>& WeakGround : Slot.PermittedContactGroundComponents)
			{
				UPrimitiveComponent* GroundComp = WeakGround.Get();
				FBodyInstance* GroundBody = GroundComp ? GroundComp->GetBodyInstance() : nullptr;
				if (FPhysicsActorHandle GroundHandle = GroundBody ? GroundBody->GetPhysicsActorHandle() : nullptr)
				{
					Input.FlatGroundUniqueIds.Add(GroundHandle->GetGameThreadAPI().UniqueIdx());
				}
			}
			if (TargetsCount > 0 && Slot.CachedTargets.Num() >= TargetsCount)
			{
				FMemory::Memcpy(
					Input.Targets.GetData() + SlotIdx * TargetsCount,
					Slot.CachedTargets.GetData(),
					static_cast<SIZE_T>(TargetsCount) * sizeof(float));
			}
			if (!AppendSlotActuators(SlotIdx, Model, Slot, Input.DriveActuators, Input.EffortActuators, OutError))
			{
				return false;
			}
		}
		Input.SlotGroundOffsets[Model.NumSlots] = Input.FlatGroundUniqueIds.Num();

		if (TargetsCount > 0)
		{
			PackSlotSlices(Slots, TargetsCount, &FUERLChaosSlotCache::CachedVelocityTargets, Input.VelocityTargets);
			PackSlotSlices(Slots, TargetsCount, &FUERLChaosSlotCache::CachedFeedforwardEfforts, Input.FeedforwardEfforts);
		}
		PackSlotSlices(Slots, Model.BodiesPerSlot, &FUERLChaosSlotCache::CachedBodyForcesN, Input.BodyForcesN);
		PackSlotSlices(Slots, Model.BodiesPerSlot, &FUERLChaosSlotCache::CachedBodyTorquesNm, Input.BodyTorquesNm);
		Input.bTopologyUpdated = true;
		Input.bSlotGroundUpsUpdated = true;
		Input.bTargetsUpdated = true;
		Input.bWrenchesUpdated = true;
		Input.bTorqueScalesUpdated = true;
		return true;
	}

	void RecordLatestContactOutput(const FSimOutput& Output, int32 ExpectedTotal) const
	{
		if (ExpectedTotal <= 0
			|| Output.NumSlots != NumSlots
			|| Output.BodiesPerSlot != BodiesPerSlot
			|| Output.BodyImpulses.Num() != ExpectedTotal
			|| Output.bBodyAnyContact.Num() != ExpectedTotal
			|| Output.StepDt <= 0.0)
		{
			return;
		}
		LatestContactDt = Output.StepDt;
		LatestImpulses = Output.BodyImpulses;
		LatestAnyContact = Output.bBodyAnyContact;
		if (Output.BodyContactPointWeightedCm.Num() == ExpectedTotal
			&& Output.BodyContactPointWeightSum.Num() == ExpectedTotal)
		{
			LatestPointWeightedCm = Output.BodyContactPointWeightedCm;
			LatestPointWeightSum = Output.BodyContactPointWeightSum;
		}
		else
		{
			LatestPointWeightedCm.SetNumZeroed(ExpectedTotal);
			LatestPointWeightSum.SetNumZeroed(ExpectedTotal);
		}
		if (Output.bBodyGroundContact.Num() == ExpectedTotal)
		{
			LatestGroundContact = Output.bBodyGroundContact;
		}
		else
		{
			LatestGroundContact.SetNumZeroed(ExpectedTotal);
		}
		if (Output.bBodyGroundSupported.Num() == ExpectedTotal)
		{
			LatestGroundSupported = Output.bBodyGroundSupported;
		}
		else
		{
			LatestGroundSupported.SetNumZeroed(ExpectedTotal);
		}
	}

	void DrainOutputs() const
	{
		if (!Callback || !World.IsValid())
		{
			return;
		}
		const int32 ExpectedTotal = NumSlots * BodiesPerSlot;
		while (Chaos::TSimCallbackOutputHandle<FSimOutput> Output = Callback->PopOutputData_External())
		{
			if (FMath::IsFinite(Output->SolverTime) && FMath::IsFinite(Output->StepDt))
			{
				if (!bHasCompletedClock || Output->SolverFrame >= CachedClock.Frame)
				{
					CachedClock.Frame = Output->SolverFrame;
					CachedClock.SolverTime = Output->SolverTime;
					CachedClock.LastDt = Output->StepDt;
					bHasCompletedClock = true;
				}
			}
			RecordLatestContactOutput(*Output, ExpectedTotal);
			const int32 ExpectedJoints = NumSlots * JointsPerSlot;
			if (ExpectedJoints > 0
				&& Output->JointsPerSlot == JointsPerSlot
				&& Output->JointAppliedTorque.Num() == ExpectedJoints)
			{
				LatestJointTorques = Output->JointAppliedTorque;
			}
		}
	}
};

FUERLChaosSimCallbackHost::FUERLChaosSimCallbackHost()
	: Impl(MakeUnique<FImpl>())
{
}

FUERLChaosSimCallbackHost::~FUERLChaosSimCallbackHost()
{
	Unregister();
}

bool FUERLChaosSimCallbackHost::Register(
	UWorld& World,
	const FUERLPhysicsModel& Model,
	TConstArrayView<FUERLChaosSlotCache> Slots,
	FString& OutError)
{
	Unregister();
	Chaos::FPhysicsSolver* Solver = ResolveWorldSolver(&World);
	if (!Solver)
	{
		OutError = TEXT("Chaos backend requires an active World Chaos solver");
		return false;
	}

	Impl->World = &World;
	Impl->NumSlots = Model.NumSlots;
	Impl->BodiesPerSlot = Model.BodiesPerSlot;
	Impl->JointsPerSlot = Model.JointsPerSlot;
	Impl->TargetsPerSlot = Model.Actuators.Num();
	Impl->bHasCompletedClock = false;
	Impl->CachedClock = FUERLSolverClockSnapshot();
	Impl->ResetContactBuffers(Model.NumSlots, Model.BodiesPerSlot, Model.JointsPerSlot);

	Impl->Callback = Solver->CreateAndRegisterSimCallbackObject_External<FUERLChaosSimCallback>();
	FSimInput* Input = Impl->Callback->GetProducerInputData_External();
	if (!Impl->PopulateTopologyInput(*Solver, Model, Slots, *Input, OutError))
	{
		Unregister();
		return false;
	}
	OutError.Reset();
	return true;
}

bool FUERLChaosSimCallbackHost::UpdateTopology(
	UWorld& World,
	const FUERLPhysicsModel& Model,
	TConstArrayView<FUERLChaosSlotCache> Slots,
	FString& OutError)
{
	if (!IsRegistered())
	{
		return Register(World, Model, Slots, OutError);
	}
	Chaos::FPhysicsSolver* Solver = ResolveWorldSolver(&World);
	if (!Solver)
	{
		OutError = TEXT("Chaos backend UpdateTopology requires an active World Chaos solver");
		return false;
	}
	FSimInput Staged;
	if (!Impl->PopulateTopologyInput(*Solver, Model, Slots, Staged, OutError))
	{
		return false;
	}
	Impl->NumSlots = Model.NumSlots;
	Impl->BodiesPerSlot = Model.BodiesPerSlot;
	Impl->JointsPerSlot = Model.JointsPerSlot;
	Impl->TargetsPerSlot = Model.Actuators.Num();
	FSimInput* Input = Impl->Callback->GetProducerInputData_External();
	*Input = MoveTemp(Staged);
	OutError.Reset();
	return true;
}

void FUERLChaosSimCallbackHost::Unregister()
{
	if (Impl && Impl->Callback)
	{
		if (Chaos::FPhysicsSolver* Solver = ResolveWorldSolver(Impl->World.Get()))
		{
			if (FSimInput* Input = Impl->Callback->GetProducerInputData_External())
			{
				Input->bUnregisterRequested = true;
			}
			Solver->UnregisterAndFreeSimCallbackObject_External(Impl->Callback);
		}
		Impl->Callback = nullptr;
	}
	if (Impl)
	{
		Impl->World.Reset();
		Impl->NumSlots = 0;
		Impl->BodiesPerSlot = 0;
		Impl->JointsPerSlot = 0;
		Impl->TargetsPerSlot = 0;
		Impl->bHasCompletedClock = false;
		Impl->CachedClock = FUERLSolverClockSnapshot();
		Impl->ResetContactBuffers(0, 0, 0);
	}
}

bool FUERLChaosSimCallbackHost::IsRegistered() const
{
	return Impl && Impl->Callback != nullptr && Impl->World.IsValid();
}

void FUERLChaosSimCallbackHost::PublishControl(
	TConstArrayView<FUERLChaosSlotCache> Slots,
	int32 TargetsPerSlot,
	bool bTorqueScalesChanged)
{
	if (!IsRegistered())
	{
		return;
	}
	FSimInput* Input = Impl->Callback->GetProducerInputData_External();
	const int32 SlotCount = Slots.Num();
	if (TargetsPerSlot > 0)
	{
		PackSlotSlices(Slots, TargetsPerSlot, &FUERLChaosSlotCache::CachedTargets, Input->Targets);
		PackSlotSlices(Slots, TargetsPerSlot, &FUERLChaosSlotCache::CachedVelocityTargets, Input->VelocityTargets);
		PackSlotSlices(Slots, TargetsPerSlot, &FUERLChaosSlotCache::CachedFeedforwardEfforts, Input->FeedforwardEfforts);
		Input->bTargetsUpdated = true;
	}
	PackSlotSlices(Slots, Impl->BodiesPerSlot, &FUERLChaosSlotCache::CachedBodyForcesN, Input->BodyForcesN);
	PackSlotSlices(Slots, Impl->BodiesPerSlot, &FUERLChaosSlotCache::CachedBodyTorquesNm, Input->BodyTorquesNm);
	Input->bWrenchesUpdated = true;
	if (bTorqueScalesChanged || Input->bTopologyUpdated)
	{
		Input->SlotTorqueScales.SetNum(SlotCount);
		for (int32 SlotIdx = 0; SlotIdx < SlotCount; ++SlotIdx)
		{
			Input->SlotTorqueScales[SlotIdx] = Slots[SlotIdx].TorqueScale;
		}
		Input->bTorqueScalesUpdated = true;
	}
}

void FUERLChaosSimCallbackHost::MarkSlotsReset(
	TConstArrayView<int32> ResetSlotIndices,
	TConstArrayView<FUERLChaosSlotCache> Slots)
{
	if (!IsRegistered() || ResetSlotIndices.IsEmpty())
	{
		return;
	}
	Impl->DrainOutputs();
	for (const int32 SlotIdx : ResetSlotIndices)
	{
		if (SlotIdx < 0 || SlotIdx >= Impl->NumSlots)
		{
			continue;
		}
		const int32 Base = SlotIdx * Impl->BodiesPerSlot;
		for (int32 BodyIdx = 0; BodyIdx < Impl->BodiesPerSlot; ++BodyIdx)
		{
			const int32 Off = Base + BodyIdx;
			if (Impl->LatestImpulses.IsValidIndex(Off))
			{
				Impl->LatestImpulses[Off] = FVector::ZeroVector;
				Impl->LatestPointWeightedCm[Off] = FVector::ZeroVector;
				Impl->LatestPointWeightSum[Off] = 0.0;
				Impl->LatestAnyContact[Off] = 0;
				Impl->LatestGroundContact[Off] = 0;
				Impl->LatestGroundSupported[Off] = 0;
			}
		}
		const int32 JointBase = SlotIdx * Impl->JointsPerSlot;
		for (int32 JointIdx = 0; JointIdx < Impl->JointsPerSlot; ++JointIdx)
		{
			if (Impl->LatestJointTorques.IsValidIndex(JointBase + JointIdx))
			{
				Impl->LatestJointTorques[JointBase + JointIdx] = 0.0f;
			}
		}
	}
	FSimInput* Input = Impl->Callback->GetProducerInputData_External();
	for (const int32 SlotIdx : ResetSlotIndices)
	{
		Input->ResetSlotIndices.AddUnique(SlotIdx);
	}
	if (Slots.Num() == Impl->NumSlots)
	{
		Input->SlotGroundUps.SetNum(Impl->NumSlots);
		for (int32 SlotIdx = 0; SlotIdx < Impl->NumSlots; ++SlotIdx)
		{
			Input->SlotGroundUps[SlotIdx] = ResolveSlotGroundUp(Slots[SlotIdx]);
		}
		Input->bSlotGroundUpsUpdated = true;
	}
}

void FUERLChaosSimCallbackHost::InvalidateSlots(TConstArrayView<int32> InvalidatedSlotIndices)
{
	if (!IsRegistered() || InvalidatedSlotIndices.IsEmpty())
	{
		return;
	}
	FSimInput* Input = Impl->Callback->GetProducerInputData_External();
	for (const int32 SlotIdx : InvalidatedSlotIndices)
	{
		if (SlotIdx >= 0 && SlotIdx < Impl->NumSlots)
		{
			Input->InvalidatedSlotIndices.AddUnique(SlotIdx);
		}
	}
}

bool FUERLChaosSimCallbackHost::ReadCompletedClock(FUERLSolverClockSnapshot& OutClock) const
{
	if (!IsRegistered())
	{
		return false;
	}
	Impl->DrainOutputs();
	if (!Impl->bHasCompletedClock)
	{
		return false;
	}
	OutClock = Impl->CachedClock;
	return true;
}

void FUERLChaosSimCallbackHost::ReadLatestJointTorques(
	TConstArrayView<int32> SlotIndices,
	TArray<float>& OutJointAppliedTorque) const
{
	if (!IsRegistered() || Impl->JointsPerSlot <= 0)
	{
		return;
	}
	Impl->DrainOutputs();
	for (const int32 SlotIdx : SlotIndices)
	{
		if (SlotIdx < 0 || SlotIdx >= Impl->NumSlots)
		{
			continue;
		}
		const int32 Base = SlotIdx * Impl->JointsPerSlot;
		for (int32 JointIdx = 0; JointIdx < Impl->JointsPerSlot; ++JointIdx)
		{
			const int32 Off = Base + JointIdx;
			if (Impl->LatestJointTorques.IsValidIndex(Off) && OutJointAppliedTorque.IsValidIndex(Off))
			{
				OutJointAppliedTorque[Off] = Impl->LatestJointTorques[Off];
			}
		}
	}
}

bool FUERLChaosSimCallbackHost::ConsumeContacts(
	TConstArrayView<int32> SlotIndices,
	double FallbackStepSeconds,
	TArray<FUERLChaosSlotCache>& Slots,
	FUERLPhysicsContacts& OutContacts,
	FString& OutError)
{
	if (!IsRegistered())
	{
		OutError = TEXT("Chaos backend ReadBatchContacts has no registered solver callback");
		return false;
	}
	if (!FMath::IsFinite(FallbackStepSeconds) || FallbackStepSeconds <= 0.0)
	{
		OutError = TEXT("Chaos backend ReadBatchContacts requires a positive finite SolverStepSeconds");
		return false;
	}
	for (const int32 SlotIdx : SlotIndices)
	{
		if (!Slots.IsValidIndex(SlotIdx))
		{
			OutError = FString::Printf(TEXT("Chaos backend ReadBatchContacts invalid SlotIndex %d"), SlotIdx);
			return false;
		}
	}

	Impl->DrainOutputs();

	OutContacts.Resize(Impl->NumSlots, Impl->BodiesPerSlot);
	const double EffectiveDt = (Impl->LatestContactDt > 0.0) ? Impl->LatestContactDt : FallbackStepSeconds;
	const double InvCmDt = 1.0 / (100.0 * EffectiveDt);

	const int32 CurrentFrame = Impl->bHasCompletedClock ? Impl->CachedClock.Frame : INDEX_NONE;
	for (const int32 SlotIdx : SlotIndices)
	{
		OutContacts.ClearSlot(SlotIdx);
		FUERLChaosSlotCache& Slot = Slots[SlotIdx];
		const bool bAdvanceAge = (CurrentFrame == INDEX_NONE || Slot.LastContactFrame != CurrentFrame);
		const FVector GroundUp = ResolveSlotGroundUp(Slot);
		for (int32 BodyIdx = 0; BodyIdx < Impl->BodiesPerSlot; ++BodyIdx)
		{
			const int32 Offset = OutContacts.BodyOffset(SlotIdx, BodyIdx);
			const FVector NetImpulse = Impl->LatestImpulses.IsValidIndex(Offset)
				? Impl->LatestImpulses[Offset] : FVector::ZeroVector;
			const FVector WeightedPt = Impl->LatestPointWeightedCm.IsValidIndex(Offset)
				? Impl->LatestPointWeightedCm[Offset] : FVector::ZeroVector;
			const double WeightSum = Impl->LatestPointWeightSum.IsValidIndex(Offset)
				? Impl->LatestPointWeightSum[Offset] : 0.0;
			const bool bAnyContact = Impl->LatestAnyContact.IsValidIndex(Offset)
				&& Impl->LatestAnyContact[Offset] != 0;
			const bool bGroundContact = Impl->LatestGroundContact.IsValidIndex(Offset)
				&& Impl->LatestGroundContact[Offset] != 0;
			const bool bGroundSupported = Impl->LatestGroundSupported.IsValidIndex(Offset)
				&& Impl->LatestGroundSupported[Offset] != 0;
			WriteBodyContactEntry(
				NetImpulse,
				WeightedPt,
				WeightSum,
				bAnyContact,
				bGroundContact,
				bGroundSupported,
				InvCmDt,
				GroundUp,
				Offset,
				OutContacts);
			const bool bInContact = OutContacts.bInContact[Offset] != 0;
			if (bAdvanceAge)
			{
				Slot.ContactAgeSteps[BodyIdx] = bInContact ? (Slot.ContactAgeSteps[BodyIdx] + 1) : 0;
			}
			OutContacts.ContactAgeSteps[Offset] = Slot.ContactAgeSteps[BodyIdx];
		}
		Slot.LastContactFrame = CurrentFrame;
	}

	OutError.Reset();
	return true;
}
