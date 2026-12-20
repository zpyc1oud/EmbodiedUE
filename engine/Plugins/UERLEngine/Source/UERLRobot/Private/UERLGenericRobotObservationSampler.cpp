#include "UERLGenericRobotObservationSampler.h"

#include "UERLBatchBinding.h"
#include "UERLGenericRobotKinematics.h"
#include "UERLInterfaceTypes.h"


namespace
{
	// Authored terrain can have real gaps. Encode them as one metre below the probe.
	constexpr float AtlasMissDepthM = 1.0f;
	constexpr double DeploymentProbeStartHeightM = 1.0;
	constexpr double TrainingClearanceStartHeightM = 2.0;
	constexpr double ClearanceEndDepthM = 20.0;
	constexpr double TrainingScanStartHeightM = 100.0;
	constexpr double ScanEndDepthM = 100.0;
	constexpr double ScanForwardStartM = -1.0;
	constexpr double ScanForwardStepM = 0.5;
	constexpr double ScanLateralStartM = -0.6;
	constexpr double ScanLateralStepM = 0.3;

	FORCEINLINE float ResolveObservationContactSupport(
		const FUERLRobotObservationSlotView& Slot,
		const FUERLRobotTopology& Topology,
		int32 BodyIndex)
	{
		if (Slot.PhysicsContacts && Slot.SlotIndex != INDEX_NONE
			&& Slot.PhysicsContacts->BodiesPerSlot == Topology.BodyNames.Num())
		{
			return Slot.PhysicsContacts->bGroundSupported[
				Slot.PhysicsContacts->BodyOffset(Slot.SlotIndex, BodyIndex)] ? 1.0f : 0.0f;
		}
		return 0.0f;
	}

	FORCEINLINE float ResolveObservationContactForce(
		const FUERLRobotObservationSlotView& Slot,
		const FUERLRobotTopology& Topology,
		int32 BodyIndex)
	{
		if (Slot.PhysicsContacts && Slot.SlotIndex != INDEX_NONE
			&& Slot.PhysicsContacts->BodiesPerSlot == Topology.BodyNames.Num())
		{
			return static_cast<float>(Slot.PhysicsContacts->NetForceNewtons[
				Slot.PhysicsContacts->BodyOffset(Slot.SlotIndex, BodyIndex)].Size());
		}
		return 0.0f;
	}

	bool ResolveGroundClearanceMeters(
		const FUERLRobotObservationSlotView& Slot,
		const FUERLPhysicsState& State,
		int32 SIdx,
		int32 BodyIndex,
		float& OutValue,
		FString& OutError)
	{
		if (!Slot.GroundClearanceWorldHits || !Slot.GroundClearanceHitValid
			|| !Slot.GroundClearanceHitValid->IsValidIndex(BodyIndex)
			|| !Slot.GroundClearanceWorldHits->IsValidIndex(BodyIndex))
		{
			OutError = TEXT("generic Robot ground-clearance cache is missing");
			return false;
		}
		if ((*Slot.GroundClearanceHitValid)[BodyIndex] == 0)
		{
			if (Slot.bAtlas)
			{
				OutValue = AtlasMissDepthM;
				return true;
			}
			OutError = FString::Printf(
				TEXT("generic Robot ground-clearance query has no initial hit for body %d"), BodyIndex);
			return false;
		}
		const double BodyZMeters = State.BodyPosMeters[State.BodyOffset(SIdx, BodyIndex)].Z;
		const double HitZMeters = (*Slot.GroundClearanceWorldHits)[BodyIndex].Z * UERLPhysicsUnits::CmToMeters;
		OutValue = static_cast<float>(BodyZMeters - HitZMeters);
		return true;
	}

