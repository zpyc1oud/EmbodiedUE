#pragma once

#include "CoreMinimal.h"
#include "UERLBatchBinding.h"
#include "UERLProvider.h"
#include "UERLHostInputs.h"
#include "UObject/StrongObjectPtr.h"

class UWorld;
class UPrimitiveComponent;
class UPhysicalMaterial;

class UERLWORKER_API FUERLEnvironmentPool
{
public:
	~FUERLEnvironmentPool();

	bool Create(
		UWorld& World,
		int32 NumSlots,
		const TSharedRef<IUERLEnvironmentFactory>& EnvironmentFactory,
		const FUERLProviderConfig& EnvironmentConfig,
		const TSharedRef<IUERLRobotFactory>& RobotFactory,
		const FUERLProviderConfig& RobotConfig,
		const TArray<FUERLFieldDescriptor>& SelectedStateFields,
		const FUERLTerrainConfig& TerrainConfig,
		FString& OutError,
		const TArray<FUERLResolvedInput>& Inputs = {});

	void Destroy();
	bool IsCreated() const { return bCreated; }
	int32 Num() const { return Slots.Num(); }

	bool ApplyCommands(const FUERLNamedActionReader& Reader, FString& OutError);
	bool InitializeSlots(const TArray<uint16>& TerrainLevels, FString& OutError,
		TConstArrayView<float> InitialValues = {});
	TArray<float> AtlasPlacements() const;
	bool RequiresCommandsEveryPhysicsFrame() const;
	void SamplePhysicsContacts(double SolverStepSeconds);
	bool ApplyEvent(FUERLEventBatch& Event, FString& OutError);
	bool ResetSlots(
		const TArray<int32>& SlotIds,
		const TArray<uint16>& TerrainLevels,
		const TArray<float>& ResetValues,
		FString& OutError);
	bool CollectState(
		const TArray<int32>& SlotIds,
		FUERLNamedStateWriter& Writer,
		FString& OutError);
	void ValidateSlots(const TArray<int32>& SlotIds, TArray<EUERLSlotFaultCode>& OutFaults) const;

	const TArray<int32>& AllSlotIds() const;
	const TArray<uint64>& EpisodeIndices() const { return Episodes; }

#if WITH_DEV_AUTOMATION_TESTS
	const FUERLSlotContext* PhysicalTestSlot(int32 SlotId) const
	{
		return Slots.IsValidIndex(SlotId) ? &Slots[SlotId] : nullptr;
	}
#endif

private:
	bool BuildResetBatch(
		const TArray<int32>& SlotIds,
		const TArray<uint16>& TerrainLevels,
		const TArray<float>& ResetValues,
		bool bApplyRobotOverrides,
		FUERLResetBatch& OutReset,
		FString& OutError) const;
	bool ApplyResetSlots(
		const TArray<int32>& SlotIds,
		const TArray<uint16>& TerrainLevels,
		const TArray<float>& ResetValues,
		bool bApplyRobotOverrides,
		bool bAdvanceEpisode,
		FString& OutError);

	TMap<TWeakObjectPtr<UPrimitiveComponent>, TStrongObjectPtr<UPhysicalMaterial>> OriginalGroundMaterials;
	TUniquePtr<IUERLEnvironment> Environment;
	TUniquePtr<IUERLRobot> Robot;
	TArray<FUERLSlotContext> Slots;
	TArray<int32> CachedAllSlotIds;
	TArray<uint64> Episodes;
	TArray<FUERLResetBinding> ResetBindings;
	FUERLTerrainConfig TerrainConfig;
	FUERLSlotCollisionPlan CollisionPlan;
	TArray<uint16> ActiveTerrainLevels;
	TArray<bool> TerrainLevelEventPending;
	int32 LevelCount = 0;
	bool bAuthoredAtlas = false;
	bool bAllowSharedStatic = false;
	bool bCreated = false;
	FUERLHostInputs HostInputs;
	FUERLBatchBinding SourceBinding;
	TArray<float> SourceValues;
	TArray<FUERLFieldDescriptor> OutputFields;
	TWeakObjectPtr<UWorld> InputWorld;
};
