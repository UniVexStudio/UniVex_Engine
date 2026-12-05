// Copyright (c) 2026 Westward Studio. All Rights Reserved.

using AEBuildTool;

// PoseDrive's runtime: configuration, plugin identity and (in later phases) the pose database, search, movement,
// trajectory, environment, traversal, interaction and takedown systems. It is a module of its own: the plugin folder
// holds a plugin.json, so AEBT never gives these files to the "Plugins" module that contains the folder.
public class PoseDriveRuntimeModule : ModuleRules
{
    public PoseDriveRuntimeModule(ReadOnlyTargetRules Target) : base(Target)
    {
        Type = ModuleType.StaticLibrary;

        PublicDependencyModuleNames.AddRange(new string[] {
            "Plugins",
            "Math",
            "Asset",
            "Objects3D",
            "Threading",
        });
    }
}
