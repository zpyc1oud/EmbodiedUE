#include "Chaos/UERLChaosActuatorMath.h"

#include "Chaos/ChaosConstraintSettings.h"
#include "Chaos/Collision/CollisionConstraintAllocator.h"
#include "Chaos/Collision/PBDCollisionConstraint.h"
#include "Chaos/Collision/ParticleCollisions.h"
#include "Chaos/PBDJointConstraintData.h"
#include "Chaos/PBDJointConstraints.h"
#include "PhysicsProxy/JointConstraintProxy.h"
#include "PhysicsProxy/SingleParticlePhysicsProxy.h"
#include "UERLGenericRobotCommandApplier.h"

namespace UERLChaosMath
{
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

	float ComputeDriveAppliedTorquePT(
		const FSimDriveActuator& Drive,
		float Target,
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
		const double Raw = Drive.Stiffness * (static_cast<double>(Target) - static_cast<double>(Position))
			- Drive.Damping * static_cast<double>(Velocity);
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
		double Effort = UERLRobot::ComputeUnifiedActuatorEffort(
			Actuator.Law, Target, Position, Velocity, 0.0);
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

	void AccumulateBodyCollisionsPT(
		Chaos::FPBDRigidParticleHandle* Particle,
		const TArray<Chaos::FGeometryParticleHandle*, TInlineAllocator<32>>& SlotParticles,
		TConstArrayView<Chaos::FUniqueIdx> SlotGroundIds,
		EUERLCollisionIsolationMode Mode,
		const FVector& GroundUp,
		bool bRequireGroundWhitelist,
		double InvCmDt,
		FVector& OutNetImpulse,
		bool& bOutGroundSupported)
	{
		OutNetImpulse = FVector::ZeroVector;
		bOutGroundSupported = false;
		if (!Particle)
		{
			return;
		}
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
				const bool bPairIsGround = SlotGroundIds.Contains(Other->UniqueIdx());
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
				return Chaos::ECollisionVisitorResult::Continue;
			});
	}
}
