#include "Misc/AutomationTest.h"
#include "Modules/ModuleManager.h"

#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshActor.h"
#include "Components/StaticMeshComponent.h"
#include "PreviewScene.h"

#include "Misc/Paths.h"
#include "UERLPolicyController.h"
#include "UERLSkeletalMeshRobotRuntime.h"
#include "Misc/FileHelper.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"

#if WITH_DEV_AUTOMATION_TESTS


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FUERLFreshExportGameTest,
	"UERL.E2E.Policy.FreshExport", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FUERLFreshExportGameTest::RunTest(const FString&)
{
	// The owning Python E2E must supply its newly trained/exported CartPole policy.
	FString SmokeArtifact;
	if (!TestTrue(TEXT("fresh artifact argument is required"),
		FParse::Value(FCommandLine::Get(), TEXT("uerlinputartifact="), SmokeArtifact))) { return false; }
	FModuleManager::Get().LoadModuleChecked(TEXT("UERLRobot"));
	FPreviewScene Scene(FPreviewScene::ConstructionValues().SetCreateDefaultLighting(false)
		.SetCreatePhysicsScene(true).ShouldSimulatePhysics(true).SetTransactional(false).SetEditor(false));
	UWorld* World = Scene.GetWorld();
	if (!TestNotNull(TEXT("world"), World)) { return false; }
	FUERLPolicyControllerConfig Config;
	Config.ArtifactPath = SmokeArtifact;
	Config.AssetPath = TEXT("/Game/Robots/CartPole/SKM_CartPole.SKM_CartPole");
	Config.bClaimAuthoredActor = false;
	FUERLPolicyController Controller;
	FString Error;
	if (!TestTrue(TEXT("fresh training export initializes"), Controller.Initialize(*World, Config, Error)))
	{ AddError(Error); return false; }
	TestTrue(TEXT("fresh policy bootstrap inference"), Controller.Step({}, {1.0/60.0, 0}, Error, false, true));
	TestEqual(TEXT("CartPole observation width"), Controller.LastObservation().Num(), 4);
	TestEqual(TEXT("CartPole action width"), Controller.LastAction().Num(), 1);
	for (float Value : Controller.LastAction()) { TestTrue(TEXT("finite fresh inference"), FMath::IsFinite(Value)); }
	Controller.Shutdown();
	return true;
}

namespace UERLPolicyControllerTestsPrivate
{
	constexpr TCHAR CartPoleRobotAsset[] = TEXT("/Game/Robots/CartPole/SKM_CartPole.SKM_CartPole");

	bool ResolveControllerCorpusPath(FString& OutPath, FString& OutError)
	{
		TArray<FString> Candidates;
		Candidates.Add(FPaths::ConvertRelativePathToFull(FPaths::Combine(
			FPaths::ProjectDir(),
			TEXT(".."),
			TEXT("tests"),
			TEXT("parity"),
			TEXT("cases"),
			TEXT("controller"),
			TEXT("cartpole_controller.uerlpol"))));
		Candidates.Add(FPaths::ConvertRelativePathToFull(FPaths::Combine(
			FPaths::ProjectDir(),
			TEXT("tests"),
			TEXT("parity"),
			TEXT("cases"),
			TEXT("controller"),
			TEXT("cartpole_controller.uerlpol"))));

		for (const FString& Candidate : Candidates)
		{
			if (FPaths::FileExists(Candidate))
			{
				OutPath = Candidate;
				return true;
			}
		}

		OutError = TEXT("controller corpus artifact not found; tried:");
		for (const FString& Candidate : Candidates)
		{
			OutError += FString::Printf(TEXT("\n  %s"), *Candidate);
		}
		return false;
	}

	AActor* SpawnGround(UWorld& World)
	{
		UStaticMesh* Cube = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
		if (!Cube)
		{
			return nullptr;
		}
		AStaticMeshActor* Ground = World.SpawnActor<AStaticMeshActor>(
			AStaticMeshActor::StaticClass(), FVector(0.0, 0.0, -50.0), FRotator::ZeroRotator);
		if (!Ground)
		{
			return nullptr;
		}
		UStaticMeshComponent* Component = Ground->GetStaticMeshComponent();
		Component->SetStaticMesh(Cube);
		Component->SetMobility(EComponentMobility::Static);
		Component->SetCollisionObjectType(ECC_WorldStatic);
		Component->SetCollisionResponseToChannel(ECC_PhysicsBody, ECR_Block);
		Component->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
		Component->SetWorldScale3D(FVector(10.0, 10.0, 0.5));
		return Ground;
	}

}



#endif
