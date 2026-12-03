@echo off
setlocal
rem Run from an x86 Native Tools prompt. Use a new working directory.
if "%~1"=="" exit /b 2
set "out=%~f1"
if exist "%out%" exit /b 2
mkdir "%out%" || exit /b 1
pushd "%out%" || exit /b 1
set "core=%~dp0..\.."
set "panel=%core%\source\settings_panel"
set "args=/nologo /std:c++17 /utf-8 /EHsc /MT /DNOMINMAX /I"%panel%" /I"%core%\include" /I"%core%\include\core" /I"%core%\include\lighting" /I"%core%\include\rendering" /I"%core%\include\vegetation""
cl %args% /W4 /WX "%panel%\HostIni.cpp" "%~dp0host_ini_tests.cpp" /Fe:host-ini-tests.exe || exit /b 1
host-ini-tests.exe "%out%\bytes" || exit /b 1
cl %args% /MP2 /DIMGUI_ENABLE_TEST_ENGINE /I"%core%\vendor\imgui" "%panel%\LightingParameters.cpp" "%panel%\HostIni.cpp" "%~dp0lighting_panel_tests.cpp" "%core%\vendor\imgui\imgui.cpp" "%core%\vendor\imgui\imgui_draw.cpp" "%core%\vendor\imgui\imgui_tables.cpp" "%core%\vendor\imgui\imgui_widgets.cpp" /Fe:lighting-ui-tests.exe /link user32.lib imm32.lib || exit /b 1
lighting-ui-tests.exe "%out%\ui"
exit /b %errorlevel%
