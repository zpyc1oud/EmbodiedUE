#pragma once

#include "CoreMinimal.h"
#include "UERLInterfaceTypes.h"

struct FConstraintInstance;

struct FUERLChaosAngularDriveGains
{
	float StiffnessGT = 0.0f;
	float DampingGT = 0.0f;
	float MaxTorqueGT = 0.0f;
	double StiffnessScale = 1.0;
	double DampingScale = 1.0;
};

UERLROBOT_API FUERLChaosAngularDriveGains ComputeUERLChaosAngularDriveGains(
	double StiffnessSI,
	double DampingSI,
	double EffortLimitSI,
	float TorqueScale = 1.0f);

UERLROBOT_API bool IsGenericRobotDriveActuator(const FUERLActuatorConfig& Actuator);

UERLROBOT_API void ConfigureGenericRobotRevoluteAngularDrive(
	FConstraintInstance& Constraint,
	const FUERLActuatorConfig& Actuator,
	float TorqueScale = 1.0f);
