#include "Tests/Unit/UERLPolicyEditorTestHelpers.h"

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLBehaviorVerificationAndComparisonTest,
	"UERL.Integration.Policy.Editor.BehaviorVerificationAndReimportComparison",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLBehaviorVerificationAndComparisonTest::RunTest(const FString& Parameters)
{
	using namespace UERLPolicyEditorTest;
	(void)Parameters;
	struct FScopedSyncPhysics5ms
	{
		FScopedSyncPhysics5ms()
		{
			if (UPhysicsSettings* Settings = GetMutableDefault<UPhysicsSettings>())
			{
				bValid = true;
				OldAsync = Settings->bTickPhysicsAsync;
				OldAsyncDt = Settings->AsyncFixedTimeStepSize;
				OldSubstep = Settings->bSubstepping;
				OldSubstepAsync = Settings->bSubsteppingAsync;
				OldSubstepDt = Settings->MaxSubstepDeltaTime;
				OldMaxSubsteps = Settings->MaxSubsteps;
				OldMinDt = Settings->MinPhysicsDeltaTime;

				Settings->bTickPhysicsAsync = false;
				Settings->bSubstepping = true;
				Settings->bSubsteppingAsync = false;
				Settings->MaxSubstepDeltaTime = 0.005f;
				Settings->MaxSubsteps = 10;
				Settings->MinPhysicsDeltaTime = 0.0f;
			}
		}

		~FScopedSyncPhysics5ms()
		{
			if (bValid)
			{
				if (UPhysicsSettings* Settings = GetMutableDefault<UPhysicsSettings>())
				{
					Settings->bTickPhysicsAsync = OldAsync;
					Settings->AsyncFixedTimeStepSize = OldAsyncDt;
					Settings->bSubstepping = OldSubstep;
					Settings->bSubsteppingAsync = OldSubstepAsync;
					Settings->MaxSubstepDeltaTime = OldSubstepDt;
					Settings->MaxSubsteps = OldMaxSubsteps;
					Settings->MinPhysicsDeltaTime = OldMinDt;
				}
			}
		}

		bool bValid = false;
		bool OldAsync = false;
		float OldAsyncDt = 0.0f;
		bool OldSubstep = false;
		bool OldSubstepAsync = false;
		float OldSubstepDt = 0.0f;
		int32 OldMaxSubsteps = 0;
		float OldMinDt = 0.0f;
	} PhysicsGuard;

	UUERLPolicyAsset* Shipped = LoadShippedPolicyForDetails();
	if (!TestNotNull(TEXT("shipped planar policy for behavior verification"), Shipped))
	{
		return false;
	}
	UUERLPolicyEditorSubsystem* Subsystem = GEditor ? GEditor->GetEditorSubsystem<UUERLPolicyEditorSubsystem>() : nullptr;
	if (!TestNotNull(TEXT("UERLPolicyEditorSubsystem available"), Subsystem))
	{
		return false;
	}

	UUERLPolicyAsset* Asset = DuplicateObject(Shipped, GetTransientPackage());
	if (!TestNotNull(TEXT("transient policy copy created"), Asset))
	{
		return false;
	}
	FPropertyEditorModule& PropertyEditor = FModuleManager::LoadModuleChecked<FPropertyEditorModule>(TEXT("PropertyEditor"));

	// 1. Before running behavior check: Binding is Valid, Behavior Verification is Not Verified.
	const FString InitialDetails = ReadCustomDetailsText(PropertyEditor, Asset);
	TestTrue(TEXT("policy Details shows valid TargetMesh binding before behavior check"),
		InitialDetails.Contains(TEXT("Binding: Valid")));
	TestTrue(TEXT("policy Details separates Behavior Verification as Not Verified initially"),
		InitialDetails.Contains(TEXT("Behavior Verification: Not Verified")));

	// 2. Run synchronous Stand / Forward / Turn / Stop behavior verification.
	const FUERLBehaviorVerificationReport Report1 = Subsystem->RunBehaviorVerification(Asset, /*bRecordHistory=*/true);
	TestEqual(TEXT("behavior verification passes all phases"), Report1.Status, EUERLBehaviorVerificationStatus::Passed);
	TestEqual(TEXT("planar policy runs 4 standard verification phases"), Report1.Phases.Num(), 4);
	for (const FUERLBehaviorPhaseResult& Phase : Report1.Phases)
	{
		TestTrue(FString::Printf(TEXT("phase '%s' passes (%s)"), *Phase.PhaseName.ToString(), *Phase.Summary), Phase.bPassed);
	}
	TestTrue(TEXT("verified policy Details shows Verified (Pass)"),
		ReadCustomDetailsText(PropertyEditor, Asset).Contains(TEXT("Behavior Verification: Verified (Pass)")));

	// 3. Mutating ArtifactBytes must mark previous verification Stale immediately.
	const FUERLBehaviorVerificationReport* Latest = nullptr;
	const FUERLBehaviorVerificationReport* Previous = nullptr;
	const TArray<uint8> OriginalBytes = Asset->ArtifactBytes;
	Asset->ArtifactBytes.Add(0);
	TestEqual(TEXT("mutating policy bytes marks verification Stale"),
		Subsystem->GetVerificationStatus(*Asset, Latest, Previous),
		EUERLBehaviorVerificationStatus::Stale);
	TestTrue(TEXT("Details reflects Stale verification state"),
		ReadCustomDetailsText(PropertyEditor, Asset).Contains(TEXT("Behavior Verification: Stale")));
	Asset->ArtifactBytes = OriginalBytes;

	// 4. Mutating PhysicsAsset body mass on a transient copy also invalidates fingerprint to Stale.
	USkeletalMesh* DupMesh = Asset->TargetMesh ? DuplicateObject(Asset->TargetMesh.Get(), GetTransientPackage()) : nullptr;
	UPhysicsAsset* DupPhys = (DupMesh && DupMesh->GetPhysicsAsset())
		? DuplicateObject(DupMesh->GetPhysicsAsset(), GetTransientPackage())
		: nullptr;
	if (DupMesh && DupPhys && !DupPhys->SkeletalBodySetups.IsEmpty() && DupPhys->SkeletalBodySetups[0])
	{
		DupPhys->SkeletalBodySetups[0]->DefaultInstance.MassScale *= 1.05f;
		DupMesh->SetPhysicsAsset(DupPhys);
		Asset->TargetMesh = DupMesh;
		TestEqual(TEXT("mutating PhysicsAsset body mass marks verification Stale"),
			Subsystem->GetVerificationStatus(*Asset, Latest, Previous),
			EUERLBehaviorVerificationStatus::Stale);
		Asset->TargetMesh = Shipped->TargetMesh;
	}

	// 5. Updating UPhysicsSettings marks verification Stale, then re-running computes delta vs prev.
	if (UPhysicsSettings* Settings = GetMutableDefault<UPhysicsSettings>())
	{
		Settings->MaxSubstepDeltaTime = 0.004f;
		Settings->MaxSubsteps = 12;
	}
	TestEqual(TEXT("changing UPhysicsSettings marks verification Stale"),
		Subsystem->GetVerificationStatus(*Asset, Latest, Previous),
		EUERLBehaviorVerificationStatus::Stale);

	const FUERLBehaviorVerificationReport Report2 = Subsystem->RunBehaviorVerification(Asset, /*bRecordHistory=*/true);
	TestEqual(TEXT("second behavior verification run passes"), Report2.Status, EUERLBehaviorVerificationStatus::Passed);
	TestEqual(TEXT("status is Passed after re-run"),
		Subsystem->GetVerificationStatus(*Asset, Latest, Previous),
		EUERLBehaviorVerificationStatus::Passed);
	TestNotNull(TEXT("previous verification snapshot retained for comparison"), Previous);
	const FString ComparisonSummary = Latest ? Latest->FormatMultilineSummary(Previous) : FString();
	TestTrue(TEXT("comparison summary includes delta vs prev metrics"),
		ComparisonSummary.Contains(TEXT("delta vs prev:")));

	// 6. Verify ACharacter and AUERLRobotPawn coexist in the same UWorld and standard locomotion input drives movement & stop cleanly.
	TUniquePtr<FPreviewScene> CoexistScene = MakeUnique<FPreviewScene>(
		FPreviewScene::ConstructionValues()
			.SetCreateDefaultLighting(false)
			.SetCreatePhysicsScene(true)
			.ShouldSimulatePhysics(true));
	UWorld* CoexistWorld = CoexistScene->GetWorld();
	UStaticMesh* CubeMesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
	if (!TestNotNull(TEXT("coexistence preview world"), CoexistWorld) || !TestNotNull(TEXT("cube mesh"), CubeMesh))
	{
		return false;
	}
	if (CubeMesh->IsCompiling())
	{
		FStaticMeshCompilingManager::Get().FinishCompilation({ CubeMesh });
	}
	FActorSpawnParameters SpawnParams;
	SpawnParams.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
	AStaticMeshActor* Ground = CoexistWorld->SpawnActor<AStaticMeshActor>(
		FVector(0.0, 0.0, -25.0), FRotator::ZeroRotator, SpawnParams);
	if (Ground && Ground->GetStaticMeshComponent())
	{
		UStaticMeshComponent* GroundComp = Ground->GetStaticMeshComponent();
		GroundComp->SetStaticMesh(CubeMesh);
		GroundComp->SetMobility(EComponentMobility::Static);
		GroundComp->SetCollisionObjectType(ECC_WorldStatic);
		GroundComp->SetCollisionResponseToAllChannels(ECR_Block);
		GroundComp->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
		GroundComp->SetWorldScale3D(FVector(40.0, 40.0, 0.5));
	}

	ACharacter* CoexistingChar = CoexistWorld->SpawnActor<ACharacter>(
		FVector(300.0, 0.0, 100.0), FRotator::ZeroRotator, SpawnParams);
	const double RobotSpawnZ = UERLPolicyBehaviorVerifier::ComputeRecommendedSpawnHeightCm(*Asset);
	AUERLRobotPawn* CoexistingRobot = CoexistWorld->SpawnActor<AUERLRobotPawn>(
		FVector(0.0, 0.0, RobotSpawnZ), FRotator::ZeroRotator, SpawnParams);
	if (!TestNotNull(TEXT("coexisting ACharacter spawned"), CoexistingChar)
		|| !TestNotNull(TEXT("coexisting AUERLRobotPawn spawned"), CoexistingRobot))
	{
		return false;
	}
	CoexistingRobot->RobotMesh->SetSkeletalMesh(Shipped->TargetMesh);
	CoexistingRobot->RobotMovement->DefaultBehavior = Asset;
	CoexistingRobot->RobotMovement->CommandSmoothingRate = 0.0f;
	CoexistingRobot->RobotMovement->Activate(false);
	TestEqual(TEXT("coexisting robot Pawn activates beside ACharacter"),
		CoexistingRobot->RobotMovement->GetRobotState(),
		EUERLRobotState::Active);

	for (int32 Tick = 0; Tick < 15; ++Tick)
	{
		CoexistingRobot->AddMovementInput(FVector(1.0, 0.0, 0.0), 1.0f);
		CoexistWorld->Tick(ELevelTick::LEVELTICK_All, 0.010f);
		++GFrameCounter;
	}
	TestTrue(TEXT("AddMovementInput drives positive forward locomotion command"),
		CoexistingRobot->RobotMovement->GetCurrentLocomotionCommandUE().ForwardCmPerSec > 5.0f);

	for (int32 Tick = 0; Tick < 15; ++Tick)
	{
		CoexistingRobot->RobotMovement->RequestPathMove(FVector(80.0, 0.0, 0.0));
		CoexistWorld->Tick(ELevelTick::LEVELTICK_All, 0.010f);
		++GFrameCounter;
	}
	TestTrue(TEXT("RequestPathMove drives positive forward locomotion command"),
		CoexistingRobot->RobotMovement->GetCurrentLocomotionCommandUE().ForwardCmPerSec > 5.0f);

	CoexistingRobot->RobotMovement->StopActiveMovement();
	for (int32 Tick = 0; Tick < 15; ++Tick)
	{
		CoexistWorld->Tick(ELevelTick::LEVELTICK_All, 0.010f);
		++GFrameCounter;
	}
	TestTrue(TEXT("StopActiveMovement clears forward locomotion command"),
		FMath::Abs(CoexistingRobot->RobotMovement->GetCurrentLocomotionCommandUE().ForwardCmPerSec) < 5.0f);
	TestNotNull(TEXT("coexisting ACharacter retains UCharacterMovementComponent"),
		CoexistingChar->GetCharacterMovement());

	CoexistScene.Reset();
	AddInfo(TEXT("[VERIFY] Behavior verification, staleness detection, delta comparison, and ACharacter + AUERLRobotPawn coexistence pass"));
	return true;
}

#endif
