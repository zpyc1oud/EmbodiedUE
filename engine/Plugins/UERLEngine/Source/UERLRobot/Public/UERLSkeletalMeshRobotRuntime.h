#pragma once

#include "CoreMinimal.h"
#include "Templates/UniquePtr.h"
#include "UObject/WeakObjectPtr.h"
#include "UERLInterfaceTypes.h"
#include "UERLInputContract.h"
#include "UERLPhysicsSnapshot.h"

class AActor;
class USkeletalMeshComponent;
class UWorld;

/** Describe one named actuator used by an in-game SkeletalMesh robot. */
struct UERLROBOT_API FUERLSkeletalMeshRuntimeActuator
{
	FName JointName;
	FString TargetMode;
	FString Unit;
	FString Coordinate;
	FString Axis;
	double Stiffness = 0.0;
	double Damping = 0.0;
	double EffortLimit = 0.0;
	double DefaultPosition = 0.0;

	/** First field inconsistent with this drive, or nullptr. */
	const TCHAR* InvalidField() const;
};

/** Select one generic robot observation by semantic type and reflected target name. */
struct FUERLSkeletalMeshRuntimeObservation
{
	EUERLObservationType Type = EUERLObservationType::None;
	FName TargetName;
};

/** Configure one authored SkeletalMesh robot for direct in-game control. */
struct FUERLSkeletalMeshRobotRuntimeConfig
{
	FString AssetPath;
	/** Optional explicit authored component for direct deployment claim. */
	USkeletalMeshComponent* ClaimedMesh = nullptr;
	/** Optional transform used only when the runtime spawns a new Actor. */
	FTransform PlacementTransform = FTransform::Identity;
	bool bHasPlacementTransform = false;
	TArray<FUERLSkeletalMeshRuntimeActuator> Actuators;
	TArray<FUERLSkeletalMeshRuntimeObservation> Observations;
	/** Exact plan field names when using declared inputs. */
	TArray<FName> StateFieldNames;
	TArray<FUERLResolvedInput> Inputs;
	FVector GroundOrigin = FVector::ZeroVector;
	FVector GroundNormal = FVector::UpVector;
	TArray<TWeakObjectPtr<AActor>> TerrainQueryActors;
	/** Host actor excluded from deployment pose-reset probes. */
	TWeakObjectPtr<AActor> GroundQueryIgnoreActor;
	double InitialRootHeightMeters = 0.0;
	bool bClaimAuthoredActor = true;
	ECollisionChannel GroundTraceChannel = ECC_WorldStatic;
	bool bPreserveAuthoredCollisionProfile = true;
};

/**
 * Run the existing generic SkeletalMesh physics adapter without a Worker session.
 *
 * The caller supplies named actuator and observation selections. This module owns
 * topology reflection, schema binding, reset, state collection, and Chaos drive
 * application behind one in-game interface.
 */
class UERLROBOT_API FUERLSkeletalMeshRobotRuntime
{
public:
	FUERLSkeletalMeshRobotRuntime();
	~FUERLSkeletalMeshRobotRuntime();

	FUERLSkeletalMeshRobotRuntime(const FUERLSkeletalMeshRobotRuntime&) = delete;
	FUERLSkeletalMeshRobotRuntime& operator=(const FUERLSkeletalMeshRobotRuntime&) = delete;

	bool Initialize(UWorld& World, const FUERLSkeletalMeshRobotRuntimeConfig& Config, FString& OutError);
	/** Sample the completed solver step; the caller must be in TG_PostPhysics. */
	void SamplePhysicsContacts(double SolverStepSeconds);
	/** Read the last completed dt from this Robot's World solver. */
	double GetLastSolverStepSeconds();
	/** Read the completed solver clock; the caller decides whether Frame advanced. */
	bool ReadCompletedSolverClock(FUERLSolverClockSnapshot& OutClock, FString& OutError) const;
	/** Clear the shared Robot contact sample without destroying its actor. */
	void ClearContactState();
	/** Clear contact and cached terrain samples without destroying its actor. */
	void ClearObservationCaches();
	bool CollectState(TArray<float>& OutState, FString& OutError) const;
	/** Live Slot actor transform; spawn path returns the spawned Actor, claim path returns the owner. */
	bool GetPrimaryActorTransform(FTransform& OutTransform, FString& OutError) const;
	/** Claimed mesh component when the claim path is active; null for spawned robots. */
	USkeletalMeshComponent* GetControlledMeshComponent() const;
	bool ApplyActuatorTargets(TConstArrayView<float> Targets, FString& OutError);
	/** Scale actuator gains/effort limits in [0, 2]; 1.0 bypasses, 0.0 is free ragdoll. */
	bool SetTorqueScale(float Scale, FString& OutError);
	float GetTorqueScale() const;
	/** Reconfigure observations/inputs/actuators on the live mesh without resetting pose. */
	bool ReconfigureInPlace(const FUERLSkeletalMeshRobotRuntimeConfig& NewConfig, FString& OutError);
	/** Reset the live Robot to its captured reference pose without destroying it. */
	bool ResetToReferencePose(FString& OutError);
	void Reset();

	int32 StateWidth() const;
	int32 ActuatorCount() const;
	bool IsInitialized() const;
	/** Return false once the live physics binding has been invalidated or destroyed. */
	bool IsLiveBindingValid() const;
	FName GetRootBodyName() const;
	bool IsFixedBase() const;
	const FUERLRobotTopology& GetTopology() const;
	const TArray<FUERLFieldDescriptor>& SelectedStateFields() const;

private:
	class FImpl;
	TUniquePtr<FImpl> Impl;
};
