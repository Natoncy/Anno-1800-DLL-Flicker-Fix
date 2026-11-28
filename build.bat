@echo off
rem Builds out\d3d12.dll (x64) with the Visual Studio C++ tools.
setlocal
cd /d "%~dp0"

rem vswhere's output goes through a file: inside "for /f ... in (...)" the ")" of "Program Files (x86)" ends
rem the clause. -all also finds installs that vswhere reports as incomplete (for example while an update is
rem pending); their C++ tools still work, and vcvars64.bat is checked below.
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
set "VSTMP=%TEMP%\annodescriptorfix_vsdir.txt"
set "VSDIR="
"%VSWHERE%" -all -latest -prerelease -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath > "%VSTMP%" 2>nul
set /p VSDIR=<"%VSTMP%"
del "%VSTMP%" 2>nul
if defined VSDIR if not exist "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" set "VSDIR="
if not defined VSDIR (
    echo Visual Studio with the C++ x64 tools was not found.
    exit /b 1
)
call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1

if not exist out mkdir out
ml64 /nologo /c /Fo out\stubs.obj src\stubs.asm || exit /b 1
cl /nologo /O2 /MT /W4 /EHsc /GS /DUNICODE /D_UNICODE /Fo:out\ /c src\dllmain.cpp || exit /b 1
link /nologo /DLL /MACHINE:X64 /DEF:src\exports.def /OUT:out\d3d12.dll out\dllmain.obj out\stubs.obj kernel32.lib user32.lib dxgi.lib || exit /b 1
copy /y d3d12_Anno1800DLLFlickerFix.ini out\ >nul
echo Built out\d3d12.dll
