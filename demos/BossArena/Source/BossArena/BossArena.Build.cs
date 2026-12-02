using UnrealBuildTool;

public class BossArena : ModuleRules
{
	public BossArena(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
		PublicDependencyModuleNames.AddRange(new string[]
		{
			"AIModule",
			"Core",
			"CoreUObject",
			"Engine",
			"GameplayTasks",
			"InputCore",
			"NavigationSystem",
			"PhysicsCore",
			"Slate",
			"SlateCore",
			"UERLPolicy",
			"UERLRobot",
		});
		if (Target.bBuildEditor)
		{
			PrivateDependencyModuleNames.AddRange(new string[]
			{
				"AssetRegistry",
				"MeshDescription",
				"SkeletalMeshDescription",
				"UnrealEd",
			});
		}
	}
}
