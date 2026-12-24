#include "UERLHeightFieldCommandlet.h"

#include "AssetRegistry/AssetRegistryModule.h"
#include "CollisionQueryParams.h"
#include "Components/StaticMeshComponent.h"
#include "Editor.h"
#include "Engine/HitResult.h"
#include "Engine/StaticMeshActor.h"
#include "Engine/World.h"
#include "AssetCompilingManager.h"
#include "EngineUtils.h"
#include "FileHelpers.h"
#include "Misc/DataValidation.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "UERLStaticHeightField.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"

DEFINE_LOG_CATEGORY_STATIC(LogUERLHeightFieldCommandlet, Log, All);

namespace
{
	constexpr int32 TileSideCm = 800;
	constexpr int32 PitchCm = 5;

	bool ParseAtlas(const FString& Map, const FString& Sidecar, int32& Rows, int32& Columns, TArray<FVector>& Ground)
	{
		TArray<FString> Lines, Fields;
		if (!FFileHelper::LoadFileToStringArray(Lines, *Sidecar) || Lines.IsEmpty()) { return false; }
		Lines[0].ParseIntoArray(Fields, TEXT(","), false);
		if (Fields.Num() != 4 || Fields[0] != TEXT("atlas-v1") || Fields[1] != Map
			|| !LexTryParseString(Rows, *Fields[2]) || !LexTryParseString(Columns, *Fields[3])
			|| Rows <= 0 || Rows > 100 || Columns <= 0 || Columns > 100
			|| Lines.Num() != 1 + Rows * Columns) { return false; }
		for (int32 I = 0; I < Rows * Columns; ++I)
		{
			Fields.Reset();
			Lines[I + 1].ParseIntoArray(Fields, TEXT(","), false);
			double X = 0, Y = 0, Z = 0;
			const int32 Row = I / Columns, Col = I % Columns;
			if (Fields.Num() != 5 || Fields[0] != FString::FromInt(Row) || Fields[1] != FString::FromInt(Col)
				|| !LexTryParseString(X, *Fields[2]) || !LexTryParseString(Y, *Fields[3])
				|| !LexTryParseString(Z, *Fields[4]) || FMath::Abs(Z) >= 500.0 || !FMath::IsFinite(Z)
				|| X != (2 * Row + 1 - Rows) * TileSideCm / 2.0
				|| Y != (Columns - 1 - 2 * Col) * TileSideCm / 2.0) { return false; }
			Ground.Add(FVector(X, Y, Z));
		}
		return true;
	}

