#include "BossDemoBuildAssetsCommandlet.h"

#include "Animation/Skeleton.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "Misc/PackageName.h"
#include "PhysicsEngine/BodyInstance.h"
#include "PhysicsEngine/BodySetup.h"
#include "PhysicsEngine/ConstraintInstance.h"
#include "PhysicsEngine/PhysicsAsset.h"
#include "PhysicsEngine/PhysicsConstraintTemplate.h"
#include "PhysicsEngine/SkeletalBodySetup.h"
#include "ReferenceSkeleton.h"
#include "UObject/Package.h"

#include "BossDemo/BossDemoGameMode.h"
#include "BossDemo/BossDemoSpiderActor.h"
#include "Components/DirectionalLightComponent.h"
#include "Components/ExponentialHeightFogComponent.h"
#include "Components/SkyAtmosphereComponent.h"
#include "Components/SkyLightComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/DirectionalLight.h"
#include "Engine/ExponentialHeightFog.h"
#include "Engine/SkyLight.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshActor.h"
#include "GameFramework/PlayerStart.h"
#include "GameFramework/WorldSettings.h"
#include "Materials/MaterialInstanceConstant.h"
#include "Materials/MaterialInterface.h"
#include "UERLPolicyAsset.h"
#include "UERLRobotMovementComponent.h"

#if WITH_EDITOR
#include "AssetRegistry/AssetRegistryModule.h"
#include "EditorFramework/AssetImportData.h"
#include "MeshDescription.h"
#include "Rendering/SkeletalMeshLODModel.h"
#include "Rendering/SkeletalMeshModel.h"
#include "SkeletalMeshAttributes.h"
#include "UObject/SavePackage.h"
#endif

DEFINE_LOG_CATEGORY_STATIC(LogBossDemoAssets, Log, All);

namespace
{
#if WITH_EDITOR
	constexpr float DefaultBossScaleFactor = 10.0f;

	bool SaveAssetPackage(UObject* Asset)
	{
		if (!Asset)
		{
			return false;
		}
		UPackage* Pkg = Asset->GetOutermost();
		Pkg->MarkPackageDirty();
		const FString Filename = FPackageName::LongPackageNameToFilename(
			Pkg->GetName(),
			FPackageName::GetAssetPackageExtension());
		FSavePackageArgs SaveArgs;
		SaveArgs.TopLevelFlags = RF_Public | RF_Standalone;
		SaveArgs.Error = GWarn;
		return UPackage::SavePackage(Pkg, Asset, *Filename, SaveArgs);
	}

	template <typename TAsset>
	TAsset* DuplicateIntoPackage(TAsset* Source, const FString& TargetPackageName)
	{
		if (!Source)
		{
			return nullptr;
		}
		const FString AssetName = FPackageName::GetShortName(TargetPackageName);
		UPackage* Package = CreatePackage(*TargetPackageName);
		if (!Package)
		{
			return nullptr;
		}
		Package->FullyLoad();
		FObjectDuplicationParameters Params(Source, Package);
		Params.DestName = FName(*AssetName);
		Params.FlagMask = RF_AllFlags;
		Params.ApplyFlags = RF_Public | RF_Standalone;
		TAsset* Copy = Cast<TAsset>(StaticDuplicateObjectEx(Params));
		if (Copy)
		{
			FAssetRegistryModule::AssetCreated(Copy);
		}
		return Copy;
	}

	void ScaleReferenceSkeletonTranslations(FReferenceSkeleton& RefSkeleton, float Scale)
	{
		const int32 NumBones = RefSkeleton.GetRawBoneNum();
		FReferenceSkeletonModifier Modifier(RefSkeleton, nullptr);
		for (int32 BoneIdx = 0; BoneIdx < NumBones; ++BoneIdx)
		{
			FTransform Pose = RefSkeleton.GetRawRefBonePose()[BoneIdx];
			Pose.SetTranslation(Pose.GetTranslation() * Scale);
			Modifier.UpdateRefPoseTransform(BoneIdx, Pose);
		}
	}

