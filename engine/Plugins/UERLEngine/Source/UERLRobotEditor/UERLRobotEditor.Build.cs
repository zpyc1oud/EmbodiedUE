using UnrealBuildTool;

public class UERLRobotEditor : ModuleRules
{
	public UERLRobotEditor(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
		PrivateDependencyModuleNames.AddRange(new[]
		{
			"Core", "CoreUObject", "Engine", "Json", "AssetRegistry", "AnimationCore",
			"GeometryCore", "MeshDescription", "StaticMeshDescription", "SkeletalMeshDescription", "SkeletalMeshUtilitiesCommon",
			"PhysicsCore", "PhysicsUtilities", "RenderCore", "UERLRobot", "UnrealEd"
		});
	}
}
