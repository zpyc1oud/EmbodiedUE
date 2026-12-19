#pragma once

#include "CoreMinimal.h"
#include "Templates/SharedPointer.h"

#include "UERLGenericRobotKinematics.h"
#include "UERLGenericRobotStateFields.h"
#include "UERLProvider.h"

namespace UERLGenericRobot
{
	UERLROBOT_API extern const FName RobotId;
	UERLROBOT_API extern const FName ClaimAuthoredActor;
	UERLROBOT_API extern const FName SolverStepCommands;

	UERLROBOT_API TSharedRef<IUERLRobotFactory> MakeFactory();

	bool ApplyActuatorTargets(IUERLRobot& Robot, TConstArrayView<float> Targets, FString& OutError);
}
