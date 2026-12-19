#include "Chaos/UERLGroundQuery.h"

#include "Chaos/UERLChaosSlotRegistry.h"
#include "UERLPhysicsTypes.h"

#include "Chaos/ParticleHandle.h"
#include "Components/PrimitiveComponent.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "Physics/Experimental/PhysInterface_Chaos.h"
#include "Physics/Experimental/PhysScene_Chaos.h"
#include "PhysicsEngine/BodyInstance.h"
#include "PhysicsProxy/SingleParticlePhysicsProxy.h"

namespace
{
	FName ResolveGroundQueryTag(const TCHAR* QueryName)
	{
		static const FName GroundClearanceTag(TEXT("ground-clearance"));
		static const FName TerrainHeightTag(TEXT("terrain-height"));
		if (QueryName && QueryName[0] == TEXT('g') && FCString::Strcmp(QueryName, TEXT("ground-clearance")) == 0)
		{
			return GroundClearanceTag;
		}
		if (QueryName && QueryName[0] == TEXT('t') && FCString::Strcmp(QueryName, TEXT("terrain-height")) == 0)
		{
			return TerrainHeightTag;
		}
		return FName(QueryName);
	}

	void CollectActorGroundComponents(
		AActor* Actor,
		AActor* IgnoredActor,
		ECollisionChannel TargetChannel,
		TArray<UPrimitiveComponent*, TInlineAllocator<8>>& OutComponents)
	{
		if (!Actor || Actor == IgnoredActor || !IsValid(Actor))
		{
			return;
		}
		for (UActorComponent* Component : Actor->GetComponents())
		{
			UPrimitiveComponent* PrimComp = Cast<UPrimitiveComponent>(Component);
			if (PrimComp
				&& PrimComp->IsRegistered()
				&& PrimComp->IsQueryCollisionEnabled()
				&& PrimComp->GetCollisionObjectType() == TargetChannel
				&& PrimComp->GetCollisionResponseToChannel(TargetChannel) == ECR_Block)
			{
				OutComponents.Add(PrimComp);
			}
		}
	}
}

void ResolveUERLPermittedGroundComponents(
	const FUERLGroundQueryContext& Query,
	TArray<UPrimitiveComponent*, TInlineAllocator<8>>& OutComponents)
{
	OutComponents.Reset();
	const bool bSharedWorld = Query.CollisionProfile.Scope() == EUERLEnvironmentCollisionScope::SharedWorld;
	if ((!bSharedWorld && Query.Purpose != EUERLTerrainQueryPurpose::ExplicitBinding)
		|| Query.Purpose == EUERLTerrainQueryPurpose::DeploymentWorldStatic)
	{
		return;
	}
	const ECollisionChannel TargetChannel = bSharedWorld
		? ECC_WorldStatic
		: Query.CollisionProfile.Channel();
	if (!Query.PermittedRawActors.IsEmpty())
	{
		for (AActor* Actor : Query.PermittedRawActors)
		{
			CollectActorGroundComponents(Actor, Query.IgnoredActor, TargetChannel, OutComponents);
		}
		return;
	}
	if (Query.PermittedActors)
	{
		for (const TWeakObjectPtr<AActor>& WeakActor : *Query.PermittedActors)
		{
			CollectActorGroundComponents(WeakActor.Get(), Query.IgnoredActor, TargetChannel, OutComponents);
		}
	}
}

