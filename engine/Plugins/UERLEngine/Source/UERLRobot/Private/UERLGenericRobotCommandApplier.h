#pragma once

#include "CoreMinimal.h"
#include "UERLInterfaceTypes.h"

class USkeletalMeshComponent;
struct FConstraintInstance;

UERLROBOT_API bool IsGenericRobotDriveActuator(const FUERLActuatorConfig& Actuator);

UERLROBOT_API void ConfigureGenericRobotRevoluteAngularDrive(
	FConstraintInstance& Constraint,
	const FUERLActuatorConfig& Actuator,
	float TorqueScale = 1.0f);

UERLROBOT_API void ConfigureGenericRobotRevoluteAngularDrives(
	USkeletalMeshComponent& Component,
	const TArray<int32>& ConstraintIndices,
	TConstArrayView<FUERLActuatorConfig> Actuators,
	float TorqueScale = 1.0f);
