@echo off
setlocal EnableDelayedExpansion
cd /d "%~dp0"

set "APP_VER=3.5.0"
set "OUT_EXE=%~dp0dist\EverythingVS_Setup_v%APP_VER%_x64.exe"

echo ========================================================
echo   EverythingVS v%APP_VER% - Windows .EXE Installer Builder
echo ========================================================
echo.

echo [1/2] Building EverythingVS (Release ^| x64)...
call "%~dp0build.bat" Release x64
if errorlevel 1 (
    echo [ERROR] Build failed. Cannot package installer.
    pause
    exit /b 1
)

if not exist "%~dp0dist" mkdir "%~dp0dist"

:: Method 1: Inno Setup 6 (if installed)
set "ISCC="
if exist "%ProgramFiles(x86)%\Inno Setup 6\ISCC.exe" set "ISCC=%ProgramFiles(x86)%\Inno Setup 6\ISCC.exe"
if exist "%ProgramFiles%\Inno Setup 6\ISCC.exe" set "ISCC=%ProgramFiles%\Inno Setup 6\ISCC.exe"
if not defined ISCC (
    for /f "delims=" %%I in ('where ISCC.exe 2^>nul') do set "ISCC=%%I"
)

if defined ISCC (
    echo [2/2] Building professional Inno Setup installer...
    "%ISCC%" "%~dp0installer\EverythingVS.iss"
    if not errorlevel 1 (
        echo.
        echo [OK] Installer ready: %OUT_EXE%
        pause
        exit /b 0
    )
)

:: Method 2: Built-in Windows IExpress (pre-installed on every Windows 10/11 PC!)
echo [2/2] Inno Setup not found. Building standalone .EXE installer using built-in Windows IExpress...
set "STAGE=%~dp0obj\installer_stage"
if exist "%STAGE%" rmdir /s /q "%STAGE%"
mkdir "%STAGE%"
copy /y "%~dp0bin\x64\Release\EverythingVS.exe" "%STAGE%\" >nul
copy /y "%~dp0Everything.ini" "%STAGE%\" >nul
copy /y "%~dp0installer\install_payload.ps1" "%STAGE%\" >nul

set "SED=%STAGE%\setup.sed"
(
echo [Version]
echo Class=IEXPRESS
echo SEDVersion=3
echo [Options]
echo PackagePurpose=InstallApp
echo ShowInstallProgramWindow=1
echo HideExtractAnimation=0
echo UseLongFileName=1
echo InsideCompressed=0
echo CAB_FixedSize=0
echo CAB_ResvCodeSigning=0
echo RebootMode=N
echo InstallPrompt=Do you want to install EverythingVS v%APP_VER%?
echo DisplayLicense=
echo FinishMessage=
echo TargetName=%OUT_EXE%
echo FriendlyName=EverythingVS v%APP_VER% Setup
echo AppLaunched=powershell.exe -NoProfile -ExecutionPolicy Bypass -File install_payload.ps1
echo PostInstallCmd=^<None^>
echo AdminQuietInstCmd=
echo UserQuietInstCmd=
echo SourceFiles=SourceFiles
echo [Strings]
echo FILE0="EverythingVS.exe"
echo FILE1="Everything.ini"
echo FILE2="install_payload.ps1"
echo [SourceFiles]
echo SourceFiles0=%STAGE%\
echo [SourceFiles0]
echo %%FILE0%%=
echo %%FILE1%%=
echo %%FILE2%%=
) > "%SED%"

"%SystemRoot%\System32\iexpress.exe" /N /Q "%SED%"
if exist "%OUT_EXE%" (
    echo.
    echo [OK] Standalone Windows Installer created:
    echo      %OUT_EXE%
) else (
    echo [ERROR] Failed to create installer .EXE.
    pause
    exit /b 1
)
pause
exit /b 0
