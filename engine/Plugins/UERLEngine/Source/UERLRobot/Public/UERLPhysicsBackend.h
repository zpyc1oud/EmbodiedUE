#pragma once

#include "CoreMinimal.h"
#include "Engine/EngineTypes.h"
#include "Templates/UniquePtr.h"
#include "UERLPhysicsSnapshot.h"

class AActor;
class UWorld;

/**
 * Backend-agnostic RL physics semantics interface (Isaac-Lab-style separation
 * between physics semantics and concrete Chaos solver implementation).
 *
 * Upper-layer observation/command/policy code depends only on this interface
 * and SI-unit snapshots, keeping Chaos::, FPhysicsCommand, and FBodyInstance
 * confined inside UERLRobot/Private/Chaos/.
 */
class UERLROBOT_API IUERLPhysicsBackend
{
public:
	virtual ~IUERLPhysicsBackend() = default;

	virtual FName BackendName() const = 0;

	virtual bool ReadWorldSnapshot(
		const UWorld& World,
		const AActor* Owner,
		FUERLPhysicsSnapshot& OutSnapshot,
		FString& OutError) const = 0;

	virtual bool ReadSolverClock(
		const UWorld& World,
		FUERLSolverClockSnapshot& OutClock,
		FString& OutError) const = 0;

	virtual bool MeasureGroundClearanceMeters(
		UWorld& World,
		const FVector& Location,
		const FVector& Up,
		double& OutMeters,
		FString& OutError,
		const AActor* IgnoreActor = nullptr,
		ECollisionChannel TraceChannel = ECC_WorldStatic) const = 0;
};

/** Create the default UE 5.8 Chaos physics backend implementation. */
UERLROBOT_API TUniquePtr<IUERLPhysicsBackend> CreateUERLChaosPhysicsBackend();
