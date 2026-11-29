// Copyright (c) 2026 Westward Studio. All Rights Reserved.

using AEBuildTool;

public class EditorAppModule : ModuleRules
{
    public EditorAppModule(ReadOnlyTargetRules Target) : base(Target)
    {
        Type = ModuleType.StaticLibrary;

        PublicDependencyModuleNames.AddRange(new string[] {
            "EditorCore",
            "Viewport",
            "Engine",
            "World",
            "Pack"
        });

        // The product editor entry point lives at Engine/App/Internal/editor/
        ExtraSourceDirectories.AddRange(new string[] {
            "../../App/Internal/editor"
        });

        PublicIncludePaths.AddRange(new string[] {
            "../../App/Internal/editor",
            "../../App/Internal/editor/viewports"
        });

        PublicSystemLibraries.AddRange(new string[] {
            "GL",
            "GLX",
            "X11"
        });
    }
}
