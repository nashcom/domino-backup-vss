@echo off
REM
REM backup_via_vss.cmd
REM
REM Triggers a Persistent AutoRecovery VSS snapshot via diskshadow.exe
REM (Windows Server only -- not available on Windows desktop editions),
REM using the script in backup.txt. See:
REM https://docs.microsoft.com/en-us/windows-server/administration/windows-commands/diskshadow
REM
REM This is an alternative to vssbackup.exe (the parent directory's
REM custom C++ requester) for exercising the same "persistent
REM autorecovery" call sequence using a built-in Windows tool instead --
REM useful for quick manual testing or scripted automation.

del backup_meta.cab 2>nul
del backup.log 2>nul

REM Read the Domino data directory from the registry, same key
REM vssbackup.exe uses, and derive the volume (for backup.txt's ADD
REM VOLUME/DELETE SHADOWS) and the subpath within it (for mybackup.cmd's
REM MOUNT) -- both exported so diskshadow, and mybackup.cmd underneath
REM it, inherit them.
for /f "tokens=2,*" %%A in ('reg query "HKLM\SOFTWARE\HCL\Domino" /v DataPath 2^>nul ^| findstr /i "REG_SZ"') do set DOMINO_DATA_DIR=%%B

if not defined DOMINO_DATA_DIR (
    echo ERROR: could not read HKLM\SOFTWARE\HCL\Domino\DataPath -- is Domino installed?
    exit /b 1
)

set DOMINO_VOLUME=%DOMINO_DATA_DIR:~0,2%
set DOMINO_DATA_SUBPATH=%DOMINO_DATA_DIR:~2%

echo Domino data directory : %DOMINO_DATA_DIR%
echo Target volume          : %DOMINO_VOLUME%

REM EXPOSE requires the mount folder to already exist as an empty NTFS
REM directory -- diskshadow won't create it, unlike vssbackup.exe's own
REM ExposeSnapshot() step.
if not exist c:\backup_mount mkdir c:\backup_mount

set STARTTIME=%TIME%

diskshadow -s backup.txt -l backup.log

set ENDTIME=%TIME%

REM Elapsed-time calculation -- parses H:MM:SS.cc (or H:MM:SS,cc,
REM depending on locale), converts both timestamps to centiseconds
REM since midnight, and reformats the difference. Assumes the run
REM doesn't cross midnight.
set OPTIONS="tokens=1-4 delims=:.,"
for /f %OPTIONS% %%a in ("%STARTTIME%") do set start_h=%%a&set start_m=%%b&set start_s=%%c&set start_ms=%%d
for /f %OPTIONS% %%a in ("%ENDTIME%") do set end_h=%%a&set end_m=%%b&set end_s=%%c&set end_ms=%%d

REM %TIME% pads single-digit hours with a leading space (e.g. " 9:23:45"),
REM not a zero -- fix that up before the arithmetic below.
set start_h=%start_h: =0%
set end_h=%end_h: =0%

set /a start_totalcs=(1%start_h%-100)*360000 + (1%start_m%-100)*6000 + (1%start_s%-100)*100 + (1%start_ms%-100)
set /a end_totalcs=(1%end_h%-100)*360000 + (1%end_m%-100)*6000 + (1%end_s%-100)*100 + (1%end_ms%-100)
set /a elapsed_cs=end_totalcs-start_totalcs
if %elapsed_cs% lss 0 set /a elapsed_cs+=8640000

set /a hh=elapsed_cs/360000
set /a mm=(elapsed_cs-hh*360000)/6000
set /a ss=(elapsed_cs-hh*360000-mm*6000)/100
set /a cc=elapsed_cs-hh*360000-mm*6000-ss*100

if %hh% lss 10 set hh=0%hh%
if %mm% lss 10 set mm=0%mm%
if %ss% lss 10 set ss=0%ss%
if %cc% lss 10 set cc=0%cc%

echo.
echo Runtime: %hh%:%mm%:%ss%.%cc%