void PrepareUERLPermittedGroundTargets_AssumesLocked(
	TConstArrayView<UPrimitiveComponent*> PermittedComponents,
	FUERLPreparedGroundTargets& OutTargets)
{
	OutTargets.BodyTargets.Reset();
	OutTargets.FallbackComponents.Reset();
	TArray<FPhysicsShapeHandle> Shapes;
	for (UPrimitiveComponent* Comp : PermittedComponents)
	{
		if (!Comp)
		{
			continue;
		}
		if (FBodyInstance* BI = Comp->GetBodyInstance(); BI && BI->IsValidBodyInstance())
		{
			const FBodyInstance* TargetBI = BI->WeldParent ? BI->WeldParent : BI;
			if (const FPhysicsActorHandle RigidBody = TargetBI->GetPhysicsActor())
			{
				Shapes.Reset();
				TargetBI->GetAllShapes_AssumesLocked(Shapes);
				FUERLPreparedGroundBodyTarget& Target = OutTargets.BodyTargets.AddDefaulted_GetRef();
				Target.OwnerActor = Comp->GetOwner();
				Target.WorldBounds = Comp->Bounds.GetBox();
				const auto& ActorAPI = RigidBody->GetGameThreadAPI();
				Target.WorldTM = FTransform(ActorAPI.R(), ActorAPI.X());
				Target.SimpleGeometries.Reserve(Shapes.Num());
				for (const FPhysicsShapeHandle& ShapeRef : Shapes)
				{
					if (!ShapeRef.IsValid() || !TargetBI->IsShapeBoundToBody(ShapeRef))
					{
						continue;
					}
					const Chaos::FPerShapeData* Shape = ShapeRef.Shape;
					if (!Shape || !Shape->GetQueryEnabled())
					{
						continue;
					}
					const Chaos::Filter::FShapeFilterData& ShapeFilter = Shape->GetShapeFilterData();
					if (!ShapeFilter.HasFlag(Chaos::EFilterFlags::SimpleCollision))
					{
						continue;
					}
					if (const Chaos::FImplicitObject* Geom = Shape->GetGeometry())
					{
						Target.SimpleGeometries.Add(Geom);
					}
				}
				continue;
			}
		}
		OutTargets.FallbackComponents.Add(Comp);
	}
}

bool QueryUERLGroundHit_PreparedLocked(
	const FUERLGroundQueryContext& Query,
	const FUERLPreparedGroundTargets& Targets,
	const FVector& Start,
	const FVector& End,
	const TCHAR* QueryName,
	FVector& OutImpactPoint,
	FString& OutError)
{
	const FVector Delta = End - Start;
	const double DeltaMag = Delta.Size();
	if (DeltaMag <= UE_KINDA_SMALL_NUMBER)
	{
		OutError = FString::Printf(
			TEXT("generic Robot %s query found no permitted WorldStatic ground"), QueryName);
		return false;
	}
	const FVector WorldDir = Delta / DeltaMag;
	const FBox RayBounds = FBox(FVector::Min(Start, End), FVector::Max(Start, End)).ExpandBy(FVector(1.0, 1.0, 1.0));
	double BestDistance = TNumericLimits<double>::Max();
	FVector BestImpactPoint = FVector::ZeroVector;
	bool bFound = false;

	for (const FUERLPreparedGroundBodyTarget& Target : Targets.BodyTargets)
	{
		if (Target.OwnerActor == Query.IgnoredActor || Target.SimpleGeometries.IsEmpty())
		{
			continue;
		}
		if (Target.WorldBounds.IsValid
			&& !Target.WorldBounds.GetExtent().IsNearlyZero()
			&& !Target.WorldBounds.Intersect(RayBounds))
		{
			continue;
		}
		const FVector LocalStart = Target.WorldTM.InverseTransformPositionNoScale(Start);
		const FVector LocalDir = Target.WorldTM.InverseTransformVectorNoScale(WorldDir);
		for (const Chaos::FImplicitObject* Geom : Target.SimpleGeometries)
		{
			Chaos::FReal Distance = 0.0;
			Chaos::FVec3 LocalPosition = Chaos::FVec3::ZeroVector;
			Chaos::FVec3 LocalNormal = Chaos::FVec3::ZeroVector;
			int32 FaceIndex = INDEX_NONE;
			if (Geom->Raycast(LocalStart, LocalDir, DeltaMag, 0, Distance, LocalPosition, LocalNormal, FaceIndex)
				&& Distance < BestDistance)
			{
				BestDistance = Distance;
				BestImpactPoint = Target.WorldTM.TransformPositionNoScale(LocalPosition);
				bFound = true;
			}
		}
	}

	if (!Targets.FallbackComponents.IsEmpty())
	{
		FCollisionQueryParams QueryParams(FCollisionQueryParams::DefaultQueryParam);
		QueryParams.TraceTag = ResolveGroundQueryTag(QueryName);
		QueryParams.bTraceComplex = false;
		QueryParams.AddIgnoredActor(Query.IgnoredActor);
		FHitResult CandidateHit;
		for (UPrimitiveComponent* Comp : Targets.FallbackComponents)
		{
			if (!Comp || Comp->GetOwner() == Query.IgnoredActor)
			{
				continue;
			}
			CandidateHit.Reset();
			if (Comp->LineTraceComponent(CandidateHit, Start, End, QueryParams)
				&& CandidateHit.Distance < BestDistance)
			{
				BestDistance = CandidateHit.Distance;
				BestImpactPoint = CandidateHit.ImpactPoint;
				bFound = true;
			}
		}
	}

	if (!bFound)
	{
		OutError = FString::Printf(
			TEXT("generic Robot %s query found no permitted WorldStatic ground"), QueryName);
		return false;
	}
	OutImpactPoint = BestImpactPoint;
	return true;
}

