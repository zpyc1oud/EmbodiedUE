#include "Misc/AutomationTest.h"

#include "UERLPhysicsTypes.h"

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLGenericRobotContactStateTest,
	"UERL.Unit.Robot.GenericContact.StateLifecycle",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLGenericRobotContactStateTest::RunTest(const FString& Parameters)
{
	FUERLPhysicsContacts Contacts;
	Contacts.Resize(2, 3);
	TestEqual(TEXT("flattened contact buffer matches NumSlots * BodiesPerSlot"), Contacts.NetForceNewtons.Num(), 6);
	TestEqual(TEXT("body 0 starts without ground support"), Contacts.bGroundSupported[Contacts.BodyOffset(0, 0)], static_cast<uint8>(0));
	TestEqual(TEXT("body 2 starts without contact"), Contacts.bInContact[Contacts.BodyOffset(0, 2)], static_cast<uint8>(0));

	const int32 Slot0Body2 = Contacts.BodyOffset(0, 2);
	const int32 Slot1Body1 = Contacts.BodyOffset(1, 1);
	Contacts.NetForceNewtons[Slot0Body2] = FVector(0.0, 0.0, 120.0);
	Contacts.NormalForceNewtons[Slot0Body2] = 120.0f;
	Contacts.bInContact[Slot0Body2] = 1;
	Contacts.bGroundSupported[Slot0Body2] = 1;
	Contacts.ContactAgeSteps[Slot0Body2] = 4;

	Contacts.NetForceNewtons[Slot1Body1] = FVector(0.0, 0.0, 80.0);
	Contacts.NormalForceNewtons[Slot1Body1] = 80.0f;
	Contacts.bInContact[Slot1Body1] = 1;
	Contacts.bGroundSupported[Slot1Body1] = 1;
	Contacts.ContactAgeSteps[Slot1Body1] = 2;

	// Resize with identical dimensions must preserve existing slot data.
	Contacts.Resize(2, 3);
	TestEqual(TEXT("idempotent Resize preserves Slot 0 support"), Contacts.bGroundSupported[Slot0Body2], static_cast<uint8>(1));
	TestEqual(TEXT("idempotent Resize preserves Slot 1 support"), Contacts.bGroundSupported[Slot1Body1], static_cast<uint8>(1));

	// ClearSlot must clear only the targeted slot and leave other slots untouched.
	Contacts.ClearSlot(0);
	TestEqual(TEXT("ClearSlot clears Slot 0 contact flag"), Contacts.bInContact[Slot0Body2], static_cast<uint8>(0));
	TestEqual(TEXT("ClearSlot clears Slot 0 support flag"), Contacts.bGroundSupported[Slot0Body2], static_cast<uint8>(0));
	TestTrue(TEXT("ClearSlot clears Slot 0 force"), Contacts.NetForceNewtons[Slot0Body2].IsNearlyZero());
	TestEqual(TEXT("ClearSlot leaves Slot 1 support intact"), Contacts.bGroundSupported[Slot1Body1], static_cast<uint8>(1));
	TestTrue(TEXT("ClearSlot leaves Slot 1 force intact"), FMath::IsNearlyEqual(Contacts.NormalForceNewtons[Slot1Body1], 80.0f, 1.0e-5f));

	// ClearStep resets all per-step contact flags and forces across slots.
	Contacts.ClearStep();
	TestEqual(TEXT("ClearStep clears Slot 1 contact flag"), Contacts.bInContact[Slot1Body1], static_cast<uint8>(0));
	TestEqual(TEXT("ClearStep clears Slot 1 support flag"), Contacts.bGroundSupported[Slot1Body1], static_cast<uint8>(0));
	TestTrue(TEXT("ClearStep clears Slot 1 force"), Contacts.NetForceNewtons[Slot1Body1].IsNearlyZero());

	AddInfo(TEXT("[VERIFY] AC-UE-UNIT-ROBOT-CONTACT-001: FUERLPhysicsContacts supports per-slot isolation and step-boundary clearing"));
	return true;
}

#endif
