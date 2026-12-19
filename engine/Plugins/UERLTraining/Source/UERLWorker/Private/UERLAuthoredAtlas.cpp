#include "UERLAuthoredAtlas.h"
#include "UERLPhysicsSnapshot.h"

#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshActor.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/DefaultPawn.h"
#include "GameFramework/PlayerController.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"

const FName UERLAuthoredAtlas::EnvironmentId(TEXT("uerl.environment.authored_terrain_atlas"));

namespace
{
	const FName RowsKey(TEXT("atlas.rows"));
	const FName ColumnsKey(TEXT("atlas.columns"));
	const FName SharedKey(TEXT("atlas.allow_shared_static"));
	constexpr double HalfExtent = 400.0;

	bool IsInt(double V, int32 Min, int32 Max)
	{
		return FMath::IsFinite(V) && V >= Min && V <= Max && V == static_cast<int32>(V);
	}

	bool ReadDouble(const FString& Text, double& Value)
	{
		if (!Text.IsNumeric())
		{
			return false;
		}
		Value = FCString::Atod(*Text);
		return FMath::IsFinite(Value);
	}

	struct FAtlas
	{
		TArray<FVector> Ground;
		TArray<TWeakObjectPtr<AStaticMeshActor>> Columns;

		bool Load(UWorld& World, int32 Rows, int32 Cols, FString& Error)
		{
			const FString Package = World.PersistentLevel->GetOutermost()->GetName();
			FString File;
			TArray<FString> Lines;
			if (!FPackageName::TryConvertLongPackageNameToFilename(Package, File)
				|| !FFileHelper::LoadFileToStringArray(Lines, *(File + TEXT(".atlas")))
				|| Lines.Num() != 1 + Rows * Cols
				|| Lines[0] != FString::Printf(TEXT("atlas-v1,%s,%d,%d"), *Package, Rows, Cols))
			{
				Error = FString::Printf(TEXT("atlas missing or invalid for map %s"), *Package);
				return false;
			}
			Columns.SetNum(Cols);
			bool bFoundBorder = false;
			for (TActorIterator<AActor> It(&World); It; ++It)
			{
				TInlineComponentArray<UPrimitiveComponent*> Primitives;
				It->GetComponents(Primitives);
				for (UPrimitiveComponent* Primitive : Primitives)
				{
					// Editor debug render primitives may advertise collision but have
					// no body. Use the same physics-body predicate as shared_world.
					if (!Primitive->IsRegistered() || Primitive->GetCollisionEnabled() == ECollisionEnabled::NoCollision
						|| (!It->HasAnyFlags(RF_WasLoaded) && !IsUERLValidPhysicsPrimitive(Primitive)))
					{
						continue;
					}
					AStaticMeshActor* Actor = Cast<AStaticMeshActor>(*It);
					UStaticMeshComponent* Mesh = Actor ? Actor->GetStaticMeshComponent() : nullptr;
					UStaticMesh* Asset = Mesh ? Mesh->GetStaticMesh() : nullptr;
					const bool bBorder = Actor && Actor->ActorHasTag(TEXT("Border"));
					int32 Col = INDEX_NONE;
					for (int32 I = 0; Actor && I < Cols; ++I)
					{
						if (Actor->ActorHasTag(FName(*FString::Printf(TEXT("C%02d"), I))))
						{
							Col = I;
							break;
						}
					}
					if (!Asset || Mesh != Primitive
						|| (!bBorder && Col == INDEX_NONE) || (bBorder && Col != INDEX_NONE)
						|| (bBorder ? bFoundBorder : Columns[Col].IsValid())
						|| Mesh->Mobility != EComponentMobility::Static
						|| !Mesh->IsQueryCollisionEnabled() || !Mesh->IsPhysicsCollisionEnabled()
						|| Mesh->GetCollisionObjectType() != ECC_WorldStatic)
					{
						Error = FString::Printf(TEXT("unexpected atlas collider %s"), *Primitive->GetPathName());
						return false;
					}
					if (bBorder) { bFoundBorder = true; }
					else { Columns[Col] = Actor; }
				}
			}
			if (!bFoundBorder || Columns.ContainsByPredicate([](const auto& Actor) { return !Actor.IsValid(); }))
			{
				Error = TEXT("atlas needs all column colliders and the border");
				return false;
			}
			for (int32 I = 0; I < Rows * Cols; ++I)
			{
				const int32 Row = I / Cols;
				const int32 Col = I % Cols;
				TArray<FString> F;
				Lines[I + 1].ParseIntoArray(F, TEXT(","), false);
				double X = 0, Y = 0, Z = 0;
				if (F.Num() != 5 || F[0] != FString::FromInt(Row) || F[1] != FString::FromInt(Col)
					|| !ReadDouble(F[2], X) || !ReadDouble(F[3], Y) || !ReadDouble(F[4], Z)
					|| X != (2 * Row + 1 - Rows) * HalfExtent || Y != (Cols - 1 - 2 * Col) * HalfExtent
					|| !FMath::IsFinite(Z) || FMath::Abs(Z) >= 500.0)
				{
					Error = FString::Printf(TEXT("malformed atlas tile row %d col %d"), Row, Col);
					return false;
				}
				FHitResult Hit;
				if (!World.LineTraceSingleByObjectType(Hit, FVector(X, Y, 500), FVector(X, Y, -500),
						FCollisionObjectQueryParams(ECC_WorldStatic))
					|| Hit.GetComponent() != Columns[Col]->GetStaticMeshComponent()
					|| FMath::Abs(Z - Hit.ImpactPoint.Z) > 1.0 || Hit.ImpactNormal.Z <= 0.0)
				{
					Error = FString::Printf(TEXT("atlas ground mismatch row %d col %d"), Row, Col);
					return false;
				}
				Ground.Add(Hit.ImpactPoint);
			}
			return true;
		}
	};

