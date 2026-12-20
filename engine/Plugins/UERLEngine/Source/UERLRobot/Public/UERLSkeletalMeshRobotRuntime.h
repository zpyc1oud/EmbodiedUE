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

	const TCHAR* InvalidField() const;
};

struct FUERLSkeletalMeshRuntimeObservation
{
	EUERLObservationType Type = EUERLObservationType::None;
	FName TargetName;
};

struct FUERLSkeletalMeshRobotRuntimeConfig
{
	FString AssetPath;
	USkeletalMeshComponent* ClaimedMesh = nullptr;
	FTransform PlacementTransform = FTransform::Identity;
	bool bHasPlacementTransform = false;
	TArray<FUERLSkeletalMeshRuntimeActuator> Actuators;
	TArray<FUERLSkeletalMeshRuntimeObservation> Observations;
	TArray<FName> StateFieldNames;
	TArray<FUERLResolvedInput> Inputs;
	FVector GroundOrigin = FVector::ZeroVector;
	FVector GroundNormal = FVector::UpVector;
	TArray<TWeakObjectPtr<AActor>> TerrainQueryActors;
	TWeakObjectPtr<AActor> GroundQueryIgnoreActor;
	double InitialRootHeightMeters = 0.0;
	bool bClaimAuthoredActor = true;
	ECollisionChannel GroundTraceChannel = ECC_WorldStatic;
	bool bPreserveAuthoredCollisionProfile = true;
};

class UERLROBOT_API FUERLSkeletalMeshRobotRuntime
{
public:
	FUERLSkeletalMeshRobotRuntime();
	~FUERLSkeletalMeshRobotRuntime();

	FUERLSkeletalMeshRobotRuntime(const FUERLSkeletalMeshRobotRuntime&) = delete;
	FUERLSkeletalMeshRobotRuntime& operator=(const FUERLSkeletalMeshRobotRuntime&) = delete;

	bool Initialize(UWorld& World, const FUERLSkeletalMeshRobotRuntimeConfig& Config, FString& OutError);
	void SamplePhysicsContacts(double SolverStepSeconds);
	double GetLastSolverStepSeconds();
	bool ReadCompletedSolverClock(FUERLSolverClockSnapshot& OutClock, FString& OutError) const;
	void ClearContactState();
	void ClearObservationCaches();
	bool CollectState(TArray<float>& OutState, FString& OutError) const;
	bool GetPrimaryActorTransform(FTransform& OutTransform, FString& OutError) const;
	USkeletalMeshComponent* GetControlledMeshComponent() const;
	bool ApplyActuatorTargets(TConstArrayView<float> Targets, FString& OutError);
	bool SetTorqueScale(float Scale, FString& OutError);
	float GetTorqueScale() const;
	bool ReconfigureInPlace(const FUERLSkeletalMeshRobotRuntimeConfig& NewConfig, FString& OutError);
	bool ResetToReferencePose(FString& OutError);
	void Reset();

	int32 StateWidth() const;
	int32 ActuatorCount() const;
	bool IsInitialized() const;
	bool IsLiveBindingValid() const;
	FName GetRootBodyName() const;
	bool IsFixedBase() const;
	const FUERLRobotTopology& GetTopology() const;
	const TArray<FUERLFieldDescriptor>& SelectedStateFields() const;

private:
	class FImpl;
	TUniquePtr<FImpl> Impl;
};