	bool ResolveTerrainHeightScanMeters(
		const FUERLRobotObservationSlotView& Slot,
		const FUERLRobotTopology& Topology,
		const FUERLPhysicsState& State,
		int32 SIdx,
		int32 BodyIndex,
		FString& OutError)
	{
		if (BodyIndex != Topology.RootBodyIndex)
		{
			OutError = TEXT("generic Robot terrain scan must be bound to the root body");
			return false;
		}
		if (!Slot.TerrainHeightValues || !Slot.TerrainHeightWorldHits || !Slot.TerrainHeightHitValid
			|| Slot.TerrainHeightWorldHits->Num() != UERLTerrainHeightScanWidth
			|| Slot.TerrainHeightHitValid->Num() != UERLTerrainHeightScanWidth)
		{
			OutError = TEXT("generic Robot terrain-height cache is missing");
			return false;
		}
		const double RootZMeters = State.BodyPosMeters[State.BodyOffset(SIdx, Topology.RootBodyIndex)].Z;
		Slot.TerrainHeightValues->SetNumUninitialized(UERLTerrainHeightScanWidth);
		for (int32 Index = 0; Index < UERLTerrainHeightScanWidth; ++Index)
		{
			if ((*Slot.TerrainHeightHitValid)[Index] == 0)
			{
				if (Slot.bAtlas)
				{
					(*Slot.TerrainHeightValues)[Index] = -AtlasMissDepthM;
					continue;
				}
				OutError = FString::Printf(
					TEXT("generic Robot terrain-height query has no initial hit at scan index %d"), Index);
				return false;
			}
			const double HitZMeters = (*Slot.TerrainHeightWorldHits)[Index].Z * UERLPhysicsUnits::CmToMeters;
			(*Slot.TerrainHeightValues)[Index] = static_cast<float>(HitZMeters - RootZMeters);
		}
		return true;
	}

	bool WriteObservationEntryFromBackend(
		int32 SlotId,
		const FUERLRobotObservationSlotView& Slot,
		const FUERLRobotTopology& Topology,
		const FUERLRobotObservationPlanEntry& Entry,
		const FUERLBatchFieldBinding* Binding,
		const FVector& OriginMeters,
		const FQuat& InvObservationRotation,
		FUERLNamedStateWriter& Writer,
		FString& OutError)
	{
		auto WriteScalarValue = [&](float Value) -> bool
		{
			return Binding
				? Writer.WriteScalar(SlotId, *Binding, Value)
				: Writer.WriteScalar(SlotId, Entry.FieldName, Value);
		};
		auto WriteVectorValue = [&](TConstArrayView<float> Values) -> bool
		{
			return Binding
				? Writer.WriteVector(SlotId, *Binding, Values)
				: Writer.WriteVector(SlotId, Entry.FieldName, Values);
		};

		const FUERLPhysicsState& State = *Slot.PhysicsState;
		const int32 SIdx = Slot.SlotIndex;

		switch (Entry.Type)
		{
		case EUERLObservationType::BodyPose:
			{
				const int32 Offset = State.BodyOffset(SIdx, Entry.BodyIndex);
				const FVector LocalPosMeters = InvObservationRotation.RotateVector(
					State.BodyPosMeters[Offset] - OriginMeters);
				const FQuat LocalRot = (InvObservationRotation * State.BodyRot[Offset]).GetNormalized();
				const float Values[] = {
					static_cast<float>(LocalPosMeters.X),
					static_cast<float>(LocalPosMeters.Y),
					static_cast<float>(LocalPosMeters.Z),
					static_cast<float>(LocalRot.X),
					static_cast<float>(LocalRot.Y),
					static_cast<float>(LocalRot.Z),
					static_cast<float>(LocalRot.W),
				};
				checkf(WriteVectorValue(TConstArrayView<float>(Values, UE_ARRAY_COUNT(Values))),
					TEXT("generic Robot failed to write State field '%s'"), *Entry.FieldName.ToString());
			}
			break;
		case EUERLObservationType::BodyLinearVelocity:
			{
				const FVector Velocity = InvObservationRotation.RotateVector(
					State.BodyLinVelMeters[State.BodyOffset(SIdx, Entry.BodyIndex)]);
				const float Values[] = {
					static_cast<float>(Velocity.X), static_cast<float>(Velocity.Y), static_cast<float>(Velocity.Z) };
				checkf(WriteVectorValue(TConstArrayView<float>(Values, UE_ARRAY_COUNT(Values))),
					TEXT("generic Robot failed to write State field '%s'"), *Entry.FieldName.ToString());
			}
			break;
		case EUERLObservationType::BodyAngularVelocity:
			{
				const FVector Velocity = InvObservationRotation.RotateVector(
					State.BodyAngVelRad[State.BodyOffset(SIdx, Entry.BodyIndex)]);
				const float Values[] = {
					static_cast<float>(Velocity.X), static_cast<float>(Velocity.Y), static_cast<float>(Velocity.Z) };
				checkf(WriteVectorValue(TConstArrayView<float>(Values, UE_ARRAY_COUNT(Values))),
					TEXT("generic Robot failed to write State field '%s'"), *Entry.FieldName.ToString());
			}
			break;
		case EUERLObservationType::JointPosition:
			checkf(WriteScalarValue(State.JointPos[State.JointOffset(SIdx, Entry.JointIndex)]),
				TEXT("generic Robot failed to write State field '%s'"), *Entry.FieldName.ToString());
			break;
		case EUERLObservationType::JointVelocity:
			checkf(WriteScalarValue(State.JointVel[State.JointOffset(SIdx, Entry.JointIndex)]),
				TEXT("generic Robot failed to write State field '%s'"), *Entry.FieldName.ToString());
			break;
		case EUERLObservationType::GroundClearance:
			{
				float Value = 0.0f;
				if (!ResolveGroundClearanceMeters(Slot, State, SIdx, Entry.BodyIndex, Value, OutError))
				{
					return false;
				}
				checkf(WriteScalarValue(Value),
					TEXT("generic Robot failed to write State field '%s'"), *Entry.FieldName.ToString());
			}
			break;
		case EUERLObservationType::TerrainHeight:
			{
				if (!ResolveTerrainHeightScanMeters(Slot, Topology, State, SIdx, Entry.BodyIndex, OutError))
				{
					return false;
				}
				checkf(WriteVectorValue(*Slot.TerrainHeightValues),
					TEXT("generic Robot failed to write State field '%s'"), *Entry.FieldName.ToString());
			}
			break;
		case EUERLObservationType::Contact:
			checkf(WriteScalarValue(ResolveObservationContactSupport(Slot, Topology, Entry.BodyIndex)),
				TEXT("generic Robot failed to write State field '%s'"), *Entry.FieldName.ToString());
			break;
		case EUERLObservationType::ContactForce:
			checkf(WriteScalarValue(ResolveObservationContactForce(Slot, Topology, Entry.BodyIndex)),
				TEXT("generic Robot failed to write State field '%s'"), *Entry.FieldName.ToString());
			break;
		default:
			checkNoEntry();
			break;
		}
		return true;
	}
}

