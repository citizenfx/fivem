@echo off

setlocal

py -3 --version >nul 2>&1

if errorlevel 1 (
    echo PREBUILD : error PY3X : ``py -3`` could not be executed, make sure Python 3 with the py launcher is installed.
    exit /B 1
)

py -3 "%~dp0ext\natives\build_natives.py" %*

if errorlevel 1 (
    exit /B 1
)
