# domino-backup-vss

Backup VSS Resources for Domino Backup

Reference resources for the correct Volume Shadow Copy Service (VSS) "Persistent AutoRecovery"
call sequence for HCL Domino, from three different angles: a custom C++ requester, a custom C++
test writer, and Microsoft's own built-in `diskshadow.exe` tool. None of these are backup
applications themselves -- each demonstrates and lets you verify the correct VSS mechanics, then
hands off to a placeholder script/step where a real backup product would do its own work.

## Contents

### [`vssbackup/`](vssbackup/)

A minimal, single-file C++20/Win32 requester (`vssbackup.exe`) that walks through the complete
VSS AutoRecovery call sequence a real backup product must implement -- `SetContext`,
`GatherWriterMetadata`, component selection by volume overlap, `PrepareForBackup`,
`DoSnapshotSet`, exposing and verifying the snapshot, and tearing it down -- with every step
logged. Auto-detects the Domino data volume from the registry. See
[vssbackup/README.md](vssbackup/README.md).

### [`vsswriter/`](vsswriter/)

A custom C++ VSS writer (`vsswriter.exe`) used to validate `vssbackup/`'s (or any other
requester's) behavior without needing a real Domino server. Registers a component, participates
in the freeze/thaw/AutoRecovery sequence, and bumps a `.tag` marker file the same way the real
Domino Backup Writer does, so the requester side can be tested independently. See
[vsswriter/README.md](vsswriter/README.md).

### [`diskshadow/`](diskshadow/)

The same "Persistent AutoRecovery" sequence, driven entirely by plain `.cmd`/`.txt` scripts using
Microsoft's built-in `diskshadow.exe` tool instead of a custom requester -- no compilation
required. Auto-detects the Domino data volume from the registry the same way `vssbackup/` does.
See [diskshadow/README.md](diskshadow/README.md).

## Building

`vssbackup/` and `vsswriter/` each build with `nmake` from a Visual Studio x64 Native Tools
command prompt:

```
cd vssbackup
nmake /f mswin64.mak

cd ..\vsswriter
nmake /f mswin64.mak
```

`diskshadow/` needs no build step -- see its own README for requirements and usage.

## License

Apache License 2.0 -- see [LICENSE](LICENSE).
