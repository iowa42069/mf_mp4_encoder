@echo off
setlocal
where g++ >nul 2>nul || (echo ERROR: g++ not found on PATH. & exit /b 1)
g++ -std=c++17 -O2 -Wall -Wextra -municode mf_mp4_encoder.cpp -o mfmp4.exe -lmfplat -lmf -lmfuuid -lshlwapi -lole32 -lpropsys -luuid
if errorlevel 1 exit /b %errorlevel%
echo Built mfmp4.exe
