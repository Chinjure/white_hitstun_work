@echo off
setlocal
call "D:\BuildTool\VC\Auxiliary\Build\vcvars64.bat" >nul
cd /d "D:\quake\v1.0.7.0\NG2B\_white_hitstun_work\NG2BWHITE-0.35-projectile-hitstun\LOP-RANDO-DLL-HELPER"
if not exist "..\build" mkdir "..\build"
set CLANG="D:\ng2_tools\llvm\bin\clang-cl.exe"
%CLANG% /nologo /c /std:c++17 /O2 /DNDEBUG /D_WINDOWS /D_USRDLL /DUNICODE /D_UNICODE /D_CRT_SECURE_NO_WARNINGS /EHsc /MD /W3 ^
  /I"." /Fo"..\build\\" ^
  dllmain.cpp function.cpp globals.cpp hooks.cpp hitstun.cpp mentor.cpp pch.cpp spawndata.cpp warrior.cpp
if errorlevel 1 exit /b 1
"D:\ng2_tools\llvm\bin\lld-link.exe" /nologo /DLL /MACHINE:X64 /DEBUG /OPT:REF /OPT:ICF ^
  /OUT:"..\build\main.dll" /PDB:"..\build\main.pdb" /IMPLIB:"..\build\main.lib" ^
  "..\build\dllmain.obj" "..\build\function.obj" "..\build\globals.obj" "..\build\hooks.obj" "..\build\hitstun.obj" ^
  "..\build\mentor.obj" "..\build\pch.obj" "..\build\spawndata.obj" "..\build\warrior.obj" ^
  kernel32.lib user32.lib gdi32.lib advapi32.lib
if errorlevel 1 exit /b 1
endlocal
