#pragma once

#include "CoreMinimal.h"

#include "UERLProvider.h"

namespace UERLGenericRobot
{
	UERLROBOT_API bool BuildGenericRobotStateFields(
		const FUERLRobotTopology& Topology,
		TArray<FUERLFieldDescriptor>& OutFields,
		FString& OutError);

	UERLROBOT_API FUERLFieldDescriptor BuildGenericRobotActuatorActionField(
		const TArray<FUERLActuatorConfig>& Actuators);

	UERLROBOT_API bool ValidateGenericRobotProviderConfig(
		const FUERLProviderConfig& Input,
		FUERLRobotDescriptor& InOutDescriptor,
		FUERLProviderConfig& OutEffective,
		FString& OutError);
}