	void ScalePhysicsAssetInPlace(UPhysicsAsset& PhysicsAsset, float Scale, float MassScale)
	{
		for (USkeletalBodySetup* BodySetup : PhysicsAsset.SkeletalBodySetups)
		{
			if (!BodySetup)
			{
				continue;
			}
			for (FKSphereElem& Sphere : BodySetup->AggGeom.SphereElems)
			{
				Sphere.Center *= Scale;
				Sphere.Radius *= Scale;
			}
			for (FKBoxElem& Box : BodySetup->AggGeom.BoxElems)
			{
				Box.Center *= Scale;
				Box.X *= Scale;
				Box.Y *= Scale;
				Box.Z *= Scale;
			}
			for (FKSphylElem& Sphyl : BodySetup->AggGeom.SphylElems)
			{
				Sphyl.Center *= Scale;
				Sphyl.Radius *= Scale;
				Sphyl.Length *= Scale;
			}
			for (FKTaperedCapsuleElem& Capsule : BodySetup->AggGeom.TaperedCapsuleElems)
			{
				Capsule.Center *= Scale;
				Capsule.Radius0 *= Scale;
				Capsule.Radius1 *= Scale;
				Capsule.Length *= Scale;
			}
			for (FKConvexElem& Convex : BodySetup->AggGeom.ConvexElems)
			{
				for (FVector& Vertex : Convex.VertexData)
				{
					Vertex *= Scale;
				}
				Convex.UpdateElemBox();
			}
			BodySetup->DefaultInstance.COMNudge *= Scale;
			if (BodySetup->DefaultInstance.bOverrideMass)
			{
				BodySetup->DefaultInstance.SetMassOverride(
					BodySetup->DefaultInstance.GetMassOverride() * MassScale, true);
			}
			BodySetup->InvalidatePhysicsData();
			BodySetup->CreatePhysicsMeshes();
		}

		for (UPhysicsConstraintTemplate* Constraint : PhysicsAsset.ConstraintSetup)
		{
			if (!Constraint)
			{
				continue;
			}
			Constraint->DefaultInstance.Pos1 *= Scale;
			Constraint->DefaultInstance.Pos2 *= Scale;
			Constraint->SetDefaultProfile(Constraint->DefaultInstance);
		}

		PhysicsAsset.UpdateBodySetupIndexMap();
		PhysicsAsset.UpdateBoundsBodiesArray();
		PhysicsAsset.MarkPackageDirty();
	}

	bool MeasureRobotMasses(
		USkeletalMesh* Mesh,
		UPhysicsAsset* PhysicsAsset,
		TArray<TPair<FName, float>>& OutBodyMasses,
		float& OutTotalMass)
	{
		OutBodyMasses.Reset();
		OutTotalMass = 0.0f;

		UWorld::InitializationValues IVS;
		IVS.InitializeScenes(true)
			.AllowAudioPlayback(false)
			.RequiresHitProxies(false)
			.CreatePhysicsScene(true)
			.CreateNavigation(false)
			.CreateAISystem(false)
			.ShouldSimulatePhysics(true)
			.EnableTraceCollision(false)
			.SetTransactional(false)
			.CreateFXSystem(false);
		UWorld* TempWorld = UWorld::CreateWorld(
			EWorldType::Inactive,
			false,
			TEXT("BossMassProbeWorld"),
			nullptr,
			false,
			ERHIFeatureLevel::Num,
			&IVS);
		if (!TempWorld)
		{
			return false;
		}

		AActor* ProbeActor = TempWorld->SpawnActor<AActor>(AActor::StaticClass(), FVector::ZeroVector, FRotator::ZeroRotator);
		USkeletalMeshComponent* SkelComp = NewObject<USkeletalMeshComponent>(ProbeActor, TEXT("ProbeSkelMesh"));
		ProbeActor->SetRootComponent(SkelComp);
		SkelComp->SetSkeletalMeshAsset(Mesh);
		SkelComp->SetPhysicsAsset(PhysicsAsset, true);
		SkelComp->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
		SkelComp->RegisterComponent();
		SkelComp->SetSimulatePhysics(true);
		SkelComp->SetAllBodiesSimulatePhysics(true);

		const FVector FootPos = SkelComp->GetBoneLocation(TEXT("tibia_rf"), EBoneSpaces::ComponentSpace);
		const FVector RootPos = SkelComp->GetBoneLocation(TEXT("base_link"), EBoneSpaces::ComponentSpace);
		UE_LOG(LogBossDemoAssets, Display,
			TEXT("Probe %s: RootToTibiaRF_cm=%.2f SkelCompBounds=%s"),
			*Mesh->GetName(),
			FVector::Distance(RootPos, FootPos),
			*SkelComp->Bounds.BoxExtent.ToString());

		for (const USkeletalBodySetup* Setup : PhysicsAsset->SkeletalBodySetups)
		{
			if (!Setup)
			{
				continue;
			}
			if (FBodyInstance* BI = SkelComp->GetBodyInstance(Setup->BoneName))
			{
				const float Mass = BI->GetBodyMass();
				OutBodyMasses.Emplace(Setup->BoneName, Mass);
				OutTotalMass += Mass;
			}
		}

		TempWorld->DestroyWorld(false);
		return !OutBodyMasses.IsEmpty();
	}

