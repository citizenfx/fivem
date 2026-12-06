@echo off
rem ============================================================================
rem  Build primjs.lib for ghost-scripting-primjs (server + client).
rem
rem  WHY THIS EXISTS / WHY NOT PLAIN MSBUILD:
rem  PrimJS's core (lynx-family/primjs) uses computed-goto dispatch, __builtin_*
rem  and __attribute__ — MSVC cl.exe cannot compile it. clang-cl (clang's
rem  MSVC-ABI driver) can, and emits a .lib that links with the MSVC-built tree.
rem
rem  USAGE:
rem    1. Clone the source (API must match our PrimJSScriptRuntime.cpp — LEPUS_*
rem       with GC mode; verified at commit 7815fd1):
rem         git clone https://github.com/lynx-family/primjs.git
rem    2. Set PRIMJS_SRC below to that checkout, CLEXE to a clang-cl.exe
rem       (x86_64-pc-windows-msvc target), then run this from a shell.
rem    3. The resulting primjs.lib is vendored at fivem/vendor/primjs/lib/.
rem       Headers are vendored under fivem/vendor/primjs/src + /include.
rem
rem  KEY DEFINES (must match the component build in code/vendor/primjs.lua):
rem    DISABLE_NANBOX=0  -> LEPUSValue layout (ABI-critical)
rem    WIN32=1           -> JS_LIMB_BITS=32 uniformly (bignum.cc doesn't include
rem                         windows.h, quickjs.cc does; without this the limb
rem                         width disagrees -> js_bigint_* link mismatch +
rem                         __int128/__udivti3). 32-bit limbs also avoid __int128,
rem                         so no clang compiler-rt (__udivti3) is needed.
rem
rem  COMPONENT BUILD CAVEAT (code/build/server/windows/ghost-scripting-primjs.vcxproj):
rem    premake emits PlatformToolset v143 (cl.exe), which can't parse primjs
rem    headers. After each `premake5 --game=server vs2022`, re-inject into the
rem    Release|x64 PropertyGroup:
rem        <CLToolPath>...dir of clang-cl...</CLToolPath>
rem        <CLToolExe>clang-cl.exe</CLToolExe>
rem    so MSBuild compiles the component with clang-cl too.
rem ============================================================================
setlocal enabledelayedexpansion
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1

if "%PRIMJS_SRC%"=="" set PRIMJS_SRC=%~dp0primjs_src
if "%CLEXE%"=="" set CLEXE=C:\Users\jungl\tools\mingw64\bin\clang-cl.exe
set OUT=%~dp0build
set OBJ=%OUT%\obj
if not exist "%OBJ%" mkdir "%OBJ%"
cd /d "%PRIMJS_SRC%"

set INC=/I. /Isrc /Isrc\interpreter /Isrc\interpreter\quickjs\include /Iinclude
set DEF=/DCONFIG_VERSION=\"2019-09-10\" /DLYNX_SIMPLIFY=1 /DDISABLE_NANBOX=0 /DPRIMJS_MIN_LOG_LEVEL=5 /DOS_WIN=1 /DWIN32=1 /D_CRT_SECURE_NO_WARNINGS /DNOMINMAX /DWIN32_LEAN_AND_MEAN
set FLAGS=/c /std:c++17 /EHsc /O2 /MD -Wno-c99-designator -Wno-deprecated-declarations -Wno-microsoft-include

set FAIL=0
for %%F in (src\interpreter\quickjs\source\*.cc src\gc\*.cc src\basic\log\*.cc src\basic\modp_b64\*.cc) do (
  "%CLEXE%" %FLAGS% %INC% %DEF% "%%F" /Fo"%OBJ%\%%~nF.obj" >>"%OUT%\build.log" 2>&1
  if !errorlevel! neq 0 ( echo FAILED: %%F & set FAIL=1 ) else ( echo ok: %%~nF )
)
if %FAIL%==1 ( echo BUILD FAILED - see %OUT%\build.log & exit /b 1 )
lib /NOLOGO /OUT:"%OUT%\primjs.lib" "%OBJ%\*.obj" >>"%OUT%\build.log" 2>&1
echo primjs.lib -> %OUT%\primjs.lib  (copy to fivem/vendor/primjs/lib/)