FTransform ObserveGenericRobotBodyWorldTransform(
	const FUERLRobotObservationSlotView& Slot,
	const FUERLRobotTopology& Topology,
	int32 BodyIndex)
{
	checkf(Slot.Component, TEXT("generic Robot ground query has no component"));
	checkf(Topology.BodyNames.IsValidIndex(BodyIndex), TEXT("generic Robot ground query has invalid body index"));
	if (Slot.PhysicsState && Slot.SlotIndex != INDEX_NONE
		&& Slot.PhysicsState->BodiesPerSlot == Topology.BodyNames.Num())
	{
		const int32 Offset = Slot.PhysicsState->BodyOffset(Slot.SlotIndex, BodyIndex);
		if (Slot.PhysicsState->BodyPosMeters.IsValidIndex(Offset)
			&& Slot.PhysicsState->BodyRot.IsValidIndex(Offset))
		{
			return FTransform(
				Slot.PhysicsState->BodyRot[Offset],
				Slot.PhysicsState->BodyPosMeters[Offset] * UERLPhysicsUnits::MetersToCm);
		}
	}
	checkf(false, TEXT("generic Robot body transform query requires populated FUERLPhysicsState"));
	return FTransform::Identity;
}

bool BuildGenericRobotTerrainQueryBatch(
	TConstArrayView<int32> SlotIds,
	TConstArrayView<FUERLRobotObservationSlotView> SlotViews,
	const FUERLRobotTopology& Topology,
	TConstArrayView<FUERLRobotObservationPlanEntry> Plan,
	FUERLTerrainQueryBatchRequest& OutRequest,
	TArray<FUERLSlotTerrainRaySlice>& OutSlices)
{
	OutRequest.SlotIndices.Reset();
	OutRequest.RaysPerSlot.Reset();
	OutRequest.ProbeStartsMeters.Reset();
	OutRequest.ProbeEndsMeters.Reset();
	OutSlices.Reset();

	int32 RaysPerSlotCount = 0;
	for (const FUERLRobotObservationPlanEntry& Entry : Plan)
	{
		if (Entry.Type == EUERLObservationType::GroundClearance)
		{
			RaysPerSlotCount += 1;
		}
		else if (Entry.Type == EUERLObservationType::TerrainHeight)
		{
			RaysPerSlotCount += UERLTerrainHeightScanWidth;
		}
	}
	if (RaysPerSlotCount == 0 || SlotIds.IsEmpty())
	{
		return false;
	}

	OutRequest.SlotIndices.Reserve(SlotIds.Num());
	OutRequest.RaysPerSlot.Reserve(SlotIds.Num());
	OutRequest.ProbeStartsMeters.Reserve(SlotIds.Num() * RaysPerSlotCount);
	OutRequest.ProbeEndsMeters.Reserve(SlotIds.Num() * RaysPerSlotCount);
	OutSlices.Reserve(SlotIds.Num());

	const FVector WorldUp = FVector::UpVector;
	for (int32 Idx = 0; Idx < SlotIds.Num(); ++Idx)
	{
		const int32 SlotId = SlotIds[Idx];
		const FUERLRobotObservationSlotView& Slot = SlotViews[Idx];
		checkf(Slot.PhysicsState && Slot.SlotIndex != INDEX_NONE,
			TEXT("terrain query batch requires populated FUERLPhysicsState"));
		const FUERLPhysicsState& State = *Slot.PhysicsState;
		const int32 SIdx = Slot.SlotIndex;
		const bool bDeployment = Slot.TerrainQueryPurpose == EUERLTerrainQueryPurpose::DeploymentWorldStatic;

		const int32 RayStart = OutRequest.ProbeStartsMeters.Num();
		for (const FUERLRobotObservationPlanEntry& Entry : Plan)
		{
			if (Entry.Type == EUERLObservationType::GroundClearance)
			{
				const FVector BodyPosM = State.BodyPosMeters[State.BodyOffset(SIdx, Entry.BodyIndex)];
				const double StartH = bDeployment ? DeploymentProbeStartHeightM : TrainingClearanceStartHeightM;
				OutRequest.ProbeStartsMeters.Add(BodyPosM + WorldUp * StartH);
				OutRequest.ProbeEndsMeters.Add(BodyPosM - WorldUp * ClearanceEndDepthM);
			}
			else if (Entry.Type == EUERLObservationType::TerrainHeight)
			{
				const int32 RootOffset = State.BodyOffset(SIdx, Topology.RootBodyIndex);
				const FVector RootPosM = State.BodyPosMeters[RootOffset];
				const FQuat RootRot = State.BodyRot[RootOffset];
				FVector Forward = RootRot.GetForwardVector();
				Forward = (Forward - WorldUp * FVector::DotProduct(Forward, WorldUp)).GetSafeNormal();
				if (Forward.IsNearlyZero())
				{
					Forward = FVector::ForwardVector;
				}
				const FVector Right = FVector::CrossProduct(WorldUp, Forward).GetSafeNormal();
				const double StartH = bDeployment ? DeploymentProbeStartHeightM : TrainingScanStartHeightM;
				for (int32 FIdx = 0; FIdx < UERLTerrainHeightScanForwardCount; ++FIdx)
				{
					for (int32 LIdx = 0; LIdx < UERLTerrainHeightScanLateralCount; ++LIdx)
					{
						const double FwdM = ScanForwardStartM + static_cast<double>(FIdx) * ScanForwardStepM;
						const double LatM = ScanLateralStartM + static_cast<double>(LIdx) * ScanLateralStepM;
						const FVector ProbeM = RootPosM + Forward * FwdM + Right * LatM;
						OutRequest.ProbeStartsMeters.Add(ProbeM + WorldUp * StartH);
						OutRequest.ProbeEndsMeters.Add(ProbeM - WorldUp * ScanEndDepthM);
					}
				}
			}
		}
		const int32 RayCount = OutRequest.ProbeStartsMeters.Num() - RayStart;
		OutRequest.SlotIndices.Add(SlotId);
		OutRequest.RaysPerSlot.Add(RayCount);
		OutSlices.Add({ SlotId, RayStart, RayCount });
	}
	return true;
}

