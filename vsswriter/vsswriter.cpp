
/*
 * --- Example Backup Volume Shadow Copy Service (VSS) Writer ---
 *
 * Copyright (c) 2026 Nash!Com, Daniel Nashed
 * SPDX-License-Identifier: Apache-2.0
 * Licensed under the Apache License, Version 2.0.
 * See LICENSE or https://www.apache.org/licenses/LICENSE-2.0
 *
 * Reference implementation of a Volume Shadow Copy Service (VSS) writer
 * that demonstrates how a backup-aware application participates in
 * Persistent AutoRecovery snapshots and updates the mounted snapshot
 * during the AutoRecovery phase.
 *
 * This is a TEST VSS writer intended for development, diagnostics and
 * integration testing. Its purpose is to demonstrate—step by step, with
 * full logging—the VSS writer callbacks, metadata, component selection
 * and AutoRecovery flow expected by backup applications such as the
 * HCL Domino Backup VSS requester.
 *
 * Build: nmake /f mswin64.mak (see README.md)
 */

#include <windows.h>
#include <vss.h>
#include <vswriter.h>
#include <atlbase.h>
#include <fileapi.h>
#include <stdio.h>
#include <time.h>

#include <iostream>
#include <string>
#include <vector>

#include "vsswriter.hpp"

/*

General information about VSS:
https://docs.microsoft.com/en-us/windows-server/storage/file-server/volume-shadow-copy-service

VSS Writer Documentation:
https://docs.microsoft.com/en-us/windows/win32/api/vswriter/nl-vswriter-cvsswriter

Useful commands:

vssadmin list writers

Manual mount operation would look like this. 
The final backslash is required!

mklink /D c:\backupvss_snapshot \\?\GLOBALROOT\Device\HarddiskVolumeShadowCopy42\"

*/

char g_szTaskName[]  = "testvss";

static const wchar_t  g_wszTestVSSWriterName[]   = L"Test Backup Writer";
static const wchar_t  g_wszDataGroupName[]       = L"TestData";
static char           g_szSnapshotMount[MAX_PATH+1] = "C:\\testvss_snapshot";
static int            g_SnapshotStatus = 0;
static wchar_t        g_wszDataDirectory[MAX_PATH+1] = L"d:\\notesdata";
static wchar_t        g_wszTagFileName[MAX_PATH+1]   = L"";


static int g_LogLevel = 0;

#define DOMINO_WRITER_GUID   L"{80461abd-eb56-4daa-8e92-ca8d3689abcd}"

void log_internal (char *pszPrefix, char *pszLogMessage, HRESULT hr)
{
    time_t now;
    struct tm *tm_info;
    char   time_buf[32];
    static char szEmpty[] = "";

    if (NULL == pszPrefix)
        pszPrefix = szEmpty;

    if (NULL == pszLogMessage)
        return;

    time(&now);
    tm_info = localtime(&now);

    strftime (time_buf, sizeof(time_buf), "%Y-%m-%d %H:%M:%S", tm_info);

    if (hr)
        printf("[%s] %s%s: 0x%x\n", time_buf, pszPrefix, pszLogMessage, hr);
    else
        printf("[%s] %s%s\n", time_buf, pszPrefix, pszLogMessage);
}

void log_msg (char *pszLogMessage)
{
    log_internal ("", pszLogMessage, 0);
}

void log_error (char *pszLogMessage, HRESULT hr)
{
    log_internal ("", pszLogMessage, hr);
}

void debug (char *pszLogMessage)
{
    if (g_LogLevel < 1)
        return;

    log_internal ("", pszLogMessage, 0);
}


void ConvertWcharToUppercase(wchar_t* str)
{
    while(*str != L'\0')
    {
        *str = towupper(*str);
        str++;
    }
}


