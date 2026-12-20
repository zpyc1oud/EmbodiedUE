#include "UERLEnvironmentPool.h"
#include "UERLPhysicsSnapshot.h"
#include <limits>

#include "Components/PrimitiveComponent.h"
#include "Engine/World.h"

namespace
{
	void NeutralizeGroundFriction(UPrimitiveComponent& Ground)
	{
		NeutralizeUERLGroundFriction(Ground);
	}
}

FUERLEnvironmentPool::~FUERLEnvironmentPool()
{
	Destroy();
}

bool FUERLEnvironmentPool::Create(
	UWorld& World,
	int32 NumSlots,
	const TSharedRef<IUERLEnvironmentFactory>& EnvironmentFactory,
	const FUERLProviderConfig& EnvironmentConfig,
	const TSharedRef<IUERLRobotFactory>& RobotFactory,
	const FUERLProviderConfig& RobotConfig,
	const TArray<FUERLFieldDescriptor>& SelectedStateFields,
	const FUERLTerrainConfig& InTerrainConfig,
	FString& OutError,
	const TArray<FUERLResolvedInput>& Inputs)
{
	Destroy();
	if (NumSlots <= 0)
	{
		OutError = TEXT("environment pool requires at least one Slot");
		return false;
	}
	const EUERLEnvironmentCollisionScope CollisionScope = EnvironmentFactory->Describe().CollisionScope;
	if (!CollisionPlan.Compile(NumSlots, CollisionScope, OutError))
	{
		return false;
	}
	TerrainConfig = InTerrainConfig;

	ResetBindings = RobotConfig.ResetBindings;

	Environment = EnvironmentFactory->Create(EnvironmentConfig);
	Robot = RobotFactory->Create(RobotConfig);
	if (!Environment || !Robot)
	{
		OutError = TEXT("provider factory returned a null instance");
		Destroy();
		return false;
	}
	if (!Inputs.IsEmpty())
	{
		TArray<FUERLFieldDescriptor> HostFields = EnvironmentFactory->Describe().StateFields;
		HostFields.Append(RobotFactory->Describe().StateFields);
		if (!HostInputs.Configure(Inputs, HostFields, SelectedStateFields, OutError)) { Destroy(); return false; }
		InputWorld = &World; OutputFields = SelectedStateFields;
		FUERLBatchSchema Schema;
		for (const auto& Field : RobotFactory->Describe().ActionFields)
		{ Schema.ActionFields.Add({Field, Schema.ActionWidth}); Schema.ActionWidth += Field.Width; }
		for (const auto& Field : HostInputs.SourceFields())
		{ Schema.StateFields.Add({Field, Schema.StateWidth}); Schema.StateWidth += Field.Width; }
		if (Schema.StateWidth > 0 && !SourceBinding.Compile(Schema, RobotFactory->Describe().ActionFields, HostFields, OutError))
		{ Destroy(); return false; }
		SourceValues.SetNumUninitialized(NumSlots * Schema.StateWidth);
	}
	if (!Robot->PrepareState(HostInputs.IsActive() ? HostInputs.SourceFields() : SelectedStateFields, OutError))
	{
		Destroy();
		return false;
	}
	if (!Environment->CreateSlots(
		World, NumSlots, CollisionPlan, TerrainConfig, Slots, OutError))
	{
		Destroy();
		return false;
	}
	if (Slots.Num() != NumSlots)
	{
		OutError = TEXT("Environment did not create the requested number of stable Slots");
		Destroy();
		return false;
	}
	CachedAllSlotIds.SetNumUninitialized(NumSlots);
	for (int32 Index = 0; Index < Slots.Num(); ++Index)
	{
		CachedAllSlotIds[Index] = Index;
		if (Slots[Index].SlotId != Index)
		{
			OutError = TEXT("Environment returned non-contiguous Slot identities");
			Destroy();
			return false;
		}
		if (!Slots[Index].CollisionProfile.IsValid()
			|| Slots[Index].CollisionProfile.Scope() != CollisionScope)
		{
			OutError = TEXT("Environment returned a Slot without its compiled collision profile");
			Destroy();
			return false;
		}
	}
	bAuthoredAtlas = Slots[0].AtlasColumn != INDEX_NONE;
	LevelCount = bAuthoredAtlas
		? static_cast<int32>(EnvironmentConfig.Scalars.FindRef(TEXT("atlas.rows")))
		: TerrainConfig.NumLevels;
	bAllowSharedStatic = bAuthoredAtlas && EnvironmentConfig.Scalars.FindRef(TEXT("atlas.allow_shared_static")) == 1.0;
	if (bAuthoredAtlas && (LevelCount <= 0 || TerrainConfig.NumLevels != 0))
	{
		OutError = TEXT("authored atlas requires valid rows and no procedural terrain");
		Destroy();
		return false;
	}
	if (LevelCount > 0)
	{
		ActiveTerrainLevels.Init(0, NumSlots);
		if (bAuthoredAtlas)
		{
			for (const FUERLSlotContext& Slot : Slots)
			{
				ActiveTerrainLevels[Slot.SlotId] = Slot.AtlasInitialLevel;
			}
		}
		TerrainLevelEventPending.Init(false, NumSlots);
	}
	if (!Robot->SpawnIntoSlots(World, Slots, OutError))
	{
		Destroy();
		return false;
	}

	if (HostInputs.IsActive())
	{
		TArray<FUERLInputSlotBinding> Bindings;
		for (const auto& Slot : Slots)
		{
			FUERLInputSlotBinding& Binding = Bindings.AddDefaulted_GetRef();
			Binding.Slot = Slot; Binding.World = &World;
			Binding.SceneBindings.Add(TEXT("ground"), Slot.CollisionProfile.Scope() == EUERLEnvironmentCollisionScope::SharedWorld
				? Slot.TerrainQueryActors : Slot.EnvironmentActors);
			Robot->FillInputSlotBinding(Slot.SlotId, Binding);
		}
		if (!HostInputs.Bind(MoveTemp(Bindings), OutError)) { Destroy(); return false; }
	}
	Episodes.SetNumZeroed(NumSlots);
	bCreated = true;
	return true;
}

