#pragma once

#include "CoreMinimal.h"
#include "UERLInterfaceTypes.h"

struct FUERLRobotObservationPlanEntry
{
	FName FieldName;
	EUERLObservationType Type = EUERLObservationType::None;
	int32 BodyIndex = INDEX_NONE;
	int32 JointIndex = INDEX_NONE;
	int32 Width = 0;
};

UERLROBOT_API void SelectRobotObservationFields(
	const TArray<FUERLFieldDescriptor>& AvailableFields,
	const TArray<FUERLFieldDescriptor>& SelectedFields,
	TArray<FUERLFieldDescriptor>& OutFields);

UERLROBOT_API bool CompileRobotObservationPlan(
	const FUERLRobotTopology& Topology,
	const TArray<FUERLFieldDescriptor>& SelectedFields,
	TArray<FUERLRobotObservationPlanEntry>& OutPlan,
	FString& OutError);