void DumpVolSnapAttr(LONG lContext)
{

    if (lContext & VSS_VOLSNAP_ATTR_PERSISTENT)
        printf ("VSS_VOLSNAP_ATTR_PERSISTENT\n");

    if (lContext & VSS_VOLSNAP_ATTR_NO_AUTORECOVERY)
        printf ("VSS_VOLSNAP_ATTR_NO_AUTORECOVERY\n");

    if (lContext & VSS_VOLSNAP_ATTR_CLIENT_ACCESSIBLE)
        printf ("VSS_VOLSNAP_ATTR_CLIENT_ACCESSIBLE\n");

    if (lContext & VSS_VOLSNAP_ATTR_NO_AUTO_RELEASE)
        printf ("VSS_VOLSNAP_ATTR_NO_AUTO_RELEASE\n");

    if (lContext & VSS_VOLSNAP_ATTR_NO_WRITERS)
        printf ("VSS_VOLSNAP_ATTR_NO_WRITERS\n");

    if (lContext & VSS_VOLSNAP_ATTR_TRANSPORTABLE)
        printf ("VSS_VOLSNAP_ATTR_TRANSPORTABLE\n");

    if (lContext & VSS_VOLSNAP_ATTR_NOT_SURFACED)
        printf ("VSS_VOLSNAP_ATTR_NOT_SURFACED\n");

    if (lContext & VSS_VOLSNAP_ATTR_NOT_TRANSACTED)
        printf ("VSS_VOLSNAP_ATTR_NOT_TRANSACTED\n");

    if (lContext & VSS_VOLSNAP_ATTR_HARDWARE_ASSISTED)
        printf ("VSS_VOLSNAP_ATTR_HARDWARE_ASSISTED\n");

    if (lContext & VSS_VOLSNAP_ATTR_DIFFERENTIAL)
        printf ("VSS_VOLSNAP_ATTR_DIFFERENTIAL\n");

    if (lContext & VSS_VOLSNAP_ATTR_PLEX)
        printf ("VSS_VOLSNAP_ATTR_PLEX\n");

    if (lContext & VSS_VOLSNAP_ATTR_IMPORTED)
        printf ("VSS_VOLSNAP_ATTR_IMPORTED\n");

    if (lContext & VSS_VOLSNAP_ATTR_EXPOSED_LOCALLY)
        printf ("VSS_VOLSNAP_ATTR_EXPOSED_LOCALLY\n");

    if (lContext & VSS_VOLSNAP_ATTR_EXPOSED_REMOTELY)
        printf ("VSS_VOLSNAP_ATTR_EXPOSED_REMOTELY\n");

    if (lContext & VSS_VOLSNAP_ATTR_AUTORECOVER)
        printf ("VSS_VOLSNAP_ATTR_AUTORECOVER\n");

    if (lContext & VSS_VOLSNAP_ATTR_ROLLBACK_RECOVERY)
        printf ("VSS_VOLSNAP_ATTR_ROLLBACK_RECOVERY\n");

    if (lContext & VSS_VOLSNAP_ATTR_DELAYED_POSTSNAPSHOT)
        printf ("VSS_VOLSNAP_ATTR_DELAYED_POSTSNAPSHOT\n");

    if (lContext & VSS_VOLSNAP_ATTR_TXF_RECOVERY)
        printf ("VSS_VOLSNAP_ATTR_TXF_RECOVERY\n");

    if (lContext & VSS_VOLSNAP_ATTR_FILE_SHARE)
        printf ("VSS_VOLSNAP_ATTR_FILE_SHARE\n");

    printf ("\n");
}


BOOL WriteTestFile(LPCWSTR wszSnapshotMount)
{
    WCHAR wszFileName[MAX_PATH];
    HANDLE hFile;
    DWORD dwWritten;

    time_t now;
    struct tm *tm_info;

    char szTimestamp[64];
    char szContent[128];

    now = time(NULL);
    tm_info = localtime(&now);

    strftime (szTimestamp, sizeof(szTimestamp), "%Y%m%d-%H%M%S", tm_info);
    snprintf (szContent,   sizeof(szContent),   "Snapshot test written at %s\r\n", szTimestamp);
    swprintf (wszFileName, sizeof(wszFileName), L"%ls\\snapshot-test-%hs.txt", wszSnapshotMount, szTimestamp);

    hFile = CreateFileW(
                wszFileName,
                GENERIC_WRITE,
                0,
                NULL,
                CREATE_ALWAYS,
                FILE_ATTRIBUTE_NORMAL,
                NULL);

    if (hFile == INVALID_HANDLE_VALUE)
    {
        wprintf (L"CreateFileW failed [%lu]: %ls\n", GetLastError(), wszFileName);
        return FALSE;
    }

    if (!WriteFile (hFile, szContent, (DWORD) strlen(szContent), &dwWritten, NULL))
    {
        wprintf (L"WriteFile failed [%lu]\n", GetLastError());

        CloseHandle (hFile);
        return FALSE;
    }

    CloseHandle (hFile);
    wprintf (L"Test file written: %ls\n", wszFileName);
    return TRUE;
}


