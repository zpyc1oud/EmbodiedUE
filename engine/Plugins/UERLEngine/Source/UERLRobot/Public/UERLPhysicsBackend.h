#pragma once

#include "CoreMinimal.h"
#include "Templates/UniquePtr.h"
#include "UERLPhysicsSnapshot.h"
#include "UERLPhysicsTypes.h"

class UWorld;

/**
 * Backend-agnostic RL physics semantics interface separating SI physics
 * contracts from concrete Chaos solver internals.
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

	/** Bind runtime slots, cache low-level physics handles, and capture RAII claim leases. */
	virtual bool BindSlots(
		const FUERLPhysicsModel& Model,
		TConstArrayView<FUERLSlotRuntimeBinding> Bindings,
		FString& OutError) = 0;

	/** Release cached handles and restore any claimed authored-actor physics leases. */
	virtual void UnbindSlots() = 0;

	/** Return false once any bound slot's live physics handles or constraints become stale. */
	virtual bool IsLiveBindingValid() const { return true; }

	/** Hot-update actuator, solver-iteration, or collision model parameters in place. */
	virtual bool NotifyModelChanged(
		EUERLPhysicsModelFlags Flags,
		const FUERLPhysicsModel& Model,
		FString& OutError) = 0;

	/** Apply unified SI actuator targets and slot torque scales. */
	virtual bool WriteControl(
		const FUERLPhysicsControl& Control,
		FString& OutError) = 0;

	/** Apply SI world-space velocity deltas (m/s) to the simulated root body of each listed slot. */
	virtual bool ApplyRootImpulses(
		TConstArrayView<int32> SlotIndices,
		TConstArrayView<FVector> WorldVelocityDeltasMetersPerSec,
		FString& OutError) = 0;

	/** Update static/dynamic friction (and optional restitution) per slot, reusing a per-slot material. */
	virtual bool SetSlotFriction(
		TConstArrayView<int32> SlotIndices,
		TConstArrayView<float> StaticFrictions,
		TConstArrayView<float> DynamicFrictions,
		FString& OutError,
		TConstArrayView<float> Restitutions = {}) = 0;

	/** Atomically validate and reset one or more slots' body states and contact history. */
	virtual bool ResetSlots(
		const FUERLSlotResetBatch& Batch,
		FString& OutError) = 0;

	/**
	 * Enqueue NumSubsteps solver advances before the host engine frame ticks
	 * (used by UERLStepPipeline single-frame headless substepping; flushed by EndFrame).
	 */
	virtual bool StepSubsteps(
		int32 NumSubsteps,
		double DtSeconds,
		FString& OutError) = 0;

	/** Batch-read SI body/joint state and atomic solver clock under a single physics read lock. */
	virtual bool ReadBatchState(
		TConstArrayView<int32> SlotIndices,
		FUERLPhysicsState& OutState,
		FString& OutError) const = 0;

	/** Batch-read 3D SI contact forces, normals, support flags, and contact ages. */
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

	/** Read completed step clock from the solver callback output buffer. */
	virtual bool ReadStepClock(
		FUERLSolverClockSnapshot& OutClock,
		FString& OutError) const = 0;
};

/** Create the default UE 5.8 Chaos physics backend bound to a specific UWorld. */
UERLROBOT_API TUniquePtr<IUERLPhysicsBackend> CreateUERLChaosPhysicsBackend(UWorld* World);