	int32 BuildBossRobotAssets(float BossScaleFactor, const TCHAR* RobotPackageFolder)
	{
		if (!FMath::IsFinite(BossScaleFactor) || BossScaleFactor < 0.1f)
		{
			UE_LOG(LogBossDemoAssets, Error, TEXT("Invalid -scale=%.4f (must be >= 0.1)"), BossScaleFactor);
			return 1;
		}
		const float BossMassScaleFactor = FMath::Pow(BossScaleFactor, 3.0f);
		USkeleton* SourceSkeleton = LoadObject<USkeleton>(
			nullptr, TEXT("/UERLEngine/Samples/PhantomX/SK_PhantomX_Skeleton.SK_PhantomX_Skeleton"));
		USkeletalMesh* SourceMesh = LoadObject<USkeletalMesh>(
			nullptr, TEXT("/UERLEngine/Samples/PhantomX/SK_PhantomX.SK_PhantomX"));
		UPhysicsAsset* SourcePA = LoadObject<UPhysicsAsset>(
			nullptr, TEXT("/UERLEngine/Samples/PhantomX/PA_PhantomX.PA_PhantomX"));
		if (!SourceSkeleton || !SourceMesh || !SourcePA)
		{
			UE_LOG(LogBossDemoAssets, Error,
				TEXT("Failed to load source PhantomX assets under /UERLEngine/Samples/PhantomX/"));
			return 1;
		}

		TArray<TPair<FName, float>> SourceMasses;
		float SourceTotalMass = 0.0f;
		if (!MeasureRobotMasses(SourceMesh, SourcePA, SourceMasses, SourceTotalMass))
		{
			UE_LOG(LogBossDemoAssets, Error, TEXT("Failed to measure source PhantomX body masses"));
			return 1;
		}
		UE_LOG(LogBossDemoAssets, Display,
			TEXT("Source PhantomX: bodies=%d constraints=%d total_mass=%.4f kg bounds=%s"),
			SourcePA->SkeletalBodySetups.Num(),
			SourcePA->ConstraintSetup.Num(),
			SourceTotalMass,
			*SourceMesh->GetImportedBounds().BoxExtent.ToString());

		const FString Folder(RobotPackageFolder);
		USkeleton* BossSkeleton = DuplicateIntoPackage<USkeleton>(
			SourceSkeleton, Folder / TEXT("SK_PhantomX_Boss_Skeleton"));
		USkeletalMesh* BossMesh = DuplicateIntoPackage<USkeletalMesh>(
			SourceMesh, Folder / TEXT("SK_PhantomX_Boss"));
		UPhysicsAsset* BossPA = DuplicateIntoPackage<UPhysicsAsset>(
			SourcePA, Folder / TEXT("PA_PhantomX_Boss"));
		if (!BossSkeleton || !BossMesh || !BossPA)
		{
			UE_LOG(LogBossDemoAssets, Error,
				TEXT("Failed to duplicate source assets into %s"), RobotPackageFolder);
			return 1;
		}

		BossMesh->PreEditChange(nullptr);
		ScaleReferenceSkeletonTranslations(BossMesh->GetRefSkeleton(), BossScaleFactor);
		BossMesh->SetSkeleton(BossSkeleton);
		BossSkeleton->RecreateBoneTree(BossMesh);
		BossSkeleton->UpdateReferencePoseFromMesh(BossMesh);
		BossMesh->CalculateInvRefMatrices();

		for (int32 LodIdx = 0; LodIdx < BossMesh->GetLODNum(); ++LodIdx)
		{
			if (BossMesh->HasMeshDescription(LodIdx))
			{
				if (FMeshDescription* MeshDesc = BossMesh->GetMeshDescription(LodIdx))
				{
					TVertexAttributesRef<FVector3f> Positions = MeshDesc->GetVertexPositions();
					for (const FVertexID VertexID : MeshDesc->Vertices().GetElementIDs())
					{
						Positions[VertexID] *= BossScaleFactor;
					}
					USkeletalMesh::FCommitMeshDescriptionParams CommitParams;
					CommitParams.bForceUpdate = true;
					CommitParams.bMarkPackageDirty = true;
					BossMesh->CommitMeshDescription(LodIdx, CommitParams);
				}
			}
			else if (FSkeletalMeshModel* ImportedModel = BossMesh->GetImportedModel())
			{
				if (ImportedModel->LODModels.IsValidIndex(LodIdx))
				{
					FSkeletalMeshLODModel& LodModel = ImportedModel->LODModels[LodIdx];
					for (FSkelMeshSection& Section : LodModel.Sections)
					{
						for (FSoftSkinVertex& Vertex : Section.SoftVertices)
						{
							Vertex.Position *= BossScaleFactor;
						}
					}
				}
			}
		}

		BossMesh->SetAssetImportData(nullptr);
		BossMesh->SetPhysicsAsset(BossPA);
		BossMesh->PostEditChange();
		BossMesh->Build();
		BossMesh->CalculateExtendedBounds();

		ScalePhysicsAssetInPlace(*BossPA, BossScaleFactor, BossMassScaleFactor);
		BossPA->SetPreviewMesh(BossMesh, true);
		BossSkeleton->SetPreviewMesh(BossMesh, true);

		TArray<TPair<FName, float>> BossMasses;
		float BossTotalMass = 0.0f;
		if (!MeasureRobotMasses(BossMesh, BossPA, BossMasses, BossTotalMass))
		{
			UE_LOG(LogBossDemoAssets, Error, TEXT("Failed to measure %.1fx Boss body masses"), BossScaleFactor);
			return 1;
		}
		const float ExpectedTotalMass = SourceTotalMass * BossMassScaleFactor;
		if (FMath::Abs(BossTotalMass - ExpectedTotalMass) > 0.05f * ExpectedTotalMass)
		{
			UE_LOG(LogBossDemoAssets, Warning,
				TEXT("Scaled Boss mass %.4f kg deviates >5%% from expected %.4f kg; applying explicit %.1fx per-body mass overrides"),
				BossTotalMass, ExpectedTotalMass, BossMassScaleFactor);
			for (const TPair<FName, float>& SrcEntry : SourceMasses)
			{
				for (USkeletalBodySetup* Setup : BossPA->SkeletalBodySetups)
				{
					if (Setup && Setup->BoneName == SrcEntry.Key)
					{
						Setup->DefaultInstance.SetMassOverride(SrcEntry.Value * BossMassScaleFactor, true);
						Setup->InvalidatePhysicsData();
						Setup->CreatePhysicsMeshes();
						break;
					}
				}
			}
			BossPA->UpdateBodySetupIndexMap();
			BossPA->UpdateBoundsBodiesArray();
			if (!MeasureRobotMasses(BossMesh, BossPA, BossMasses, BossTotalMass))
			{
				UE_LOG(LogBossDemoAssets, Error, TEXT("Re-measure failed after explicit mass override"));
				return 1;
			}
		}

		if (!SaveAssetPackage(BossSkeleton) || !SaveAssetPackage(BossPA) || !SaveAssetPackage(BossMesh))
		{
			UE_LOG(LogBossDemoAssets, Error, TEXT("Failed to save packages under %s"), RobotPackageFolder);
			return 1;
		}

		UE_LOG(LogBossDemoAssets, Display,
			TEXT("[PASS] Built %.1fx Boss assets: bones=%d bodies=%d constraints=%d mass=%.4f kg (expected=%.4f kg) bounds=%s"),
			BossScaleFactor,
			BossMesh->GetRefSkeleton().GetRawBoneNum(),
			BossPA->SkeletalBodySetups.Num(),
			BossPA->ConstraintSetup.Num(),
			BossTotalMass,
			ExpectedTotalMass,
			*BossMesh->GetImportedBounds().BoxExtent.ToString());
		return 0;
	}