bool QueryUERLGroundHit(
	const FUERLGroundQueryContext& Query,
	UWorld& World,
	const FVector& Start,
	const FVector& End,
	const TCHAR* QueryName,
	FHitResult& OutHit,
	FString& OutError)
{
	const bool bSharedWorld = Query.CollisionProfile.Scope() == EUERLEnvironmentCollisionScope::SharedWorld;
	const bool bDeploymentWorldStatic =
		Query.Purpose == EUERLTerrainQueryPurpose::DeploymentWorldStatic;
	FCollisionQueryParams QueryParams(FCollisionQueryParams::DefaultQueryParam);
	QueryParams.TraceTag = ResolveGroundQueryTag(QueryName);
	QueryParams.bTraceComplex = false;
	QueryParams.AddIgnoredActor(Query.IgnoredActor);
	if (!bSharedWorld && Query.Purpose != EUERLTerrainQueryPurpose::ExplicitBinding)
	{
		if (!World.LineTraceSingleByChannel(
			OutHit, Start, End, Query.CollisionProfile.Channel(), QueryParams))
		{
			OutError = FString::Printf(
				TEXT("generic Robot %s query found no Slot-isolated ground"), QueryName);
			return false;
		}
		return true;
	}
	const bool bHasPermittedComponents = !Query.PermittedComponents.IsEmpty();
	const bool bHasPermittedRaw = !Query.PermittedRawActors.IsEmpty();
	const bool bHasPermittedWeak = Query.PermittedActors && !Query.PermittedActors->IsEmpty();
	if (!bDeploymentWorldStatic && !bHasPermittedComponents && !bHasPermittedRaw && !bHasPermittedWeak)
	{
		OutError = FString::Printf(
			TEXT("generic Robot %s query has no training terrain owner"), QueryName);
		return false;
	}

	if (!bDeploymentWorldStatic)
	{
		TArray<UPrimitiveComponent*, TInlineAllocator<8>> LocalComponents;
		TConstArrayView<UPrimitiveComponent*> Components = Query.PermittedComponents;
		if (Components.IsEmpty())
		{
			ResolveUERLPermittedGroundComponents(Query, LocalComponents);
			Components = LocalComponents;
		}

		bool bFound = false;
		float BestTime = TNumericLimits<float>::Max();
		FHitResult BestHit;
		FHitResult CandidateHit;
		const FBox RayBounds = FBox(FVector::Min(Start, End), FVector::Max(Start, End)).ExpandBy(FVector(1.0, 1.0, 1.0));
		for (UPrimitiveComponent* Comp : Components)
		{
			if (!Comp || Comp->GetOwner() == Query.IgnoredActor)
			{
				continue;
			}
			const FBox CompBox = Comp->Bounds.GetBox();
			if (CompBox.IsValid && !CompBox.GetExtent().IsNearlyZero() && !CompBox.Intersect(RayBounds))
			{
				continue;
			}
			CandidateHit.Reset();
			if (Comp->LineTraceComponent(CandidateHit, Start, End, QueryParams)
				&& CandidateHit.Time < BestTime)
			{
				BestTime = CandidateHit.Time;
				BestHit = CandidateHit;
				BestHit.bBlockingHit = true;
				bFound = true;
			}
		}
		if (!bFound)
		{
			OutError = FString::Printf(
				TEXT("generic Robot %s query found no permitted WorldStatic ground"), QueryName);
			return false;
		}
		OutHit = BestHit;
		return true;
	}

	TArray<FHitResult> LocalHits;
	TArray<FHitResult>* Hits = Query.ScratchHits ? Query.ScratchHits : &LocalHits;
	Hits->Reset();
	const ECollisionChannel TraceChannel = bDeploymentWorldStatic
		? Query.GroundTraceChannel
		: Query.CollisionProfile.Channel();
	const bool bHit = World.LineTraceMultiByChannel(
		*Hits, Start, End, TraceChannel, QueryParams);
	const FHitResult* MatchedHit = nullptr;
	if (bHit)
	{
		for (const FHitResult& Candidate : *Hits)
		{
			if (Candidate.bBlockingHit)
			{
				MatchedHit = &Candidate;
				break;
			}
		}
	}
	if (!MatchedHit)
	{
		OutError = FString::Printf(
			TEXT("generic Robot %s query found no ground on trace channel"), QueryName);
		return false;
	}
	OutHit = *MatchedHit;
	return true;
}

