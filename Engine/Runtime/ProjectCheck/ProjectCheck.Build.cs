// Copyright (c) 2026 Westward Studio. All Rights Reserved.

using AEBuildTool;

public class ProjectCheckModule : ModuleRules
{
    public ProjectCheckModule(ReadOnlyTargetRules Target) : base(Target)
    {
        Type = ModuleType.StaticLibrary;

        PublicDependencyModuleNames.AddRange(new string[] {
            "Asset",
        });

        ExcludedFiles.AddRange(new string[] {
            "main.cpp"
        });
    }
}
