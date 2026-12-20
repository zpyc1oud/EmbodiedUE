#pragma once

#include "CoreMinimal.h"
#include "Engine/EngineTypes.h"
#include "Templates/UniquePtr.h"
#include "UERLInterfaceTypes.h"
#include "UERLSlotCollisionPlan.h"

class UWorld;
class AActor;
class UPrimitiveComponent;
class FUERLNamedActionReader;
class FUERLNamedStateWriter;

struct FUERLResetParameterDescriptor
{
	FName Name;
	TArray<EUERLDistributionType> SupportedDistributions;
};

struct FUERLEnvironmentDescriptor
{
	FName Id;
	int32 Version = 1;
	EUERLEnvironmentCollisionScope CollisionScope = EUERLEnvironmentCollisionScope::SlotIsolated;
	TArray<FUERLFieldDescriptor> StateFields;
	TArray<FUERLResetParameterDescriptor> ResetParameters;
};

struct FUERLRobotDescriptor
{
	FName Id;
	int32 Version = 1;
	TArray<FUERLFieldDescriptor> ActionFields;
	TArray<FUERLFieldDescriptor> StateFields;
	TArray<FUERLResetParameterDescriptor> ResetParameters;
	FUERLRobotTopology Topology;
};

enum class EUERLTerrainQueryPurpose : uint8
{
	TrainingOwned = 0,
	DeploymentWorldStatic = 1,
	ExplicitBinding = 2,
};

struct FUERLSlotContext
{
	int32 SlotId = INDEX_NONE;
	FVector Origin = FVector::ZeroVector;
	double GroundHeight = 0.0;
	FVector GroundNormal = FVector::UpVector;
	TArray<TWeakObjectPtr<AActor>> EnvironmentActors;
	TArray<TWeakObjectPtr<AActor>> TerrainQueryActors;
	EUERLTerrainQueryPurpose TerrainQueryPurpose = EUERLTerrainQueryPurpose::TrainingOwned;
	ECollisionChannel GroundTraceChannel = ECC_WorldStatic;
	bool bPreserveAuthoredCollisionProfile = false;
	FVector2D TerrainHalfExtent = FVector2D::ZeroVector;
	FVector TerrainBoundsOriginOffset = FVector::ZeroVector;
	bool bTerrainBoundsValid = false;
	int32 AtlasColumn = INDEX_NONE;
	uint16 AtlasInitialLevel = 0;
	FUERLSlotCollisionProfile CollisionProfile;
	TArray<TWeakObjectPtr<UPrimitiveComponent>> GroundComponents;
};

struct FUERLResetRow
{
	int32 SlotId = INDEX_NONE;
	uint16 TerrainLevel = 0;
	FVector Origin = FVector::ZeroVector;
	double GroundHeight = 0.0;
	FVector GroundNormal = FVector::UpVector;
	TArray<double> Values;
	FQuat GroundRotation = FQuat::Identity;
	bool bHasGroundRotation = false;
};

struct FUERLResetBatch
{
	TArray<FUERLResetRow> Rows;

	UERLPROVIDER_API const FUERLResetRow* Find(int32 SlotId) const;
};

enum class EUERLSlotFaultCode : uint8
{
	None = 0,
	NonFiniteStagingState = 1,
	MissingObject = 2,
	ConstraintInvalid = 3,
	PhysicsStateInvalid = 4,
	TerrainBoundary = 5,
};

class UERLPROVIDER_API IUERLEnvironment
{
public:
	virtual ~IUERLEnvironment() = default;
	virtual bool CreateSlots(
		UWorld& World,
		int32 NumSlots,
		const FUERLSlotCollisionPlan& CollisionPlan,
		const FUERLTerrainConfig& TerrainConfig,
		TArray<FUERLSlotContext>& OutSlots,
		FString& OutError) = 0;
	virtual bool ResolveGroundFrame(
		int32 SlotId,
		uint16 TerrainLevel,
		FVector& OutOrigin,
		double& OutGroundHeight,
		FVector& OutGroundNormal,
		FString& OutError) const = 0;
	virtual bool ResetSlots(const FUERLResetBatch& Reset, FString& OutError) = 0;
	virtual void CollectState(const TArray<int32>& Slots, FUERLNamedStateWriter& Writer) const = 0;
	virtual EUERLSlotFaultCode ValidateSlot(int32 SlotId, FString& OutReason) const = 0;
	virtual void DestroySlots() = 0;
};

