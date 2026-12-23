@echo off
rem V97i DSU temporary boot script (Windows)
rem No partition is flashed; rebooting the phone returns to Android.
setlocal
cd /d "%~dp0"

if not exist dada92-usb.img goto :missing
if not exist dada97i-dsu-nopersona.bin goto :missing
if not exist SHA256SUMS.txt goto :missing

echo == Verifying SHA-256
for /f "tokens=1" %%H in ('certutil -hashfile dada92-usb.img SHA256 ^| findstr /r /c:"^[0-9A-Fa-f][0-9A-Fa-f]*$"') do set H_LOADER=%%H
for /f "tokens=1" %%H in ('certutil -hashfile dada97i-dsu-nopersona.bin SHA256 ^| findstr /r /c:"^[0-9A-Fa-f][0-9A-Fa-f]*$"') do set H_PAYLOAD=%%H
if /i not "%H_LOADER%"=="5993bb645712f9aa42b2f0bd4f319125a8d050f6a448e1932c9dd7d0cd89b656" goto :badhash
if /i not "%H_PAYLOAD%"=="eb656ef52ca824439603a7051007a4ea7b2f9263c3810f128c72669b6012ba50" goto :badhash
echo dada92-usb.img  OK
echo dada97i-dsu-nopersona.bin OK

echo == Rebooting into fastboot
adb reboot bootloader
fastboot wait-for-device
echo == Booting temporary loader
fastboot boot dada92-usb.img
ping -n 8 127.0.0.1 >nul
echo == Checking DSU slot (read-only)
fastboot oem dsu
echo == Loading V97i payload and starting iOS
fastboot stage dada97i-dsu-nopersona.bin
fastboot oem run
echo.
echo Started. Rebooting the phone returns to Android.
echo Logs: fastboot oem log ^&^& fastboot get_staged run.log
exit /b 0

:missing
echo ERROR: missing image or SHA256SUMS.txt in this folder
exit /b 1
:badhash
echo ERROR: SHA-256 mismatch, aborting
exit /b 1
