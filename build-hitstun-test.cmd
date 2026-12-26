@echo off
setlocal
call "D:\BuildTool\VC\Auxiliary\Build\vcvars64.bat" >nul
cd /d "D:\quake\v1.0.7.0\NG2B\_white_hitstun_work"
"D:\ng2_tools\llvm\bin\clang-cl.exe" /nologo /std:c++17 /O2 /D_CRT_SECURE_NO_WARNINGS /EHsc /MD ^
  /I"NG2BWHITE-0.35-projectile-hitstun\LOP-RANDO-DLL-HELPER" ^
  hitstun_unit_test.cpp "NG2BWHITE-0.35-projectile-hitstun\LOP-RANDO-DLL-HELPER\hitstun.cpp" ^
  /Fe:hitstun_unit_test.exe /link kernel32.lib user32.lib
if errorlevel 1 exit /b 1
endlocal