// Builds (once) and caches this run's tag file BASE NAME (no directory),
// e.g. dominobackup_20260719143205.tag -- matching the naming convention
// vssbackup.exe recognizes (a *.tag file with a 14-digit YYYYMMDDHHMMSS
// run somewhere in the name). Generated once and reused for every
// WriteTagFile() call in this run -- the live-volume write and the
// snapshot write below both need the SAME base name, since the second one
// is meant to update the very file the freeze already captured, just seen
// through the snapshot instead of the live volume.
LPCWSTR GetTagFileBaseName()
{
    time_t     now;
    struct tm *tm_info;
    wchar_t    wszTimestamp[32] = {0};

    if (g_wszTagFileName[0])
        return g_wszTagFileName;

    now = time (NULL);
    tm_info = localtime (&now);

    wcsftime (wszTimestamp, sizeof(wszTimestamp)/sizeof(wchar_t), L"%Y%m%d%H%M%S", tm_info);

    swprintf (g_wszTagFileName, sizeof(g_wszTagFileName)/sizeof(wchar_t),
              L"dominobackup_%ls.tag", wszTimestamp);

    return g_wszTagFileName;
}


// Writes nGeneration ("1" or "2") as the tag file's entire content inside
// wszDirectory, creating the file on first call. Called once against
// g_wszDataDirectory (the live volume) before the snapshot is created, and
// again against the mounted snapshot path once pending deltas have been
// applied to it -- both calls target the same base name from
// GetTagFileBaseName(), so the second write updates the very copy the
// freeze already captured.
BOOL WriteTagFile (LPCWSTR wszDirectory, int nGeneration)
{
    wchar_t wszFileName[MAX_PATH+1] = {0};
    HANDLE  hFile;
    DWORD   dwWritten;
    char    szContent[16] = {0};

    swprintf (wszFileName, sizeof(wszFileName)/sizeof(wchar_t), L"%ls\\%ls", wszDirectory, GetTagFileBaseName());

    snprintf (szContent, sizeof (szContent), "%d", nGeneration);

    hFile = CreateFileW (
                wszFileName,
                GENERIC_WRITE,
                0,
                NULL,
                CREATE_ALWAYS,
                FILE_ATTRIBUTE_NORMAL,
                NULL);

    if (hFile == INVALID_HANDLE_VALUE)
    {
        wprintf (L"CreateFileW failed [%lu]: %ls\n", GetLastError(), wszFileName);
        return FALSE;
    }

    if (!WriteFile (hFile, szContent, (DWORD) strlen (szContent), &dwWritten, NULL))
    {
        wprintf (L"WriteFile failed [%lu]\n", GetLastError());
        CloseHandle (hFile);
        return FALSE;
    }

    CloseHandle (hFile);
    wprintf (L"Tag file written: %ls (value: %d)\n", wszFileName, nGeneration);
    return TRUE;
}


// Deletes this run's tag file from the live data directory, if any, and
// clears the cached base name so the next WriteTagFile() call starts a
// fresh file/timestamp. The copy inside the snapshot needs no separate
// cleanup -- it goes away with the shadow copy itself when the requester
// deletes the snapshot set.
BOOL DeleteTagFile()
{
    wchar_t wszFileName[MAX_PATH+1] = {0};
    BOOL    bResult = TRUE;

    if (!g_wszTagFileName[0])
        return TRUE;

    swprintf (wszFileName, sizeof(wszFileName)/sizeof(wchar_t), L"%ls\\%ls", g_wszDataDirectory, g_wszTagFileName);

    if (INVALID_FILE_ATTRIBUTES == GetFileAttributesW (wszFileName))
    {
        g_wszTagFileName[0] = L'\0';
        return TRUE;
    }

    if (!DeleteFileW (wszFileName))
    {
        wprintf (L"DeleteFileW failed [%lu]: %ls\n", GetLastError(), wszFileName);
        bResult = FALSE;
    }
    else
    {
        wprintf (L"Tag file deleted: %ls\n", wszFileName);
    }

    g_wszTagFileName[0] = L'\0';
    return bResult;
}


TestVSSWriter::TestVSSWriter()
{
    debug ("TestVSSWriter::TestVSSWriter called");
}

TestVSSWriter::~TestVSSWriter()
{
    debug ("TestVSSWriter::~TestVSSWriter called");
    Uninitialize();
}

STDMETHODIMP TestVSSWriter::Uninitialize()
{
    debug ("TestVSSWriter::Uninitialize called");

    return Unsubscribe();
}