	class FEnvironment final : public IUERLEnvironment
	{
	public:
		explicit FEnvironment(const FUERLProviderConfig& In) : Config(In) {}

		bool CreateSlots(UWorld& World, int32 Count, const FUERLSlotCollisionPlan& Plan,
			const FUERLTerrainConfig& Terrain, TArray<FUERLSlotContext>& Out, FString& Error) override
		{
			DestroySlots();
			Out.Reset();
			const auto& Scalars = Config.Scalars;
			const int32 Rows = static_cast<int32>(Scalars[RowsKey]);
			const int32 Cols = static_cast<int32>(Scalars[ColumnsKey]);
			if (Terrain.NumLevels != 0 || Scalars.Num() != Count + 3)
			{
				Error = TEXT("atlas requires one route per slot and forbids procedural terrain");
				return false;
			}
			TArray<int32> InitialTiles;
			TSet<int32> Seen;
			for (int32 I = 0; I < Count; ++I)
			{
				const double* V = Scalars.Find(FName(*FString::Printf(TEXT("atlas.slot.%d"), I)));
				if (!V || !IsInt(*V, 0, Rows * Cols - 1)
					|| (Scalars[SharedKey] == 0.0 && Seen.Contains(static_cast<int32>(*V))))
				{
					Error = FString::Printf(TEXT("invalid, missing or duplicate atlas route for slot %d"), I);
					return false;
				}
				const int32 Tile = static_cast<int32>(*V);
				InitialTiles.Add(Tile);
				Seen.Add(Tile);
			}
			// GameModeBase spawns a local player pawn even for a headless
			// worker. Only suppress that transient actor; never ignore arbitrary
			// colliders or mutate an authored pawn.
			APlayerController* Player = World.GetFirstPlayerController();
			APawn* Pawn = Player ? Player->GetPawn() : nullptr;
			if (Pawn && Pawn->GetClass() == ADefaultPawn::StaticClass()
				&& !Pawn->HasAnyFlags(RF_WasLoaded) && Pawn->GetActorEnableCollision())
			{
				DisabledPawn = Pawn;
				Pawn->SetActorEnableCollision(false);
			}
			if (!Atlas.Load(World, Rows, Cols, Error))
			{
				return false;
			}
			for (int32 I = 0; I < Count; ++I)
			{
				const int32 Tile = InitialTiles[I];
				const int32 Col = Tile % Cols;
				AStaticMeshActor* Actor = Atlas.Columns[Col].Get();
				Route.Add(Col);
				auto& Slot = Out.AddDefaulted_GetRef();
				Slot.SlotId = I;
				Slot.Origin = Atlas.Ground[Tile];
				Slot.GroundHeight = Slot.Origin.Z;
				Slot.GroundNormal = FVector::UpVector;
				Slot.TerrainHalfExtent = FVector2D(HalfExtent, HalfExtent);
				Slot.bTerrainBoundsValid = true;
				Slot.AtlasColumn = Col;
				Slot.AtlasInitialLevel = static_cast<uint16>(Tile / Cols);
				Slot.CollisionProfile = Plan.Profile(I);
				Slot.TerrainQueryActors.Add(Actor);
				Slot.GroundComponents.Add(Actor->GetStaticMeshComponent());
			}
			return true;
		}

