#pragma once

#include "CoreMinimal.h"
#include "PhysicsEngine/ConstraintInstance.h"
#include "UERLInterfaceTypes.h"

UERLROBOT_API bool ResolveGenericJointCoordinate(
	const FConstraintInstance& Instance,
	EUERLJointCoordinate& OutCoordinate,
	FString& OutError,
	int32 JointIndex);

UERLROBOT_API FVector GenericJointCoordinateAxis(EUERLJointCoordinate Coordinate);

UERLROBOT_API bool IsGenericAngularCoordinate(EUERLJointCoordinate Coordinate);

UERLROBOT_API double ConvertGenericJointEffortToChaos(
	double EffortSi,
	EUERLJointCoordinate Coordinate);

UERLROBOT_API FTransform ComposeGenericConstraintFrameWorld(
	const FTransform& RefFrameLocal,
	const FTransform& BodyWorld);

UERLROBOT_API FTransform RecoverGenericBodyWorldFromConstraintFrame(
	const FTransform& RefFrameLocal,
	const FTransform& FrameWorld);

UERLROBOT_API FTransform ComposeGenericRootBodyWorld(
	const FTransform& RootBodyReference,
	const FTransform& RobotRootWorld);

UERLROBOT_API FTransform RecoverGenericRobotRootWorld(
	const FTransform& RootBodyReference,
	const FTransform& RootBodyWorld);

UERLROBOT_API double MeasureGenericJointPosition(
	const FTransform& ChildFrameWorld,
	const FTransform& ParentFrameWorld,
	EUERLJointCoordinate Coordinate);

struct FUERLGenericBodyState
{
	FTransform Transform = FTransform::Identity;
	FVector LinearVelocity = FVector::ZeroVector;
	FVector AngularVelocity = FVector::ZeroVector;
};

UERLROBOT_API FUERLGenericBodyState RebaseGenericBodyState(
	const FUERLGenericBodyState& Body,
	const FUERLGenericBodyState& CurrentRoot,
	const FUERLGenericBodyState& TargetRoot);
