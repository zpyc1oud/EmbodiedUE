#include "Misc/AutomationTest.h"

#include "Engine/SkeletalMesh.h"
#include "UERLTopologyReflector.h"
#include "UERLTopologyReflectionInternal.h"

#include "PhysicsEngine/ConstraintInstance.h"
#include "PhysicsEngine/PhysicsAsset.h"
#include "PhysicsEngine/PhysicsConstraintTemplate.h"
#include "PhysicsEngine/SkeletalBodySetup.h"

#if WITH_DEV_AUTOMATION_TESTS


IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLTopologyReflectorCartPoleAssetTest,
	"UERL.Integration.Robot.TopologyReflector.CartPoleAsset",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLTopologyReflectorCartPoleAssetTest::RunTest(const FString& Parameters)
{
	USkeletalMesh* Mesh = LoadObject<USkeletalMesh>(
		nullptr, TEXT("/Game/Robots/CartPole/SKM_CartPole.SKM_CartPole"));
	TestNotNull(TEXT("CartPole SkeletalMesh loads"), Mesh);
	if (!Mesh)
	{
		return false;
	}

	UPhysicsAsset* PhysicsAsset = Mesh->GetPhysicsAsset();
	TestNotNull(TEXT("CartPole SkeletalMesh has a PhysicsAsset"), PhysicsAsset);
	if (!PhysicsAsset)
	{
		return false;
	}

	FUERLRobotTopology Topology;
	FString Error;
	TestTrue(TEXT("CartPole asset topology reflects"), FUERLTopologyReflector::ReflectSkeletalMesh(Mesh, Topology, Error));
	if (!Error.IsEmpty())
	{
		AddInfo(Error);
		return false;
	}

	const int32 BaseIndex = Topology.BodyNames.IndexOfByKey(FName(TEXT("base")));
	const int32 CartIndex = Topology.BodyNames.IndexOfByKey(FName(TEXT("cart")));
	const int32 PoleIndex = Topology.BodyNames.IndexOfByKey(FName(TEXT("pole")));
	TestEqual(TEXT("CartPole has three bodies"), Topology.BodyNames.Num(), 3);
	TestEqual(TEXT("CartPole root is base"), Topology.RootBodyIndex, BaseIndex);
	TestTrue(TEXT("CartPole has a fixed base"), Topology.bFixedBase);
	TestTrue(TEXT("CartPole body names are present"), BaseIndex != INDEX_NONE && CartIndex != INDEX_NONE && PoleIndex != INDEX_NONE);
	if (Topology.Joints.Num() != 2 || BaseIndex == INDEX_NONE || CartIndex == INDEX_NONE || PoleIndex == INDEX_NONE)
	{
		return false;
	}

	bool bCartJointFound = false;
	bool bPoleJointFound = false;
	for (const FUERLJointTopology& Joint : Topology.Joints)
	{
		if (Joint.ParentBodyIndex == BaseIndex && Joint.ChildBodyIndex == CartIndex)
		{
			bCartJointFound = true;
			TestEqual(TEXT("CartPole cart coordinate is prismatic"), Joint.Coordinate, EUERLJointCoordinate::LinearX);
			TestEqual(TEXT("CartPole cart coordinate type is prismatic"), Joint.CoordinateType, EUERLJointCoordinateType::Prismatic);
		}
		if (Joint.ParentBodyIndex == CartIndex && Joint.ChildBodyIndex == PoleIndex)
		{
			bPoleJointFound = true;
			TestEqual(TEXT("CartPole pole coordinate is revolute"), Joint.Coordinate, EUERLJointCoordinate::Twist);
			TestEqual(TEXT("CartPole pole coordinate type is revolute"), Joint.CoordinateType, EUERLJointCoordinateType::Revolute);
		}
	}
	TestTrue(TEXT("CartPole has base-to-cart joint"), bCartJointFound);
	TestTrue(TEXT("CartPole has cart-to-pole joint"), bPoleJointFound);
	AddInfo(TEXT("[VERIFY] AC-UE-INTEGRATION-ROBOT-TOPO-005: reflects the real CartPole PhysicsAsset"));
	return true;
}

#endif