void ApplyGenericRobotTerrainQueryBatchResult(
	TConstArrayView<FUERLRobotObservationSlotView> SlotViews,
	const FUERLRobotTopology& Topology,
	TConstArrayView<FUERLRobotObservationPlanEntry> Plan,
	TConstArrayView<FUERLSlotTerrainRaySlice> Slices,
	const FUERLTerrainQueryBatchResult& Result)
{
	for (int32 SliceIdx = 0; SliceIdx < Slices.Num(); ++SliceIdx)
	{
		const FUERLRobotObservationSlotView& Slot = SlotViews[SliceIdx];
		if (Slot.bAtlas)
		{
			Slot.GroundClearanceHitValid->Init(0, Topology.BodyNames.Num());
			Slot.TerrainHeightHitValid->Init(0, UERLTerrainHeightScanWidth);
		}
		int32 Cursor = Slices[SliceIdx].RayStart;
		for (const FUERLRobotObservationPlanEntry& Entry : Plan)
		{
			if (Entry.Type == EUERLObservationType::GroundClearance)
			{
				if (Result.HitValid.IsValidIndex(Cursor) && Result.HitValid[Cursor] != 0
					&& Slot.GroundClearanceWorldHits && Slot.GroundClearanceHitValid
					&& Slot.GroundClearanceWorldHits->IsValidIndex(Entry.BodyIndex))
				{
					(*Slot.GroundClearanceWorldHits)[Entry.BodyIndex] = Result.HitPointMeters[Cursor] * UERLPhysicsUnits::MetersToCm;
					(*Slot.GroundClearanceHitValid)[Entry.BodyIndex] = 1;
				}
				++Cursor;
			}
			else if (Entry.Type == EUERLObservationType::TerrainHeight)
			{
				for (int32 ScanIdx = 0; ScanIdx < UERLTerrainHeightScanWidth; ++ScanIdx)
				{
					if (Result.HitValid.IsValidIndex(Cursor) && Result.HitValid[Cursor] != 0
						&& Slot.TerrainHeightWorldHits && Slot.TerrainHeightHitValid
						&& Slot.TerrainHeightWorldHits->IsValidIndex(ScanIdx))
					{
						(*Slot.TerrainHeightWorldHits)[ScanIdx] = Result.HitPointMeters[Cursor] * UERLPhysicsUnits::MetersToCm;
						(*Slot.TerrainHeightHitValid)[ScanIdx] = 1;
					}
					++Cursor;
				}
			}
		}
	}
}