STDMETHODIMP TestVSSWriter::Initialize()
{
    HRESULT hr  = S_OK;
    VSS_ID TestVSSWriterId = {0};

    hr = CLSIDFromString (DOMINO_WRITER_GUID, &TestVSSWriterId);

    if (S_OK != hr)
    {
        log_error ("Cannot convert GUID", hr);
        goto Done;
    }

    hr = CVssWriter::Initialize(
        TestVSSWriterId,            // ID
        g_wszTestVSSWriterName,     // name
        VSS_UT_USERDATA,            // usage type
        VSS_ST_OTHER,               // source type
        VSS_APP_FRONT_END,          // application level
        60*1000,                    // freeze timeout value
        VSS_AWS_NO_ALTERNATE_WRITER // No alternate writer
    );

    if (S_OK != hr)
    {
        log_error ("CVssWriter::Initialize failed", hr);
        goto Done;
    }

    // Subscribe for events
    hr = Subscribe();

    if (S_OK != hr)
    {
        log_error ("CVssWriter::Subscribe failed", hr);
        goto Done;
    }

Done:

    return hr;
}

STDMETHODIMP_(bool) TestVSSWriter::AddComponents (IVssCreateWriterMetadata *pMetadata)
{
    bool    bResult = false;
    HRESULT hr      = S_OK;

    hr = pMetadata->AddComponent(
        VSS_CT_FILEGROUP,        // Component type
        g_wszDataDirectory,      // Logical path
        g_wszDataGroupName,      // Component name
        g_wszDataGroupName,      // Caption / Friendly name
        NULL,                    // Icon
        0,                       // Icon size
        false,                   // Restore metadata (reserved for future use)
        false,                   // Notify on backup complete (reserved for future use)
        false,                   // Selectable
        false,                   // Selectable for restore
        VSS_CF_BACKUP_RECOVERY); // dwComponentFlags: Signal that we want to update the snapshot in OnPostSnapshot event to signal VSS_VOLSNAP_ATTR_AUTORECOVER

    if (S_OK != hr)
    {
        log_error ("AddComponent Error", hr);
        goto Done;
    }

    /* Declare the component's actual files so a requester doing
       volume-overlap component selection can resolve TestData to a real
       volume, instead of only picking it up via a "declared nothing"
       fallback. */
    hr = pMetadata->AddFilesToFileGroup(
        g_wszDataDirectory,      // Logical path (same as AddComponent)
        g_wszDataGroupName,      // Group name
        g_wszDataDirectory,      // Path
        L"*.*",                  // Filespec -- everything under it
        true,                    // Recursive
        NULL);                   // Alternate location

    if (S_OK != hr)
    {
        log_error ("AddFilesToFileGroup Error", hr);
        goto Done;
    }

    bResult = true;

Done:

    return bResult;
}

/*
 OnIdentify event handler
 ------------------------
 It is called as a result of the Requester calling GatherWriterMetadata.
 Writer should express its metadata by describing how Requesters should deal with it during backup and restore and which files it covers.
*/

STDMETHODIMP_(bool) TestVSSWriter::OnIdentify (IVssCreateWriterMetadata *pMetadata)
{
    HRESULT hr      = S_OK;
    bool    bResult = false;

    debug ("TestVSSWriter::OnIdentify called");

    hr = pMetadata->SetRestoreMethod(
        VSS_RME_RESTORE_TO_ALTERNATE_LOCATION,
        NULL,
        NULL,
        VSS_WRE_ALWAYS,
        false);

    if (S_OK != hr)
    {
        log_error ("Error in SetRestoreMethod()", hr);
        goto Done;
    }

    if (!AddComponents (pMetadata))
    {
        log_error ("Error in AddComponents", S_OK);
        goto Done;
    }

    /*
      Returning false from OnIdentify has very strong implications.
      Unlike other events it does not indicate error on the Requester side.
      Instead it makes Writer completely invisible to the Requester.
    */

    bResult = true;

Done:

    return bResult;
}


/*
 OnPrepareBackup event handler
 -----------------------------
 This is called as a result of the Requester calling PrepareForBackup
 This indicates to the Writer that a backup sequence has started
*/

STDMETHODIMP_(bool) TestVSSWriter::OnPrepareBackup (IVssWriterComponents *pComponents)
{
    UNREFERENCED_PARAMETER (pComponents);
    debug ("TestVSSWriter::OnPrepareBackup called");

    /* Write the tag file on the live volume before the snapshot is
       created, so the freeze captures generation 1 -- vssbackup.exe reads
       this same value from the live directory as its "before" check. */
    WriteTagFile (g_wszDataDirectory, 1);

    return true;
}


