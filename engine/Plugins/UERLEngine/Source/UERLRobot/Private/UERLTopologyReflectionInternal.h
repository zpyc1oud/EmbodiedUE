#pragma once

#include "CoreMinimal.h"
#include "UERLInterfaceTypes.h"

class UPhysicsAsset;

bool ReflectPhysicsAssetTopology(
	const UPhysicsAsset* PhysicsAsset,
	FUERLRobotTopology& OutTopology,
	FString& OutError);
