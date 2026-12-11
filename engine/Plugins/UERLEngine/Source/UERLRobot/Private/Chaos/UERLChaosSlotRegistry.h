#pragma once

#include "CoreMinimal.h"
#include "Engine/EngineTypes.h"
#include "Templates/UniquePtr.h"
#include "UERLGenericRobotCommandApplier.h"
#include "UERLPhysicsTypes.h"

class AActor;
class UPrimitiveComponent;
class USkeletalMeshComponent;
class UWorld;
struct FBodyInstance;
struct FConstraintInstance;
struct FUERLGenericRobotCanonicalBody;

/** RAII lease capturing original physics settings of a claimed authored Actor. */
struct FUERLChaosSlotLease
{
	struct FSavedBodyIterations
	{
		FName BodyName = NAME_None;
		uint8 PositionIterations = 0;
		uint8 VelocityIterations = 0;
		uint8 ProjectionIterations = 0;
		bool bOverrideIterations = false;
	};

	bool bActive = false;
	TWeakObjectPtr<USkeletalMeshComponent> Component;
	TArray<TPair<FName, uint8>> SavedSleepTypes;
	TArray<FSavedBodyIterations> SavedIterations;

	/** First-time bind: capture original settings when bSaveOriginal is true, then apply floor. */
	void CaptureAndApply(
		UWorld& World,
		USkeletalMeshComponent& InComponent,
		const TArray<FName>& BodyNames,
		const FUERLSolverIterationSpec& Iterations,
		bool bSaveOriginal);

	/** Hot-update solver iteration floor without disturbing captured original lease state. */
	void ApplyIterations(
		UWorld& World,
		USkeletalMeshComponent& InComponent,
		const TArray<FName>& BodyNames,
		const FUERLSolverIterationSpec& Iterations);

	void Release();
};

/** Cached per-slot handles and mutable runtime state owned inside Private/Chaos/. */
struct FUERLChaosSlotCache
{
	TWeakObjectPtr<AActor> Owner;
	TWeakObjectPtr<USkeletalMeshComponent> Component;
	TArray<FBodyInstance*> BodyInstances;
	TArray<FConstraintInstance*> Constraints;
	TArray<int32> ConstraintIndices;
	TArray<float> CachedTargets;
	TArray<float> LastAppliedDriveTargets;
	TArray<int32> ContactAgeSteps;
	FUERLSlotFrame Frame;
	TArray<TWeakObjectPtr<AActor>> TerrainQueryActors;
	TArray<UPrimitiveComponent*> PermittedGroundComponents;
	EUERLTerrainQueryPurpose TerrainQueryPurpose = EUERLTerrainQueryPurpose::TrainingOwned;
	ECollisionChannel GroundTraceChannel = ECC_WorldStatic;
	FUERLSlotCollisionProfile CollisionProfile;
	FUERLCollisionIsolation CollisionIsolation;
	float TorqueScale = 1.0f;
	FUERLChaosSlotLease Lease;
	TUniquePtr<FUERLGenericRobotSolverStepCommands> SolverStepCommands;
};

/**
 * Own flattened slot caches, RAII authored-actor leases, collision group setup,
 * and model hot-update synchronization for FUERLChaosPhysicsBackend.
 */
class FUERLChaosSlotRegistry final
{
public:
	~FUERLChaosSlotRegistry();

	bool Bind(
		UWorld& World,
		const FUERLPhysicsModel& InModel,
		TConstArrayView<FUERLSlotRuntimeBinding> Bindings,
		FString& OutError);
	void Unbind();

	bool ApplyModelUpdate(
		UWorld& World,
		EUERLPhysicsModelFlags Flags,
		const FUERLPhysicsModel& NewModel,
		FString& OutError);

	bool IsBound() const { return bBound; }
	const FUERLPhysicsModel& Model() const { return CachedModel; }
	TArray<FUERLChaosSlotCache>& Slots() { return SlotCaches; }
	const TArray<FUERLChaosSlotCache>& Slots() const { return SlotCaches; }

	FUERLRobotCommandSlotView MakeCommandView(FUERLChaosSlotCache& Slot) const;

private:
	void ApplySlotCollisionGroup(UWorld& World, FUERLChaosSlotCache& Slot) const;
	void RefreshPermittedGroundComponents(FUERLChaosSlotCache& Slot) const;

	bool bBound = false;
	FUERLPhysicsModel CachedModel;
	TArray<FUERLChaosSlotCache> SlotCaches;
};

/**
 * Domain-level spawn helpers confined to Private/Chaos/ so AssetLoader never
 * touches FBodyInstance or SetAllBodies* directly.
 */
bool ReadUERLChaosRootNotifyRigidBodyCollision(const USkeletalMeshComponent* Component);

bool InitializeUERLChaosRobotBodies(
	USkeletalMeshComponent& Component,
	const FUERLRobotTopology& Topology,
	bool bOwnsActor,
	bool bPreserveAuthoredCollisionProfile,
	const FUERLSlotCollisionProfile& CollisionProfile,
	int32 SlotId,
	const FTransform& CanonicalFrame,
	const FQuat& SlotGroundRotation,
	TArray<FBodyInstance*>& OutBodyInstances,
	TArray<FUERLGenericRobotCanonicalBody>& OutCanonicalBodies,
	FString& OutError);

void FinalizeUERLChaosHeadlessBodyBlend(USkeletalMeshComponent& Component);