STDMETHODIMP_(int) TestVSSWriter::CheckRequestedVolumesInVssScope()
{
    size_t len               = 0;
    int    nRetVal           = BACKUPVSS_SNAPSHOT_IN_SCOPE;
    const DWORD dwBufferSize = BACKUPVSS_SNAPSHOT_MAX_WCHARBUF_SIZE;
    DWORD dwReturnLength     = 0;
    bool bDriveFound         = false;

    wchar_t wszVolumePathName[dwBufferSize]   = {0};
    wchar_t wszDriveNames[dwBufferSize]       = {0};
    char    szLogMessageMessage[MAXSPRINTF+1] = {0};

    m_SnapshotDevices.clear();

    DWORD dwVolumeCount  = CVssWriter::GetCurrentVolumeCount();
    snprintf (szLogMessageMessage, sizeof (szLogMessageMessage), "BackupVss: Volume Count: [ %d ]", dwVolumeCount);
    debug(szLogMessageMessage);

    if (dwVolumeCount == 0)
    {
        log_msg ("Warning : Volume count is 0, but it is safer to perform backup");
        return BACKUPVSS_SNAPSHOT_NO_VOLUME; // making safe assumption to do backup and not risking lossing backup.
    }

    LPCWSTR* pwszSnapshotDevice = CVssWriter::GetCurrentVolumeArray();

    for (WORD i = 0; i < dwVolumeCount; i++)
    {
        m_SnapshotDevices.push_back(pwszSnapshotDevice[i]);

        if (GetVolumePathNameW(pwszSnapshotDevice[i], wszVolumePathName, dwBufferSize))
        {
            memset (m_wszDataSnapshotDevice, 0, sizeof (m_wszDataSnapshotDevice));

            if (GetVolumePathNamesForVolumeNameW(wszVolumePathName, wszDriveNames, dwBufferSize, &dwReturnLength))
            {
                WCHAR* pwszPath = wszDriveNames;
                while (*pwszPath)
                {
                    wchar_t wszTempDataDirectory[dwBufferSize] = {0};
                    wchar_t wszTempPath[dwBufferSize] = {0};
                    wcsncpy(wszTempDataDirectory, g_wszDataDirectory, (sizeof(wszTempDataDirectory) / sizeof(wchar_t)) - 1);
                    wcsncpy(wszTempPath,pwszPath, (sizeof(wszTempPath) / sizeof(wchar_t)) - 1);
                    ConvertWcharToUppercase(wszTempDataDirectory);
                    ConvertWcharToUppercase(wszTempPath);

                    snprintf (szLogMessageMessage, sizeof (szLogMessageMessage), "Volume Name: [ %ws ]  Drive name: [ %ws ]", wszVolumePathName, wszDriveNames);
                    debug (szLogMessageMessage);

                    wchar_t* pwszfoundPtr = wcsstr(wszTempDataDirectory, wszTempPath);

                    if (pwszfoundPtr)
                    {
                        bDriveFound = true;

                        wcsncpy(m_wszDataSnapshotDevice, pwszSnapshotDevice[i], (sizeof(m_wszDataSnapshotDevice)/sizeof(wchar_t)) - 1);
                        snprintf (szLogMessageMessage, sizeof (szLogMessageMessage),"Found snapshot device for data directory: [%ws]", m_wszDataSnapshotDevice);
                        debug (szLogMessageMessage);
                    }
                    pwszPath += wcslen(pwszPath) + 1;
                }
            }
        }
    }

    if (bDriveFound)
    {
        nRetVal = BACKUPVSS_SNAPSHOT_IN_SCOPE;
    }
    else
    {
        nRetVal = BACKUPVSS_SNAPSHOT_NOT_IN_SCOPE;
    }
    return nRetVal;
}


/*
 OnPrepareSnapshot event handler
 -------------------------------
 This is called as a result of the Requester calling DoSnapshotSet.
 Time consuming actions required before I/O to the disk will be blocked
 prior to the snapshot should be performed here.
*/

STDMETHODIMP_(bool) TestVSSWriter::OnPrepareSnapshot()
{
    debug ("TestVSSWriter::OnPrepareSnapshot called");

    m_nBackupInVssScope = CheckRequestedVolumesInVssScope();

    if (BACKUPVSS_SNAPSHOT_NOT_IN_SCOPE == m_nBackupInVssScope)
    {
       log_msg ("Skipping backup operation - Domino data dir volume is not one of the volumes requested for backup");
       return true;
    }
    else
    {
        m_nBackupInVssScope = BACKUPVSS_SNAPSHOT_IN_SCOPE;
    }

    return true;
}