void FUERLEnvironmentPool::Destroy()
{
	HostInputs.Release(); SourceBinding.Reset(); SourceValues.Reset(); OutputFields.Reset(); InputWorld.Reset();
	for (const auto& Entry : OriginalGroundMaterials)
	{
		if (UPrimitiveComponent* Ground = Entry.Key.Get())
		{
			Ground->SetPhysMaterialOverride(Entry.Value.Get());
		}
	}
	OriginalGroundMaterials.Reset();
	if (Robot)
	{
		Robot->DestroySlots();
		Robot.Reset();
	}
	if (Environment)
	{
		Environment->DestroySlots();
		Environment.Reset();
	}
	Slots.Reset();
	CachedAllSlotIds.Reset();
	Episodes.Reset();
	ResetBindings.Reset();
	TerrainConfig = FUERLTerrainConfig();
	ActiveTerrainLevels.Reset();
	LevelCount = 0;
	bAuthoredAtlas = false;
	bAllowSharedStatic = false;
	TerrainLevelEventPending.Reset();
	CollisionPlan.Reset();
	bCreated = false;
}

bool FUERLEnvironmentPool::ApplyCommands(const FUERLNamedActionReader& Reader, FString& OutError)
{
	if (!bCreated || !Robot || Reader.NumRows() != Slots.Num())
	{
		OutError = TEXT("cannot apply commands before the Environment Pool is ready");
		return false;
	}

	return Robot->ApplyCommands(Reader, OutError);
}