	bool PrepareAtlas(UWorld& World, const FString& Map, const FString& Sidecar, bool bVerifyOnly,
		TArray<AUERLHeightFieldBaker*>& Bakers, TArray<FVector>& Ground, FString& Error)
	{
		int32 Rows = 0, Columns = 0;
		if (!ParseAtlas(Map, Sidecar, Rows, Columns, Ground))
		{
			Error = TEXT("Missing or malformed atlas-v1 sidecar.");
			return false;
		}
		TSet<AUERLHeightFieldBaker*> Expected;
		TSet<AStaticMeshActor*> SelectedSources;
		for (int32 Col = 0; Col < Columns; ++Col)
		{
			const FString Tag = FString::Printf(TEXT("C%02d"), Col);
			AStaticMeshActor* Source = nullptr;
			for (TActorIterator<AActor> It(&World); It; ++It)
			{
				if (!It->ActorHasTag(FName(*Tag))) { continue; }
				AStaticMeshActor* Mesh = Cast<AStaticMeshActor>(*It);
				if (!Mesh || Source || It->ActorHasTag(TEXT("Border")))
				{
					Error = TEXT("Expected exactly one non-border static mesh actor tagged ") + Tag;
					return false;
				}
				Source = Mesh;
			}
			if (!Source || SelectedSources.Contains(Source))
			{
				Error = TEXT("Missing or reused atlas collider ") + Tag;
				return false;
			}
			SelectedSources.Add(Source);
			// Match authored atlas spawn-point collision, but do not substitute those
			// points or heights for the selected cell-centre collision bake.
			for (int32 Row = 0; Row < Rows; ++Row)
			{
				const FVector& Point = Ground[Row * Columns + Col];
				FHitResult Hit;
				if (!World.LineTraceSingleByObjectType(Hit, FVector(Point.X, Point.Y, 500),
					FVector(Point.X, Point.Y, -500), FCollisionObjectQueryParams(ECC_WorldStatic))
					|| Hit.GetComponent() != Source->GetStaticMeshComponent()
					|| FMath::Abs(Point.Z - Hit.ImpactPoint.Z) > 1.0 || Hit.ImpactNormal.Z <= 0.0)
				{
					Error = FString::Printf(
						TEXT("Atlas collision mismatch row %d column %d. hit=%s z=%f expected=%f physics=%d scene=%d"),
						Row, Col, *GetNameSafe(Hit.GetComponent()), Hit.ImpactPoint.Z, Point.Z,
						Source->GetStaticMeshComponent()->IsPhysicsStateCreated(), World.GetPhysicsScene() != nullptr);
					return false;
				}
			}

			const FString Name = TEXT("KineGenHeightField_") + Tag;
			const FString AssetPackage = Map + TEXT("_HeightField_") + Tag;
			const FString AssetName = FPackageName::GetShortName(AssetPackage);
			const FVector Origin(-Rows * TileSideCm / 2.0, (Columns - 2 * Col - 2) * TileSideCm / 2.0, 0);
			const FIntPoint Cells(Rows * TileSideCm / PitchCm, TileSideCm / PitchCm);
			AActor* Named = FindObject<AActor>(World.PersistentLevel, *Name);
			auto* Baker = Cast<AUERLHeightFieldBaker>(Named);
			if (!Named && !bVerifyOnly)
			{
				FActorSpawnParameters Spawn;
				Spawn.Name = FName(*Name);
				Spawn.OverrideLevel = World.PersistentLevel;
				Baker = World.SpawnActor<AUERLHeightFieldBaker>(
					AUERLHeightFieldBaker::StaticClass(), Origin, FRotator::ZeroRotator, Spawn);
				if (Baker)
				{
					Baker->Cells = Cells;
					Baker->CellSizeCm = PitchCm;
					Baker->GroundSources = {Source};
					Baker->bUseTopSurface = true;
					Baker->MarkPackageDirty();
				}
			}
			if (!Baker || Baker->GetActorLocation() != Origin || Baker->Cells != Cells
				|| !Baker->bUseTopSurface || Baker->CellSizeCm != PitchCm || Baker->GroundSources.Num() != 1
				|| Baker->GroundSources[0] != Source)
			{
				Error = TEXT("Missing/conflicting atlas bake binding ") + Name;
				return false;
			}
			if (!Baker->HeightField && !bVerifyOnly)
			{
				if (FPackageName::DoesPackageExist(AssetPackage))
				{
					Baker->HeightField = LoadObject<UUERLStaticHeightField>(
						nullptr, *(AssetPackage + TEXT(".") + AssetName));
					if (!Baker->HeightField || Baker->HeightField->Grid.BakerPath != Baker->GetPathName())
					{
						Error = TEXT("Existing unrelated or unreadable data asset: ") + AssetPackage;
						return false;
					}
				}
				else
				{
					UPackage* Pkg = CreatePackage(*AssetPackage);
					Baker->HeightField = NewObject<UUERLStaticHeightField>(
						Pkg, FName(*AssetName), RF_Public | RF_Standalone);
					FAssetRegistryModule::AssetCreated(Baker->HeightField);
					Pkg->MarkPackageDirty();
				}
				Baker->MarkPackageDirty();
			}
			if (!Baker->HeightField || Baker->HeightField->GetOutermost()->GetName() != AssetPackage)
			{
				Error = TEXT("Missing/conflicting atlas data asset ") + AssetPackage;
				return false;
			}
			Expected.Add(Baker);
		}
		for (AUERLHeightFieldBaker* Baker : Bakers)
		{
			if (!Expected.Contains(Baker))
			{
				Error = TEXT("Unexpected extra height field in atlas: ") + Baker->GetPathName();
				return false;
			}
		}
		Bakers = Expected.Array();
		Bakers.Sort([](const AUERLHeightFieldBaker& A, const AUERLHeightFieldBaker& B)
			{ return A.GetName() < B.GetName(); });
		return true;
	}

	bool SaveAsset(UUERLStaticHeightField* Asset)
	{
		UPackage* Package = Asset->GetOutermost();
		if (!Package->IsDirty()) { return true; }
		const FString Filename = FPackageName::LongPackageNameToFilename(
			Package->GetName(), FPackageName::GetAssetPackageExtension());
		FSavePackageArgs Args;
		Args.TopLevelFlags = RF_Public | RF_Standalone;
		Args.Error = GWarn;
		return UPackage::SavePackage(Package, Asset, *Filename, Args);
	}

	int32 Fail(const FString& Error)
	{
		UE_LOG(LogUERLHeightFieldCommandlet, Error, TEXT("%s"), *Error);
		return 1;
	}
}

