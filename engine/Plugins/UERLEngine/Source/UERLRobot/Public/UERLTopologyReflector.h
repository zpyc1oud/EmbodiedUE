#pragma once

#include "CoreMinimal.h"
#include "UERLInterfaceTypes.h"

class USkeletalMesh;

class UERLROBOT_API FUERLTopologyReflector
{
public:
	static bool ReflectSkeletalMesh(
		const USkeletalMesh* SkeletalMesh,
		FUERLRobotTopology& OutTopology,
		FString& OutError);
};