bool WriteGenericRobotObservationFields(
	int32 SlotId,
	const FUERLRobotObservationSlotView& Slot,
	const FUERLRobotTopology& Topology,
	TConstArrayView<FUERLRobotObservationPlanEntry> Plan,
	FUERLNamedStateWriter& Writer,
	FString& OutError,
	TConstArrayView<const FUERLBatchFieldBinding*> PlanBindings)
{
	checkf(Slot.Component, TEXT("generic Robot cannot collect State without a component"));
	checkf(Slot.PhysicsState && Slot.SlotIndex != INDEX_NONE,
		TEXT("generic Robot observation requires populated FUERLPhysicsState from FUERLBoundRobotBatch"));
	OutError.Reset();

	const FVector OriginMeters = Slot.Origin * UERLPhysicsUnits::CmToMeters;
	const FQuat InvObservationRotation = Slot.ObservationRotation.Inverse();

	for (int32 PlanIndex = 0; PlanIndex < Plan.Num(); ++PlanIndex)
	{
		const FUERLBatchFieldBinding* Binding = PlanBindings.IsValidIndex(PlanIndex)
			? PlanBindings[PlanIndex] : nullptr;
		if (!WriteObservationEntryFromBackend(
			SlotId, Slot, Topology, Plan[PlanIndex], Binding, OriginMeters, InvObservationRotation, Writer, OutError))
		{
			return false;
		}
	}
	return true;
}

bool WriteGenericRobotObservationBatch(
	TConstArrayView<int32> SlotIds,
	TConstArrayView<FUERLRobotObservationSlotView> SlotViews,
	const FUERLRobotTopology& Topology,
	TConstArrayView<FUERLRobotObservationPlanEntry> Plan,
	FUERLNamedStateWriter& Writer,
	FString& OutError,
	TConstArrayView<const FUERLBatchFieldBinding*> PlanBindings)
{
	check(SlotIds.Num() == SlotViews.Num());
	for (int32 I = 0; I < SlotIds.Num(); ++I)
	{
		if (!WriteGenericRobotObservationFields(
			SlotIds[I], SlotViews[I], Topology, Plan, Writer, OutError, PlanBindings))
		{
			return false;
		}
	}
	OutError.Reset();
	return true;
}