bool FUERLEnvironmentPool::RequiresCommandsEveryPhysicsFrame() const
{
	return Robot->RequiresCommandsEveryPhysicsFrame();
}

void FUERLEnvironmentPool::SamplePhysicsContacts(double SolverStepSeconds)
{
	Robot->SamplePhysicsContacts(SolverStepSeconds);
}

bool FUERLEnvironmentPool::ApplyEvent(FUERLEventBatch& Event, FString& OutError)
{
	if (!bCreated || !Environment || !Robot)
	{
		OutError = TEXT("cannot apply an event before the Environment Pool is ready");
		return false;
	}
	if (Event.SlotIds.Num() != Event.Values.Num() || Event.SlotIds.IsEmpty())
	{
		OutError = TEXT("event Slot/value rows must be non-empty and aligned");
		return false;
	}
	TSet<int32> Seen;
	for (const int32 SlotId : Event.SlotIds)
	{
		if (!Slots.IsValidIndex(SlotId) || Seen.Contains(SlotId))
		{
			OutError = FString::Printf(TEXT("invalid or duplicate event Slot %d"), SlotId);
			return false;
		}
		Seen.Add(SlotId);
	}
	for (const FVector& Value : Event.Values)
	{
		if (Value.ContainsNaN())
		{
			OutError = TEXT("event values must be finite");
			return false;
		}
	}

	switch (Event.Kind)
	{
	case EUERLEventKind::GroundFriction:
	{
		TArray<UPrimitiveComponent*> Grounds;
		for (int32 Row = 0; Row < Event.SlotIds.Num(); ++Row)
		{
			const FVector& Value = Event.Values[Row];
			if (Value.X < 0.0 || Value.Y < 0.0 || Value.Z != 0.0)
			{
				OutError = TEXT("ground friction requires non-negative static/dynamic values");
				return false;
			}
			bool bHasGround = false;
			for (const TWeakObjectPtr<UPrimitiveComponent>& Ground : Slots[Event.SlotIds[Row]].GroundComponents)
			{
				UPrimitiveComponent* Component = Ground.Get();
				if (Component && Component->IsRegistered())
				{
					Grounds.AddUnique(Component);
					bHasGround = true;
				}
			}
			if (!bHasGround)
			{
				OutError = FString::Printf(
					TEXT("ground friction Slot %d has no registered ground component"), Event.SlotIds[Row]);
				return false;
			}
		}
		if (!Robot->ApplyEvent(Event, OutError))
		{
			return false;
		}
		for (UPrimitiveComponent* Ground : Grounds)
		{
			const TWeakObjectPtr<UPrimitiveComponent> GroundKey(Ground);
			if (!OriginalGroundMaterials.Contains(GroundKey))
			{
				OriginalGroundMaterials.Add(
					GroundKey, TStrongObjectPtr<UPhysicalMaterial>(Ground->GetPhysicsMaterialOverride()));
			}
			NeutralizeGroundFriction(*Ground);
		}
		return true;
	}
	case EUERLEventKind::TerrainTierParams:
	{
		if (TerrainConfig.NumLevels < 1)
		{
			OutError = TEXT("terrain tier parameters require procedural terrain");
			return false;
		}
		TArray<uint16> AppliedLevels;
		AppliedLevels.Reserve(Event.SlotIds.Num());
		for (int32 Row = 0; Row < Event.SlotIds.Num(); ++Row)
		{
			const float RoughnessScale = static_cast<float>(Event.Values[Row].X);
			if (RoughnessScale < 0.0f || RoughnessScale > 1.0f
				|| Event.Values[Row].Y != 0.0 || Event.Values[Row].Z != 0.0)
			{
				OutError = TEXT("terrain roughness scale must be normalized to [0, 1]");
				return false;
			}
			const int32 Level = FMath::Clamp(
				FMath::RoundToInt(RoughnessScale * static_cast<float>(TerrainConfig.NumLevels - 1)),
				0, TerrainConfig.NumLevels - 1);
			ActiveTerrainLevels[Event.SlotIds[Row]] = static_cast<uint16>(Level);
			TerrainLevelEventPending[Event.SlotIds[Row]] = true;
			AppliedLevels.Add(static_cast<uint16>(Level));
		}
		Event.AppliedTerrainLevels = MoveTemp(AppliedLevels);
		return true;
	}
	case EUERLEventKind::RootPush:
		return Robot->ApplyEvent(Event, OutError);
	default:
		OutError = TEXT("unknown event kind");
		return false;
	}
}