/*
 OnFreeze event handler
 ----------------------
 This is called as a result of the Requester calling DoSnapshotSet.
 At this stage Writer should communicate to its application that I/O on the disk will be held for a short period of time.
 Writer is expected to handle this event quickly as it is essential for the system performance to get through the Freeze-Thaw sequence swiftly.
*/

STDMETHODIMP_(bool) TestVSSWriter::OnFreeze()
{
    char    szBuffer[255]     = {0};
    wchar_t wszFileName[MAX_PATH+1] = {0};
    size_t  len               = 0;
    bool    bResult           = false;

    debug ("TestVSSWriter::OnFreeze called");

    bResult = true;
    return bResult;
}


/*
 OnThaw event handler
 --------------------
 This is called as a result of the Requester calling DoSnapshotSet.
 At this stage Writer should communicate to its application that I/O on the disk has been resumed.
 Writer is expected to handle this event quickly.
*/

STDMETHODIMP_(bool) TestVSSWriter::OnThaw()
{
    bool  bResult = false;

    debug ("TestVSSWriter::OnThaw called");

    bResult = true;
    return bResult;
}


/*
 OnPostSnapshot event handler
 ----------------------------
 This is called as a result of the Requester calling DoSnapshotSet.
 At this stage Writer gets access to the shadow copy of the volumes that were 
 snapshotted and is expected to perform auto recovery if needed.
*/

STDMETHODIMP_(bool) TestVSSWriter::OnPostSnapshot (IVssWriterComponents *pComponents)
{
    UINT    uiComponentCount       = 0;
    UINT    uiCounter              = 0;
    HRESULT hr                     = S_OK;
    bool    bResult                = false;
    bool    bPostSnapshotSent      = false;
    LONG    lContext               = 0;
    LPCWSTR pwszSnapshotDevice     = NULL;
    wchar_t wszDiskMount[MAX_PATH+1] = {0};
    wchar_t wszSnapshotMount[MAX_PATH+1] = {0};
    wchar_t wszSnapshotDataDir[MAX_PATH+1] = {0};
    LPCWSTR pwszDataSubPath        = NULL;
    char    szLogMessageMessage[MAXSPRINTF+1] = {0};

    BOOLEAN bRet;

    debug ("TestVSSWriter::OnPostSnapshot called");

    log_msg ("--- Snapshot Devices ---");

    m_SnapshotDevices.push_back(L"C:\\");
    m_SnapshotDevices.push_back(L"D:\\");
    m_SnapshotDevices.push_back(L"E:\\");

    for (const auto &item : m_SnapshotDevices)
    {
        pwszSnapshotDevice = NULL;
        hr = GetSnapshotDeviceName (item.c_str(), &pwszSnapshotDevice);

        if (S_OK == hr)
        {
            snprintf (szLogMessageMessage, sizeof (szLogMessageMessage),"[ %ws ] -> [ %ws ]", item.c_str(), pwszSnapshotDevice);
            log_msg (szLogMessageMessage);
        }
        else
        {
            snprintf (szLogMessageMessage, sizeof (szLogMessageMessage), "Error GetSnapshotDeviceName() : [ %ws ]", item.c_str());
            log_error (szLogMessageMessage, hr);
        }
    }

    hr = GetSnapshotDeviceName (g_wszDataDirectory, &pwszSnapshotDevice);

    if (S_OK == hr)
    {
    }
    else
    {
        log_error ("GetSnapshotDeviceName", hr);
    }

    /* Ensure we return OK */
    bResult = true;

    lContext = GetContext();

    DumpVolSnapAttr (lContext);

    if (NULL == pComponents)
    {
        log_msg ("OnPostSnapshot - No components found");
        goto Done;
    }

    hr = pComponents->GetComponentCount (&uiComponentCount);

    if (S_OK != hr)
    {
        log_error ("OnPostSnapshot - Cannot get components", hr);
        goto Done;
    }

    printf ("OnPostSnapshot - ComponentCount: %d\n", uiComponentCount);

    for (uiCounter = 0; uiCounter < uiComponentCount; ++uiCounter)
    {
        CComPtr<IVssComponent>  pComponent;
        CComBSTR                bstrComponentName;

        hr = pComponents->GetComponent (uiCounter, &pComponent);

        if (S_OK != hr)
        {
            log_error ("OnPostSnapshot - Cannot get component", hr);
            goto Done;
        }

        hr = pComponent->GetComponentName (&bstrComponentName);

        if (S_OK != hr)
        {
            log_error ("OnPostSnapshot - Cannot get component name", hr);
            goto Done;
        }

        if (lContext & VSS_VOLSNAP_ATTR_AUTORECOVER)
        {
            printf ("Auto Recovery Operations for [%ws]\n", static_cast<wchar_t*> (bstrComponentName));

            /* Mount the device to allow auto recovery operations */

            if (pwszSnapshotDevice)
            {
                printf ("OnPostSnapshot - Snapshot-Device: %ws\n", pwszSnapshotDevice);

                swprintf (wszDiskMount, sizeof (wszDiskMount), L"%ws%ws", pwszSnapshotDevice, L"\\");
                swprintf (wszSnapshotMount, sizeof (wszSnapshotMount), L"%hs", g_szSnapshotMount);

                bRet = CreateSymbolicLinkW (wszSnapshotMount, wszDiskMount, SYMBOLIC_LINK_FLAG_DIRECTORY);

                if (bRet)
                {
                    DWORD dwSleepSeconds = 10;

                    WriteTestFile(wszSnapshotMount);

                    printf ("OnPostSnapshot - Mounted Snapshot on (%ws) - Waiting %u seconds\n", wszSnapshotMount, dwSleepSeconds);

                    /* Run post Snapshot operations to stop backup and merge deltas into snapshot if available */

                    Sleep (dwSleepSeconds*1000);

                    /* Deltas applied -- bump the tag file's copy inside the
                       snapshot to generation 2. wszSnapshotMount is a
                       symlink to the snapshot's volume root, so the data
                       directory's own subpath (g_wszDataDirectory minus its
                       drive letter) has to be appended to reach the same
                       relative location the live write used. */

                    pwszDataSubPath = g_wszDataDirectory;
                    if (pwszDataSubPath[0] && (L':' == pwszDataSubPath[1]))
                    {
                        pwszDataSubPath += 2;
                    }

                    swprintf (wszSnapshotDataDir, sizeof(wszSnapshotDataDir)/sizeof(wchar_t),
                              L"%ls%ls", wszSnapshotMount, pwszDataSubPath);

                    WriteTagFile (wszSnapshotDataDir, 2);

                    /* Unmount the snapshot */
        
                    bRet = RemoveDirectoryW (wszSnapshotMount);

                    if (bRet)
                        log_msg ("OnPostSnapshot - Unmounted Snapshot");
                    else
                        log_error ("OnPostSnapshot - Cannot unmount Snapshot!", S_OK);
                }
                else
                {
                    log_error ("OnPostSnapshot - Cannot mount Snapshot!", S_OK);
                }
            }
        }
        else
        {
            printf ("Component [%ws]\n", static_cast<wchar_t*> (bstrComponentName));
        }

    } /* for */

    bResult = true;

Done:

    DeleteTagFile();

    if (!bResult)
    {
        // Set error
    }
    return bResult;
}


