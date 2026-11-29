// Copyright (c) 2026 Westward Studio. All Rights Reserved.

using AEBuildTool;

/// The AfterlightEngine editor on Android: a shared library the Hub loads and runs on its activity (see
/// engine_install.h, kEditorAndroidEntryPoint). Built only for Android.
public class EditorAndroidModule : ModuleRules
{
    public EditorAndroidModule(ReadOnlyTargetRules Target) : base(Target)
    {
        Type = ModuleType.StaticLibrary;

        PublicDependencyModuleNames.AddRange(new string[] {
            "EditorApp",
            "AndroidHost"
        });

        PrivateIncludePaths.AddRange(new string[] {
            "../../../../contracts/v2"
        });

        PublicSystemLibraries.AddRange(new string[] {
            "android:android",
            "android:log",
            "android:EGL",
            "android:GLESv3"
        });
    }
}
