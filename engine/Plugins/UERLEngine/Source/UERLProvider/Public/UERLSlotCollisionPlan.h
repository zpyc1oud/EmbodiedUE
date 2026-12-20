#pragma once

#include "CoreMinimal.h"
#include "Engine/EngineTypes.h"

class UPrimitiveComponent;
struct FBodyInstance;

enum class EUERLEnvironmentCollisionScope : uint8
{
	SlotIsolated,
	SharedWorld,
};

struct UERLPROVIDER_API FUERLSlotCollisionProfile
{
public:
	FUERLSlotCollisionProfile() = default;

	bool IsValid() const;
	EUERLEnvironmentCollisionScope Scope() const;
	ECollisionChannel Channel() const;
	int32 CollisionGroup() const;
	void ApplyRobot(UPrimitiveComponent& Component) const;
	void ApplySlotEnvironment(UPrimitiveComponent& Component) const;
	bool ApplyRobotBody(FBodyInstance& Body) const;

private:
	FUERLSlotCollisionProfile(
		EUERLEnvironmentCollisionScope InScope,
		uint8 InChannelIndex,
		int32 InCollisionGroup)
		: CollisionScope(InScope)
		, ChannelIndex(InChannelIndex)
		, CollisionGroupValue(InCollisionGroup)
	{
	}

	EUERLEnvironmentCollisionScope CollisionScope = EUERLEnvironmentCollisionScope::SlotIsolated;
	uint8 ChannelIndex = MAX_uint8;
	int32 CollisionGroupValue = INDEX_NONE;

	friend class FUERLSlotCollisionPlan;
};

class UERLPROVIDER_API FUERLSlotCollisionPlan
{
public:
	static constexpr int32 MaxSlots = static_cast<int32>(ECC_GameTraceChannel50) + 1;
	static constexpr int32 MaxSharedWorldSlots = 65536;

	bool Compile(int32 NumSlots, EUERLEnvironmentCollisionScope Scope, FString& OutError);
	void Reset();
	bool IsCompiled() const { return !Profiles.IsEmpty(); }
	const FUERLSlotCollisionProfile& Profile(int32 SlotId) const;

private:
	TArray<FUERLSlotCollisionProfile> Profiles;
};
