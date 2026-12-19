using UnrealBuildTool;

public class UERLInterface : ModuleRules
{
	public UERLInterface(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;

		PublicDependencyModuleNames.Add("Core");

		PrivateDependencyModuleNames.Add("Json");
	}
}
