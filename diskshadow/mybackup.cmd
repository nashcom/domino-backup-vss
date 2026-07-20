@echo off
REM
REM mybackup.cmd
REM
REM Placeholder backup application, run by backup.txt's "exec mybackup.cmd"
REM step while the AutoRecovery snapshot is mounted at c:\backup_mount.
REM Stands in for a real backup product the same way vssbackup.cmd does in
REM the parent directory -- replace this with real backup logic (e.g.
REM robocopy to a backup target) to make it an actual backup step.
REM
REM backup.txt exposes the whole Domino data volume at c:\backup_mount;
REM DOMINO_DATA_SUBPATH (set by backup_via_vss.cmd from the registry, and
REM inherited here since mybackup.cmd runs as diskshadow's child process)
REM is the data directory's own path within that volume, so this always
REM points at the actual data directory regardless of where it lives.
REM
REM This default implementation only lists MOUNT's own immediate entries
REM (not recursive -- add /s to the dir command below to descend into
REM subdirectories too), to confirm the mounted snapshot is readable.

set MOUNT=c:\backup_mount%DOMINO_DATA_SUBPATH%
set LISTING_LOG=mybackup-listing.log

echo mybackup.cmd: simulating backup of %MOUNT%
echo Full listing written to %LISTING_LOG%
echo.

if not exist "%MOUNT%" (
    echo ERROR: mount directory not found: %MOUNT%
    exit /b 1
)

set TAG_FOUND=
for %%f in ("%MOUNT%\*.tag") do (
    set TAG_FOUND=%%f
    echo Tag file in snapshot: %%~nxf
    type "%%f"
    echo.
)
if not defined TAG_FOUND echo Tag file in snapshot: NOT FOUND
echo.

(
    echo --------------------------------------------------------------------------------
    echo Tag file in snapshot
    echo --------------------------------------------------------------------------------
    echo.
    if defined TAG_FOUND (
        echo %TAG_FOUND%
        type "%TAG_FOUND%"
    ) else (
        echo NOT FOUND
    )
    echo.
    echo --------------------------------------------------------------------------------
    echo Listing of %MOUNT% without sub directories
    echo --------------------------------------------------------------------------------
    echo.
) > "%LISTING_LOG%"

dir /b "%MOUNT%" >> "%LISTING_LOG%"

exit /b 0
