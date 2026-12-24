#include "UERLStaticHeightField.h"
#include "UERLHeightFieldMath.h"

#if WITH_EDITOR
#include "CollisionQueryParams.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/HitResult.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshActor.h"
#include "Misc/DataValidation.h"
#include "PhysicsEngine/BodyInstance.h"
#include "PhysicsEngine/BodySetup.h"

namespace
{
	using UERLHeightFieldMath::ContactToleranceCm;
	using UERLHeightFieldMath::FInterval;

	struct FSource
	{
		UStaticMeshComponent* Mesh;
		FBox Bounds;
		bool bTriangleSurface;
	};

	bool ReadSource(AStaticMeshActor* Actor, const AUERLHeightFieldBaker& Baker,
		FSource& Source, FString& Error)
	{
		UStaticMeshComponent* Mesh = IsValid(Actor) ? Actor->GetStaticMeshComponent() : nullptr;
		UBodySetup* Body = Mesh ? Mesh->GetBodySetup() : nullptr;
		if (!Body || !Mesh->GetStaticMesh() || Actor->GetLevel() != Baker.GetLevel()
			|| Mesh->GetClass() != UStaticMeshComponent::StaticClass() || !Mesh->IsRegistered()
			|| Mesh->Mobility != EComponentMobility::Static || Mesh->GetCollisionObjectType() != ECC_WorldStatic
			|| !Mesh->IsQueryCollisionEnabled() || !Mesh->IsPhysicsCollisionEnabled())
		{
			Error = TEXT("Select static, registered WorldStatic mesh ground with query and physics collision in this level.");
			return false;
		}
		TInlineComponentArray<UPrimitiveComponent*> GroundComponents;
		Actor->GetComponents(GroundComponents);
		for (const UPrimitiveComponent* Other : GroundComponents)
		{
			if (Other != Mesh && Other->IsRegistered() && Other->IsQueryCollisionEnabled()
				&& Other->IsPhysicsCollisionEnabled())
			{
				Error = TEXT("Ground sources must not have additional colliding components."); return false;
			}
		}
		const bool bTriangles = Body->GetCollisionTraceFlag() == CTF_UseComplexAsSimple;
		const auto& Geometry = Body->AggGeom;
		const int32 ConvexCount = Geometry.BoxElems.Num() + Geometry.SphereElems.Num()
			+ Geometry.SphylElems.Num() + Geometry.ConvexElems.Num();
		if (!bTriangles && (ConvexCount != 1 || Geometry.GetElementCount() != 1))
		{
			Error = FString::Printf(TEXT("%s: compound or unsupported simple collision; author separate convex ground sources."),
				*Actor->GetPathName());
			return false;
		}
		const FBodyInstance* Instance = Mesh->GetBodyInstance();
		if (!Instance || !Instance->IsValidBodyInstance())
		{
			Error = TEXT("The selected mesh has no registered collision body."); return false;
		}
		const FBox Bounds = Instance->GetBodyBounds();
		if (!Bounds.IsValid || Bounds.Min.ContainsNaN() || Bounds.Max.ContainsNaN())
		{
			Error = TEXT("Invalid collision bounds."); return false;
		}
		Source = {Mesh, Bounds, bTriangles};
		return true;
	}

	bool SampleSource(const FSource& S, double X, double Y, bool bUseTopSurface, TArray<FInterval>& Solids, FString& Error)
	{
		if (X < S.Bounds.Min.X || X > S.Bounds.Max.X || Y < S.Bounds.Min.Y || Y > S.Bounds.Max.Y)
		{
			return true;
		}
		const FVector High(X, Y, S.Bounds.Max.Z + 1.0);
		const FVector Low(X, Y, S.Bounds.Min.Z - 1.0);
		// Trace the selected component alone; unrelated scene, robot or neighbouring column cannot contribute.
		FCollisionQueryParams Params;
		Params.bTraceComplex = S.bTriangleSurface;
		FHitResult Top;
		if (!S.Mesh->LineTraceComponent(Top, High, Low, Params))
		{
			return true;
		}
		const double Z = Top.ImpactPoint.Z;
		if (Top.bStartPenetrating || !FMath::IsFinite(Z))
		{
			Error = TEXT("Invalid top collision hit."); return false;
		}
		if (S.bTriangleSurface)
		{
			// Treat an authored triangle sheet conservatively: a second blocking layer
			// is ambiguous (including a double-sided closed shell), unless the author explicitly selects the top surface.
			FHitResult Lower;
			if (!bUseTopSurface && Z - ContactToleranceCm > Low.Z && S.Mesh->LineTraceComponent(
				Lower, FVector(X, Y, Z - ContactToleranceCm), Low, Params))
			{
				Error = FString::Printf(TEXT("%s: more than one triangle collision layer at (%.3f, %.3f) cm."),
					*S.Mesh->GetPathName(), X, Y);
				return false;
			}
			Solids.Add({Z, Z});
			return true;
		}
		// A single convex primitive intersects a vertical line in at most one interval.
		FHitResult Bottom;
		if (!S.Mesh->LineTraceComponent(Bottom, Low, High, Params) || Bottom.bStartPenetrating
			|| !FMath::IsFinite(Bottom.ImpactPoint.Z) || Bottom.ImpactPoint.Z > Z + ContactToleranceCm)
		{
			Error = TEXT("Could not bracket a convex ground collider."); return false;
		}
		Solids.Add({Bottom.ImpactPoint.Z, Z});
		return true;
	}