	AStaticMeshActor* SpawnArenaBlock(
		UWorld& World,
		UStaticMesh* Mesh,
		UMaterialInterface* Material,
		const FVector& Location,
		const FRotator& Rotation,
		const FVector& Scale)
	{
		AStaticMeshActor* Actor = World.SpawnActor<AStaticMeshActor>(AStaticMeshActor::StaticClass(), Location, Rotation);
		if (!Actor)
		{
			return nullptr;
		}
		UStaticMeshComponent* Comp = Actor->GetStaticMeshComponent();
		Comp->SetStaticMesh(Mesh);
		if (Material)
		{
			Comp->SetMaterial(0, Material);
		}
		Comp->SetMobility(EComponentMobility::Static);
		Comp->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
		Comp->SetCollisionObjectType(ECC_WorldStatic);
		Comp->SetCollisionResponseToAllChannels(ECR_Block);
		Comp->SetWorldScale3D(Scale);
		return Actor;
	}

	int32 BuildBossArenaMap(const FString& PolicyObjectPath)
	{
		UStaticMesh* CubeMesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
		UStaticMesh* CylinderMesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cylinder.Cylinder"));
		UMaterialInterface* FloorGridMat = LoadObject<UMaterialInterface>(
			nullptr, TEXT("/Engine/BasicShapes/BasicShapeMaterial.BasicShapeMaterial"));
		UMaterialInterface* BlockMat = FloorGridMat;
		if (!CubeMesh || !CylinderMesh)
		{
			UE_LOG(LogBossDemoAssets, Error, TEXT("Failed to load /Engine/BasicShapes/{Cube,Cylinder}"));
			return 1;
		}

		UUERLPolicyAsset* PolicyAsset = nullptr;
		if (!PolicyObjectPath.IsEmpty())
		{
			const FString ResolvedPolicy = PolicyObjectPath.Contains(TEXT("."))
				? PolicyObjectPath
				: (PolicyObjectPath + TEXT(".") + FPackageName::GetShortName(PolicyObjectPath));
			PolicyAsset = LoadObject<UUERLPolicyAsset>(nullptr, *ResolvedPolicy);
			if (!PolicyAsset)
			{
				UE_LOG(LogBossDemoAssets, Error, TEXT("Failed to load Boss policy asset '%s'"), *ResolvedPolicy);
				return 1;
			}
		}

		const FString MapPackageName = TEXT("/Game/BossDemo/Maps/L_BossArena");
		UPackage* MapPackage = CreatePackage(*MapPackageName);
		if (!MapPackage)
		{
			UE_LOG(LogBossDemoAssets, Error, TEXT("Failed to create map package '%s'"), *MapPackageName);
			return 1;
		}
		MapPackage->FullyLoad();

		UWorld* ArenaWorld = UWorld::CreateWorld(EWorldType::Editor, false, TEXT("L_BossArena"), MapPackage, false);
		if (!ArenaWorld)
		{
			UE_LOG(LogBossDemoAssets, Error, TEXT("Failed to create UWorld L_BossArena"));
			return 1;
		}
		ArenaWorld->SetFlags(RF_Public | RF_Standalone);
		if (AWorldSettings* WS = ArenaWorld->GetWorldSettings())
		{
			WS->DefaultGameMode = ABossDemoGameMode::StaticClass();
		}

		// Floor (44m x 44m, top surface at Z = 0)
		SpawnArenaBlock(*ArenaWorld, CubeMesh, FloorGridMat, FVector(0.0, 0.0, -50.0), FRotator::ZeroRotator, FVector(44.0, 44.0, 1.0));

		// Perimeter walls (4m high)
		SpawnArenaBlock(*ArenaWorld, CubeMesh, BlockMat, FVector(2250.0, 0.0, 200.0), FRotator::ZeroRotator, FVector(1.0, 46.0, 4.0));
		SpawnArenaBlock(*ArenaWorld, CubeMesh, BlockMat, FVector(-2250.0, 0.0, 200.0), FRotator::ZeroRotator, FVector(1.0, 46.0, 4.0));
		SpawnArenaBlock(*ArenaWorld, CubeMesh, BlockMat, FVector(0.0, 2250.0, 200.0), FRotator::ZeroRotator, FVector(46.0, 1.0, 4.0));
		SpawnArenaBlock(*ArenaWorld, CubeMesh, BlockMat, FVector(0.0, -2250.0, 200.0), FRotator::ZeroRotator, FVector(46.0, 1.0, 4.0));

		// Central elevated combat platform (10m x 10m x 0.60m) + 4 wide gentle 11-deg ramps
		SpawnArenaBlock(*ArenaWorld, CubeMesh, BlockMat, FVector(0.0, 0.0, 30.0), FRotator::ZeroRotator, FVector(10.0, 10.0, 0.60));
		SpawnArenaBlock(*ArenaWorld, CubeMesh, BlockMat, FVector(-720.0, 0.0, 16.0), FRotator(11.0, 0.0, 0.0), FVector(4.8, 4.4, 0.30));
		SpawnArenaBlock(*ArenaWorld, CubeMesh, BlockMat, FVector(720.0, 0.0, 16.0), FRotator(-11.0, 0.0, 0.0), FVector(4.8, 4.4, 0.30));
		SpawnArenaBlock(*ArenaWorld, CubeMesh, BlockMat, FVector(0.0, -720.0, 16.0), FRotator(0.0, 0.0, -11.0), FVector(4.4, 4.8, 0.30));
		SpawnArenaBlock(*ArenaWorld, CubeMesh, BlockMat, FVector(0.0, 720.0, 16.0), FRotator(0.0, 0.0, 11.0), FVector(4.4, 4.8, 0.30));

		// 4 tactical industrial cover pillars & chest-high barricades
		const FVector PillarPositions[] = {
			FVector(-1050.0, -1050.0, 225.0),
			FVector(-1050.0, 1050.0, 225.0),
			FVector(1050.0, -1050.0, 225.0),
			FVector(1050.0, 1050.0, 225.0),
		};
		for (const FVector& Pos : PillarPositions)
		{
			SpawnArenaBlock(*ArenaWorld, CylinderMesh, BlockMat, Pos, FRotator::ZeroRotator, FVector(2.2, 2.2, 4.5));
		}
		SpawnArenaBlock(*ArenaWorld, CubeMesh, BlockMat, FVector(-850.0, -450.0, 65.0), FRotator(0.0, 18.0, 0.0), FVector(0.8, 3.2, 1.3));
		SpawnArenaBlock(*ArenaWorld, CubeMesh, BlockMat, FVector(-850.0, 450.0, 65.0), FRotator(0.0, -18.0, 0.0), FVector(0.8, 3.2, 1.3));
		SpawnArenaBlock(*ArenaWorld, CubeMesh, BlockMat, FVector(1480.0, 0.0, 65.0), FRotator::ZeroRotator, FVector(0.9, 4.0, 1.3));

		// Scattered low rubble slabs (10-16cm high) for Boss rough-terrain footwork
		SpawnArenaBlock(*ArenaWorld, CubeMesh, BlockMat, FVector(320.0, -420.0, 6.0), FRotator(0.0, 12.0, 0.0), FVector(1.8, 1.2, 0.12));
		SpawnArenaBlock(*ArenaWorld, CubeMesh, BlockMat, FVector(380.0, 480.0, 7.0), FRotator(0.0, -25.0, 0.0), FVector(2.1, 1.4, 0.14));
		SpawnArenaBlock(*ArenaWorld, CubeMesh, BlockMat, FVector(-340.0, 620.0, 6.0), FRotator(0.0, 35.0, 0.0), FVector(1.6, 1.3, 0.12));
		SpawnArenaBlock(*ArenaWorld, CubeMesh, BlockMat, FVector(-420.0, -680.0, 7.5), FRotator(0.0, -14.0, 0.0), FVector(2.2, 1.5, 0.15));

		// Lighting & Atmosphere
		ADirectionalLight* Sun = ArenaWorld->SpawnActor<ADirectionalLight>(
			ADirectionalLight::StaticClass(), FVector(0.0, 0.0, 1200.0), FRotator(-32.0f, -40.0f, 0.0f));
		if (Sun && Sun->GetLightComponent())
		{
			if (UDirectionalLightComponent* DirLight = Cast<UDirectionalLightComponent>(Sun->GetLightComponent()))
			{
				DirLight->SetIntensity(7.5f);
				DirLight->SetAtmosphereSunLight(true);
				DirLight->SetLightColor(FLinearColor(1.0f, 0.90f, 0.78f));
			}
		}
		ASkyLight* SkyLight = ArenaWorld->SpawnActor<ASkyLight>(ASkyLight::StaticClass(), FVector(0.0, 0.0, 800.0), FRotator::ZeroRotator);
		if (SkyLight && SkyLight->GetLightComponent())
		{
			SkyLight->GetLightComponent()->SetRealTimeCaptureEnabled(true);
			SkyLight->GetLightComponent()->SetIntensity(1.2f);
		}
		ArenaWorld->SpawnActor<AActor>(ASkyAtmosphere::StaticClass());
		ArenaWorld->SpawnActor<AExponentialHeightFog>(AExponentialHeightFog::StaticClass());

		// PlayerStart & Boss Spider
		APlayerStart* PlayerStart = ArenaWorld->SpawnActor<APlayerStart>(
			APlayerStart::StaticClass(), FVector(-1400.0, 0.0, 100.0), FRotator(0.0f, 0.0f, 0.0f));
		ABossDemoSpiderActor* BossActor = ArenaWorld->SpawnActor<ABossDemoSpiderActor>(
			ABossDemoSpiderActor::StaticClass(), FVector(1180.0, 0.0, 48.0), FRotator(0.0f, 180.0f, 0.0f));
		if (BossActor && BossActor->GetPolicyComponent() && PolicyAsset)
		{
			BossActor->GetPolicyComponent()->DefaultBehavior = PolicyAsset;
		}
		if (!PlayerStart || !BossActor)
		{
			UE_LOG(LogBossDemoAssets, Error, TEXT("Failed to spawn PlayerStart or BossDemoSpiderActor"));
			return 1;
		}

		FAssetRegistryModule::AssetCreated(ArenaWorld);
		MapPackage->MarkPackageDirty();
		const FString MapFilename = FPackageName::LongPackageNameToFilename(
			MapPackageName, FPackageName::GetMapPackageExtension());
		FSavePackageArgs SaveArgs;
		SaveArgs.TopLevelFlags = RF_Public | RF_Standalone;
		SaveArgs.Error = GWarn;
		if (!UPackage::SavePackage(MapPackage, ArenaWorld, *MapFilename, SaveArgs))
		{
			UE_LOG(LogBossDemoAssets, Error, TEXT("Failed to save map package '%s'"), *MapFilename);
			return 1;
		}

		UE_LOG(LogBossDemoAssets, Display, TEXT("[PASS] Built playable arena map '%s' -> %s"), *MapPackageName, *MapFilename);
		return 0;
	}
#endif
}

