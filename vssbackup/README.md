# Domino VSS AutoRecovery Reference Implementation

- [Purpose](#purpose)
- [Why VSS AutoRecovery matters for Domino](#why-vss-autorecovery-matters-for-domino)
- [VSS call flow](#vss-call-flow)
- [Component selection](#component-selection)
- [Build instructions](#build-instructions)
- [Running](#running)
  - [Default volume detection](#default-volume-detection)
  - [Default mount point](#default-mount-point)
  - [AutoRecovery tag file check](#autorecovery-tag-file-check)
  - [External backup script](#external-backup-script)
- [Expected output](#expected-output)
- [Non-goals](#non-goals)

## Purpose

`vssbackup.exe` is a minimal, native Windows requester for the Microsoft Volume Shadow Copy Service (VSS).
It creates a **Persistent AutoRecovery** shadow copy of the volume that holds the HCL Domino data directory

The Domino data volume is auto-detected from `HKLM\SOFTWARE\HCL\Domino\DataPath`
(see [Default volume detection](#default-volume-detection) below).

This is **not** a backup application. It does not copy, archive, compress, or restore anything itself.
Its job is to walk through the complete VSS call sequence a real backup product must
implement, with every step logged, and then hand off to an external script,
[`vssbackup.cmd`](vssbackup.cmd) (see [External backup script](#external-backup-script)), once
the snapshot is mounted and verified — so that:

- Backup vendors have a small, readable reference for the correct AutoRecovery flow instead of
  having to "reverse-engineer" it from the general VSS documentation.
- Domino administrators can run it against their own server to confirm the Domino Backup VSS
  writer is registered, healthy, and correctly participates in a snapshot — without needing a
  full third-party backup product installed just to test that. The `*.tag` file check (see
  [AutoRecovery tag file check](#autorecovery-tag-file-check)) gives a direct, visible pass/fail
  signal for that, rather than requiring you to trust the writer's own status report.

A plain whole-volume backup is not enough on its own: Domino's writer only performs AutoRecovery
processing when the requester explicitly selects its exposed component via `AddComponent()` — see
[Component selection](#component-selection).

The entire implementation lives in a single file, [`main.cpp`](main.cpp), intentionally free of
helper classes, frameworks, and abstractions, so it can be read top to bottom like a tutorial.

## Why VSS AutoRecovery matters for Domino

Domino does not rely on VSS writer freeze/thaw to make an application-consistent backup the way
a simple flat-file writer would. Instead, the Domino Backup writer uses the **AutoRecovery**
mechanism: during `PrepareForBackup()` it records a recovery marker into the NSF transaction log,
and during `BackupComplete()` it finalizes that marker. When Domino is restarted against a
snapshot taken this way, it can roll the transaction log forward from that exact marker instead
of requiring a full consistency check.

If a backup product uses the wrong snapshot context, or skips `BackupComplete()`, the writer
never gets to finalize that marker — the snapshot may still exist, but it is no longer the clean
AutoRecovery point Domino expects on restore. That's precisely the gap this tool is meant to make
visible: it explicitly checks for the Domino writer, exercises the full call sequence, and logs
every step so a missing or misbehaving writer is obvious rather than silently wrong.

## VSS call flow

```mermaid
sequenceDiagram
    participant App as vssbackup.exe
    participant VSS as VSS Framework
    participant Writer as Domino Backup Writer
    participant Provider as VSS Provider
    participant Script as vssbackup.cmd

    App->>App: read live *.tag file (before)
    App->>VSS: CoInitializeEx / CreateVssBackupComponents
    App->>VSS: InitializeForBackup()
    App->>VSS: SetBackupState(bSelectComponents=true, VSS_BT_COPY)
    App->>VSS: SetContext(VSS_CTX_APP_ROLLBACK)
    App->>VSS: GatherWriterMetadata()
    VSS->>Writer: identify
    App->>VSS: GatherWriterStatus() / enumerate writers
    App->>VSS: GetWriterMetadata() / AddComponent(DominoDatabases)
    App->>VSS: IsVolumeSupported()
    App->>VSS: StartSnapshotSet()
    App->>VSS: AddToSnapshotSet(volume)
    App->>VSS: PrepareForBackup()
    VSS->>Writer: OnPrepareBackup (bumps *.tag, writes AutoRecovery marker)
    App->>VSS: DoSnapshotSet()
    VSS->>Provider: create shadow copy
    App->>VSS: ExposeSnapshot(mount folder)
    App->>App: read mounted *.tag file (after) -- compare to "before"
    App->>Script: vssbackup.cmd (NOTESDATA, VSSBACKUP_BACKUP_TIME, ...)
    App->>VSS: SetBackupSucceeded(DominoDatabases)
    App->>VSS: BackupComplete()
    VSS->>Writer: OnBackupComplete (finalizes AutoRecovery marker)
    App->>App: DeleteVolumeMountPoint() ("UnexposeSnapshot" equivalent)
    App->>VSS: DeleteSnapshots()
    App->>VSS: CoUninitialize
```

A note on four steps that deviate from the naive flow description:

- **`SetBackupState()` is included even though it isn't in the spec's step list, and uses
  `VSS_BT_COPY` with component selection enabled.** It must be called between
  `InitializeForBackup()` and `PrepareForBackup()` to declare the backup type at all — skipping it
  makes `PrepareForBackup()` fail with `VSS_E_BAD_STATE`. The specific `(bSelectComponents=true,
  VSS_BT_COPY)` combination matters beyond that: a plain whole-volume backup with zero components
  selected — what an earlier version of this tool did, using `VSS_BT_FULL` and
  `bSelectComponents=false` — never triggers Domino's AutoRecovery processing at all, regardless
  of context flags. Confirmed against a working Veeam VSS log: the Domino writer only ran "Auto
  Recovery Operations" once a `DominoDatabases` component was explicitly selected via
  `AddComponent()` in a `VSS_BT_COPY` backup; an otherwise-identical `VSS_BT_FULL`, no-component
  run from the same log hit the exact same `Writable VSS Snapshot not supported` failure this tool
  was hitting. See [Component selection](#component-selection) below. `VSS_BT_COPY` is also the
  correct semantic choice for a non-invasive reference tool regardless of that finding — unlike
  `VSS_BT_FULL`, a copy backup does not affect Domino's own backup/log-truncation history.

- **The context is `VSS_CTX_APP_ROLLBACK` with no extra flags.** `VSS_CTX_APP_ROLLBACK`
  (`VSS_VOLSNAP_ATTR_PERSISTENT | VSS_VOLSNAP_ATTR_NO_AUTO_RELEASE`) is *itself* the
  AutoRecovery-capable "persistent" context DiskShadow's `set context persistent autorecovery`
  maps to. The only attribute flag that combines with it is
  `VSS_VOLSNAP_ATTR_NO_AUTORECOVERY`, which opts **out** of AutoRecovery.
  `VSS_VOLSNAP_ATTR_AUTORECOVER` is a property reported back on the resulting snapshot, not a
  valid input to `SetContext()` — passing it in returns `VSS_E_UNSUPPORTED_CONTEXT`.

- **There is no literal `UnexposeSnapshot()` COM method.** `ExposeSnapshot()` itself is real and
  is used exactly as the spec names it — passing `VSS_VOLSNAP_ATTR_EXPOSED_LOCALLY` and an
  existing empty NTFS directory mounts the snapshot there directly; VSS resolves the snapshot to
  a proper volume identity internally (an earlier version of this tool tried to shortcut that by
  calling the Windows API `SetVolumeMountPoint()` directly against the snapshot's raw device object
  path from `GetSnapshotProperties()` — that fails with `E_INVALIDARG`, since
  `SetVolumeMountPoint`'s target argument must be a `\\?\Volume{GUID}\`-style volume name, not a
  raw device object path). For the un-mount side, the directory `ExposeSnapshot()` mounted is
  unmounted the same way any volume mount point is: `DeleteVolumeMountPoint()`.

## Component selection

VSS supports two shapes of backup: a plain whole-volume backup (no components), and a
*component-based* backup, where the requester asks each writer's metadata what components it
exposes and explicitly selects the ones it wants via `AddComponent()`. Domino's writer only
performs AutoRecovery processing under the second shape — it exposes a single component
(observed as `DominoDatabases`), and this tool selects it automatically.

**A component is selected if it's verifiably on the target volume, or if its writer is the Domino
Backup Writer.** For every component every writer exposes, this tool resolves that component's own
declared files (`GetFile()` / `GetDatabaseFile()` / `GetDatabaseLogFile()`) to their volume via
`GetVolumePathNameW()` — the same API a writer would use to check itself (a custom test writer's
own `CheckRequestedVolumesInVssScope()` does exactly this, on the writer side) — and selects the
component if that volume matches the one this tool is snapshotting. Declared paths are expanded via
`ExpandEnvironmentStringsW()` first, since writers commonly declare paths like `%windir%\System32\
...` rather than fully-qualified ones (several OS-infrastructure writers do this for their own
data); without expanding them first, `GetVolumePathNameW()` treats an unrecognized path as relative
and silently resolves it against this process's own current directory, which can falsely "match"
whatever volume `vssbackup.exe` happens to be launched from. A component with no resolvable
files at all is skipped, **unless** its writer is Domino's, which is always selected regardless:
the real Domino Backup Writer does not reliably declare per-file component metadata through
`GatherWriterMetadata()`, so volume overlap alone cannot be trusted to find it, and this is the one
writer this tool exists specifically to exercise. Everything else — OS-infrastructure writers like
ASR, COM+ REGDB, System Writer, Registry Writer, and so on — is included only by genuine, verified
volume overlap, same as any other writer (a custom test writer used to validate this tool declares
its own files via `AddFilesToFileGroup()` for exactly this reason, so it needs no special case).

1. After `GatherWriterMetadata()`, it calls `GetWriterMetadataCount()` / `GetWriterMetadata()` to
   walk every writer's metadata, noting once per writer whether its name matches Domino's.
2. For each component, it resolves its files to a volume as above; it's selected if that volume
   matches the target volume, or if its writer is Domino's — then
   `AddComponent(instanceId, writerId, type, logicalPath, componentName)` is called and it's
   remembered. Otherwise it's skipped with a note.
3. Once selection is done, it prints whether Domino's component specifically was among those
   selected (`Domino Backup writer: component selected, will participate in this backup.` or
   `... no component selected ...`).
4. After the snapshot is created and inspected, it calls `SetBackupSucceeded()` once per added
   component, before `BackupComplete()` — the standard component-based backup completion step.

Earlier approaches were tried and reverted: filtering every writer by name excluded legitimate
writers (like the test writer); selecting every component unconditionally swept in unrelated
OS-infrastructure writers and appeared to abort the whole writer sequence; and pure volume overlap
with no exceptions missed Domino itself, since its writer doesn't declare files reliably enough to
be found by volume overlap alone. The current rule — volume overlap for everyone, plus an
unconditional exception for Domino — is the first version that gets both halves right at once.

If the Domino writer isn't found, no `AddComponent()` call happens for it, and a note is printed —
AutoRecovery is then expected to be skipped by the writer, the same way a whole-volume backup with
no components is.

## Build instructions

Requires Visual Studio 2022 with the Desktop C++ workload (Windows SDK, x64 build tools).

Open an **x64 Native Tools Command Prompt for VS 2022** and run:

```
cd D:\Claude\vssbackup
nmake /f mswin64.mak
```

This produces `vssbackup.exe`. To clean build artifacts:

```
nmake /f mswin64.mak clean
```

## Running

Must be run from an elevated (Administrator) command prompt — VSS snapshot creation and volume
mount-point management both require administrator rights.

```
vssbackup.exe                          Auto-detect the Domino data volume
vssbackup.exe -volume E:               Use the specified volume instead of auto-detection
vssbackup.exe -mount C:\some\path      Override the default snapshot mount location
vssbackup.exe -pause                   Pause before unmounting, to inspect the snapshot yourself
vssbackup.exe -quiet                   Hide supplementary "--" detail lines
vssbackup.exe -help                    Show usage
```

`-pause` stops right after the tag file comparison and before `vssbackup.cmd` runs — the
snapshot and mount are both still fully intact at that point — and waits for Enter before
continuing on. Useful for manually browsing `Explorer`/another console into the mount point to
confirm the content matches expectations before the script (or `BackupComplete()`/unmount/deletion
after it) runs.

`-quiet` hides the supplementary `--`-prefixed detail lines (registry values, mount directory
status, component names, ...). It never touches the core `Calling X()` / `Success` / `FAILED` VSS
step trace or the tag file / writer status lines — those are the actual point of this tool, so
they're always shown regardless of `-quiet`.

### Default volume detection

With no `-volume` argument, the tool reads the full Domino data directory directly from:

```
HKEY_LOCAL_MACHINE\SOFTWARE\HCL\Domino
    DataPath
```

The volume (drive letter) is used for the snapshot itself; the rest of the path is what gets
passed to `vssbackup.cmd` as `NOTESDATA`, not the whole volume. If the key or value doesn't exist,
the tool prints a clear error and asks you to pass `-volume` explicitly — in that case there is no
known data directory, so `NOTESDATA` falls back to the mount root instead.

### Default mount point

`C:\domino-vss-snapshot`, created if it doesn't already exist. Only the VSS mount *association*
is removed when the tool finishes (`DeleteVolumeMountPoint`) — the plain empty directory itself
is left in place afterward, so it's there to inspect between runs rather than disappearing along
with the snapshot.

### AutoRecovery tag file check

Domino's Backup Writer bumps a generation number into a `*.tag` marker file in the data directory
during `PrepareForBackup()`, before the volume is frozen. This tool looks for that file twice,
independently, and is explicit about whether it was found each time:

1. In the live data directory, before any VSS call is made ("before").
2. In the mounted snapshot, after `ExposeSnapshot()` succeeds ("after").

Each check prints `FOUND -- <filename>` with its content, or `NOT FOUND`, on its own. If both are
found, the two values are compared: a changed value is direct, visible proof the writer's
AutoRecovery marker update was correctly captured by the freeze, rather than just trusting the
writer's own reported state; an unchanged value means Domino may not have updated its marker
during `PrepareForBackup()` (worth investigating on the Domino side, and expected if the writer
itself reports the snapshot mount failed).

### External backup script

What happens with the mounted data is deliberately not this tool's concern — see
[Non-goals](#non-goals). Once the snapshot is mounted and the tag file re-checked, `vssbackup.exe`
looks for `vssbackup.cmd`, first next to itself (the executable's own directory) and, if not found
there, in the current working directory — covering a build that puts `vssbackup.exe` in its own
output folder (e.g. `bin\w64`) separate from where `vssbackup.cmd` and the rest of the project
live, as long as it's run from that project directory. If found, it's run and waited on before
continuing on to `BackupComplete()` — the snapshot and mount are both still fully intact while it
runs. If it isn't found in either location, this step is skipped with a note — it's optional.

The included [`vssbackup.cmd`](vssbackup.cmd) only *simulates* a backup: it lists `NOTESDATA`'s own
immediate entries (`dir /b`, not recursive — add `/s` to also descend into subdirectories),
alongside the environment variables it received, redirected by default to
`vssbackup-notesdata_<time>.log` — one file per backup time (from `VSSBACKUP_BACKUP_TIME`), not
printed to console. Replace its body with real backup logic (e.g. `robocopy` to a backup target)
to make it an actual backup step, or leave it as-is to use this tool purely as an AutoRecovery
verification check.

`vssbackup.exe` sets these environment variables before running the script:

| Variable                | Meaning                                                                 |
|--------------------------|------------------------------------------------------------------------|
| `NOTESDATA`              | Mounted Domino data directory (what the script should act on)          |
| `VSSBACKUP_MOUNT`        | Snapshot mount root                                                    |
| `VSSBACKUP_TAG_FILE`     | Full path of the AutoRecovery tag file in the snapshot (empty if none) |
| `VSSBACKUP_BACKUP_TIME`  | Backup timestamp derived from the tag file (see below; empty if none)  |

`VSSBACKUP_BACKUP_TIME` is derived from the tag file found in the *mounted snapshot* ("after"),
formatted as `YYYYMMDDHHMMSS` — the same compact form real Domino installs use for the tag filename's
own embedded generation timestamp (e.g. `dominobackup_20260719132740.tag`), which is used directly if present;
otherwise the tag file's own last-write time is formatted the same way as a fallback (e.g. for a plain `dbiid.tag`).
Already filename-safe as-is, with no separators to strip.

## Expected output

Every non-blank console line is prefixed with a `[yyyy-mm-dd hh:mm:ss.mmm]` timestamp (blank
spacer lines between blocks are left clean; the log file itself is not timestamped — see
[Log file](#log-file) above). Beside the "Calling X()" / HRESULT
blocks for each VSS call, lines prefixed `--` report on the tool's own non-VSS work (registry
lookups, directory creation, mount status):

```
[2026-07-19 14:32:05.007] No -volume specified, auto-detecting the Domino data volume...
[2026-07-19 14:32:05.014]   -- Opening registry key HKEY_LOCAL_MACHINE\SOFTWARE\HCL\Domino...
[2026-07-19 14:32:05.022]   -- Registry value "DataPath" = D:\Domino\Data
[2026-07-19 14:32:05.031] Detected Domino data directory: D:\Domino\Data
[2026-07-19 14:32:05.034]   -- Volume: D:  Data subpath within volume: \Domino\Data
[2026-07-19 14:32:05.038] Target volume    : D:\
[2026-07-19 14:32:05.043] Snapshot mount at: C:\domino-vss-snapshot
[2026-07-19 14:32:05.049] Tag file (*.tag) in D:\Domino\Data: FOUND -- dbiid.tag
[2026-07-19 14:32:05.056]   Content (before snapshot): 1

[2026-07-19 14:32:05.065] Calling CoInitializeEx()
[2026-07-19 14:32:05.068] Success

[2026-07-19 14:32:05.073] Calling CreateVssBackupComponents()
[2026-07-19 14:32:05.079] Success

[2026-07-19 14:32:05.087] Calling InitializeForBackup()
[2026-07-19 14:32:05.096] Success

[2026-07-19 14:32:05.100] Calling SetBackupState()
[2026-07-19 14:32:05.105] Success

[2026-07-19 14:32:05.112] Calling SetContext()
[2026-07-19 14:32:05.120] Success

[2026-07-19 14:32:05.123] Calling GatherWriterMetadata()
[2026-07-19 14:32:06.127] Success

[2026-07-19 14:32:06.133] Calling GatherWriterStatus()
[2026-07-19 14:32:06.140] Success

[2026-07-19 14:32:06.149] 3 VSS writer(s) registered.

[2026-07-19 14:32:06.153]   Writer Name : Domino Backup Writer   <-- Domino Backup writer
[2026-07-19 14:32:06.158]   State       : Stable
[2026-07-19 14:32:06.164]   Last Error  : None

[2026-07-19 14:32:06.172] Domino Backup writer: FOUND and included in this snapshot set.

[2026-07-19 14:32:06.175] Calling GetWriterMetadataCount()
[2026-07-19 14:32:06.179] Success
[2026-07-19 14:32:06.184]   -- Domino Backup Writer exposes 1 component(s).
[2026-07-19 14:32:06.190]   -- Component: "DominoDatabases"

[2026-07-19 14:32:06.198] Calling AddComponent()
[2026-07-19 14:32:06.207] Success
[2026-07-19 14:32:06.208] Domino Backup writer: component selected, will participate in this backup.

[2026-07-19 14:32:06.211] Calling IsVolumeSupported()
[2026-07-19 14:32:06.216] Success
...
[2026-07-19 14:32:07.223] Calling DoSnapshotSet()
[2026-07-19 14:32:12.231] Success

[2026-07-19 14:32:12.234]   -- Creating mount directory (if it doesn't already exist): C:\domino-vss-snapshot
[2026-07-19 14:32:12.238]   -- Mount directory ready.

[2026-07-19 14:32:12.244] Calling ExposeSnapshot()
[2026-07-19 14:32:12.251] Success
[2026-07-19 14:32:12.259]   -- Snapshot is now browsable at C:\domino-vss-snapshot\
[2026-07-19 14:32:12.271] Tag file (*.tag) in C:\domino-vss-snapshot\Domino\Data: FOUND -- dbiid.tag
[2026-07-19 14:32:12.275]   Content (in snapshot)    : 2
[2026-07-19 14:32:12.280] Tag changed (1 -> 2) -- Domino's
[2026-07-19 14:32:12.286] AutoRecovery marker update was correctly captured by the freeze.

[2026-07-19 14:32:12.290] Calling vssbackup.cmd()
[2026-07-19 14:32:12.290]   -- Script: D:\Claude\vssbackup\vssbackup.cmd
[2026-07-19 14:32:12.291]   -- NOTESDATA=C:\domino-vss-snapshot\Domino\Data
[2026-07-19 14:32:12.292]   -- VSSBACKUP_BACKUP_TIME=20260719143205
vssbackup.cmd: simulating backup of C:\domino-vss-snapshot\Domino\Data
Backup timestamp: 20260719143205
Full listing written to vssbackup-notesdata_20260719143205.log

[2026-07-19 14:32:12.293]   -- vssbackup.cmd exited with code 0

[2026-07-19 14:32:12.302] Calling SetBackupSucceeded()
[2026-07-19 14:32:12.305] Success

[2026-07-19 14:32:12.310] Calling BackupComplete()
[2026-07-19 14:32:12.316] Success

[2026-07-19 14:32:12.324] Calling DeleteVolumeMountPoint ("UnexposeSnapshot" equivalent)()
[2026-07-19 14:32:12.333] Success
[2026-07-19 14:32:12.336]   -- Mount association removed. The directory itself is left in place at C:\domino-vss-snapshot (not deleted) for inspection.

[2026-07-19 14:32:12.341] Calling DeleteSnapshots()
[2026-07-19 14:32:12.347] Success

[2026-07-19 14:32:12.355] Calling CoUninitialize()
[2026-07-19 14:32:12.364] Success

[2026-07-19 14:32:12.368] Completed successfully.
[2026-07-19 14:32:12.369] Runtime: 7.421 seconds
```

On failure, every step prints the API name, the HRESULT in hex, its symbolic name where known
(e.g. `VSS_E_PROVIDER_VETO`), and a human-readable explanation — never a bare hex code. The same
symbolic-name lookup is used for a writer's `Last Error` field, e.g.
`0x800423f2 (VSS_E_WRITERERROR_TIMEOUT)` rather than a bare hex code.

## Non-goals

`vssbackup.exe` itself intentionally does not:

- copy, archive, or compress files
- restore backups
- schedule backups
- support multiple snapshot sets in one run
- support remote/transportable providers
- implement incremental backups

It exists only to demonstrate — and let you verify — the correct VSS AutoRecovery call sequence for Domino.
Anything resembling an actual backup (or a simulation of one) is entirely
[`vssbackup.cmd`](vssbackup.cmd)'s job, not the executable's — see [External backup script](#external-backup-script).