/*
 OnAbort event handler
 ---------------------
 This function is called to abort the Writer's backup sequence.
 This should only be called between OnPrepareBackup and OnPostSnapshot.
 Writer may perform cleanup of some internal state it holds.
*/

STDMETHODIMP_(bool) TestVSSWriter::OnAbort()
{
    bool    bResult = false;

    debug ("TestVSSWriter::OnAbort called");

    DeleteTagFile();

    g_SnapshotStatus = 0;
    bResult = true;
    return bResult;
}


/*
 OnBackupComplete event handler
 ------------------------------
 This function is called as a result of the Requester calling BackupComplete.
 This is simply a notification for the Writer that backup is done and that it succeeded.
 As a notification it is discouraged to raise errors from this event by returning false.
*/

STDMETHODIMP_(bool) TestVSSWriter::OnBackupComplete (IVssWriterComponents *pComponents )
{
    UNREFERENCED_PARAMETER (pComponents);
    debug ("TestVSSWriter::OnBackupComplete called");

    DeleteTagFile();

    g_SnapshotStatus = 0;
    return true;
}


/*
 OnBackupShutdown event handler
 ------------------------------
 This function is called at the end of the backup process, most likely after the OnBackupComplete call when Requester releases IVssBackupComponent.
 This event may also happen as a result of the Requester shutting down or as a result of abnormal termination of the Requester.
*/

bool STDMETHODCALLTYPE TestVSSWriter::OnBackupShutdown( VSS_ID id)
{
    UNREFERENCED_PARAMETER (id);
    debug ("TestVSSWriter::OnBackupShutdown called");

    /* Catch-all cleanup for shutdown/abnormal termination paths that skip
       OnBackupComplete()/OnAbort() -- DeleteTagFile() is a no-op if the
       tag file is already gone. */
    DeleteTagFile();

    return true;
}


