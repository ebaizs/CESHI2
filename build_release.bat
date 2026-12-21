@echo off
setlocal EnableExtensions
cd /d "%~dp0"

echo [1/2] Building WINDOWS助手 (Baidu image translation + direct Windows OCR)...
call build_manual.bat /nopause
if errorlevel 1 goto failed

if not exist dist mkdir dist
if exist "dist\WINDOWS助手.exe" del /q "dist\WINDOWS助手.exe"
copy /y app.exe "dist\WINDOWS助手.exe" >nul
if errorlevel 1 goto failed
if not exist "dist\WINDOWS助手.exe" goto failed

echo.
echo [2/2] Portable EXE created.
echo [OK] Build output : app.exe
echo [OK] Portable app: dist\WINDOWS助手.exe
echo No OCR bridge DLL, MSIX, developer certificate, or package identity is generated.
echo Text OCR calls Windows.Media.Ocr directly; actual support depends on Windows runtime policy and installed OCR language components.
if /I not "%~1"=="/nopause" pause
exit /b 0

:failed
echo.
echo [ERROR] Build failed. Review the compiler or linker errors above.
if /I not "%~1"=="/nopause" pause
exit /b 1