		bool ResolveGroundFrame(int32 Slot, uint16 Level, FVector& Origin, double& Height,
			FVector& Normal, FString& Error) const override
		{
			if (!Route.IsValidIndex(Slot) || Level >= Config.Scalars[RowsKey])
			{
				Error = FString::Printf(TEXT("no atlas tile for slot %d level %d"), Slot, Level);
				return false;
			}
			Origin = Atlas.Ground[Level * Atlas.Columns.Num() + Route[Slot]];
			Height = Origin.Z;
			Normal = FVector::UpVector;
			return true;
		}

		bool ResetSlots(const FUERLResetBatch&, FString&) override { return true; }
		void CollectState(const TArray<int32>&, FUERLNamedStateWriter&) const override {}
		EUERLSlotFaultCode ValidateSlot(int32 Slot, FString&) const override
		{
			return Route.IsValidIndex(Slot) && Atlas.Columns[Route[Slot]].IsValid()
				? EUERLSlotFaultCode::None : EUERLSlotFaultCode::MissingObject;
		}
		void DestroySlots() override
		{
			if (DisabledPawn.IsValid())
			{
				DisabledPawn->SetActorEnableCollision(true);
			}
			DisabledPawn.Reset();
			Atlas = {};
			Route.Reset();
		}

	private:
		FUERLProviderConfig Config;
		FAtlas Atlas;
		TWeakObjectPtr<APawn> DisabledPawn;
		TArray<int32> Route;
	};

	class FFactory final : public IUERLEnvironmentFactory
	{
	public:
		FFactory()
		{
			Descriptor.Id = UERLAuthoredAtlas::EnvironmentId;
			Descriptor.CollisionScope = EUERLEnvironmentCollisionScope::SharedWorld;
		}
		const FUERLEnvironmentDescriptor& Describe() const override { return Descriptor; }
		bool ValidateConfig(const FUERLProviderConfig& Input, FUERLProviderConfig& Output, FString& Error) const override
		{
			const double Rows = Input.Scalars.FindRef(RowsKey);
			const double Cols = Input.Scalars.FindRef(ColumnsKey);
			if (!IsInt(Rows, 1, 64) || !IsInt(Cols, 1, 64) || !IsInt(Input.Scalars.FindRef(SharedKey), 0, 1)
				|| !Input.ResetDistributions.IsEmpty())
			{
				Error = TEXT("invalid atlas rows/columns or sharing mode");
				return false;
			}
			for (const auto& Pair : Input.Scalars)
			{
				if (Pair.Key != RowsKey && Pair.Key != ColumnsKey && Pair.Key != SharedKey
					&& (!Pair.Key.ToString().StartsWith(TEXT("atlas.slot."))
						|| !IsInt(Pair.Value, 0, static_cast<int32>(Rows * Cols) - 1)))
				{
					Error = FString::Printf(TEXT("invalid atlas scalar %s"), *Pair.Key.ToString());
					return false;
				}
			}
			Output = Input;
			Output.Scalars.FindOrAdd(SharedKey, 0.0);
			return true;
		}

		TUniquePtr<IUERLEnvironment> Create(const FUERLProviderConfig& Config) const override
		{
			return MakeUnique<FEnvironment>(Config);
		}

	private:
		FUERLEnvironmentDescriptor Descriptor;
	};
}

TSharedRef<IUERLEnvironmentFactory> UERLAuthoredAtlas::MakeFactory()
{
	return MakeShared<FFactory>();
}
