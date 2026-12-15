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
struct FProxyTimestampBase;
struct FUERLGenericRobotCanonicalBody;

struct FUERLChaosSlotLease
{
	struct FSavedBodyState
	{
		FName BodyName = NAME_None;
		TSharedPtr<const FProxyTimestampBase, ESPMode::ThreadSafe> BodyLifetime;
		uint8 SleepType = 0;
		bool bHasIterations = false;
		uint8 PositionIterations = 0;
		uint8 VelocityIterations = 0;
		uint8 ProjectionIterations = 0;
		bool bOverrideIterations = false;
		float MassScale = 1.0f;
		FVector COMNudge = FVector::ZeroVector;
		bool bHasCollisionGroup = false;
		int32 CollisionGroup = 0;
	};

	bool bActive = false;
	TWeakObjectPtr<USkeletalMeshComponent> Component;
	TArray<FSavedBodyState> SavedBodies;
	TStrongObjectPtr<UPhysicalMaterial> SavedPhysMaterialOverride;
	bool bHasSavedPhysMaterialOverride = false;

	void CaptureAndApply(
		UWorld& World,
		USkeletalMeshComponent& InComponent,
		const TArray<FName>& BodyNames,
		const FUERLSolverIterationSpec& Iterations,
		bool bSaveOriginal);

	void ApplyIterations(
		UWorld& World,
		USkeletalMeshComponent& InComponent,
		const TArray<FName>& BodyNames,
		const FUERLSolverIterationSpec& Iterations);

	void Release();
};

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
	FUERLSlotFrame Frame;
	TArray<TWeakObjectPtr<AActor>> TerrainQueryActors;
	TArray<TWeakObjectPtr<UPrimitiveComponent>> PermittedGroundComponents;
	TArray<TWeakObjectPtr<UPrimitiveComponent>> PermittedContactGroundComponents;
	EUERLTerrainQueryPurpose TerrainQueryPurpose = EUERLTerrainQueryPurpose::TrainingOwned;
	ECollisionChannel GroundTraceChannel = ECC_WorldStatic;
	FUERLSlotCollisionProfile CollisionProfile;
	FUERLCollisionIsolation CollisionIsolation;
	TStrongObjectPtr<UPhysicalMaterial> FrictionMaterial;
	FUERLChaosSlotLease Lease;
	bool bBindingInvalidated = false;
};

class FUERLChaosSlotRegistry final
{
public:
	~FUERLChaosSlotRegistry();

	bool Bind(
		UWorld& World,
		const FUERLCompiledRobotModel& InModel,
		TConstArrayView<FUERLSlotRuntimeBinding> Bindings,
		FString& OutError);
	void Unbind();

	bool ApplyModelUpdate(
		UWorld& World,
		EUERLPhysicsModelFlags Flags,
		const FUERLCompiledRobotModel& NewModel,
		FString& OutError);

	bool ValidateSlotBinding(int32 SlotIdx, const TCHAR* Context, FString& OutError) const;
	bool AreSlotBindingsValid() const;
	void InvalidateStaleSlots();

	bool IsBound() const { return bBound; }
	const FUERLCompiledRobotModel& Model() const { return CachedModel; }
	TArray<FUERLChaosSlotCache>& Slots() { return SlotCaches; }
	const TArray<FUERLChaosSlotCache>& Slots() const { return SlotCaches; }
	TArray<float>& FlatTargets() { return FlatTargetsBuffer; }
	const TArray<float>& FlatTargets() const { return FlatTargetsBuffer; }
	TArray<float>& FlatTorqueScales() { return FlatTorqueScalesBuffer; }
	const TArray<float>& FlatTorqueScales() const { return FlatTorqueScalesBuffer; }
	FUERLChaosSimCallbackHost& SimCallback() { return SimCallbackHost; }
	const FUERLChaosSimCallbackHost& SimCallback() const { return SimCallbackHost; }

private:
	void ApplySlotCollisionGroup(UWorld& World, FUERLChaosSlotCache& Slot) const;
	bool ApplyMassProperties(const FUERLCompiledRobotModel& Model, FString& OutError);
	void RefreshPermittedGroundComponents(FUERLChaosSlotCache& Slot) const;

	bool bBound = false;
	TWeakObjectPtr<UWorld> BoundWorld;
	FDelegateHandle DestroyPhysicsDelegateHandle;
	FDelegateHandle PhysScenePreTickHandle;
	FUERLCompiledRobotModel CachedModel;
	TArray<FUERLChaosSlotCache> SlotCaches;
	TArray<float> FlatTargetsBuffer;
	TArray<float> FlatTorqueScalesBuffer;
	FUERLChaosSimCallbackHost SimCallbackHost;
};

TSharedPtr<const FProxyTimestampBase, ESPMode::ThreadSafe> GetUERLChaosJointLifetime(const FConstraintInstance& Constraint);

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
