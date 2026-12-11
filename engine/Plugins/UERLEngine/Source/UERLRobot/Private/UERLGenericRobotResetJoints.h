#pragma once

#include "CoreMinimal.h"
#include "UERLGenericRobotKinematics.h"
#include "UERLGenericRobotResetApplier.h"
#include "UERLInterfaceTypes.h"

bool ValidateGenericRobotJointReset(
	const FUERLRobotResetSlotRef& Slot,
	const FUERLRobotTopology& Topology,
	const FUERLResetBinding& Binding,
	double Value,
	FString& OutError);

bool ApplyGenericRobotJointResetBindings(
	const FUERLRobotResetSlotRef& Slot,
	const FUERLRobotTopology& Topology,
	TConstArrayView<int32> ParentBodyIndices,
	TConstArrayView<FUERLResetBinding> ResetBindings,
	const FUERLResetRow& Row,
	const FString& TargetType,
	TArray<FUERLGenericBodyState>& InOutBodies,
	FString& OutError);
