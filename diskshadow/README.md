# Domino VSS AutoRecovery via diskshadow.exe

A self-contained reference for creating a "Persistent AutoRecovery" VSS snapshot of the Domino
data volume using Microsoft's built-in `diskshadow.exe` tool and plain `.cmd`/`.txt` scripts -- No compilation required.
Useful for quick manual testing, or as a starting point for scripted automation.

`diskshadow.exe` ships by default only on **Windows Server**, not desktop editions.
The binary itself can be copied from a Server install onto Windows 11 and run there too.
See the official reference:
https://docs.microsoft.com/en-us/windows-server/administration/windows-commands/diskshadow

This is **not** a backup application. It creates and mounts the snapshot, hands off to a
placeholder script (`mybackup.cmd`) to stand in for a real backup product, then tears the
snapshot down. Replace `mybackup.cmd`'s body with real backup logic to make it an actual backup
step.

## Files

| File                    | Role                                                                          |
|-------------------------|--------------------------------------------------------------------------------|
| `backup_via_vss.cmd`    | Entry point. Detects the Domino data volume, then runs `backup.txt`.          |
| `backup.txt`            | `diskshadow` script: creates, exposes, and tears down the snapshot.           |
| `mybackup.cmd`          | Placeholder backup application, run while the snapshot is mounted.            |
| `cleanup_via_vss.cmd`   | Entry point for `cleanup.txt` -- releases a stuck mount/orphaned snapshot.    |
| `cleanup.txt`           | `diskshadow` script: unexposes and deletes any leftover shadow copy.          |

## Domino data volume detection

`backup_via_vss.cmd` reads the Domino data directory from the registry:

```
HKEY_LOCAL_MACHINE\SOFTWARE\HCL\Domino
    DataPath
```

and derives two environment variables from it:

- `DOMINO_VOLUME` -- the drive letter (e.g. `d:`), used by `backup.txt`'s `ADD VOLUME` and
  `DELETE SHADOWS VOLUME` commands.
- `DOMINO_DATA_SUBPATH` -- the data directory's own path within that volume (e.g. `\dominodata`),
  used by `mybackup.cmd` to find the data directory inside the exposed mount.

Both are plain Windows environment variables, set before `diskshadow.exe` is launched. Child
processes inherit their parent's environment by default, and this chain holds all the way
through: `backup_via_vss.cmd` (cmd.exe) -> `diskshadow.exe` -> `mybackup.cmd` (its own cmd.exe,
launched by diskshadow's `EXEC`). `diskshadow` scripts substitute `%VARNAME%` tokens against both
its own internally-defined aliases (like `%domino_vol%`, created by `ADD VOLUME ... ALIAS
domino_vol`) and the inherited OS environment -- confirmed working in practice, not just assumed
from documentation. That's what lets `backup.txt` reference `%DOMINO_VOLUME%` directly, with no
hardcoded drive letter anywhere and no need to regenerate the script per machine.

If the registry key isn't found, `backup_via_vss.cmd` prints an error and exits rather than
proceeding with an undefined volume.

**Known gap**: `cleanup.txt` still hardcodes `delete shadows volume d:` rather than using
`%DOMINO_VOLUME%`, since `cleanup_via_vss.cmd` doesn't (yet) do the same registry lookup
`backup_via_vss.cmd` does. Fine as-is if Domino's data volume is `d:`; edit it (or ask for the
registry-lookup step to be added to `cleanup_via_vss.cmd` too) if it differs.

## VSS call flow

