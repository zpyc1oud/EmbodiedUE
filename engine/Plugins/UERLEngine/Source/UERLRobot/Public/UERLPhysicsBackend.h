#pragma once

#include "CoreMinimal.h"
#include "Engine/EngineTypes.h"
#include "Templates/UniquePtr.h"
#include "UERLPhysicsSnapshot.h"
#include "UERLPhysicsTypes.h"

class AActor;
class UPrimitiveComponent;
class USkeletalMeshComponent;
class UWorld;

/**
 * Backend-agnostic RL physics semantics interface (Newton / Isaac-Lab-style
 * separation between SI physics contracts and concrete Chaos solver internals).
 *
 * Upper-layer observation, command, reset, step, and deployment policy code
 * depends only on this interface and UERLPhysicsTypes, keeping Chaos::,
 * FPhysicsCommand, FBodyInstance, and solver stepping confined inside
 * UERLRobot/Private/Chaos/.
 */
class UERLROBOT_API IUERLPhysicsBackend
{
public:
	virtual ~IUERLPhysicsBackend() = default;

	virtual FName BackendName() const = 0;

	/** Bind runtime slots, cache low-level physics handles, and capture RAII claim leases. */
	virtual bool BindSlots(
		const FUERLPhysicsModel& Model,
		TConstArrayView<FUERLSlotRuntimeBinding> Bindings,
		FString& OutError) = 0;

	/** Release cached handles and restore any claimed authored-actor physics leases. */
	virtual void UnbindSlots() = 0;

	/** Hot-update actuator, solver-iteration, or collision model parameters in place. */
	virtual bool NotifyModelChanged(
		EUERLPhysicsModelFlags Flags,
		const FUERLPhysicsModel& Model,
		FString& OutError) = 0;

	/** Apply unified SI actuator targets, per-joint control weights, and slot torque scales. */
	virtual bool WriteControl(
		const FUERLPhysicsControl& Control,
		FString& OutError) = 0;

	/** Atomically validate and reset one or more slots' body states and contact history. */
	virtual bool ResetSlots(
		const FUERLSlotResetBatch& Batch,
		FString& OutError) = 0;

	/** Advance the underlying solver by NumSubsteps synchronous substeps (headless training). */
	virtual bool StepSubsteps(
		int32 NumSubsteps,
		double DtSeconds,
		FString& OutError) = 0;

	/** Batch-read SI body/joint state and atomic solver clock under a single physics read lock. */
	virtual bool ReadBatchState(
		TConstArrayView<int32> SlotIndices,
		FUERLPhysicsState& OutState,
		FString& OutError) const = 0;

	/** Batch-read 3D SI contact forces, normals, support flags, and contact ages under one read lock. */
	virtual bool ReadBatchContacts(
		TConstArrayView<int32> SlotIndices,
		double SolverStepSeconds,
		FUERLPhysicsContacts& OutContacts,
		FString& OutError) = 0;

	/** Batch-execute SI terrain raycasts using slot-scoped training or deployment filters. */
	virtual bool QueryBatchTerrain(
		const FUERLTerrainQueryBatchRequest& Request,
		FUERLTerrainQueryBatchResult& OutResult,
		FString& OutError) const = 0;

	/** Read World physics settings and active solver diagnostics without mutating them. */
	virtual bool ReadWorldSnapshot(
		const AActor* Owner,
		FUERLPhysicsSnapshot& OutSnapshot,
		FString& OutError) const = 0;

	/** Read the completed solver clock from the bound World. */
	virtual bool ReadSolverClock(
		FUERLSolverClockSnapshot& OutClock,
		FString& OutError) const = 0;

	/** Drain PT->GT solver-step callback clock outputs when solver-step commands are active. */
	virtual bool ReadCompletedCallbackClock(
		int32& OutCompletedSteps,
		double& OutSolverTime,
		double& OutLastDt) const = 0;

	/** Downward single-point ground clearance in metres for deployment readiness checks. */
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

/** Make a ground surface pass the Robot's friction through unchanged in Chaos. */
UERLROBOT_API void NeutralizeUERLGroundFriction(UPrimitiveComponent& Ground);

/** Return true when a PrimitiveComponent has a live, valid physics BodyInstance. */
UERLROBOT_API bool IsUERLValidPhysicsPrimitive(const UPrimitiveComponent* Component);

/** Apply a transient Multiply-combined friction material override to a Robot mesh. */
UERLROBOT_API void ApplyUERLRobotFrictionMaterial(
	USkeletalMeshComponent& Component,
	FName RootBodyName,
	float StaticFriction,
	float DynamicFriction);
