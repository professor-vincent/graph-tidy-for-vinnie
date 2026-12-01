using UnrealBuildTool;

public class GraphTidyForVinnie : ModuleRules
{
	public GraphTidyForVinnie(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;

		PublicDependencyModuleNames.AddRange(new string[]
		{
			"Core",
			"CoreUObject",
			"Engine",
		});

		PrivateDependencyModuleNames.AddRange(new string[]
		{
			"InputCore",
			"Slate",
			"SlateCore",
			"UnrealEd",
			"GraphEditor",
			"KismetWidgets",
			"BlueprintGraph",
			"DeveloperSettings",
			"ToolMenus",
		});
	}
}
