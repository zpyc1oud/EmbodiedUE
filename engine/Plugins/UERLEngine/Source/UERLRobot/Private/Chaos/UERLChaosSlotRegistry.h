#pragma once

#include "CoreMinimal.h"
#include "Chaos/UERLChaosSimCallback.h"
#include "Engine/EngineTypes.h"
#include "UObject/StrongObjectPtr.h"
#include "UERLPhysicsTypes.h"

class AActor;
class UPhysicalMaterial;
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
	struct FSavedBodyMass
	{
		FName BodyName = NAME_None;
		float MassScale = 1.0f;
		FVector COMNudge = FVector::ZeroVector;
	};

	TArray<TPair<FName, uint8>> SavedSleepTypes;
	TArray<FSavedBodyIterations> SavedIterations;
	TArray<FSavedBodyMass> SavedMasses;
	TStrongObjectPtr<UPhysicalMaterial> SavedPhysMaterialOverride;
	bool bHasSavedPhysMaterialOverride = false;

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
	TArray<const void*> BoundBodyHandles;
	TArray<int32> BoundBodyUniqueIds;
	TArray<float> InitialMassScales;
	TArray<FVector> InitialComNudgesCm;
	TArray<FConstraintInstance*> Constraints;
	TArray<const void*> BoundJointProxies;
	TArray<int32> ConstraintIndices;
	TArray<float> CachedTargets;
	TArray<float> CachedVelocityTargets;
	TArray<float> CachedFeedforwardEfforts;
	TArray<FVector> CachedBodyForcesN;
	TArray<FVector> CachedBodyTorquesNm;
	TArray<int32> ContactAgeSteps;
	int32 LastContactFrame = INDEX_NONE;
	FUERLSlotFrame Frame;
	TArray<TWeakObjectPtr<AActor>> TerrainQueryActors;
	TArray<TWeakObjectPtr<UPrimitiveComponent>> PermittedGroundComponents;
	TArray<TWeakObjectPtr<UPrimitiveComponent>> PermittedContactGroundComponents;
	EUERLTerrainQueryPurpose TerrainQueryPurpose = EUERLTerrainQueryPurpose::TrainingOwned;
	ECollisionChannel GroundTraceChannel = ECC_WorldStatic;
	FUERLSlotCollisionProfile CollisionProfile;
	FUERLCollisionIsolation CollisionIsolation;
	float TorqueScale = 1.0f;
	TStrongObjectPtr<UPhysicalMaterial> FrictionMaterial;
	FUERLChaosSlotLease Lease;
	bool bBindingInvalidated = false;
};

/**
 * Own flattened slot caches, RAII authored-actor leases, collision group setup,
 * singleton solver callback, and model hot-update sync for FUERLChaosPhysicsBackend.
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

	bool ValidateSlotBinding(int32 SlotIdx, const TCHAR* Context, FString& OutError) const;
	bool AreSlotBindingsValid() const;
	void InvalidateStaleSlots();

	bool IsBound() const { return bBound; }
	const FUERLPhysicsModel& Model() const { return CachedModel; }
	TArray<FUERLChaosSlotCache>& Slots() { return SlotCaches; }
	const TArray<FUERLChaosSlotCache>& Slots() const { return SlotCaches; }
	FUERLChaosSimCallbackHost& SimCallback() { return SimCallbackHost; }
	const FUERLChaosSimCallbackHost& SimCallback() const { return SimCallbackHost; }

private:
	void ApplySlotCollisionGroup(UWorld& World, FUERLChaosSlotCache& Slot) const;
	bool ApplyMassProperties(const FUERLPhysicsModel& Model, FString& OutError);
	void RefreshPermittedGroundComponents(FUERLChaosSlotCache& Slot) const;

	bool bBound = false;
	TWeakObjectPtr<UWorld> BoundWorld;
	FDelegateHandle DestroyPhysicsDelegateHandle;
	FDelegateHandle PhysScenePreTickHandle;
	FUERLPhysicsModel CachedModel;
	TArray<FUERLChaosSlotCache> SlotCaches;
	FUERLChaosSimCallbackHost SimCallbackHost;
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
	TArray<FUERLGenericRobotCanonicalBody>& OutCanonicalBodies,
	FString& OutError);

void FinalizeUERLChaosHeadlessBodyBlend(USkeletalMeshComponent& Component);
