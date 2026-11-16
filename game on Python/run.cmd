@echo off
rem Metal Slug in Python: 68000 code lifted to build\lift\mslug_code.py
set "MS_ROOT=%~dp0"
set "PYTHONPATH=%MS_ROOT%python"
if not defined MS_CACHE set "MS_CACHE=%MS_ROOT%cache"
set "PYTHONPYCACHEPREFIX=%MS_CACHE%\pycache"
set "NUMBA_CACHE_DIR=%MS_CACHE%\numba"
python -m mslug.app %*
