@echo off
REM
REM cleanup_via_vss.cmd
REM
REM Removes any leftover VSS shadow copy for the Domino data volume --
REM run this after an interrupted/hung backup_via_vss.cmd run to release
REM a stuck mount point and delete the orphaned snapshot before retrying.

del cleanup.log 2>nul

diskshadow -s cleanup.txt -l cleanup.log
