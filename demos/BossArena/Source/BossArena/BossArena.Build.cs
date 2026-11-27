using UnrealBuildTool;

public class BossArena : ModuleRules
{
	public BossArena(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
		PublicDependencyModuleNames.AddRange(new string[]
		{
			"Core",
			"CoreUObject",
			"Engine",
			"InputCore",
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
