using UnrealBuildTool;

public class UERLPolicyEditor : ModuleRules
{
	public UERLPolicyEditor(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
		PublicDependencyModuleNames.AddRange(new[]
		{
			"Core",
			"CoreUObject",
			"Engine",
			"UERLPolicy",
			"UERLRobot",
		});
		PrivateDependencyModuleNames.AddRange(new[]
		{
			"AdvancedPreviewScene",
			"AssetDefinition",
			"AssetRegistry",
			"AssetTools",
			"BlueprintGraph",
			"ContentBrowser",
			"DataValidation",
			"DesktopPlatform",
			"EditorFramework",
			"EditorSubsystem",
			"InputCore",
			"Json",
			"Kismet",
			"KismetCompiler",
			"LevelEditor",
			"MessageLog",
			"Projects",
			"PropertyEditor",
			"Slate",
			"SlateCore",
			"ToolMenus",
			"UnrealEd",
		});
	}
}