	bool SameBake(const FUERLBakedHeightGrid& A, const FUERLBakedHeightGrid& B)
	{
		return A.BakerPath == B.BakerPath && A.Sources == B.Sources && A.OriginCm == B.OriginCm
			&& A.Cells == B.Cells && A.CellSizeCm == B.CellSizeCm
			&& A.ValidBits == B.ValidBits && A.HeightsCm == B.HeightsCm;
	}
}

bool AUERLHeightFieldBaker::BuildGrid(FUERLBakedHeightGrid& Grid, FString& Error) const
{
	const int64 Count = int64(Cells.X) * Cells.Y;
	if (Cells.X <= 0 || Cells.Y <= 0 || Count > 16 * 1024 * 1024 || !FMath::IsFinite(CellSizeCm)
		|| CellSizeCm <= 0.0 || GetActorLocation().ContainsNaN()
		|| !GetActorQuat().Equals(FQuat::Identity) || !GetActorScale3D().Equals(FVector::OneVector))
	{
		Error = TEXT("Use a finite, world-axis-aligned unscaled grid with positive cells and pitch (max 16M cells per asset).");
		return false;
	}
	if (GroundSources.IsEmpty())
	{
		Error = TEXT("No ground sources selected."); return false;
	}
	TArray<FSource> Sources;
	for (AStaticMeshActor* Actor : GroundSources)
	{
		FSource S{};
		if (!ReadSource(Actor, *this, S, Error)) { return false; }
		if (Sources.ContainsByPredicate([&S](const FSource& Other) { return Other.Mesh == S.Mesh; }))
		{
			Error = TEXT("Duplicate ground source."); return false;
		}
		Sources.Add(S);
		Grid.Sources.Add(S.Mesh->GetPathName() + TEXT(":") + S.Mesh->GetStaticMesh()->GetPathName());
	}
	Grid.Sources.Sort();
	Grid.BakerPath = GetPathName();
	Grid.OriginCm = GetActorLocation();
	Grid.Cells = Cells;
	Grid.CellSizeCm = CellSizeCm;
	Grid.HeightsCm.SetNumZeroed(static_cast<int32>(Count));
	Grid.ValidBits.SetNumZeroed(static_cast<int32>((Count + 7) / 8));
	TArray<FInterval> Solids;
	int32 ValidCount = 0;
	for (int32 Y = 0; Y < Cells.Y; ++Y)
	{
		for (int32 X = 0; X < Cells.X; ++X)
		{
			const double WX = Grid.OriginCm.X + (X + 0.5) * CellSizeCm;
			const double WY = Grid.OriginCm.Y + (Y + 0.5) * CellSizeCm;
			Solids.Reset();
			for (const FSource& S : Sources)
			{
				if (!SampleSource(S, WX, WY, bUseTopSurface, Solids, Error)) { return false; }
			}
			if (Solids.IsEmpty()) { continue; }
			Solids.Sort([](const FInterval& A, const FInterval& B) { return A.Low < B.Low; });
			double Top = 0.0;
			if (!UERLHeightFieldMath::FindSingleTop(Solids.GetData(), Solids.Num(), Top))
			{
				Error = FString::Printf(TEXT("Multiple ground layers with a gap at cell (%d, %d)."), X, Y);
				return false;
			}
			const int32 Index = Y * Cells.X + X;
			const float LocalZ = static_cast<float>(Top - Grid.OriginCm.Z);
			if (!FMath::IsFinite(LocalZ)) { Error = TEXT("Non-finite relative height."); return false; }
			Grid.HeightsCm[Index] = LocalZ;
			Grid.ValidBits[Index / 8] |= static_cast<uint8>(1u << (Index % 8));
			++ValidCount;
		}
	}
	if (!ValidCount) { Error = TEXT("The grid contains no selected ground."); return false; }
	return true;
}

bool AUERLHeightFieldBaker::Bake(FString& Error)
{
	if (!HeightField)
	{
		Error = TEXT("Assign a Static Height Field data asset first."); return false;
	}
	if (!HeightField->Grid.BakerPath.IsEmpty() && HeightField->Grid.BakerPath != GetPathName())
	{
		Error = TEXT("Another map binding owns this bake. Assign a new asset."); return false;
	}
	FUERLBakedHeightGrid Candidate;
	if (!BuildGrid(Candidate, Error)) { return false; }
	if (!SameBake(Candidate, HeightField->Grid))
	{
		HeightField->Modify();
		HeightField->Grid = MoveTemp(Candidate);
		HeightField->MarkPackageDirty();
	}
	if (BakedGroundSources != GroundSources)
	{
		Modify();
		BakedGroundSources = GroundSources;
		MarkPackageDirty();
	}
	return true;
}

EDataValidationResult AUERLHeightFieldBaker::IsDataValid(FDataValidationContext& Context) const
{
	const EDataValidationResult Inherited = Super::IsDataValid(Context);
	if (Inherited == EDataValidationResult::Invalid) { return Inherited; }
	FUERLBakedHeightGrid Candidate;
	FString Error;
	if (!HeightField || BakedGroundSources != GroundSources || !BuildGrid(Candidate, Error) || !SameBake(Candidate, HeightField->Grid))
	{
		Context.AddError(FText::FromString(Error.IsEmpty() ? TEXT("Missing or stale height field: bake and save the map and asset.") : Error));
		return EDataValidationResult::Invalid;
	}
	return EDataValidationResult::Valid;
}
#endif