UUERLHeightFieldCommandlet::UUERLHeightFieldCommandlet(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	HelpDescription = TEXT("Bake or verify map-owned static height fields.");
	HelpUsage = TEXT("-map=/Game/Map [-atlas] [-verifyonly]");
	IsClient = false;
	IsServer = false;
	IsEditor = true;
	LogToConsole = true;
	ShowErrorCount = true;
	UseCommandletResultAsExitCode = true;
}

int32 UUERLHeightFieldCommandlet::Main(const FString& Params)
{
	TArray<FString> Tokens, Switches;
	TMap<FString, FString> Values;
	ParseCommandLine(*Params, Tokens, Switches, Values);
	const FString Map = Values.FindRef(TEXT("map"));
	if (!Map.StartsWith(TEXT("/Game/")) || !FPackageName::IsValidLongPackageName(Map))
	{
		return Fail(TEXT("Expected -map=/Game/Path/Map (long package name)."));
	}
	FString Filename;
	if (!FPackageName::TryConvertLongPackageNameToFilename(Map, Filename) || !GEditor
		|| !FEditorFileUtils::LoadMap(Filename + FPackageName::GetMapPackageExtension(), false, true))
	{
		return Fail(TEXT("Could not load map. Check Git LFS objects and map dependencies: ") + Map);
	}
	UWorld* World = GEditor->GetEditorWorldContext().World();
	if (!World || !World->PersistentLevel || World->GetOutermost()->GetName() != Map
		|| World->GetWorldPartition() || !World->GetStreamingLevels().IsEmpty())
	{
		return Fail(TEXT("Expected a loaded, non-streaming project map: ") + Map);
	}
	FAssetCompilingManager::Get().FinishAllCompilation();
	World->UpdateWorldComponents(true, false);
	World->EnsureCollisionTreeIsBuilt();
	TArray<AUERLHeightFieldBaker*> Bakers;
	for (TActorIterator<AUERLHeightFieldBaker> It(World); It; ++It) { Bakers.Add(*It); }
	const bool bVerifyOnly = Switches.Contains(TEXT("verifyonly"));
	TArray<FVector> AtlasGround;
	FString Error;
	if (Switches.Contains(TEXT("atlas"))
		&& !PrepareAtlas(*World, Map, Filename + TEXT(".atlas"), bVerifyOnly, Bakers, AtlasGround, Error))
	{
		return Fail(Error);
	}
	if (Bakers.IsEmpty()) { return Fail(TEXT("Map has no height field bindings.")); }
	TSet<UUERLStaticHeightField*> Assets;
	for (AUERLHeightFieldBaker* Baker : Bakers)
	{
		auto* Asset = Baker->HeightField.Get();
		if (!Asset || Assets.Contains(Asset) || Baker->GetLevel() != World->PersistentLevel
			|| !Asset->GetOutermost()->GetName().StartsWith(TEXT("/Game/")))
		{
			return Fail(TEXT("Each persistent binding needs its own project data asset: ") + Baker->GetPathName());
		}
		Assets.Add(Asset);
		if (bVerifyOnly)
		{
			FDataValidationContext Context;
			if (Baker->IsDataValid(Context) != EDataValidationResult::Valid)
			{
				return Fail(TEXT("Height field validation failed: ") + Baker->GetPathName());
			}
		}
		else if (!Baker->Bake(Error))
		{
			return Fail(Baker->GetPathName() + TEXT(": ") + Error);
		}
	}
	for (const FVector& Point : AtlasGround)
	{
		double Height = 0;
		int32 CoveredCount = 0;
		for (UUERLStaticHeightField* Asset : Assets)
		{
			if (Asset->Grid.TryGetWorldHeightCm(FVector2D(Point.X, Point.Y), Height)) { ++CoveredCount; }
		}
		if (CoveredCount != 1) { return Fail(TEXT("Baked atlas does not cover exactly one field at ") + Point.ToString()); }
	}
	// Do not write any package until every bake completed. Package saves themselves are not atomic as a group.
	if (!bVerifyOnly)
	{
		for (UUERLStaticHeightField* Asset : Assets)
		{
			if (!SaveAsset(Asset)) { return Fail(TEXT("Cannot save data asset ") + Asset->GetPathName()); }
		}
		if (World->GetOutermost()->IsDirty() && !FEditorFileUtils::SaveLevel(World->PersistentLevel))
		{
			return Fail(TEXT("Cannot save map ") + Map);
		}
	}
	UE_LOG(LogUERLHeightFieldCommandlet, Display, TEXT("[PASS] %s %d height field bindings in %s"),
		bVerifyOnly ? TEXT("Verified") : TEXT("Baked"), Bakers.Num(), *Map);
	return 0;
}
