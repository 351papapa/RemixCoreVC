@echo off
setlocal
if /i "%~1"=="/?" goto usage
if not "%~4"=="" goto usage

set "addon_sdk=%PLUGIN_SDK_DIR%"
if not "%~1"=="" set "addon_sdk=%~f1"
if not defined addon_sdk (
    echo Set PLUGIN_SDK_DIR or pass the path to the Plugin SDK. 1>&2
    exit /b 2
)
set "addon_core=%~dp0..\..\RemixCoreVC"
if not "%~2"=="" set "addon_core=%~f2"
set "addon_out=%~dp0build"
if not "%~3"=="" set "addon_out=%~f3"

if not exist "%addon_sdk%\plugin_vc\game_vc\CClock.h" (
    echo Vice City headers not found under "%addon_sdk%". 1>&2
    exit /b 2
)
set "addon_lib=%addon_sdk%\output\lib\Plugin_VC.lib"
if not exist "%addon_lib%" (
    echo Build the 32-bit Vice City library in the Plugin SDK first. 1>&2
    exit /b 2
)
set "addon_api=%addon_core%\include\api"
if not exist "%addon_api%\remixapi\bridge_remix_api.h" (
    echo RemixCoreVC Bridge API headers not found under "%addon_api%". 1>&2
    exit /b 2
)

if /i "%VSCMD_ARG_TGT_ARCH%"=="x86" goto compile
if defined VSCMD_ARG_TGT_ARCH (
    echo Open a regular command prompt or an x86 Native Tools prompt. 1>&2
    exit /b 2
)
set "addon_vswhere=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if exist "%addon_vswhere%" (
    for /f "usebackq delims=" %%I in (`"%addon_vswhere%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -find VC\Auxiliary\Build\vcvars32.bat`) do set "addon_vcvars=%%I"
)
if not defined addon_vcvars (
    echo Install Visual Studio C++ Desktop Development or use an x86 Native Tools prompt. 1>&2
    exit /b 2
)
call "%addon_vcvars%" >nul
if errorlevel 1 exit /b %errorlevel%

:compile
if not exist "%addon_out%" mkdir "%addon_out%"
if not exist "%addon_out%" exit /b 2

cl /nologo /std:c++latest /utf-8 /EHsc /O2 /MT /LD /W3 ^
   /DGTAVC /DRW /DPLUGIN_SGV_10EN /DTARGET_NAME=AirtrainContrails /D_CRT_SECURE_NO_WARNINGS ^
   /I"%addon_sdk%\plugin_vc" /I"%addon_sdk%\plugin_vc\game_vc" ^
   /I"%addon_sdk%\plugin_vc\game_vc\enums" /I"%addon_sdk%\plugin_vc\game_vc\rw" ^
   /I"%addon_sdk%\shared" /I"%addon_sdk%\shared\game" ^
   /I"%addon_api%" /I"%addon_api%\remixapi" ^
   /Fo"%addon_out%\AirtrainContrails.obj" "%~dp0AirtrainContrails.cpp" ^
   /link /NOLOGO /INCREMENTAL:NO /MACHINE:X86 /OUT:"%addon_out%\AirtrainContrails.asi" ^
   "%addon_lib%" user32.lib shell32.lib
if errorlevel 1 exit /b %errorlevel%

cl /nologo /std:c++20 /utf-8 /EHsc /O2 /MT /W4 ^
   /Fo"%addon_out%\test_contrails.obj" /Fe"%addon_out%\test_contrails.exe" "%~dp0test_contrails.cpp"
if errorlevel 1 exit /b %errorlevel%
"%addon_out%\test_contrails.exe"
exit /b %errorlevel%

:usage
echo Usage: build.cmd [Plugin-SDK-directory] [RemixCoreVC-project-directory] [output-directory]
echo Set PLUGIN_SDK_DIR to omit the first argument.
exit /b 2
