# vsswriter - Custom Test VSS Writer

A minimal custom VSS writer (`vsswriter.exe`), used to validate a requester's VSS AutoRecovery
handling -- e.g. [`vssbackup/`](../vssbackup/) -- without needing a real Domino server. Registers
itself as `Test Backup Writer`, exposes a single `TestData` component, and participates fully in
the freeze/thaw/AutoRecovery sequence the same way the real Domino Backup Writer does.

## How it works

- **`OnIdentify`**: declares the `TestData` component (`VSS_CT_FILEGROUP`) and, via
  `AddFilesToFileGroup()`, its actual files under the configured data directory -- so a requester
  doing volume-overlap component selection can resolve it to a real volume, not just pick it up
  through a "declared nothing" fallback.
- **`OnPrepareBackup`**: writes generation `1` into a `dominobackup_<timestamp>.tag` marker file in
  the live data directory, before the volume is frozen -- mirroring the real Domino Backup
  Writer's own AutoRecovery marker bump.
- **`OnFreeze`/`OnThaw`**: standard freeze/thaw handling.
- **`OnPostSnapshot`**: if the resulting snapshot carries `VSS_VOLSNAP_ATTR_AUTORECOVER`, mounts
  the snapshot device via a symbolic link, writes a test file into it, waits (simulating a
  delta-merge step), then bumps the tag file's copy inside the snapshot to generation `2` --
  proving the marker update was correctly captured by the freeze -- before unmounting.
- **`OnBackupComplete`/`OnAbort`/`OnBackupShutdown`**: delete the tag file from the live data
  directory as cleanup, so repeated test runs don't accumulate stale `.tag` files.

## Build instructions

Requires Visual Studio 2022 with the Desktop C++ workload (ATL support, Windows SDK, x64 build
tools).

Open an **x64 Native Tools Command Prompt for VS 2022** and run:

```
cd vsswriter
nmake /f mswin64.mak
```

To clean build artifacts:

```
nmake /f mswin64.mak clean
```

## Running

```
vsswriter.exe                Start the writer, using the default data directory (d:\notesdata)
vsswriter.exe -n <path>      Use the specified data directory instead
vsswriter.exe -d             Enable verbose debug logging
vsswriter.exe <path>         Test-only mode: report the volume/drive info for <path> and exit,
                              without starting the writer
```

Once started, `vsswriter.exe` registers with VSS and waits -- run a VSS backup (e.g.
[`vssbackup.exe`](../vssbackup/) or [`diskshadow/backup_via_vss.cmd`](../diskshadow/)) against the
same data directory/volume while it's running to exercise the full writer lifecycle. It shuts down
automatically once the requester completes `BackupComplete()`.

## Non-goals

`vsswriter.exe` is a test double, not a real application writer. It does not:

- back up or protect any real application data
- persist across reboots or run as a service
- support restore (`OnPreRestore`/`OnPostRestore` are minimal stubs)
- support more than one component or one data directory per run