bool QueryUERLGroundHitsBatch_Locked(
	UWorld* World,
	TConstArrayView<UPrimitiveComponent*> PermittedComponents,
	const FUERLGroundQueryContext& Query,
	TConstArrayView<FVector> StartsCm,
	TConstArrayView<FVector> EndsCm,
	const TCHAR* QueryName,
	TArray<FVector>& OutImpactPointsCm,
	FString& OutError,
	bool bUseEndOnMiss)
{
	const int32 NumRays = StartsCm.Num();
	if (EndsCm.Num() != NumRays)
	{
		OutError = TEXT("ground query batch start/end array mismatch");
		return false;
	}
	OutImpactPointsCm.SetNumZeroed(NumRays);
	bool bTraceOk = true;
	FString TraceError;
	FPhysicsCommand::ExecuteRead(World ? World->GetPhysicsScene() : nullptr, [&]()
	{
		FUERLPreparedGroundTargets PreparedTargets;
		PrepareUERLPermittedGroundTargets_AssumesLocked(PermittedComponents, PreparedTargets);
		for (int32 Index = 0; Index < NumRays; ++Index)
		{
			FVector ImpactPoint = FVector::ZeroVector;
			if (!QueryUERLGroundHit_PreparedLocked(
				Query, PreparedTargets, StartsCm[Index], EndsCm[Index], QueryName, ImpactPoint, TraceError))
			{
				// A grid can extend beyond its tile's collision mesh before the root crosses the edge.
				if (bUseEndOnMiss && !PermittedComponents.IsEmpty())
				{
					OutImpactPointsCm[Index] = EndsCm[Index];
					continue;
				}
				TraceError = FString::Printf(TEXT("ray %d: %s"), Index, *TraceError);
				bTraceOk = false;
				return;
			}
			OutImpactPointsCm[Index] = ImpactPoint;
		}
	});
	if (!bTraceOk)
	{
		OutError = MoveTemp(TraceError);
		return false;
	}
	OutError.Reset();
	return true;
}

namespace
{
	bool ComponentsMatch(
		TConstArrayView<UPrimitiveComponent*> A,
		TConstArrayView<UPrimitiveComponent*> B)
	{
		if (A.Num() != B.Num())
		{
			return false;
		}
		for (int32 Idx = 0; Idx < A.Num(); ++Idx)
		{
			if (A[Idx] != B[Idx])
			{
				return false;
			}
		}
		return true;
	}

	void ResolveLivePermittedComponents(
		const FUERLChaosSlotCache& Slot,
		TArray<UPrimitiveComponent*, TInlineAllocator<8>>& OutLive)
	{
		OutLive.Reset();
		for (const TWeakObjectPtr<UPrimitiveComponent>& WeakComp : Slot.PermittedGroundComponents)
		{
			if (UPrimitiveComponent* LiveComp = WeakComp.Get())
			{
				OutLive.Add(LiveComp);
			}
		}
	}

