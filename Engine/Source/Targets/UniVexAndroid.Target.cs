// Copyright (c) 2026 UniVex Studios. All Rights Reserved.

using AEBuildTool;

/// libunivex_android.so: the Android runtime APK's native code (see Engine/Tools/android/build_apk.py).
public class AEAndroidTarget : TargetRules
{
    public AEAndroidTarget(TargetInfo Target) : base(Target)
    {
        Type = TargetType.Program;
        OutputName = "univex_android";
        ExtraModuleNames.AddRange(new string[] {
            "AndroidRuntime"
        });
    }
}
