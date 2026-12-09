#pragma once

#include "CoreMinimal.h"
#include "Engine/EngineTypes.h"
#include "Templates/UniquePtr.h"
#include "UERLPhysicsSnapshot.h"

class AActor;
class UWorld;
struct FBodyInstance;
struct FUERLSlotCollisionProfile;

/**
 * Backend-agnostic RL physics semantics interface (Isaac-Lab-style separation
 * between physics semantics and concrete Chaos solver implementation).
 *
 * Upper-layer observation/command/policy code depends only on this UWorld-free
 * interface and SI-unit snapshots, keeping Chaos::, FPhysicsCommand, and
 * FBodyInstance confined inside UERLRobot/Private/Chaos/.
 */
class UERLROBOT_API IUERLPhysicsBackend
{
public:
	virtual ~IUERLPhysicsBackend() = default;

	virtual FName BackendName() const = 0;

	virtual bool ReadWorldSnapshot(
		const AActor* Owner,
		FUERLPhysicsSnapshot& OutSnapshot,
		FString& OutError) const = 0;

	virtual bool ReadSolverClock(
		FUERLSolverClockSnapshot& OutClock,
		FString& OutError) const = 0;

	virtual bool MeasureGroundClearanceMeters(
		const FVector& Location,
		const FVector& Up,
		double& OutMeters,
		FString& OutError,
		const AActor* IgnoreActor = nullptr,
		ECollisionChannel TraceChannel = ECC_WorldStatic) const = 0;
};

/** Create the default UE 5.8 Chaos physics backend bound to a specific UWorld. */
UERLROBOT_API TUniquePtr<IUERLPhysicsBackend> CreateUERLChaosPhysicsBackend(UWorld* World);

/** Apply a compiled shared-world Slot collision profile to one initialized Chaos physics body. */
UERLROBOT_API bool ApplyUERLSlotCollisionProfileToBody(
	const FUERLSlotCollisionProfile& Profile,
	FBodyInstance& Body);