```mermaid
sequenceDiagram
    participant Trigger as backup_via_vss.cmd
    participant DS as diskshadow.exe
    participant VSS as VSS Framework
    participant Writer as Domino Backup Writer
    participant Script as mybackup.cmd

    Trigger->>Trigger: reg query DataPath -> DOMINO_VOLUME, DOMINO_DATA_SUBPATH
    Trigger->>Trigger: mkdir c:\backup_mount (if missing)
    Trigger->>DS: diskshadow -s backup.txt -l backup.log
    DS->>DS: SET CONTEXT PERSISTENT
    DS->>DS: BEGIN BACKUP
    DS->>DS: ADD VOLUME %DOMINO_VOLUME% ALIAS domino_vol
    DS->>VSS: CREATE
    VSS->>Writer: PrepareForBackup / Freeze / Thaw / PostSnapshot
    DS->>VSS: EXPOSE %domino_vol% c:\backup_mount
    DS->>Script: EXEC mybackup.cmd
    Script->>Script: find and read *.tag in c:\backup_mount%DOMINO_DATA_SUBPATH%
    Script->>Script: list directory, write mybackup-listing.log
    DS->>VSS: UNEXPOSE c:\backup_mount
    DS->>DS: END BACKUP
    DS->>VSS: DELETE SHADOWS VOLUME %DOMINO_VOLUME%
    DS->>DS: EXIT
    Trigger->>Trigger: print runtime
```

`SET CONTEXT PERSISTENT` alone is sufficient to get an AutoRecovery-capable snapshot -- no
separate "autorecovery" keyword or flag is needed. Persistent context is itself the
AutoRecovery-capable context; VSS and the provider automatically add the AutoRecover attribute to
the resulting snapshot as a consequence of using it, not as something requested separately. This
mirrors the underlying VSS C API, where `VSS_CTX_APP_ROLLBACK` (persistent, no-auto-release) is
the context that yields AutoRecovery, and `VSS_VOLSNAP_ATTR_AUTORECOVER` is a property reported
back on the resulting snapshot rather than a valid input to `SetContext()`.

## Running

Requires an elevated (Administrator) command prompt, and `diskshadow.exe` available on the
machine -- present by default on Windows Server, or copied over from one onto Windows 11.

```
cd D:\Claude\vssbackup\diskshadow
backup_via_vss.cmd
```

If it's interrupted (e.g. Ctrl+C, or an error partway through) and leaves a shadow copy or an
exposed `c:\backup_mount` behind, clean up before retrying:

```
cleanup_via_vss.cmd
```

`cleanup_via_vss.cmd` is safe to run even when there's nothing to clean up -- `DELETE SHADOWS` on
a volume with no shadow copies is a no-op, not an error, and `UNEXPOSE` on a mount point that
isn't exposed just prints a message.

## Expected output

`backup_via_vss.cmd` prints the detected Domino data directory and target volume, then
`diskshadow`'s own verbose trace (also written to `backup.log`), then `mybackup.cmd`'s tag file
reading and listing confirmation, then the total runtime:

```
Domino data directory : d:\dominodata
Target volume          : d:

-> set verbose on
-> set metadata backup_meta.cab
-> set context persistent
-> begin backup
-> add volume d: alias domino_vol
-> create
-> expose %domino_vol% c:\backup_mount
-> %domino_vol% = {...}

mybackup.cmd: simulating backup of c:\backup_mount\dominodata
Full listing written to mybackup-listing.log

Tag file in snapshot: dominobackup_20260719195247.tag
2

-> unexpose c:\backup_mount
-> end backup
-> delete shadows volume d:

Runtime: 00:00:14.23
```

`mybackup-listing.log` (not printed to console) contains the same tag file reading plus the full
directory listing, for a persistent record of what the placeholder backup step saw.

## Non-goals

This directory intentionally does not:

- Copy, archive, or compress files
- Restore backups
- Schedule backups
- Support multiple snapshot sets in one run
- Support remote/transportable providers
- Implement incremental backups
- Generate `backup.txt`/`cleanup.txt` dynamically (relies on `diskshadow`'s own `%VAR%` substitution against the inherited environment instead)
- support more than one volume per run

It exists only to demonstrate -- and let you verify -- the correct VSS AutoRecovery call sequence
for Domino using a built-in Windows tool. Anything resembling an actual backup (or a simulation of
one) is entirely `mybackup.cmd`'s job, not `diskshadow`'s.

