@echo off
setlocal EnableExtensions
set "NO_PAUSE=0"
if /I "%~1"=="/nopause" set "NO_PAUSE=1"
cd /d "%~dp0"

rem Build WINDOWS助手 with Microsoft Visual C++ (Visual Studio 2022).
rem SQLite remains a C source file and is compiled by cl.exe in C mode (/TC).
rem Text OCR calls Windows.Media.Ocr directly in-process through C++/WinRT.
rem No OCR bridge DLL, OCR cloud API, MSIX package or developer certificate is required.
rem Windows.Media.Ocr is officially documented as package-identity-only; this build attempts
rem the direct call used by the supplied reference source and reports the real runtime HRESULT.

if not defined VSCMD_VER (
    set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
    if not exist "%VSWHERE%" set "VSWHERE=%ProgramFiles%\Microsoft Visual Studio\Installer\vswhere.exe"
    if not exist "%VSWHERE%" (
        echo [ERROR] Visual Studio Installer vswhere.exe was not found.
        echo Install Visual Studio 2022 Build Tools with Desktop development with C++ and Windows SDK.
        goto failed
    )
    set "VSROOT="
    for /f "usebackq tokens=*" %%I in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSROOT=%%I"
    if not defined VSROOT (
        echo [ERROR] Visual Studio C++ x64 Build Tools were not found.
        goto failed
    )
    if not exist "%VSROOT%\VC\Auxiliary\Build\vcvars64.bat" (
        echo [ERROR] vcvars64.bat was not found.
        goto failed
    )
    call "%VSROOT%\VC\Auxiliary\Build\vcvars64.bat"
    if errorlevel 1 goto failed
)

where cl.exe
if errorlevel 1 (
    echo [ERROR] MSVC cl.exe is unavailable.
    goto failed
)
where rc.exe
if errorlevel 1 (
    echo [ERROR] Windows SDK rc.exe is unavailable.
    goto failed
)

if not exist "include\sqlite3.h" (
    echo [ERROR] include\sqlite3.h not found.
    goto failed
)
if not exist "sqlite3.c" (
    echo [ERROR] sqlite3.c not found.
    goto failed
)

echo.
echo [INFO] MSVC compiler and Windows SDK tools detected.
echo.
echo [1/3] Compiling SQLite C source with MSVC...
if exist sqlite3.obj del /q sqlite3.obj
cl.exe /nologo /TC /c /O2 /MT /D SQLITE_THREADSAFE=1 /I include sqlite3.c /Fo"sqlite3.obj"
if errorlevel 1 goto failed
if not exist sqlite3.obj (
    echo [ERROR] sqlite3.obj was not generated.
    goto failed
)

echo.
echo [2/3] Compiling Windows Assistant C++ sources and resources...
if exist resource.res del /q resource.res
rc.exe /nologo /I src /fo resource.res src\resource.rc
if errorlevel 1 goto failed

if exist app.exe del /q app.exe
cl.exe /nologo /std:c++20 /EHsc /O2 /W3 /utf-8 /MT ^
 /DUNICODE /D_UNICODE /DNOMINMAX /DWIN32_LEAN_AND_MEAN /DWINVER=0x0A00 /D_WIN32_WINNT=0x0A00 ^
 /Isrc /Iinclude ^
 src\main.cpp src\capture.cpp src\dragout.cpp src\editor.cpp src\shortcuts.cpp src\store.cpp src\text_services.cpp src\windows_ocr.cpp src\translator.cpp ^
 sqlite3.obj resource.res ^
 /Fe:app.exe ^
 /link /SUBSYSTEM:WINDOWS ^
 gdiplus.lib comctl32.lib shell32.lib ole32.lib oleaut32.lib uuid.lib windowsapp.lib ^
 comdlg32.lib shlwapi.lib advapi32.lib crypt32.lib winhttp.lib msimg32.lib gdi32.lib user32.lib
if errorlevel 1 goto failed
if not exist app.exe (
    echo [ERROR] app.exe was not generated.
    goto failed
)

echo.
echo [OK] MSVC build succeeded.
echo Output: "%CD%\app.exe"
if "%NO_PAUSE%"=="0" pause
exit /b 0

:failed
echo.
echo [ERROR] MSVC build failed. Review the compiler or linker errors above.
if "%NO_PAUSE%"=="0" pause
exit /b 1