bool FUERLEnvironmentPool::BuildResetBatch(
	const TArray<int32>& SlotIds,
	const TArray<uint16>& TerrainLevels,
	const TArray<float>& ResetValues,
	bool bApplyRobotOverrides,
	FUERLResetBatch& OutReset,
	FString& OutError) const
{
	if (LevelCount > 0 && !TerrainLevels.IsEmpty() && TerrainLevels.Num() != Slots.Num())
	{
		OutError = TEXT("terrain level batch must contain one value per Slot");
		return false;
	}
	if (bApplyRobotOverrides && ResetValues.Num() != Slots.Num() * ResetBindings.Num())
	{
		OutError = TEXT("Robot reset value batch must contain one fixed vector per Slot");
		return false;
	}
	if (!bApplyRobotOverrides && !ResetValues.IsEmpty())
	{
		OutError = TEXT("initial Slot placement does not accept Robot reset overrides");
		return false;
	}
	OutReset.Rows.Reset();
	TSet<int32> Seen;
	for (int32 SlotId : SlotIds)
	{
		if (!Slots.IsValidIndex(SlotId) || Seen.Contains(SlotId))
		{
			OutError = FString::Printf(TEXT("invalid or duplicate reset Slot %d"), SlotId);
			return false;
		}
		Seen.Add(SlotId);
		FUERLResetRow& Row = OutReset.Rows.AddDefaulted_GetRef();
		Row.SlotId = SlotId;
		if (bApplyRobotOverrides)
		{
			Row.Values.SetNumUninitialized(ResetBindings.Num());
		}
		if (LevelCount > 0)
		{
			Row.TerrainLevel = TerrainLevelEventPending.IsValidIndex(SlotId)
				&& TerrainLevelEventPending[SlotId]
				? ActiveTerrainLevels[SlotId]
				: TerrainLevels.IsEmpty()
				? ActiveTerrainLevels[SlotId]
				: TerrainLevels[SlotId];
			if (Row.TerrainLevel >= LevelCount)
			{
				OutError = FString::Printf(TEXT("terrain level %d is out of range for Slot %d"), Row.TerrainLevel, SlotId);
				return false;
			}
			Row.bHasGroundRotation = bAuthoredAtlas;
			Row.GroundRotation = FQuat::Identity;
			if (!Environment->ResolveGroundFrame(
				SlotId,
				Row.TerrainLevel,
				Row.Origin,
				Row.GroundHeight,
				Row.GroundNormal,
				OutError))
			{
				return false;
			}
		}
		else
		{
			Row.Origin = Slots[SlotId].Origin;
			Row.GroundHeight = Slots[SlotId].GroundHeight;
			Row.GroundNormal = Slots[SlotId].GroundNormal;
		}
		for (int32 BindingIndex = 0; bApplyRobotOverrides && BindingIndex < ResetBindings.Num(); ++BindingIndex)
		{
			const float Value = ResetValues[SlotId * ResetBindings.Num() + BindingIndex];
			if (!FMath::IsFinite(Value))
			{
				OutError = FString::Printf(TEXT("Robot reset value '%s' must be finite"), *ResetBindings[BindingIndex].Name.ToString());
				return false;
			}
			Row.Values[BindingIndex] = Value;
		}
	}
	return true;
}

