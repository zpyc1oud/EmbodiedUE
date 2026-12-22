#pragma once

#include "CoreMinimal.h"
#include "Engine/EngineTypes.h"

class AActor;
class UPrimitiveComponent;
class USkeletalMeshComponent;
class UWorld;

struct UERLROBOT_API FUERLSimulatedBodyMassSnapshot
{
	double MassKg = 0.0;
	FVector InertiaTensor = FVector::ZeroVector;
	FQuat MassSpaceLocalRotation = FQuat::Identity;
	FVector LocalCenterOfMass = FVector::ZeroVector;
	bool bInertiaConditioningEnabled = false;
};

struct UERLROBOT_API FUERLPhysicsSnapshot
{
	FName SolverPath = NAME_None;
	bool bHasSolver = false;
	bool bTickPhysicsAsync = false;
	double AsyncFixedTimeStepSize = 0.0;
	bool bSubsteppingAsync = false;
	bool bSubstepping = false;
	double MaxSubstepDeltaTime = 0.0;
	int32 MaxSubsteps = 0;
	double MinPhysicsDeltaTime = 0.0;
	double MaxPhysicsDeltaTime = 0.0;
	double WorldTimeDilation = 1.0;
	double OwnerTimeDilation = 1.0;
	bool bOwnerTimeDilationKnown = false;
	double GravityZ = 0.0;
};

struct UERLROBOT_API FUERLSolverClockSnapshot
{
	int32 Frame = 0;
	double SolverTime = 0.0;
	double LastDt = 0.0;
};

UERLROBOT_API bool ReadUERLPhysicsSnapshot(
	const UWorld& World,
	const AActor* Owner,
	FUERLPhysicsSnapshot& OutSnapshot,
	FString& OutError);

UERLROBOT_API bool ReadUERLSolverClock(
	const UWorld& World,
	FUERLSolverClockSnapshot& OutClock,
	FString& OutError);

UERLROBOT_API bool MeasureUERLWorldStaticClearanceMeters(
	UWorld& World,
	const FVector& Location,
	const FVector& Up,
	double& OutMeters,
	FString& OutError,
	const AActor* IgnoreActor = nullptr,
	ECollisionChannel GroundTraceChannel = ECC_WorldStatic);

UERLROBOT_API void NeutralizeUERLGroundFriction(UPrimitiveComponent& Ground);

UERLROBOT_API bool IsUERLValidPhysicsPrimitive(const UPrimitiveComponent* Component);

UERLROBOT_API bool ReadUERLSimulatedBodyMass(
	const USkeletalMeshComponent& Component,
	FName BoneName,
	FUERLSimulatedBodyMassSnapshot& OutSnapshot);
