@echo off
REM Copyright (c) 2026 Westward Studio. All Rights Reserved.
REM AEBuildTool (AEBT) Launcher for Windows

set SCRIPT_DIR=%~dp0

python "%SCRIPT_DIR%Engine\Tools\AEBT\aebt.py" %*

