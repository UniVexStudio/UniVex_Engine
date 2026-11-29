// Copyright (c) 2026 Westward Studio. All Rights Reserved.

using AEBuildTool;

public class ObjectsCanvasModule : ModuleRules
{
    public ObjectsCanvasModule(ReadOnlyTargetRules Target) : base(Target)
    {
        Type = ModuleType.StaticLibrary;

        PublicDependencyModuleNames.AddRange(new string[] {
            "Math",
            "Component",
            "Entity",
        });

        PrivateDependencyModuleNames.AddRange(new string[] {

        });
    }
}