bool FUERLEnvironmentPool::InitializeSlots(
	const TArray<uint16>& TerrainLevels, FString& OutError, TConstArrayView<float> InitialValues)
{
	if (!bAuthoredAtlas)
	{
		return ApplyResetSlots(AllSlotIds(), TerrainLevels, {}, false, false, OutError);
	}
	if (InitialValues.Num() != ResetBindings.Num() || InitialValues.IsEmpty())
	{
		OutError = TEXT("authored atlas requires one nominal Robot reset vector");
		return false;
	}
	TArray<float> Values;
	Values.Reserve(Slots.Num() * InitialValues.Num());
	for (int32 Index = 0; Index < Slots.Num(); ++Index)
	{
		Values.Append(InitialValues.GetData(), InitialValues.Num());
	}
	return ApplyResetSlots(AllSlotIds(), {}, Values, true, false, OutError);
}

TArray<float> FUERLEnvironmentPool::AtlasPlacements() const
{
	TArray<float> Result;
	if (bAuthoredAtlas)
	{
		Result.Reserve(Slots.Num() * 5);
		for (const FUERLSlotContext& Slot : Slots)
		{
			Result.Add(static_cast<float>(ActiveTerrainLevels[Slot.SlotId]));
			Result.Add(static_cast<float>(Slot.AtlasColumn));
			Result.Add(static_cast<float>(Slot.Origin.X));
			Result.Add(static_cast<float>(Slot.Origin.Y));
			Result.Add(static_cast<float>(Slot.GroundHeight));
		}
	}
	return Result;
}

bool FUERLEnvironmentPool::ResetSlots(
	const TArray<int32>& SlotIds,
	const TArray<uint16>& TerrainLevels,
	const TArray<float>& ResetValues,
	FString& OutError)
{
	return ApplyResetSlots(SlotIds, TerrainLevels, ResetValues, true, true, OutError);
}

bool FUERLEnvironmentPool::ApplyResetSlots(
	const TArray<int32>& SlotIds,
	const TArray<uint16>& TerrainLevels,
	const TArray<float>& ResetValues,
	bool bApplyRobotOverrides,
	bool bAdvanceEpisode,
	FString& OutError)
{
	if (!bCreated || !Environment || !Robot)
	{
		OutError = TEXT("cannot Reset before the Environment Pool is ready");
		return false;
	}
	for (int32 SlotId : SlotIds)
	{
		if (!Episodes.IsValidIndex(SlotId))
		{
			OutError = FString::Printf(TEXT("invalid reset Slot %d"), SlotId);
			return false;
		}
	}
	if (LevelCount > 0 && !TerrainLevels.IsEmpty())
	{
		if (TerrainLevels.Num() != Slots.Num())
		{
			OutError = TEXT("terrain level batch must contain one value per Slot");
			return false;
		}
		for (uint16 TerrainLevel : TerrainLevels)
		{
			if (TerrainLevel >= LevelCount)
			{
				OutError = FString::Printf(TEXT("terrain level %d is out of range"), TerrainLevel);
				return false;
			}
		}
	}
	FUERLResetBatch Reset;
	if (!BuildResetBatch(
		SlotIds, TerrainLevels, ResetValues, bApplyRobotOverrides, Reset, OutError))
	{
		return false;
	}
	if (bAuthoredAtlas && !bAllowSharedStatic)
	{
		// Validate the final occupancy, not intermediate row order: swaps are legal.
		TArray<uint16> NextLevels = ActiveTerrainLevels;
		for (const FUERLResetRow& Row : Reset.Rows)
		{
			NextLevels[Row.SlotId] = Row.TerrainLevel;
		}
		TSet<FIntPoint> Occupied;
		for (const FUERLSlotContext& Slot : Slots)
		{
			const FIntPoint Tile(Slot.AtlasColumn, NextLevels[Slot.SlotId]);
			if (Occupied.Contains(Tile))
			{
				OutError = FString::Printf(TEXT("duplicate atlas tile at Slot %d"), Slot.SlotId);
				return false;
			}
			Occupied.Add(Tile);
		}
	}
	if (!Environment->ResetSlots(Reset, OutError))
	{
		return false;
	}
	if (!Robot->ResetSlots(Reset, OutError))
	{
		return false;
	}
	if (HostInputs.IsActive() && !HostInputs.Reset(SlotIds, OutError)) { return false; }
	if (bAdvanceEpisode)
	{
		for (int32 SlotId : SlotIds)
		{
			++Episodes[SlotId];
		}
	}
	for (const FUERLResetRow& Row : Reset.Rows)
	{
		Slots[Row.SlotId].Origin = Row.Origin;
		Slots[Row.SlotId].GroundHeight = Row.GroundHeight;
		Slots[Row.SlotId].GroundNormal = Row.GroundNormal;
		if (LevelCount > 0)
		{
			ActiveTerrainLevels[Row.SlotId] = Row.TerrainLevel;
			TerrainLevelEventPending[Row.SlotId] = false;
		}
	}
	return true;
}

