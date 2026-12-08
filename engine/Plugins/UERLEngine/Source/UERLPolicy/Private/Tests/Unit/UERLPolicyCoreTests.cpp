#include "Misc/AutomationTest.h"
#include "UERLPolicyCore.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyCoreBlendRampTest,
	"UERL.Unit.Policy.Core.BlendRamp",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FUERLPolicyCoreBlendRampTest::RunTest(const FString& Parameters)
{
	FUERLScalarBlendRamp Ramp;
	Ramp.BeginBlendIn(1.0f, 0.5f);
	TestTrue(TEXT("Blend-in starts at 0"), FMath::IsNearlyZero(Ramp.Value()));
	TestTrue(TEXT("Blend-in is active"), Ramp.IsBlending());

	Ramp.Advance(0.25f);
	TestTrue(TEXT("Halfway smoothstep equals 0.5"), FMath::IsNearlyEqual(Ramp.Value(), 0.5f, 1e-4f));

	Ramp.Advance(0.25f);
	TestTrue(TEXT("Completed blend-in reaches 1.0"), FMath::IsNearlyEqual(Ramp.Value(), 1.0f, 1e-5f));
	TestFalse(TEXT("Completed blend-in stops blending"), Ramp.IsBlending());

	Ramp.SetTarget(5.0f, 0.0f, 0.0f, 2.0f);
	TestTrue(TEXT("Out-of-range target clamps to 2.0"), FMath::IsNearlyEqual(Ramp.Value(), 2.0f, 1e-5f));

	Ramp.SyncExternalProperty(0.25f, 0.0f, 2.0f);
	TestTrue(TEXT("External property change snaps ramp"), FMath::IsNearlyEqual(Ramp.Value(), 0.25f, 1e-5f));
	return true;
}