	bool ValidateTerrainQueryRequest(
		const FUERLChaosSlotRegistry& Registry,
		const FUERLTerrainQueryBatchRequest& Request,
		FString& OutError)
	{
		if (!Registry.IsBound())
		{
			OutError = TEXT("Chaos backend QueryBatchTerrain called before BindSlots");
			return false;
		}
		const int32 TotalRays = Request.ProbeStartsMeters.Num();
		if (Request.ProbeEndsMeters.Num() != TotalRays
			|| Request.SlotIndices.Num() != Request.RaysPerSlot.Num())
		{
			OutError = TEXT("Chaos backend QueryBatchTerrain request array lengths do not match");
			return false;
		}
		int32 ExpectedRays = 0;
		for (const int32 Count : Request.RaysPerSlot)
		{
			if (Count < 0)
			{
				OutError = TEXT("Chaos backend QueryBatchTerrain RaysPerSlot cannot be negative");
				return false;
			}
			ExpectedRays += Count;
		}
		if (ExpectedRays != TotalRays)
		{
			OutError = TEXT("Chaos backend QueryBatchTerrain RaysPerSlot sum does not match probe count");
			return false;
		}
		const TArray<FUERLChaosSlotCache>& Slots = Registry.Slots();
		TArray<UPrimitiveComponent*, TInlineAllocator<8>> LiveComps;
		for (int32 ReqIdx = 0; ReqIdx < Request.SlotIndices.Num(); ++ReqIdx)
		{
			const int32 SlotIdx = Request.SlotIndices[ReqIdx];
			if (!Slots.IsValidIndex(SlotIdx))
			{
				OutError = FString::Printf(TEXT("Chaos backend QueryBatchTerrain invalid SlotIndex %d"), SlotIdx);
				return false;
			}
			const bool bRequiresPermittedGround =
				Slots[SlotIdx].TerrainQueryPurpose == EUERLTerrainQueryPurpose::ExplicitBinding
				|| (Slots[SlotIdx].CollisionProfile.Scope() == EUERLEnvironmentCollisionScope::SharedWorld
					&& Slots[SlotIdx].TerrainQueryPurpose == EUERLTerrainQueryPurpose::TrainingOwned);
			if (Request.RaysPerSlot[ReqIdx] > 0 && bRequiresPermittedGround)
			{
				ResolveLivePermittedComponents(Slots[SlotIdx], LiveComps);
				if (LiveComps.IsEmpty())
				{
					OutError = FString::Printf(
						TEXT("Chaos backend QueryBatchTerrain failed: Slot %d has no training terrain owner (missing or destroyed)."), SlotIdx);
					return false;
				}
			}
		}
		return true;
	}
}