UBossDemoBuildAssetsCommandlet::UBossDemoBuildAssetsCommandlet(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	HelpDescription = TEXT("Build playable or training PhantomX Boss assets and the BossArena demo map.");
	HelpUsage = TEXT("-run=BossDemoBuildAssets -buildplayablerobot | -buildrobot [-scale=10.0] | -buildarena [-policy=/Game/BossDemo/DA_PhantomX_Boss3x]");
	IsClient = false;
	IsServer = false;
	IsEditor = true;
	LogToConsole = true;
	ShowErrorCount = true;
	ShowProgress = false;
	FastExit = true;
	UseCommandletResultAsExitCode = true;
}

int32 UBossDemoBuildAssetsCommandlet::Main(const FString& Params)
{
#if WITH_EDITOR
	TArray<FString> Tokens;
	TArray<FString> Switches;
	TMap<FString, FString> ParamValues;
	ParseCommandLine(*Params, Tokens, Switches, ParamValues);

	if (Switches.Contains(TEXT("buildplayablerobot")))
	{
		return BuildBossRobotAssets(3.0f, TEXT("/Game/BossDemo/Robot/Playable"));
	}

	if (Switches.Contains(TEXT("buildrobot")))
	{
		float ScaleFactor = DefaultBossScaleFactor;
		if (const FString* ScaleStr = ParamValues.Find(TEXT("scale")); ScaleStr && !ScaleStr->IsEmpty())
		{
			ScaleFactor = FCString::Atof(**ScaleStr);
		}
		return BuildBossRobotAssets(ScaleFactor, TEXT("/Game/BossDemo/Robot"));
	}

	if (Switches.Contains(TEXT("buildarena")))
	{
		const FString PolicyPath = ParamValues.FindRef(TEXT("policy"));
		return BuildBossArenaMap(PolicyPath.IsEmpty() ? TEXT("/Game/BossDemo/DA_PhantomX_Boss3x") : PolicyPath);
	}

	UE_LOG(LogBossDemoAssets, Error, TEXT("Specify -buildplayablerobot, -buildrobot, or -buildarena"));
	return 1;
#else
	return 1;
#endif
}
