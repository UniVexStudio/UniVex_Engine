// Copyright (c) 2026 Westward Studio. All Rights Reserved.

using AEBuildTool;

/// libae_android.so: the Android runtime APK's native code (see Engine/Tools/android/build_apk.py).
public class AEAndroidTarget : TargetRules
{
    public AEAndroidTarget(TargetInfo Target) : base(Target)
    {
        Type = TargetType.Program;
        OutputName = "ae_android";
        ExtraModuleNames.AddRange(new string[] {
            "AndroidRuntime"
        });
    }
}