struct FUERLInputSlotBinding;

class UERLPROVIDER_API IUERLRobot
{
public:
	virtual ~IUERLRobot() = default;
	virtual void FillInputSlotBinding(int32 SlotId, FUERLInputSlotBinding& Binding) const {}
	virtual bool SpawnIntoSlots(UWorld& World, const TArray<FUERLSlotContext>& Slots, FString& OutError) = 0;
	virtual bool PrepareState(const TArray<FUERLFieldDescriptor>& SelectedStateFields, FString& OutError)
	{
		return true;
	}
	virtual bool ApplyCommands(const FUERLNamedActionReader& Reader, FString& OutError) = 0;
	virtual bool SetTorqueScale(float Scale, FString& OutError)
	{
		(void)Scale;
		OutError = TEXT("Robot does not support runtime TorqueScale");
		return false;
	}
	virtual bool ReconfigureInPlace(
		const TArray<FUERLFieldDescriptor>& SelectedStateFields,
		TConstArrayView<FUERLActuatorConfig> NewActuators,
		FString& OutError)
	{
		(void)SelectedStateFields;
		(void)NewActuators;
		OutError = TEXT("Robot does not support in-place reconfiguration");
		return false;
	}
	virtual bool IsLiveBindingValid() const { return true; }
	virtual bool RequiresCommandsEveryPhysicsFrame() const { return true; }
	virtual void SamplePhysicsContacts(double SolverStepSeconds) { (void)SolverStepSeconds; }
	virtual bool ApplyEvent(const FUERLEventBatch&, FString& OutError)
	{
		OutError = TEXT("Robot does not support Session-mediated events");
		return false;
	}
	virtual bool ResetSlots(const FUERLResetBatch& Reset, FString& OutError) = 0;
	virtual bool GetPrimaryActorTransform(FTransform& OutTransform, FString& OutError) const
	{
		OutTransform = FTransform::Identity;
		OutError = TEXT("Robot does not expose a primary actor transform");
		return false;
	}
	virtual AActor* GetPrimaryActor() const { return nullptr; }
	virtual bool ReadSolverStepClock(int32& OutCompletedSteps, double& OutSolverTime, double& OutLastDt) const
	{
		(void)OutCompletedSteps;
		(void)OutSolverTime;
		(void)OutLastDt;
		return false;
	}
	virtual void ClearContactState() {}
	virtual void ClearObservationCaches() { ClearContactState(); }
	virtual bool RefreshPhysicsState(const TArray<int32>& Slots, FString& OutError) const
	{
		(void)Slots;
		OutError.Reset();
		return true;
	}
	virtual void CollectState(const TArray<int32>& Slots, FUERLNamedStateWriter& Writer) const = 0;
	virtual bool TryCollectState(
		const TArray<int32>& Slots,
		FUERLNamedStateWriter& Writer,
		FString& OutError) const
	{
		CollectState(Slots, Writer);
		OutError.Reset();
		return true;
	}
	virtual EUERLSlotFaultCode ValidateSlot(int32 SlotId, FString& OutReason) const = 0;
	virtual void DestroySlots() = 0;
};

class UERLPROVIDER_API IUERLEnvironmentFactory
{
public:
	virtual ~IUERLEnvironmentFactory() = default;
	virtual const FUERLEnvironmentDescriptor& Describe() const = 0;
	virtual bool ValidateConfig(const FUERLProviderConfig& Input, FUERLProviderConfig& OutEffective, FString& OutError) const = 0;
	virtual TUniquePtr<IUERLEnvironment> Create(const FUERLProviderConfig& EffectiveConfig) const = 0;
};

class UERLPROVIDER_API IUERLRobotFactory
{
public:
	virtual ~IUERLRobotFactory() = default;
	virtual const FUERLRobotDescriptor& Describe() const = 0;
	virtual bool ValidateConfig(const FUERLProviderConfig& Input, FUERLProviderConfig& OutEffective, FString& OutError) const = 0;
	virtual TUniquePtr<IUERLRobot> Create(const FUERLProviderConfig& EffectiveConfig) const = 0;
};
