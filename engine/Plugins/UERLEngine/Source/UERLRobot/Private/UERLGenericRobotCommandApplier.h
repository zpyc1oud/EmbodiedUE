#pragma once

#include "CoreMinimal.h"
#include "UERLInterfaceTypes.h"

class USkeletalMeshComponent;
struct FConstraintInstance;

/** Return whether an actuator is held by a Chaos joint drive instead of an applied effort. */
UERLROBOT_API bool IsGenericRobotDriveActuator(const FUERLActuatorConfig& Actuator);

/**
 * Configure the Chaos angular drive of one revolute position actuator on its
 * reflected twist, swing1, or swing2 coordinate.
 * SI stiffness/damping/effort are converted to Chaos units only here.
 * TorqueScale == 1.0f runs the exact unscaled path; 0.0f disables the drive (free ragdoll).
 */
UERLROBOT_API void ConfigureGenericRobotRevoluteAngularDrive(
	FConstraintInstance& Constraint,
	const FUERLActuatorConfig& Actuator,
	float TorqueScale = 1.0f);

/** Configure the Chaos angular drives of every revolute position actuator. */
UERLROBOT_API void ConfigureGenericRobotRevoluteAngularDrives(
	USkeletalMeshComponent& Component,
	const TArray<int32>& ConstraintIndices,
	TConstArrayView<FUERLActuatorConfig> Actuators,
	float TorqueScale = 1.0f);