/*
 OnPreRestore event handler
 --------------------------
 This function is called as a result of the Requester calling PreRestore.
 This will be called immediately before resting files.
*/

bool STDMETHODCALLTYPE TestVSSWriter::OnPreRestore (IVssWriterComponents *pComponents)
{
    UNREFERENCED_PARAMETER (pComponents);
    debug ("TestVSSWriter::OnPreRestore called");
    return true;
}


/*
 OnPostRestore event handler
 ---------------------------
 This function is called as a result of the Requester calling PreRestore.
 This will be called immediately after files being restored.
*/

bool STDMETHODCALLTYPE TestVSSWriter::OnPostRestore (IVssWriterComponents *pComponents)
{
    UINT    uiComponentCount = 0;
    UINT    uiCounter        = 0;
    HRESULT hr               = S_OK;
    bool    bResult          = false;

    debug ("TestVSSWriter::OnPostRestore called");

    hr = pComponents->GetComponentCount (&uiComponentCount);
    if (S_OK != hr)
    {
        log_error ("Error in GetComponentCount()", hr);
        goto Done;
    }

    for (uiCounter = 0; uiCounter < uiComponentCount; ++uiCounter)
    {
        CComPtr<IVssComponent>  pComponent;
        CComBSTR                bstrComponentName;

        hr = pComponents->GetComponent (uiCounter, &pComponent);

        if (S_OK != hr)
        {
            log_error ("Error in GetComponent()", hr);
            goto Done;
        }

        hr = pComponent->GetComponentName (&bstrComponentName);

        if (S_OK != hr)
        {
            log_error ("Error in GetComponentName()", hr);
            goto Done;
        }

        printf ("Component: %ws\n", static_cast<wchar_t*> (bstrComponentName));
    }

    bResult = true;

Done:
    if (!bResult)
    {
        // Set error
    }
    return bResult;
}

void TestBackupWriter()
{
    HRESULT hr = S_OK;

    log_msg ("Test VSS Writer started");

    g_SnapshotStatus = 1;

    TestVSSWriter writer;

    /* Initializes the COM library required for VSS operations */
    hr = ::CoInitializeEx (NULL, COINIT_MULTITHREADED);

    if (S_OK != hr)
    {
        log_error ("CoInitializeEx failed", hr);
        goto Done;
    }

    hr = writer.Initialize();

    if (FAILED(hr))
    {
        log_error ("Writer initialize failed", hr);
        goto Done;
    }

    /* Wait for termination */
    while (g_SnapshotStatus)
    {
        Sleep (100);
    }

    log_msg ("Shutdown pending...");
    Sleep (4*1000);

    writer.Uninitialize();

Done:

    return;
}


void TestMount (char *pszTestMount)
{
    BOOL    bRet      = FALSE;
    UINT    DriveType = 0;
    wchar_t wszVolumePathName[MAX_PATH+1] = {0};
    wchar_t wszPathName[MAX_PATH+1]       = {0};

    swprintf (wszPathName, sizeof (wszPathName), L"%hs", pszTestMount);

    bRet = GetVolumePathNameW (wszPathName, wszVolumePathName, sizeof (wszVolumePathName)-1);

    DriveType = GetDriveTypeW (wszPathName);

    printf ("Ret: %u VolumePath: [%ws] Type: %u\n", bRet, wszVolumePathName, DriveType);
}


int main (int argc, char *argv[])
{
    int  a;
    char ch;

    char pszTestMount[255] = {0};

    log_msg ("Test VSS plug-in started");

    for (a = 1; a < argc; a++)
    {
        if ('-' == *(argv[a]))
        {
            ch = *(argv[a] + 1);

            switch (ch)
            {
                case 'd':

                    g_LogLevel = 1;
                    break;

                case 'n':

                    if ((a + 1) < argc)
                    {
                        swprintf(g_wszDataDirectory, sizeof(g_wszDataDirectory), L"%hs", argv[++a]);
                    }
                    else
                    {
                        printf("Missing path after -p\n");
                        goto Done;
                    }

                    break;

                default:

                    printf(
                        "Invalid command line parameter [%s]\n",
                        argv[a]);

                    break;

            } /* switch */
        }
        else
        {
            strcpy(
                pszTestMount,
                argv[a]);
        }

    } /* for */

    if (*pszTestMount)
    {
        TestMount (pszTestMount);
        goto Done;
    }

    TestBackupWriter();

Done:

    log_msg ("Test VSS plug-in shutdown");

    return 0;
}