bool FUERLEnvironmentPool::CollectState(
	const TArray<int32>& SlotIds,
	FUERLNamedStateWriter& Writer,
	FString& OutError)
{
	if (HostInputs.IsActive())
	{
		FUERLSolverClockSnapshot Clock;
		if (!InputWorld.IsValid() || !ReadUERLSolverClock(*InputWorld, Clock, OutError)) { return false; }
		const int32 Width = SourceBinding.StateWidth();
		if (Width > 0)
		{
			FUERLNamedStateWriter SourceWriter(SourceBinding, {SourceValues.GetData(), Slots.Num(), Width});
			SourceWriter.FillRows(SlotIds, std::numeric_limits<float>::quiet_NaN());
			Environment->CollectState(SlotIds, SourceWriter);
			if (!Robot->TryCollectState(SlotIds, SourceWriter, OutError)) { return false; }
		}
		else if (Robot && !Robot->RefreshPhysicsState(SlotIds, OutError))
		{
			return false;
		}
		for (int32 SlotId : SlotIds)
		{
			TArray<float> Values;
			const auto Source = MakeArrayView(SourceValues).Slice(SlotId * Width, Width);
			if (!HostInputs.Publish(SlotId, Clock.Frame, Clock.SolverTime, Source, Values, OutError))
			{
				Writer.FillRows({SlotId}, std::numeric_limits<float>::quiet_NaN());
				continue;
			}
			int32 Offset = 0;
			for (const auto& Field : OutputFields)
			{ Writer.WriteVector(SlotId, Field.Name, MakeArrayView(Values).Slice(Offset, Field.Width)); Offset += Field.Width; }
		}
		OutError.Reset(); return true;
	}
	if (Environment) { Environment->CollectState(SlotIds, Writer); }
	if (Robot && !Robot->TryCollectState(SlotIds, Writer, OutError))
	{
		return false;
	}
	OutError.Reset();
	return true;
}

void FUERLEnvironmentPool::ValidateSlots(
	const TArray<int32>& SlotIds,
	TArray<EUERLSlotFaultCode>& OutFaults) const
{
	OutFaults.Init(EUERLSlotFaultCode::None, Slots.Num());
	for (int32 SlotId : SlotIds)
	{
		FString Reason;
		EUERLSlotFaultCode Code = Environment
			? Environment->ValidateSlot(SlotId, Reason)
			: EUERLSlotFaultCode::MissingObject;
		if (Code == EUERLSlotFaultCode::None)
		{
			Code = Robot ? Robot->ValidateSlot(SlotId, Reason) : EUERLSlotFaultCode::MissingObject;
		}
		OutFaults[SlotId] = Code;
	}
}

const TArray<int32>& FUERLEnvironmentPool::AllSlotIds() const
{
	return CachedAllSlotIds;
}
