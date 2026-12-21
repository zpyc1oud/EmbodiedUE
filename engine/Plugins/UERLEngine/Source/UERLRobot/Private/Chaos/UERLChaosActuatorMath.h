#pragma once

#include "CoreMinimal.h"
#include "Chaos/ChaosEngineInterface.h"
#include "Chaos/ParticleHandle.h"
#include "Chaos/UERLChaosSlotRegistry.h"
#include "UERLActuatorLaw.h"
#include "UERLGenericRobotKinematics.h"

namespace Chaos
{
	class FJointConstraintPhysicsProxy;
	class FPBDJointConstraintHandle;
}

namespace UERLChaosMath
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

	UERLRobot::FUERLActuatorLawConfig MakeActuatorLawConfig(const FUERLActuatorConfig& Actuator);
	bool IsDynamicBody(const Chaos::FRigidBodyHandle_Internal& Body);
	bool IsContactStateAccepted(EUERLCollisionIsolationMode Mode, Chaos::EObjectStateType OtherState);

	void ApplyDriveParamsPT(
		Chaos::FPBDJointConstraintHandle& HandlePT,
		const FSimDriveActuator& Drive,
		float TorqueScale);

	float ComputeDriveAppliedTorquePT(
		const FSimDriveActuator& Drive,
		float Target,
		float TorqueScale);

	float ApplyEffortActuatorPT(
		const FSimEffortActuator& Actuator,
		float Target,
		float TorqueScale);

	FVector ResolveSlotGroundUp(const FUERLChaosSlotCache& Slot);
	bool SlotRequiresGroundWhitelist(const FUERLChaosSlotCache& Slot);

	void AccumulateBodyCollisionsPT(
		Chaos::FPBDRigidParticleHandle* Particle,
		const TArray<Chaos::FGeometryParticleHandle*, TInlineAllocator<32>>& SlotParticles,
		TConstArrayView<Chaos::FUniqueIdx> SlotGroundIds,
		EUERLCollisionIsolationMode Mode,
		const FVector& GroundUp,
		bool bRequireGroundWhitelist,
		double InvCmDt,
		FVector& OutNetImpulse,
		bool& bOutGroundSupported);
}
