@echo off
setlocal
call "%ProgramFiles(x86)%\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars32.bat" >nul
cd /d "%~dp0"
if exist binkw32.dll del /q binkw32.dll
cl /nologo /O2 /MT /EHsc /W3 /LD windowed.cpp /link /DEF:binkw32.def /OUT:binkw32.dll /MACHINE:X86 /SUBSYSTEM:WINDOWS user32.lib advapi32.lib
echo.
if errorlevel 1 (echo BUILD FAILED & exit /b 1)
if exist binkw32.dll (echo BUILD OK -^> %~dp0binkw32.dll) else (echo BUILD FAILED)
