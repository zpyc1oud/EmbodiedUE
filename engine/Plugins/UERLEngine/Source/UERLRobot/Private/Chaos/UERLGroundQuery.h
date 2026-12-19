#pragma once

#include "CoreMinimal.h"
#include "Chaos/ImplicitObject.h"
#include "Engine/HitResult.h"
#include "UERLProvider.h"
#include "UERLSlotCollisionPlan.h"

class AActor;
class UPrimitiveComponent;
class UWorld;

struct FUERLGroundQueryContext
{
	AActor* IgnoredActor = nullptr;
	FUERLSlotCollisionProfile CollisionProfile;
	const TArray<TWeakObjectPtr<AActor>>* PermittedActors = nullptr;
	EUERLTerrainQueryPurpose Purpose = EUERLTerrainQueryPurpose::TrainingOwned;
	ECollisionChannel GroundTraceChannel = ECC_WorldStatic;
	TArray<FHitResult>* ScratchHits = nullptr;
	TConstArrayView<AActor*> PermittedRawActors;
	TConstArrayView<UPrimitiveComponent*> PermittedComponents;
};

struct FUERLPreparedGroundBodyTarget
{
	AActor* OwnerActor = nullptr;
	FTransform WorldTM = FTransform::Identity;
	FBox WorldBounds = FBox(ForceInit);
	TArray<const Chaos::FImplicitObject*, TInlineAllocator<4>> SimpleGeometries;
};

struct FUERLPreparedGroundTargets
{
	TArray<FUERLPreparedGroundBodyTarget, TInlineAllocator<4>> BodyTargets;
	TArray<UPrimitiveComponent*, TInlineAllocator<4>> FallbackComponents;
};

void ResolveUERLPermittedGroundComponents(
	const FUERLGroundQueryContext& Query,
	TArray<UPrimitiveComponent*, TInlineAllocator<8>>& OutComponents);

void PrepareUERLPermittedGroundTargets_AssumesLocked(
	TConstArrayView<UPrimitiveComponent*> PermittedComponents,
	FUERLPreparedGroundTargets& OutTargets);

bool QueryUERLGroundHit_PreparedLocked(
	const FUERLGroundQueryContext& Query,
	const FUERLPreparedGroundTargets& Targets,
	const FVector& Start,
	const FVector& End,
	const TCHAR* QueryName,
	FVector& OutImpactPoint,
	FString& OutError);

bool QueryUERLGroundHit(
	const FUERLGroundQueryContext& Query,
	UWorld& World,
	const FVector& Start,
	const FVector& End,
	const TCHAR* QueryName,
	FHitResult& OutHit,
	FString& OutError);

bool QueryUERLGroundHitsBatch_Locked(
	UWorld* World,
	TConstArrayView<UPrimitiveComponent*> PermittedComponents,
	const FUERLGroundQueryContext& Query,
	TConstArrayView<FVector> StartsCm,
	TConstArrayView<FVector> EndsCm,
	const TCHAR* QueryName,
	TArray<FVector>& OutImpactPointsCm,
	FString& OutError,
	bool bUseEndOnMiss = false);

struct FUERLTerrainQueryBatchRequest;
struct FUERLTerrainQueryBatchResult;
class FUERLChaosSlotRegistry;

bool ExecuteChaosTerrainQuery(
	UWorld& World,
	const FUERLChaosSlotRegistry& Registry,
	const FUERLTerrainQueryBatchRequest& Request,
	FUERLTerrainQueryBatchResult& OutResult,
	FString& OutError);
