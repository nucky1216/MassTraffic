// Copyright Epic Games, Inc. All Rights Reserved.

using UnrealBuildTool;

public class TrafficSIm : ModuleRules
{
	public TrafficSIm(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = ModuleRules.PCHUsageMode.UseExplicitOrSharedPCHs;
		
		PublicIncludePaths.AddRange(
			new string[] {
				// ... add public include paths required here ...
			}
			);
			
		
		PrivateIncludePaths.AddRange(
			new string[] {
				// ... add other private include paths required here ...
			}
			);
			
		
		PublicDependencyModuleNames.AddRange(
			new string[]
			{
				"Core",

                "MassSpawner",
				// ... add other public dependencies that you statically link with here ...
			}
			);
			
		
		PrivateDependencyModuleNames.AddRange(
			new string[]
			{
				"CoreUObject",
				"Engine",
				"Slate",
				"Json",
				"SlateCore",
                "StructUtils",
				"MassEntity",
				"MassSimulation",
				"MassZoneGraphNavigation",
				"ZoneGraph",
                "MassCommon",
				"MassActors",
				"MassRepresentation",
                "CesiumRuntime",
				"MassLOD",
                "HTTP",
				"JsonLibrary",
				"UMG",
				"ProceduralMeshComponent",
				"Niagara",
				"PhysicsCore",
				"MassCrowd"
				// ... add private dependencies that you statically link with here ...
			}
			);
		
		
		DynamicallyLoadedModuleNames.AddRange(
			new string[]
			{
				// ... add any modules that your module loads dynamically here ...
			}
			);

		if (Target.bBuildEditor)
		{
			PrivateDependencyModuleNames.AddRange(new string[] { "UnrealEd", "InputCore", "AssetRegistry", "RHI", "MeshDescription", "StaticMeshDescription" });
		}
	}
}