bool ExecuteChaosTerrainQuery(
	UWorld& World,
	const FUERLChaosSlotRegistry& Registry,
	const FUERLTerrainQueryBatchRequest& Request,
	FUERLTerrainQueryBatchResult& OutResult,
	FString& OutError)
{
	if (!ValidateTerrainQueryRequest(Registry, Request, OutError))
	{
		return false;
	}
	const int32 TotalRays = Request.ProbeStartsMeters.Num();
	const TArray<FUERLChaosSlotCache>& Slots = Registry.Slots();

	OutResult.HitPointMeters.SetNumZeroed(TotalRays);
	OutResult.HitDistanceMeters.SetNumZeroed(TotalRays);
	OutResult.HitValid.SetNumZeroed(TotalRays);
	if (TotalRays == 0)
	{
		OutError.Reset();
		return true;
	}

	struct FSlotRaySpan
	{
		int32 SlotIdx = INDEX_NONE;
		int32 RayStart = 0;
		int32 RayCount = 0;
		TArray<UPrimitiveComponent*, TInlineAllocator<8>> LiveComponents;
	};
	TArray<FSlotRaySpan, TInlineAllocator<64>> PreparedSpans;
	TArray<FSlotRaySpan, TInlineAllocator<16>> WorldTraceSpans;

	FPhysScene* Scene = World.GetPhysicsScene();
	int32 RayCursor = 0;
	for (int32 ReqIdx = 0; ReqIdx < Request.SlotIndices.Num(); ++ReqIdx)
	{
		const int32 SlotIdx = Request.SlotIndices[ReqIdx];
		const int32 RayCount = Request.RaysPerSlot[ReqIdx];
		const FUERLChaosSlotCache& Slot = Slots[SlotIdx];
		FSlotRaySpan Span;
		Span.SlotIdx = SlotIdx;
		Span.RayStart = RayCursor;
		Span.RayCount = RayCount;
		ResolveLivePermittedComponents(Slot, Span.LiveComponents);
		const bool bUsePrepared = Scene != nullptr
			&& Slot.TerrainQueryPurpose == EUERLTerrainQueryPurpose::TrainingOwned
			&& !Span.LiveComponents.IsEmpty();
		if (bUsePrepared)
		{
			PreparedSpans.Add(MoveTemp(Span));
		}
		else
		{
			WorldTraceSpans.Add(MoveTemp(Span));
		}
		RayCursor += RayCount;
	}

	TArray<FHitResult> ScratchHits;

	if (!PreparedSpans.IsEmpty())
	{
		FPhysicsCommand::ExecuteRead(Scene, [&]()
		{
			struct FPreparedGroup
			{
				TConstArrayView<UPrimitiveComponent*> Components;
				FUERLPreparedGroundTargets Targets;
			};
			TArray<FPreparedGroup, TInlineAllocator<8>> Cache;

			for (const FSlotRaySpan& Span : PreparedSpans)
			{
				const FUERLChaosSlotCache& Slot = Slots[Span.SlotIdx];
				const FUERLPreparedGroundTargets* PreparedPtr = nullptr;
				for (const FPreparedGroup& Group : Cache)
				{
					if (ComponentsMatch(Group.Components, Span.LiveComponents))
					{
						PreparedPtr = &Group.Targets;
						break;
					}
				}
				if (!PreparedPtr)
				{
					FPreparedGroup& Group = Cache.AddDefaulted_GetRef();
					Group.Components = Span.LiveComponents;
					PrepareUERLPermittedGroundTargets_AssumesLocked(Span.LiveComponents, Group.Targets);
					PreparedPtr = &Group.Targets;
				}

				FUERLGroundQueryContext Query;
				Query.IgnoredActor = Slot.Owner.Get();
				Query.CollisionProfile = Slot.CollisionProfile;
				Query.PermittedActors = &Slot.TerrainQueryActors;
				Query.Purpose = Slot.TerrainQueryPurpose;
				Query.GroundTraceChannel = Slot.GroundTraceChannel;
				Query.ScratchHits = &ScratchHits;
				Query.PermittedComponents = Span.LiveComponents;

				for (int32 LocalRay = 0; LocalRay < Span.RayCount; ++LocalRay)
				{
					const int32 Idx = Span.RayStart + LocalRay;
					const FVector StartCm = Request.ProbeStartsMeters[Idx] * UERLPhysicsUnits::MetersToCm;
					const FVector EndCm = Request.ProbeEndsMeters[Idx] * UERLPhysicsUnits::MetersToCm;
					FVector ImpactCm = FVector::ZeroVector;
					FString RayError;
					if (QueryUERLGroundHit_PreparedLocked(
						Query, *PreparedPtr, StartCm, EndCm, TEXT("ChaosBackendTerrainQuery"), ImpactCm, RayError))
					{
						OutResult.HitPointMeters[Idx] = ImpactCm * UERLPhysicsUnits::CmToMeters;
						OutResult.HitDistanceMeters[Idx] = static_cast<float>(FVector::Dist(StartCm, ImpactCm) * UERLPhysicsUnits::CmToMeters);
						OutResult.HitValid[Idx] = 1;
					}
				}
			}
		});
	}

	for (const FSlotRaySpan& Span : WorldTraceSpans)
	{
		const FUERLChaosSlotCache& Slot = Slots[Span.SlotIdx];
		FUERLGroundQueryContext Query;
		Query.IgnoredActor = Slot.Owner.Get();
		Query.CollisionProfile = Slot.CollisionProfile;
		Query.PermittedActors = &Slot.TerrainQueryActors;
		Query.Purpose = Slot.TerrainQueryPurpose;
		Query.GroundTraceChannel = Slot.GroundTraceChannel;
		Query.ScratchHits = &ScratchHits;
		Query.PermittedComponents = Span.LiveComponents;

		for (int32 LocalRay = 0; LocalRay < Span.RayCount; ++LocalRay)
		{
			const int32 Idx = Span.RayStart + LocalRay;
			const FVector StartCm = Request.ProbeStartsMeters[Idx] * UERLPhysicsUnits::MetersToCm;
			const FVector EndCm = Request.ProbeEndsMeters[Idx] * UERLPhysicsUnits::MetersToCm;
			FHitResult Hit;
			FString RayError;
			if (QueryUERLGroundHit(Query, World, StartCm, EndCm, TEXT("ChaosBackendTerrainQuery"), Hit, RayError))
			{
				OutResult.HitPointMeters[Idx] = Hit.ImpactPoint * UERLPhysicsUnits::CmToMeters;
				OutResult.HitDistanceMeters[Idx] = static_cast<float>(FVector::Dist(StartCm, Hit.ImpactPoint) * UERLPhysicsUnits::CmToMeters);
				OutResult.HitValid[Idx] = 1;
			}
		}
	}

	OutError.Reset();
	return true;
}
