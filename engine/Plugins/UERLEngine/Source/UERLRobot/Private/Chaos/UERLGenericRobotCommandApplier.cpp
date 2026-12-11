#include "UERLGenericRobotCommandApplier.h"

#include "Chaos/ChaosConstraintSettings.h"
#include "Components/SkeletalMeshComponent.h"
#include "PhysicsEngine/ConstraintInstance.h"
#include "UERLGenericRobotKinematics.h"

bool IsGenericRobotDriveActuator(const FUERLActuatorConfig& Actuator)
{
	return Actuator.TargetMode == TEXT("position") && Actuator.CoordinateType == TEXT("revolute");
}

void ConfigureGenericRobotRevoluteAngularDrive(
	FConstraintInstance& Constraint,
	const FUERLActuatorConfig& Actuator,
	float TorqueScale)
{
	// TwistAndSwing drives only the unlocked swing axis, so one swing flag
	// serves both swing1 (Z) and swing2 (Y) coordinates.
	const bool bTwist = Actuator.Coordinate == UERLJointCoordinateName(EUERLJointCoordinate::Twist);
	Constraint.SetAngularDriveMode(EAngularDriveMode::TwistAndSwing);
	if (TorqueScale <= 0.0f)
	{
		Constraint.SetOrientationDriveTwistAndSwing(false, false);
		Constraint.SetAngularVelocityDriveTwistAndSwing(false, false);
		Constraint.SetAngularDriveParams(0.0f, 0.0f, 0.0f);
		Constraint.SetAngularDriveAccelerationMode(false);
		return;
	}
	Constraint.SetOrientationDriveTwistAndSwing(bTwist, !bTwist);
	Constraint.SetAngularVelocityDriveTwistAndSwing(bTwist, !bTwist);
	// UE scales angular drive gains when it builds the Chaos constraint.
	// Actuator gains are physical SI gains, so compensate at this boundary.
	// Keep the global engine settings and the torque cap unchanged.
	const double StiffnessScale = Chaos::ConstraintSettings::AngularDriveStiffnessScale();
	const double DampingScale = Chaos::ConstraintSettings::AngularDriveDampingScale();
	checkf(FMath::IsFinite(StiffnessScale) && StiffnessScale > 0.0
		&& FMath::IsFinite(DampingScale) && DampingScale > 0.0,
		TEXT("generic Robot SI angular drive gains require positive finite Chaos gain scales"));
	const double Scale = (TorqueScale == 1.0f) ? 1.0 : static_cast<double>(TorqueScale);
	Constraint.SetAngularDriveParams(
		static_cast<float>((Actuator.Stiffness * Scale) * 10000.0 / StiffnessScale),
		static_cast<float>((Actuator.Damping * Scale) * 10000.0 / DampingScale),
		static_cast<float>((Actuator.EffortLimit * Scale) * 10000.0));
	Constraint.SetAngularDriveAccelerationMode(false);
}

void ConfigureGenericRobotRevoluteAngularDrives(
	USkeletalMeshComponent& Component,
	const TArray<int32>& ConstraintIndices,
	TConstArrayView<FUERLActuatorConfig> Actuators,
	float TorqueScale)
{
	for (const FUERLActuatorConfig& Actuator : Actuators)
	{
		if (!IsGenericRobotDriveActuator(Actuator))
		{
			continue;
		}
		checkf(
			ConstraintIndices.IsValidIndex(Actuator.JointIndex),
			TEXT("generic Robot revolute drive has invalid joint index %d"), Actuator.JointIndex);
		FConstraintInstance* Constraint = Component.GetConstraintInstanceByIndex(
			ConstraintIndices[Actuator.JointIndex]);
		checkf(Constraint, TEXT("generic Robot revolute drive has no runtime constraint"));
		ConfigureGenericRobotRevoluteAngularDrive(*Constraint, Actuator, TorqueScale);
	}
}
