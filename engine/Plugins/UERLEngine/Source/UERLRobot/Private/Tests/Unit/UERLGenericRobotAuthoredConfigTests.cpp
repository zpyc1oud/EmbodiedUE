#include "Misc/AutomationTest.h"
#include "Modules/ModuleManager.h"

#include "UERLGenericRobotProvider.h"
#include "UERLRegistry.h"

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLGenericRobotAuthoredConfigTest,
	"UERL.Unit.Robot.GenericSkeletalMesh.AuthoredActorConfig",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLGenericRobotAuthoredConfigTest::RunTest(const FString& Parameters)
{
	FModuleManager::Get().LoadModuleChecked(TEXT("UERLRobot"));
	FString Error;
	const TSharedPtr<IUERLRobotFactory> Factory = FUERLRobotRegistry::Get().Resolve(
		UERLGenericRobot::RobotId, Error);
	TestTrue(TEXT("generic factory is registered"), Factory.IsValid());
	if (!Factory)
	{
		return false;
	}

	FUERLProviderConfig Input;
	Input.AssetPath = TEXT("/Game/Robots/CartPole/SKM_CartPole.SKM_CartPole");
	Input.Scalars.Add(UERLGenericRobot::ClaimAuthoredActor, 1.0);
	FUERLProviderConfig Effective;
	TestTrue(TEXT("generic Robot accepts the explicit authored-Actor mode"),
		Factory->ValidateConfig(Input, Effective, Error));
	Input.Scalars.Add(TEXT("robot.unowned"), 1.0);
	TestFalse(TEXT("generic Robot rejects unknown provider scalars"),
		Factory->ValidateConfig(Input, Effective, Error));
	return true;
}

#endif
