@echo off
REM
REM vssbackup.cmd
REM
REM Called by vssbackup.exe once the AutoRecovery snapshot is mounted
REM and verified. The snapshot and mount are both still fully intact
REM while this script runs.
REM
REM This default implementation only SIMULATES a backup: it lists the
REM mounted Domino data directory's content. Replace the body below
REM with real backup logic (e.g. robocopy to a backup target) to make
REM this an actual backup step.
REM
REM Environment variables provided by vssbackup.exe:
REM
REM   NOTESDATA               Mounted Domino data directory
REM   VSSBACKUP_MOUNT         Snapshot mount root
REM   VSSBACKUP_TAG_FILE      Full path of the AutoRecovery tag file in
REM                           the snapshot (empty if none was found)
REM   VSSBACKUP_BACKUP_TIME   Backup timestamp derived from the tag file,
REM                           as YYYYMMDDHHMMSS (its embedded generation
REM                           timestamp if the filename has one, else
REM                           its last-write time in the same form;
REM                           empty if no tag file was found) -- already
REM                           filename-safe, no separators to strip
REM
REM The file listing goes to vssbackup-notesdata_<time>.log, one file
REM per backup time (not overwritten), not the console. It lists only
REM NOTESDATA's own immediate entries, not subdirectories -- add /s to
REM the dir command below to recurse into them too.

set BACKUP_TIME_SAFE=%VSSBACKUP_BACKUP_TIME%
if "%BACKUP_TIME_SAFE%"=="" set BACKUP_TIME_SAFE=unknown

set LISTING_LOG=vssbackup-notesdata_%BACKUP_TIME_SAFE%.log

echo vssbackup.cmd: simulating backup of %NOTESDATA%
echo Backup timestamp: %VSSBACKUP_BACKUP_TIME%
echo Full listing written to %LISTING_LOG%
echo.

if not exist "%NOTESDATA%" (
    echo ERROR: NOTESDATA directory not found: %NOTESDATA%
    exit /b 1
)

REM All header lines are grouped into one ( ... ) block and redirected
REM once with ">" (not ">>"), so a stale file from an earlier run with
REM the same name (e.g. VSSBACKUP_BACKUP_TIME falling back to "unknown"
REM both times) doesn't just keep growing, and blank lines (echo.) come
REM out as actual blank lines rather than "ECHO is off." (which is what
REM a bare "echo" with no "." and no text prints instead).
(
    echo --------------------------------------------------------------------------------
    echo Parameters
    echo --------------------------------------------------------------------------------
    echo.
    echo NOTESDATA             : %NOTESDATA%
    echo VSSBACKUP_MOUNT       : %VSSBACKUP_MOUNT%
    echo VSSBACKUP_TAG_FILE    : %VSSBACKUP_TAG_FILE%
    echo VSSBACKUP_BACKUP_TIME : %VSSBACKUP_BACKUP_TIME%
    echo.
    echo --------------------------------------------------------------------------------
    echo Listing of data directory without sub directories
    echo --------------------------------------------------------------------------------
    echo.
) > "%LISTING_LOG%"

dir /b "%NOTESDATA%" >> "%LISTING_LOG%"

exit /b 0
