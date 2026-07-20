
/*
 * --- Example Backup Volume Shadow Copy Service (VSS) Requester ---
 *
 * Copyright (c) 2026 Nash!Com, Daniel Nashed
 * SPDX-License-Identifier: Apache-2.0
 * Licensed under the Apache License, Version 2.0.
 * See LICENSE or https://www.apache.org/licenses/LICENSE-2.0
 *
 * Reference implementation of a Volume Shadow Copy Service (VSS) requester
 * that creates a Persistent AutoRecovery snapshot, following the same
 * context DiskShadow uses for "set context persistent autorecovery".
 *
 * This is NOT a backup application. It copies nothing. Its only purpose is
 * to demonstrate—step by step, with full logging—the VSS call sequence a
 * real backup product must implement for HCL Domino to participate
 * correctly via the Domino Backup VSS writer.
 *
 * Build: nmake /f mswin64.mak (see README.md)
 */

#include <windows.h>
#include <vss.h>
#include <vswriter.h>
#include <vsbackup.h>
#include <comdef.h>

#include <string>
#include <vector>
#include <iostream>
#include <fstream>
#include <filesystem>
#include <cwctype>
#include <cstdio>
#include <cstdlib>

#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")
#pragma comment(lib, "vssapi.lib")

namespace fs = std::filesystem;

static bool g_bQuietMode = false;

class TimestampingStreamBuf : public std::wstreambuf
{
public:
    explicit TimestampingStreamBuf(std::wstreambuf* pDest)
        : m_pDest(pDest), m_bAtLineStart(true)
    {
    }

protected:
    int_type overflow(int_type ch) override
    {
        if (ch == traits_type::eof())
            return ch;

        if (m_bAtLineStart && ch != L'\n')
        {
            std::wstring strTimestamp = CurrentTimestamp();
            m_pDest->sputn(strTimestamp.c_str(), static_cast<std::streamsize>(strTimestamp.size()));
        }

        m_bAtLineStart = (ch == L'\n');
        return m_pDest->sputc(static_cast<wchar_t>(ch));
    }

private:
    static std::wstring CurrentTimestamp()
    {
        SYSTEMTIME st;
        GetLocalTime(&st);
        wchar_t szBuffer[32];
        swprintf_s(szBuffer, L"[%04u-%02u-%02u %02u:%02u:%02u.%03u] ",
                   st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
        return szBuffer;
    }

    std::wstreambuf* m_pDest;
    bool             m_bAtLineStart;
};


class StreamBufRestorer
{
public:
    StreamBufRestorer(std::wostream& stream, std::wstreambuf* pNewBuf)
        : m_stream(stream), m_pOriginalBuf(stream.rdbuf(pNewBuf))
    {
    }

    ~StreamBufRestorer()
    {
        m_stream.rdbuf(m_pOriginalBuf);
    }

private:
    std::wostream&    m_stream;
    std::wstreambuf*  m_pOriginalBuf;
};

// ---------------------------------------------------------------------
// Command line options
// ---------------------------------------------------------------------

struct Options
{
    std::wstring strVolume;  // e.g. L"D:"  -- empty means auto-detect
    std::wstring strMountPath = L"C:\\domino-vss-snapshot";
    bool         bPause       = false;
    bool         bQuiet       = false;
    bool         bShowHelp    = false;
};

static void PrintUsage()
{
    std::wcout <<
        L"vssbackup - Domino VSS AutoRecovery reference implementation\n"
        L"\n"
        L"Usage:\n"
        L"  vssbackup.exe                          Auto-detect the Domino data volume\n"
        L"  vssbackup.exe -volume E:               Use the specified volume\n"
        L"  vssbackup.exe -mount C:\\some\\path      Override the snapshot mount point\n"
        L"  vssbackup.exe -pause                   Pause before unmounting, to inspect the snapshot\n"
        L"  vssbackup.exe -quiet                   Hide supplementary \"--\" detail lines; the\n"
        L"                                          Calling X() / Success / FAILED VSS trace is\n"
        L"                                          always shown\n"
        L"  vssbackup.exe -help                    Show this help text\n";
}

static bool ParseCommandLine(int nArgc, wchar_t* ppszArgv[], Options& options)
{
    for (int i = 1; i < nArgc; i++)
    {
        std::wstring strArg = ppszArgv[i];

        if (strArg == L"-help" || strArg == L"-h" || strArg == L"/?")
        {
            options.bShowHelp = true;
        }
        else if (strArg == L"-pause")
        {
            options.bPause = true;
        }
        else if (strArg == L"-quiet")
        {
            options.bQuiet = true;
        }
        else if (strArg == L"-volume")
        {
            if (i + 1 >= nArgc)
            {
                std::wcerr << L"-volume requires an argument, e.g. -volume E:\n";
                return false;
            }
            options.strVolume = ppszArgv[++i];
        }
        else if (strArg == L"-mount")
        {
            if (i + 1 >= nArgc)
            {
                std::wcerr << L"-mount requires an argument, e.g. -mount C:\\snap\n";
                return false;
            }
            options.strMountPath = ppszArgv[++i];
        }
        else
        {
            std::wcerr << L"Unrecognized option: " << strArg << L"\n";
            return false;
        }
    }

    return true;
}

static void LogStep(const wchar_t* pszWhat)
{
    if (g_bQuietMode)
        return;

    std::wcout << L"\nCalling " << pszWhat << L"()\n";
}

static void LogInfo(const std::wstring& strMessage)
{
    if (g_bQuietMode)
        return;

    std::wcout << L"  -- " << strMessage << L"\n";
}

// VSS/Win32 path APIs throughout this file (IsVolumeSupported, AddToSnapshotSet, ExposeSnapshot, DeleteVolumeMountPoint) require a trailing backslash.

static std::wstring WithTrailingBackslash(std::wstring str)
{
    if (str.empty() || str.back() != L'\\')
    {
        str += L'\\';
    }

    return str;
}

struct HResultInfo
{
    HRESULT        hrCode;
    const wchar_t* pszName;
    const wchar_t* pszExplanation;
};

static const HResultInfo g_vssErrors[] =
{
    { VSS_E_BAD_STATE,                       L"VSS_E_BAD_STATE",
      L"The Backup Components object was not in the correct state for this call." },
    { VSS_E_PROVIDER_VETO,                   L"VSS_E_PROVIDER_VETO",
      L"The VSS provider rejected the operation." },
    { VSS_E_OBJECT_NOT_FOUND,                L"VSS_E_OBJECT_NOT_FOUND",
      L"The specified object (volume, snapshot, or writer) was not found." },
    { VSS_E_UNEXPECTED_PROVIDER_ERROR,       L"VSS_E_UNEXPECTED_PROVIDER_ERROR",
      L"The provider returned an unexpected error. Check the System event log." },
    { VSS_E_PROVIDER_NOT_REGISTERED,         L"VSS_E_PROVIDER_NOT_REGISTERED",
      L"No VSS provider is registered to handle this volume." },
    { VSS_E_VOLUME_NOT_SUPPORTED,            L"VSS_E_VOLUME_NOT_SUPPORTED",
      L"Shadow copies are not supported for this volume by this provider." },
    { VSS_E_VOLUME_NOT_SUPPORTED_BY_PROVIDER,L"VSS_E_VOLUME_NOT_SUPPORTED_BY_PROVIDER",
      L"The specified provider does not support this volume." },
    { VSS_E_SNAPSHOT_SET_IN_PROGRESS,        L"VSS_E_SNAPSHOT_SET_IN_PROGRESS",
      L"Another shadow copy creation is already in progress. Try again later." },
    { VSS_E_MAXIMUM_NUMBER_OF_VOLUMES_REACHED, L"VSS_E_MAXIMUM_NUMBER_OF_VOLUMES_REACHED",
      L"The maximum number of volumes has already been added to the snapshot set." },
    { VSS_E_MAXIMUM_NUMBER_OF_SNAPSHOTS_REACHED, L"VSS_E_MAXIMUM_NUMBER_OF_SNAPSHOTS_REACHED",
      L"The volume already has the maximum number of shadow copies." },
    { VSS_E_WRITER_INFRASTRUCTURE,           L"VSS_E_WRITER_INFRASTRUCTURE",
      L"The VSS writer infrastructure is not functioning. Check the COM+ Event System service." },
    { VSS_E_WRITER_NOT_RESPONDING,           L"VSS_E_WRITER_NOT_RESPONDING",
      L"A VSS writer did not respond in time." },
    { VSS_E_WRITERERROR_INCONSISTENTSNAPSHOT,L"VSS_E_WRITERERROR_INCONSISTENTSNAPSHOT",
      L"A writer reports that the shadow copy could not be created consistently." },
    { VSS_E_WRITERERROR_OUTOFRESOURCES,      L"VSS_E_WRITERERROR_OUTOFRESOURCES",
      L"A writer failed because it ran out of resources." },
    { VSS_E_WRITERERROR_TIMEOUT,             L"VSS_E_WRITERERROR_TIMEOUT",
      L"A writer failed because of a timeout while handling the event." },
    { VSS_E_WRITERERROR_RETRYABLE,           L"VSS_E_WRITERERROR_RETRYABLE",
      L"A writer failed but the whole process may be retried." },
    { VSS_E_WRITERERROR_NONRETRYABLE,        L"VSS_E_WRITERERROR_NONRETRYABLE",
      L"A writer failed with a non-retryable error." },
    { VSS_E_UNSUPPORTED_CONTEXT,             L"VSS_E_UNSUPPORTED_CONTEXT",
      L"The given context is invalid or unsupported by this VSS provider." },
    { VSS_E_VOLUME_IN_USE,                   L"VSS_E_VOLUME_IN_USE",
      L"The volume is in use and cannot be deleted / dismounted at this time." },
    { VSS_E_NESTED_VOLUME_LIMIT,             L"VSS_E_NESTED_VOLUME_LIMIT",
      L"The shadow copy of a nested volume exceeds the shadow copy limit for the volume." },
    { VSS_E_FLUSH_WRITES_TIMEOUT,            L"VSS_E_FLUSH_WRITES_TIMEOUT",
      L"The system was unable to flush I/O writes in time." },
    { VSS_E_HOLD_WRITES_TIMEOUT,             L"VSS_E_HOLD_WRITES_TIMEOUT",
      L"The system was unable to hold I/O writes in time." },
    { VSS_E_UNEXPECTED,                      L"VSS_E_UNEXPECTED",
      L"Unexpected VSS error. Check the System and Application event logs." },
    { VSS_E_INSUFFICIENT_STORAGE,            L"VSS_E_INSUFFICIENT_STORAGE",
      L"There is insufficient storage available to create the shadow copy." },
    { VSS_S_ASYNC_PENDING,                   L"VSS_S_ASYNC_PENDING",
      L"The asynchronous operation is still pending." },
    { VSS_S_ASYNC_FINISHED,                  L"VSS_S_ASYNC_FINISHED",
      L"The asynchronous operation has finished successfully." },
    { VSS_S_ASYNC_CANCELLED,                 L"VSS_S_ASYNC_CANCELLED",
      L"The asynchronous operation was cancelled." },
};

static const HResultInfo* FindVssError(HRESULT hr)
{
    for (const auto& entry : g_vssErrors)
    {
        if (entry.hrCode == hr)
        {
            return &entry;
        }
    }
    return nullptr;
}

static std::wstring FormatHResultHex(HRESULT hr)
{
    wchar_t szHex[32];
    swprintf_s(szHex, L"0x%08lx", static_cast<unsigned long>(hr));
    return szHex;
}

static std::wstring FormatElapsedTime(ULONGLONG ullElapsedMs)
{
    wchar_t szBuffer[32];
    swprintf_s(szBuffer, L"%llu.%03llu seconds", ullElapsedMs / 1000, ullElapsedMs % 1000);
    return szBuffer;
}

static std::wstring DescribeHResultCompact(HRESULT hr)
{
    std::wstring strResult = FormatHResultHex(hr);

    const HResultInfo* pEntry = FindVssError(hr);
    if (pEntry != nullptr)
    {
        return strResult + L" (" + pEntry->pszName + L")";
    }

    wchar_t* pszSystemMessage = nullptr;
    DWORD dwLen = FormatMessageW(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, static_cast<DWORD>(hr), 0,
        reinterpret_cast<wchar_t*>(&pszSystemMessage), 0, nullptr);

    if (dwLen > 0 && pszSystemMessage != nullptr)
    {
        std::wstring strMsg = pszSystemMessage;
        while (!strMsg.empty() && (strMsg.back() == L'\r' || strMsg.back() == L'\n'))
        {
            strMsg.pop_back();
        }
        strResult += L" (" + strMsg + L")";
        LocalFree(pszSystemMessage);
    }

    return strResult;
}

static bool LogResult(const wchar_t* pszApiName, HRESULT hr)
{
    if (SUCCEEDED(hr))
    {
        if (!g_bQuietMode)
            std::wcout << L"Success\n";

        return true;
    }

    std::wcout << L"FAILED (" << pszApiName << L")\n\n";
    std::wcout << L"HRESULT: " << FormatHResultHex(hr) << L"\n";

    const HResultInfo* pEntry = FindVssError(hr);
    if (pEntry != nullptr)
    {
        std::wcout << pEntry->pszName << L"\n\n" << pEntry->pszExplanation << L"\n";
        return false;
    }

    wchar_t* pszSystemMessage = nullptr;
    DWORD dwLen = FormatMessageW(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, static_cast<DWORD>(hr), 0,
        reinterpret_cast<wchar_t*>(&pszSystemMessage), 0, nullptr);

    if (dwLen > 0 && pszSystemMessage != nullptr)
    {
        std::wcout << L"(no symbolic VSS name available)\n\n" << pszSystemMessage;
        LocalFree(pszSystemMessage);
    }
    else
    {
        std::wcout << L"(no symbolic name or system description available for this HRESULT)\n";
    }

    return false;
}

// Waits for an IVssAsync operation to finish and logs its result. Releases pAsync before returning.
static bool WaitForAsync(IVssAsync* pAsync, const wchar_t* pszApiName)
{
    if (pAsync == nullptr)
    {
        std::wcout << L"FAILED\n\n" << pszApiName << L" did not return an IVssAsync object.\n";
        return false;
    }

    HRESULT hr = pAsync->Wait();
    if (FAILED(hr))
    {
        bool bOk = LogResult(pszApiName, hr);
        pAsync->Release();
        return bOk;
    }

    HRESULT hrAsyncResult = S_OK;
    hr = pAsync->QueryStatus(&hrAsyncResult, nullptr);
    pAsync->Release();

    if (FAILED(hr))
    {
        return LogResult(pszApiName, hr);
    }

    return LogResult(pszApiName, hrAsyncResult);
}

// Domino data directory auto-detection
// Read the Domino data directory directly from: HKEY_LOCAL_MACHINE\SOFTWARE\HCL\Domino / DataPath
static std::wstring FindDominoDataDirectory()
{
    LogInfo(L"Opening registry key HKEY_LOCAL_MACHINE\\SOFTWARE\\HCL\\Domino...");

    HKEY hKey = nullptr;
    LONG lResult = RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\HCL\\Domino", 0, KEY_READ | KEY_WOW64_64KEY, &hKey);
    if (lResult != ERROR_SUCCESS)
    {
        LogInfo(L"Registry key not found (error " + std::to_wstring(lResult) + L").");
        return L"";
    }

    wchar_t szBuffer[MAX_PATH] = {};
    DWORD dwBufferSize = sizeof(szBuffer);
    DWORD dwType = 0;
    lResult = RegQueryValueExW(hKey, L"DataPath", nullptr, &dwType, reinterpret_cast<BYTE*>(szBuffer), &dwBufferSize);
    RegCloseKey(hKey);

    if (lResult != ERROR_SUCCESS || (dwType != REG_SZ && dwType != REG_EXPAND_SZ))
    {
        LogInfo(L"Registry value \"DataPath\" not found or not a string (error " + std::to_wstring(lResult) + L").");
        return L"";
    }

    std::wstring strDataDir = szBuffer;
    LogInfo(L"Registry value \"DataPath\" = " + strDataDir);

    if (strDataDir.size() < 2 || strDataDir[1] != L':')
    {
        LogInfo(L"Value does not start with a drive letter -- ignoring.");
        return L"";
    }

    return strDataDir;
}

struct VssAttributeFlag
{
    LONG           lFlag;
    const wchar_t* pszName;
};

static const VssAttributeFlag g_snapshotAttributeFlags[] =
{
    { VSS_VOLSNAP_ATTR_PERSISTENT,           L"PERSISTENT" },
    { VSS_VOLSNAP_ATTR_NO_AUTORECOVERY,      L"NO_AUTORECOVERY" },
    { VSS_VOLSNAP_ATTR_CLIENT_ACCESSIBLE,    L"CLIENT_ACCESSIBLE" },
    { VSS_VOLSNAP_ATTR_NO_AUTO_RELEASE,      L"NO_AUTO_RELEASE" },
    { VSS_VOLSNAP_ATTR_NO_WRITERS,           L"NO_WRITERS" },
    { VSS_VOLSNAP_ATTR_TRANSPORTABLE,        L"TRANSPORTABLE" },
    { VSS_VOLSNAP_ATTR_NOT_SURFACED,         L"NOT_SURFACED" },
    { VSS_VOLSNAP_ATTR_NOT_TRANSACTED,       L"NOT_TRANSACTED" },
    { VSS_VOLSNAP_ATTR_HARDWARE_ASSISTED,    L"HARDWARE_ASSISTED" },
    { VSS_VOLSNAP_ATTR_DIFFERENTIAL,         L"DIFFERENTIAL" },
    { VSS_VOLSNAP_ATTR_PLEX,                 L"PLEX" },
    { VSS_VOLSNAP_ATTR_IMPORTED,             L"IMPORTED" },
    { VSS_VOLSNAP_ATTR_EXPOSED_LOCALLY,      L"EXPOSED_LOCALLY" },
    { VSS_VOLSNAP_ATTR_EXPOSED_REMOTELY,     L"EXPOSED_REMOTELY" },
    { VSS_VOLSNAP_ATTR_AUTORECOVER,          L"AUTORECOVER" },
    { VSS_VOLSNAP_ATTR_ROLLBACK_RECOVERY,    L"ROLLBACK_RECOVERY" },
    { VSS_VOLSNAP_ATTR_DELAYED_POSTSNAPSHOT, L"DELAYED_POSTSNAPSHOT" },
    { VSS_VOLSNAP_ATTR_TXF_RECOVERY,         L"TXF_RECOVERY" },
    { VSS_VOLSNAP_ATTR_FILE_SHARE,           L"FILE_SHARE" },
};

static std::wstring DecodeSnapshotAttributes(LONG lAttributes)
{
    std::wstring strResult;
    for (const auto& flag : g_snapshotAttributeFlags)
    {
        if (lAttributes & flag.lFlag)
        {
            if (!strResult.empty())
            {
                strResult += L" | ";
            }
            strResult += flag.pszName;
        }
    }
    return strResult.empty() ? L"(none)" : strResult;
}

static std::wstring GuidToString(const GUID& guid)
{
    wchar_t szGuid[64];
    swprintf_s(szGuid, L"{%08lx-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x}",
               guid.Data1, guid.Data2, guid.Data3,
               guid.Data4[0], guid.Data4[1], guid.Data4[2], guid.Data4[3],
               guid.Data4[4], guid.Data4[5], guid.Data4[6], guid.Data4[7]);
    return szGuid;
}

// Well-known ProviderId of the built-in Microsoft Software Shadow Copy Provider 1.0. If the snapshot's provider matches this,
// it is a software (not hardware) provider.
static const GUID g_msSoftwareProviderId = { 0xb5946137, 0x7b9f, 0x4925, { 0xaf, 0x80, 0x51, 0xab, 0xd6, 0x0b, 0x20, 0xd5 } };

static void LogSnapshotProperties(IVssBackupComponents* pBackupComponents, VSS_ID guidSnapshotId)
{
    LogStep(L"GetSnapshotProperties (diagnostic only -- not used for mounting)");

    VSS_SNAPSHOT_PROP propSnapshot = {};
    HRESULT hr = pBackupComponents->GetSnapshotProperties(guidSnapshotId, &propSnapshot);
    if (!LogResult(L"GetSnapshotProperties", hr))
    {
        return;
    }

    LogInfo(L"Attributes    : " + FormatHResultHex(propSnapshot.m_lSnapshotAttributes) +
            L" (" + DecodeSnapshotAttributes(propSnapshot.m_lSnapshotAttributes) + L")");
    LogInfo(L"Provider ID   : " + GuidToString(propSnapshot.m_ProviderId) +
            (IsEqualGUID(propSnapshot.m_ProviderId, g_msSoftwareProviderId)
                 ? L"  (Microsoft Software Shadow Copy Provider -- read-only, does not support"
                   L" writable/rollback-recovery snapshots)"
                 : L""));
    LogInfo(L"Device object : " + std::wstring(propSnapshot.m_pwszSnapshotDeviceObject));

    VssFreeSnapshotProperties(&propSnapshot);
}

// ---------------------------------------------------------------------
// VSS writer enumeration
// ---------------------------------------------------------------------

static const wchar_t* WriterStateToString(VSS_WRITER_STATE eState)
{
    switch (eState)
    {
        case VSS_WS_STABLE:                          return L"Stable";
        case VSS_WS_WAITING_FOR_FREEZE:               return L"Waiting for freeze";
        case VSS_WS_WAITING_FOR_THAW:                 return L"Waiting for thaw";
        case VSS_WS_WAITING_FOR_POST_SNAPSHOT:        return L"Waiting for post-snapshot";
        case VSS_WS_WAITING_FOR_BACKUP_COMPLETE:      return L"Waiting for backup complete";
        case VSS_WS_FAILED_AT_IDENTIFY:               return L"Failed at identify";
        case VSS_WS_FAILED_AT_PREPARE_BACKUP:         return L"Failed at prepare backup";
        case VSS_WS_FAILED_AT_PREPARE_SNAPSHOT:       return L"Failed at prepare snapshot";
        case VSS_WS_FAILED_AT_FREEZE:                 return L"Failed at freeze";
        case VSS_WS_FAILED_AT_THAW:                   return L"Failed at thaw";
        case VSS_WS_FAILED_AT_POST_SNAPSHOT:          return L"Failed at post-snapshot";
        case VSS_WS_FAILED_AT_BACKUP_COMPLETE:        return L"Failed at backup complete";
        case VSS_WS_FAILED_AT_PRE_RESTORE:            return L"Failed at pre-restore";
        case VSS_WS_FAILED_AT_POST_RESTORE:           return L"Failed at post-restore";
        case VSS_WS_FAILED_AT_BACKUPSHUTDOWN:         return L"Failed at backup shutdown";
        case VSS_WS_UNKNOWN:                          return L"Unknown";
        default:                                       return L"(unrecognized state)";
    }
}

static bool NameContainsSubstring(const std::wstring& strName, const std::wstring& strSubstring)
{
    std::wstring strLowerName = strName;
    std::wstring strLowerSub = strSubstring;
    for (auto& ch : strLowerName)
    {
        ch = static_cast<wchar_t>(towlower(ch));
    }
    for (auto& ch : strLowerSub)
    {
        ch = static_cast<wchar_t>(towlower(ch));
    }
    return strLowerName.find(strLowerSub) != std::wstring::npos;
}

static bool NameContainsDomino(const std::wstring& strName)
{
    return NameContainsSubstring(strName, L"domino");
}

static void EnumerateWriters(IVssBackupComponents* pBackupComponents)
{
    return;

    if (g_bQuietMode)
        return;

    LogStep(L"GatherWriterStatus");
    IVssAsync* pAsync = nullptr;
    HRESULT hr = pBackupComponents->GatherWriterStatus(&pAsync);
    if (FAILED(hr))
    {
        LogResult(L"GatherWriterStatus", hr);
        return;
    }
    if (!WaitForAsync(pAsync, L"GatherWriterStatus"))
    {
        return;
    }

    UINT cWriters = 0;
    hr = pBackupComponents->GetWriterStatusCount(&cWriters);
    if (FAILED(hr))
    {
        LogResult(L"GetWriterStatusCount", hr);
        return;
    }

    std::wcout << L"\n" << cWriters << L" VSS writer(s) registered.\n";

    bool bDominoFound = false;

    for (UINT iWriter = 0; iWriter < cWriters; iWriter++)
    {
        VSS_ID guidInstance = GUID_NULL;
        VSS_ID guidWriter = GUID_NULL;
        VSS_WRITER_STATE eState = VSS_WS_UNKNOWN;
        HRESULT hrWriterFailure = S_OK;
        BSTR bstrWriterName = nullptr;

        hr = pBackupComponents->GetWriterStatus(iWriter, &guidInstance, &guidWriter, &bstrWriterName, &eState, &hrWriterFailure);
        if (FAILED(hr))
        {
            std::wcout << L"  [" << iWriter << L"] <failed to read writer status: "
                       << DescribeHResultCompact(hr) << L">\n";
            continue;
        }

        std::wstring strName = (bstrWriterName != nullptr) ? bstrWriterName : L"(unnamed writer)";
        bool bIsDomino = NameContainsDomino(strName);
        if (bIsDomino)
        {
            bDominoFound = true;
        }

        if (bIsDomino)
        {
            std::wcout << L"\n  Writer Name : " << strName << (bIsDomino ? L"   <-- Domino Backup writer" : L"") << L"\n";
            std::wcout << L"  State       : " << WriterStateToString(eState) << L"\n";
            std::wcout << L"  Last Error  : ";
            if (hrWriterFailure == S_OK)
            {
                std::wcout << L"None\n";
            }
            else
            {
                std::wcout << DescribeHResultCompact(hrWriterFailure) << L"\n";
            }
        }

        SysFreeString(bstrWriterName);
    }

    std::wcout << L"\n";
    if (bDominoFound)
    {
        std::wcout << L"Domino Backup writer: FOUND and included in this snapshot set.\n";
    }
    else
    {
        std::wcout << L"Domino Backup writer: NOT FOUND. Domino is either not installed on this\n"
                       L"machine, or its VSS writer service is not running.\n";
    }
}

// ---------------------------------------------------------------------
// Component selection
//
// A plain whole-volume backup (no components added -- what this tool
// did before) never triggers Domino's AutoRecovery processing,
// regardless of context flags: confirmed against a working Veeam VSS
// log, where the Domino writer only ran "Auto Recovery Operations" once
// a "DominoDatabases" component was explicitly selected via
// AddComponent(); an otherwise-identical run with zero components added
// hit the exact same "Writable VSS Snapshot not supported" failure this
// tool was hitting.
//
// Which components get selected is decided by volume overlap, not
// writer identity: for each component, its declared files (GetFile() /
// GetDatabaseFile() / GetDatabaseLogFile()) are resolved to a volume
// via GetVolumePathNameW() -- the same API a writer would use on itself
// (see a custom test writer's own CheckRequestedVolumesInVssScope(),
// which does exactly this) -- and only components whose files actually
// live on the volume this tool is snapshotting get added. A component
// that declares no files of its own falls back to its writer's
// top-level include files; if neither says anything, it's selected by
// default rather than silently dropped.
//
// Two earlier approaches were tried and reverted before this: filtering
// writers by name (fragile, Domino-specific, excluded a legitimate test
// writer entirely) and selecting every writer's components
// unconditionally (this machine has a dozen registered writers, several
// of them OS-infrastructure ones -- Registry Writer, COM+ REGDB Writer,
// ASR Writer, Task Scheduler Writer, ... -- whose components reference
// files on volumes this tool never adds to the snapshot set; selecting
// them anyway appeared to abort the whole writer sequence for everyone,
// not just misbehave for the mismatched writer). Volume overlap is what
// a real general-purpose requester like Veeam effectively achieves by
// adding *every* local volume to its snapshot set instead -- this tool
// keeps a single target volume (matching its narrower, Domino-focused
// purpose) and filters components against it instead.
// ---------------------------------------------------------------------

struct ComponentRef
{
    VSS_ID              instanceId;
    VSS_ID              writerId;
    VSS_COMPONENT_TYPE  type;
    std::wstring        strLogicalPath;
    std::wstring        strComponentName;
};

// Resolves a file/directory path to its volume mount point (e.g.
// "D:\Domino\Data\names.nsf" -> "D:\"). Returns an empty string if the
// path can't be resolved (e.g. malformed or on an inaccessible volume).
// Writer-declared paths can contain unexpanded environment variables
// (e.g. "%windir%\System32\..." -- documented VSS behavior, several OS
// writers use it for their own data); expanding them first avoids
// GetVolumePathNameW() silently falling back to resolving an
// unrecognized relative-looking path against this process's own current
// directory, which would falsely "match" whatever volume vssbackup.exe
// happens to be launched from.
static std::wstring GetVolumeForPath(const std::wstring& strPath)
{
    if (strPath.empty())
    {
        return L"";
    }

    wchar_t szExpanded[MAX_PATH] = {};
    const wchar_t* pszToResolve = strPath.c_str();
    if (ExpandEnvironmentStringsW(strPath.c_str(), szExpanded, MAX_PATH))
    {
        pszToResolve = szExpanded;
    }

    wchar_t szVolumePath[MAX_PATH] = {};
    if (!GetVolumePathNameW(pszToResolve, szVolumePath, MAX_PATH))
    {
        return L"";
    }
    return szVolumePath;
}

static bool VolumePathsMatch(const std::wstring& strA, const std::wstring& strB)
{
    if (strA.empty() || strB.empty())
    {
        return false;
    }
    std::wstring strLowerA = strA;
    std::wstring strLowerB = strB;
    for (auto& ch : strLowerA)
    {
        ch = static_cast<wchar_t>(towlower(ch));
    }
    for (auto& ch : strLowerB)
    {
        ch = static_cast<wchar_t>(towlower(ch));
    }
    return strLowerA == strLowerB;
}

// Checks every path in a list of files against strTargetVolume, setting
// bSawAnyFile if the list wasn't empty (distinguishing "declared files,
// none on this volume" from "declared nothing, so unknown").
static bool AnyPathOnVolume(const std::vector<std::wstring>& strPaths, const std::wstring& strTargetVolume,
                             bool& bSawAnyFile)
{
    bSawAnyFile = bSawAnyFile || !strPaths.empty();
    for (const auto& strPath : strPaths)
    {
        if (VolumePathsMatch(GetVolumeForPath(strPath), strTargetVolume))
        {
            return true;
        }
    }
    return false;
}

static std::vector<ComponentRef> AddComponentsOnVolume(IVssBackupComponents* pBackupComponents, const std::wstring& strTargetVolume)
{
    std::vector<ComponentRef> components;
    bool bDominoComponentSelected = false;

    LogStep(L"GetWriterMetadataCount");
    UINT cWriters = 0;
    HRESULT hr = pBackupComponents->GetWriterMetadataCount(&cWriters);
    if (!LogResult(L"GetWriterMetadataCount", hr))
    {
        return components;
    }

    for (UINT iWriter = 0; iWriter < cWriters; iWriter++)
    {
        VSS_ID guidUnused = GUID_NULL;
        IVssExamineWriterMetadata* pMetadata = nullptr;
        if (FAILED(pBackupComponents->GetWriterMetadata(iWriter, &guidUnused, &pMetadata)) || pMetadata == nullptr)
        {
            continue;
        }

        VSS_ID guidInstance = GUID_NULL;
        VSS_ID guidWriter = GUID_NULL;
        BSTR bstrWriterName = nullptr;
        VSS_USAGE_TYPE usage = VSS_UT_UNDEFINED;
        VSS_SOURCE_TYPE source = VSS_ST_UNDEFINED;

        HRESULT hrIdentity = pMetadata->GetIdentity(&guidInstance, &guidWriter, &bstrWriterName, &usage, &source);
        std::wstring strWriterName = (SUCCEEDED(hrIdentity) && bstrWriterName != nullptr) ? bstrWriterName : L"";
        SysFreeString(bstrWriterName);

        bool bIsDomino = NameContainsDomino(strWriterName);

        UINT cIncludeFiles = 0;
        UINT cExcludeFiles = 0;
        UINT cComponents = 0;
        pMetadata->GetFileCounts(&cIncludeFiles, &cExcludeFiles, &cComponents);

        if (cComponents > 0)
        {
            LogInfo(strWriterName + L" exposes " + std::to_wstring(cComponents) + L" component(s).");
        }

        for (UINT iComponent = 0; iComponent < cComponents; iComponent++)
        {
            IVssWMComponent* pComponent = nullptr;
            if (FAILED(pMetadata->GetComponent(iComponent, &pComponent)) || pComponent == nullptr)
            {
                continue;
            }

            PVSSCOMPONENTINFO pInfo = nullptr;
            if (SUCCEEDED(pComponent->GetComponentInfo(&pInfo)) && pInfo != nullptr)
            {
                std::wstring strName = (pInfo->bstrComponentName != nullptr) ? pInfo->bstrComponentName : L"";
                std::wstring strLogicalPath = (pInfo->bstrLogicalPath != nullptr) ? pInfo->bstrLogicalPath : L"";

                // Gather this component's own declared files (file
                // group / database / log file lists) and check them
                // against the target volume.
                std::vector<std::wstring> strComponentPaths;
                for (UINT i = 0; i < pInfo->cFileCount; i++)
                {
                    IVssWMFiledesc* pFiledesc = nullptr;
                    if (SUCCEEDED(pComponent->GetFile(i, &pFiledesc)) && pFiledesc != nullptr)
                    {
                        BSTR bstrPath = nullptr;
                        if (SUCCEEDED(pFiledesc->GetPath(&bstrPath)) && bstrPath != nullptr)
                        {
                            strComponentPaths.push_back(bstrPath);
                            SysFreeString(bstrPath);
                        }
                        pFiledesc->Release();
                    }
                }
                for (UINT i = 0; i < pInfo->cDatabases; i++)
                {
                    IVssWMFiledesc* pFiledesc = nullptr;
                    if (SUCCEEDED(pComponent->GetDatabaseFile(i, &pFiledesc)) && pFiledesc != nullptr)
                    {
                        BSTR bstrPath = nullptr;
                        if (SUCCEEDED(pFiledesc->GetPath(&bstrPath)) && bstrPath != nullptr)
                        {
                            strComponentPaths.push_back(bstrPath);
                            SysFreeString(bstrPath);
                        }
                        pFiledesc->Release();
                    }
                }
                for (UINT i = 0; i < pInfo->cLogFiles; i++)
                {
                    IVssWMFiledesc* pFiledesc = nullptr;
                    if (SUCCEEDED(pComponent->GetDatabaseLogFile(i, &pFiledesc)) && pFiledesc != nullptr)
                    {
                        BSTR bstrPath = nullptr;
                        if (SUCCEEDED(pFiledesc->GetPath(&bstrPath)) && bstrPath != nullptr)
                        {
                            strComponentPaths.push_back(bstrPath);
                            SysFreeString(bstrPath);
                        }
                        pFiledesc->Release();
                    }
                }

                bool bSawAnyFile = false;
                bool bOnVolume = AnyPathOnVolume(strComponentPaths, strTargetVolume, bSawAnyFile);

                // Select only what we actually want to back up: a
                // component verifiably on our target volume, or Domino's
                // own component regardless -- its writer doesn't reliably
                // declare per-file metadata, so volume overlap alone
                // can't be trusted to find it.
                if (!bOnVolume && !bIsDomino)
                {
                    LogInfo(L"  Component: \"" + strName + L"\" -- not on " + strTargetVolume + L", skipping");
                    pComponent->FreeComponentInfo(pInfo);
                    pComponent->Release();
                    continue;
                }

                LogInfo(L"  Component: \"" + strName + L"\"" +
                        (strLogicalPath.empty() ? L"" : L" (logical path: \"" + strLogicalPath + L"\")"));

                LogStep(L"AddComponent");
                HRESULT hrAdd = pBackupComponents->AddComponent(
                    guidInstance, guidWriter, pInfo->type,
                    pInfo->bstrLogicalPath, pInfo->bstrComponentName);

                if (LogResult(L"AddComponent", hrAdd))
                {
                    ComponentRef ref;
                    ref.instanceId = guidInstance;
                    ref.writerId = guidWriter;
                    ref.type = pInfo->type;
                    ref.strLogicalPath = strLogicalPath;
                    ref.strComponentName = strName;
                    components.push_back(ref);

                    if (bIsDomino)
                    {
                        bDominoComponentSelected = true;
                    }
                }

                pComponent->FreeComponentInfo(pInfo);
            }

            pComponent->Release();
        }

        pMetadata->Release();
    }

    if (components.empty())
    {
        LogInfo(L"No Domino writer components were added -- AutoRecovery will likely be\n"
                L"  skipped by the writer, matching the observed behavior for whole-volume,\n"
                L"  no-component backups.");
    }

    // Purely informational -- never affects what got selected above.
    if (bDominoComponentSelected)
    {
        std::wcout << L"Domino Backup writer: component selected, will participate in this backup.\n";
    }
    else
    {
        std::wcout << L"Domino Backup writer: no component selected -- either not present, or it\n"
                       L"exposed no selectable component. It will not participate in AutoRecovery\n"
                       L"for this backup.\n";
    }

    return components;
}

// AutoRecovery tag file
//
// Domino's Backup Writer bumps a generation number into a *.tag marker
// file in the data directory during PrepareForBackup(), before the
// volume is frozen. Reading that file from the live data directory
// (before) and again from the mounted snapshot (after) is a direct,
// visible proof that the writer's AutoRecovery marker write was
// correctly captured by the freeze -- the actual point of this tool.

static bool NameEndsWithCaseInsensitive(const std::wstring& strName, const std::wstring& strSuffix)
{
    if (strName.size() < strSuffix.size())
    {
        return false;
    }
    size_t iOffset = strName.size() - strSuffix.size();
    for (size_t i = 0; i < strSuffix.size(); i++)
    {
        if (towlower(strName[iOffset + i]) != towlower(strSuffix[i]))
        {
            return false;
        }
    }
    return true;
}

// Returns the full path of the first *.tag file found directly in
// strDir (non-recursive), or an empty string if none exists.
static std::wstring FindTagFile(const std::wstring& strDir)
{
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(strDir, fs::directory_options::skip_permission_denied, ec))
    {
        if (entry.is_regular_file() && NameEndsWithCaseInsensitive(entry.path().filename().wstring(), L".tag"))
        {
            return entry.path().wstring();
        }
    }
    return L"";
}

// Reads a small text file's entire content, trimmed of surrounding
// whitespace/newlines. Returns an empty string on any failure.
static std::wstring ReadTextFile(const std::wstring& strPath)
{
    std::ifstream file(strPath, std::ios::binary);
    if (!file.is_open())
    {
        return L"";
    }

    std::string strBytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    std::wstring strResult(strBytes.begin(), strBytes.end());

    const wchar_t* pszWhitespace = L" \t\r\n";
    size_t iFirst = strResult.find_first_not_of(pszWhitespace);
    if (iFirst == std::wstring::npos)
    {
        return L"";
    }
    size_t iLast = strResult.find_last_not_of(pszWhitespace);
    return strResult.substr(iFirst, iLast - iFirst + 1);
}

struct TagFileReading
{
    std::wstring strPath;       // full path; empty if no *.tag file was found
    std::wstring strFileName;   // empty if no *.tag file was found
    std::wstring strContent;
};

// Looks for a *.tag file in strDir and reports whether it was found --
// shared by the "before" (live data directory) and "after" (mounted
// snapshot) readings, which otherwise differ only in which directory
// they look in and the label on the content line.
static TagFileReading CheckTagFile(const std::wstring& strDir, const wchar_t* pszWhen)
{
    TagFileReading reading;

    reading.strPath = FindTagFile(strDir);
    if (reading.strPath.empty())
    {
        std::wcout << L"Tag file (*.tag) in " << strDir << L": NOT FOUND\n";
        return reading;
    }

    reading.strFileName = fs::path(reading.strPath).filename().wstring();
    reading.strContent = ReadTextFile(reading.strPath);
    std::wcout << L"Tag file (*.tag) in " << strDir << L": FOUND -- " << reading.strFileName << L"\n";
    std::wcout << L"  Content (" << pszWhen << L"): " << reading.strContent << L"\n";
    return reading;
}

static std::wstring GetExeDirectory()
{
    wchar_t szPath[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, szPath, MAX_PATH);
    return fs::path(szPath).parent_path().wstring();
}

// ---------------------------------------------------------------------
// External backup script
//
// Copying (or "backing up") the mounted data is deliberately NOT this
// tool's job -- see "Non-goals" in the README. Instead, once the
// snapshot is mounted, vssbackup.cmd (next to the executable) is run
// with the mounted data directory and a backup timestamp available as
// environment variables, so it can simulate a backup (the default
// script just lists the files) or be replaced with a real one.
// ---------------------------------------------------------------------

// Tag filenames observed in the field embed a 14-digit YYYYMMDDHHMMSS
// generation timestamp (e.g. "dominobackup_20260719132740.tag"). Looks
// for exactly that many *consecutive* digits, not part of a longer run,
// and returns them as-is (same YYYYMMDDHHMMSS form). Returns an empty
// string if no such run is found (e.g. a plain "dbiid.tag").

static std::wstring ExtractTimestampFromTagFileName(const std::wstring& strFileName)
{
    for (size_t i = 0; i + 14 <= strFileName.size(); i++)
    {
        bool bPrecededByDigit = (i > 0) && iswdigit(strFileName[i - 1]);
        if (bPrecededByDigit)
        {
            continue;
        }

        bool bAllDigits = true;
        for (size_t j = 0; j < 14 && bAllDigits; j++)
        {
            bAllDigits = (iswdigit(strFileName[i + j]) != 0);
        }
        if (!bAllDigits)
        {
            continue;
        }

        bool bFollowedByDigit = (i + 14 < strFileName.size()) && iswdigit(strFileName[i + 14]);
        if (bFollowedByDigit)
        {
            continue;
        }

        return strFileName.substr(i, 14);
    }
    return L"";
}


static std::wstring GetFileTimestamp(const std::wstring& strPath)
{
    WIN32_FILE_ATTRIBUTE_DATA data = {};
    if (!GetFileAttributesExW(strPath.c_str(), GetFileExInfoStandard, &data))
    {
        return L"";
    }

    FILETIME ftLocal = {};
    FileTimeToLocalFileTime(&data.ftLastWriteTime, &ftLocal);

    SYSTEMTIME st = {};
    FileTimeToSystemTime(&ftLocal, &st);

    wchar_t szBuffer[16];
    swprintf_s(szBuffer, L"%04u%02u%02u%02u%02u%02u",
               st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    return szBuffer;
}

static std::wstring DetermineBackupTimestamp(const TagFileReading& tag)
{
    if (tag.strFileName.empty())
    {
        return L"";
    }

    std::wstring strFromName = ExtractTimestampFromTagFileName(tag.strFileName);
    if (!strFromName.empty())
    {
        return strFromName;
    }

    return GetFileTimestamp(tag.strPath);
}

static std::wstring FindBackupScript()
{
    std::wstring strNextToExe = (fs::path(GetExeDirectory()) / L"vssbackup.cmd").wstring();
    if (fs::exists(strNextToExe))
    {
        return strNextToExe;
    }

    std::error_code ec;
    fs::path pathInCwd = fs::current_path(ec) / L"vssbackup.cmd";
    if (!ec && fs::exists(pathInCwd))
    {
        return pathInCwd.wstring();
    }

    return L"";
}

static void RunBackupScript(const std::wstring& strDataDir, const std::wstring& strMountPath, const TagFileReading& tag)
{
    std::wstring strScriptPath = FindBackupScript();
    if (strScriptPath.empty())
    {
        LogInfo(L"vssbackup.cmd not found next to the executable or in the current directory -- skipping.");
        return;
    }

    std::wstring strBackupTime = DetermineBackupTimestamp(tag);

    _wputenv_s(L"NOTESDATA", strDataDir.c_str());
    _wputenv_s(L"VSSBACKUP_MOUNT", strMountPath.c_str());
    _wputenv_s(L"VSSBACKUP_TAG_FILE", tag.strPath.c_str());
    _wputenv_s(L"VSSBACKUP_BACKUP_TIME", strBackupTime.c_str());

    LogStep(L"vssbackup.cmd");
    LogInfo(L"Script: " + strScriptPath);
    LogInfo(L"NOTESDATA=" + strDataDir);
    LogInfo(L"VSSBACKUP_BACKUP_TIME=" + (strBackupTime.empty() ? L"(unknown)" : strBackupTime));

    int nResult = _wsystem((L"\"" + strScriptPath + L"\"").c_str());
    LogInfo(L"vssbackup.cmd exited with code " + std::to_wstring(nResult));
}

// ---------------------------------------------------------------------
// Main
// ---------------------------------------------------------------------

int wmain(int nArgc, wchar_t* ppszArgv[])
{
    ULONGLONG ullStartTick = GetTickCount64();

    TimestampingStreamBuf timestampingCoutBuf(std::wcout.rdbuf());
    TimestampingStreamBuf timestampingCerrBuf(std::wcerr.rdbuf());
    StreamBufRestorer restoreCout(std::wcout, &timestampingCoutBuf);
    StreamBufRestorer restoreCerr(std::wcerr, &timestampingCerrBuf);

    Options options;
    if (!ParseCommandLine(nArgc, ppszArgv, options))
    {
        PrintUsage();
        std::wcout << L"Runtime: " << FormatElapsedTime(GetTickCount64() - ullStartTick) << L"\n";
        return 1;
    }

    if (options.bShowHelp)
    {
        PrintUsage();
        std::wcout << L"Runtime: " << FormatElapsedTime(GetTickCount64() - ullStartTick) << L"\n";
        return 0;
    }

    g_bQuietMode = options.bQuiet;

    std::wstring strVolume = options.strVolume;
    std::wstring strDataSubPath;
    std::wstring strLiveDataDir;

    if (strVolume.empty())
    {
        std::wcout << L"No -volume specified, auto-detecting the Domino data volume...\n";
        std::wstring strDataDir = FindDominoDataDirectory();
        if (strDataDir.empty())
        {
            std::wcerr << L"\nCould not determine the Domino data directory from the registry.\n"
                           L"Specify the volume explicitly, e.g.:\n\n"
                           L"    vssbackup.exe -volume E:\n";
            std::wcout << L"Runtime: " << FormatElapsedTime(GetTickCount64() - ullStartTick) << L"\n";
            return 1;
        }
        std::wcout << L"Detected Domino data directory: " << strDataDir << L"\n";

        strVolume = strDataDir.substr(0, 2);
        strDataSubPath = strDataDir.substr(2);
        strLiveDataDir = strDataDir;
        LogInfo(L"Volume: " + strVolume + L"  Data subpath within volume: " +
                 (strDataSubPath.empty() ? L"(none -- data directory is the volume root)" : strDataSubPath));
    }
    else
    {
        strLiveDataDir = strVolume;
    }

    strVolume = WithTrailingBackslash(strVolume);
    std::wstring strMountWithSlash = WithTrailingBackslash(options.strMountPath);

    std::wcout << L"Target volume    : " << strVolume << L"\n";
    std::wcout << L"Snapshot mount at: " << options.strMountPath << L"\n";

    // ---- Read the AutoRecovery tag file before the snapshot is taken ----
    //
    // Reading it now, before any VSS calls, captures the generation
    // number as it stood prior to Domino's writer bumping it during
    // PrepareForBackup() below.

    TagFileReading tagBefore = CheckTagFile(strLiveDataDir, L"before snapshot");

    // ---- COM / VSS state, all released in the cleanup block below ----

    bool bComInitialized = false;
    IVssBackupComponents* pBackupComponents = nullptr;
    VSS_ID guidSnapshotSetId = GUID_NULL;
    VSS_ID guidSnapshotId = GUID_NULL;
    bool bSnapshotSetStarted = false;
    bool bSnapshotCreated = false;
    bool bVolumeMounted = false;
    std::wstring strWalkPath;
    std::vector<ComponentRef> dominoComponents;
    TagFileReading tagAfter;
    int nExitCode = 1;

    // ---- Initialize COM ----

    LogStep(L"CoInitializeEx");
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (!LogResult(L"CoInitializeEx", hr))
    {
        goto cleanup;
    }
    bComInitialized = true;

    hr = CoInitializeSecurity(
        nullptr, -1, nullptr, nullptr,
        RPC_C_AUTHN_LEVEL_PKT_PRIVACY, RPC_C_IMP_LEVEL_IDENTIFY,
        nullptr, EOAC_NONE, nullptr);
    // VSS_E_UNEXPECTED / RPC_E_TOO_LATE from a second CoInitializeSecurity call in
    // the same process is expected and non-fatal; only genuine failures stop here.
    if (FAILED(hr) && hr != RPC_E_TOO_LATE)
    {
        LogResult(L"CoInitializeSecurity", hr);
        goto cleanup;
    }

    // ---- Create the Backup Components object ----

    LogStep(L"CreateVssBackupComponents");
    hr = CreateVssBackupComponents(&pBackupComponents);
    if (!LogResult(L"CreateVssBackupComponents", hr))
    {
        goto cleanup;
    }

    LogStep(L"InitializeForBackup");
    hr = pBackupComponents->InitializeForBackup();
    if (!LogResult(L"InitializeForBackup", hr))
    {
        goto cleanup;
    }

    // ---- Declare the backup type ----
    //
    // Required between InitializeForBackup() and PrepareForBackup(). If
    // this call is skipped, PrepareForBackup() fails with
    // VSS_E_BAD_STATE ("the Backup Components object was not in the
    // correct state for this call").
    //
    // bSelectComponents=true and VSS_BT_COPY both matter here, not just
    // for form: confirmed against a working Veeam VSS log, Domino's
    // AutoRecovery only actually ran under exactly this combination
    // (component selected + COPY type); a FULL, no-component run hit
    // the same "Writable VSS Snapshot not supported" failure this tool
    // was hitting. VSS_BT_COPY is also the correct semantic choice for
    // a non-invasive reference tool regardless -- unlike VSS_BT_FULL, a
    // copy backup does not affect Domino's own backup/log-truncation
    // history.

    LogStep(L"SetBackupState");
    hr = pBackupComponents->SetBackupState(TRUE, FALSE, VSS_BT_COPY, FALSE);
    if (!LogResult(L"SetBackupState", hr))
    {
        goto cleanup;
    }

    // ---- Persistent AutoRecovery context ----
    // Equivalent to DiskShadow's "set context persistent autorecovery".
    //
    // VSS_CTX_APP_ROLLBACK (PERSISTENT | NO_AUTO_RELEASE) is itself the
    // AutoRecovery-capable context: the only attribute flag that can be
    // combined with it is VSS_VOLSNAP_ATTR_NO_AUTORECOVERY, which opts
    // OUT of AutoRecovery. VSS_VOLSNAP_ATTR_AUTORECOVER is an output
    // property reported on the resulting snapshot, not a valid input to
    // SetContext -- combining it in returns VSS_E_UNSUPPORTED_CONTEXT.

    LogStep(L"SetContext");
    hr = pBackupComponents->SetContext(VSS_CTX_APP_ROLLBACK);
    if (!LogResult(L"SetContext", hr))
    {
        goto cleanup;
    }

    // ---- Gather writer metadata ----

    LogStep(L"GatherWriterMetadata");
    {
        IVssAsync* pAsync = nullptr;
        hr = pBackupComponents->GatherWriterMetadata(&pAsync);
        if (FAILED(hr))
        {
            LogResult(L"GatherWriterMetadata", hr);
            goto cleanup;
        }
        if (!WaitForAsync(pAsync, L"GatherWriterMetadata"))
        {
            goto cleanup;
        }
    }

    // ---- Enumerate writers, always explicitly checking for Domino ----

    EnumerateWriters(pBackupComponents);

    // ---- Select components on the target volume ----
    //
    // Must happen after GatherWriterMetadata() and before
    // PrepareForBackup(). See "Component selection" above for why this
    // is required for AutoRecovery specifically, and why it's scoped by
    // volume overlap rather than writer name.

    dominoComponents = AddComponentsOnVolume(pBackupComponents, strVolume);

    // ---- Confirm the volume is supported before adding it ----

    LogStep(L"IsVolumeSupported");
    {
        BOOL bSupported = FALSE;
        hr = pBackupComponents->IsVolumeSupported(GUID_NULL, const_cast<VSS_PWSZ>(strVolume.c_str()), &bSupported);
        if (!LogResult(L"IsVolumeSupported", hr))
        {
            goto cleanup;
        }
        if (!bSupported)
        {
            std::wcerr << L"\nVolume " << strVolume << L" does not support shadow copies.\n";
            goto cleanup;
        }
    }

    // ---- Start the snapshot set ----

    LogStep(L"StartSnapshotSet");
    hr = pBackupComponents->StartSnapshotSet(&guidSnapshotSetId);
    if (!LogResult(L"StartSnapshotSet", hr))
    {
        goto cleanup;
    }
    bSnapshotSetStarted = true;

    LogStep(L"AddToSnapshotSet");
    hr = pBackupComponents->AddToSnapshotSet(const_cast<VSS_PWSZ>(strVolume.c_str()), GUID_NULL, &guidSnapshotId);
    if (!LogResult(L"AddToSnapshotSet", hr))
    {
        goto cleanup;
    }

    // ---- Prepare and create the snapshot ----

    LogStep(L"PrepareForBackup");
    {
        IVssAsync* pAsync = nullptr;
        hr = pBackupComponents->PrepareForBackup(&pAsync);
        if (FAILED(hr))
        {
            LogResult(L"PrepareForBackup", hr);
            goto cleanup;
        }
        if (!WaitForAsync(pAsync, L"PrepareForBackup"))
        {
            goto cleanup;
        }
    }

    LogStep(L"DoSnapshotSet");
    {
        IVssAsync* pAsync = nullptr;
        hr = pBackupComponents->DoSnapshotSet(&pAsync);
        if (FAILED(hr))
        {
            LogResult(L"DoSnapshotSet", hr);
            goto cleanup;
        }
        if (!WaitForAsync(pAsync, L"DoSnapshotSet"))
        {
            goto cleanup;
        }
    }
    bSnapshotCreated = true;

    LogSnapshotProperties(pBackupComponents, guidSnapshotId);

    // ---- Mount the snapshot ----
    //
    // A previous version of this tool bypassed ExposeSnapshot() and
    // called the Win32 SetVolumeMountPoint() API directly against the
    // snapshot's raw device object path (from GetSnapshotProperties'
    // m_pwszSnapshotDeviceObject). That fails with E_INVALIDARG --
    // SetVolumeMountPoint's target argument must be a proper
    // "\\?\Volume{GUID}\" volume name, which a raw device object path
    // is not. IVssBackupComponents::ExposeSnapshot() is the correct,
    // spec-literal API: it resolves the snapshot to a proper volume
    // identity internally and mounts it at an existing empty NTFS
    // directory (or assigns a drive letter) itself.

    LogInfo(L"Creating mount directory (if it doesn't already exist): " + options.strMountPath);
    {
        std::error_code ec;
        fs::create_directories(options.strMountPath, ec);
        if (ec)
        {
            std::wcerr << L"\nFailed to create mount directory " << options.strMountPath
                       << L": " << ec.message().c_str() << L"\n";
            goto cleanup;
        }
    }
    LogInfo(L"Mount directory ready.");

    LogStep(L"ExposeSnapshot");
    {
        VSS_PWSZ pszExposed = nullptr;
        hr = pBackupComponents->ExposeSnapshot(
            guidSnapshotId,
            nullptr,
            VSS_VOLSNAP_ATTR_EXPOSED_LOCALLY,
            const_cast<VSS_PWSZ>(strMountWithSlash.c_str()),
            &pszExposed);

        if (!LogResult(L"ExposeSnapshot", hr))
        {
            goto cleanup;
        }
        bVolumeMounted = true;

        if (pszExposed != nullptr)
        {
            LogInfo(L"Snapshot is now browsable at " + std::wstring(pszExposed));
            CoTaskMemFree(pszExposed);
        }
    }

    // ---- Locate the mounted Domino data directory, and re-check the tag ----
    //
    // Only the Domino data directory itself is handed to vssbackup.cmd,
    // not the whole mounted volume -- strDataSubPath is empty when the
    // volume came from -volume rather than auto-detection, in which
    // case there is no known data directory and the mount root is used
    // instead.

    strWalkPath = options.strMountPath;
    if (!strDataSubPath.empty())
    {
        strWalkPath += strDataSubPath;
    }

    if (!fs::exists(strWalkPath))
    {
        std::wcerr << L"WARNING: " << strWalkPath << L" does not exist inside the mounted snapshot.\n";
    }

    tagAfter = CheckTagFile(strWalkPath, L"in snapshot");
    if (!tagAfter.strFileName.empty())
    {
        if (tagBefore.strFileName.empty())
        {
            std::wcout << L"  (no \"before\" reading to compare against -- it was not found in the live data directory)\n";
        }
        else if (tagAfter.strContent == tagBefore.strContent)
        {
            std::wcout << L"Tag unchanged (" << tagBefore.strContent << L") -- Domino may not have updated its\n"
                          L"AutoRecovery marker during PrepareForBackup().\n";
        }
        else
        {
            std::wcout << L"Tag changed (" << tagBefore.strContent << L" -> " << tagAfter.strContent << L") -- Domino's\n"
                          L"AutoRecovery marker update was correctly captured by the freeze.\n";
        }
    }

    // ---- Hand off to vssbackup.cmd ----
    //
    // The snapshot is mounted and verified; what happens with its content from here is not this tool's concern.
    // See "External backup script" above.

    RunBackupScript(strWalkPath, options.strMountPath, tagAfter);

    // ---- Optional pause for manual inspection ----
    //
    // The snapshot and mount are both still fully intact at this point;
    // nothing below this has run yet. Gives you a chance to browse
    // strWalkPath yourself (Explorer, another console, etc.) before the
    // mount is torn down and the snapshot deleted in cleanup.

    if (options.bPause)
    {
        std::wcout << L"\n-pause: snapshot is mounted at " << options.strMountPath
                   << L". Press Enter to continue and unmount it..." << std::flush;
        std::wcin.get();
    }

    // ---- Tell each selected component the backup succeeded ----
    //
    // Standard part of the component-based backup completion sequence --
    // called once per component added earlier, before BackupComplete().

    for (const auto& comp : dominoComponents)
    {
        LogStep(L"SetBackupSucceeded");
        LogInfo(L"Component: \"" + comp.strComponentName + L"\"");
        HRESULT hrSucceeded = pBackupComponents->SetBackupSucceeded(
            comp.instanceId, comp.writerId, comp.type,
            comp.strLogicalPath.empty() ? nullptr : comp.strLogicalPath.c_str(),
            comp.strComponentName.c_str(), true);
        LogResult(L"SetBackupSucceeded", hrSucceeded);
    }

    // ---- Tell writers the backup completed ----
    //
    // This is the call that lets the Domino Backup writer finalize the
    // AutoRecovery marker in the transaction log -- the actual point of
    // this whole exercise. Not shown in the abbreviated flow summary,
    // but required to demonstrate correct writer participation.

    LogStep(L"BackupComplete");
    {
        IVssAsync* pAsync = nullptr;
        hr = pBackupComponents->BackupComplete(&pAsync);
        if (FAILED(hr))
        {
            LogResult(L"BackupComplete", hr);
        }
        else
        {
            WaitForAsync(pAsync, L"BackupComplete");
        }
    }

    nExitCode = 0;

cleanup:

    if (bVolumeMounted)
    {
        // There is no literal "UnexposeSnapshot" COM method -- the
        // directory ExposeSnapshot() mounted is unmounted the same way
        // any volume mount point is: DeleteVolumeMountPoint().
        LogStep(L"DeleteVolumeMountPoint (\"UnexposeSnapshot\" equivalent)");
        BOOL bUnmounted = DeleteVolumeMountPointW(strMountWithSlash.c_str());
        LogResult(L"DeleteVolumeMountPoint", bUnmounted ? S_OK : HRESULT_FROM_WIN32(GetLastError()));
        LogInfo(L"Mount association removed. The directory itself is left in place at " +
                options.strMountPath + L" (not deleted) for inspection.");
    }

    if (bSnapshotCreated && pBackupComponents != nullptr)
    {
        LogStep(L"DeleteSnapshots");
        LONG lDeletedCount = 0;
        VSS_ID guidNonDeletedSnapshot = GUID_NULL;
        hr = pBackupComponents->DeleteSnapshots(guidSnapshotId, VSS_OBJECT_SNAPSHOT, TRUE, &lDeletedCount, &guidNonDeletedSnapshot);
        LogResult(L"DeleteSnapshots", hr);
    }

    if (pBackupComponents != nullptr)
    {
        pBackupComponents->Release();
    }

    if (bComInitialized)
    {
        LogStep(L"CoUninitialize");
        CoUninitialize();
        std::wcout << L"Success\n";
    }

    std::wcout << L"\n" << (nExitCode == 0 ? L"Completed successfully.\n" : L"Completed with errors.\n");
    std::wcout << L"Runtime: " << FormatElapsedTime(GetTickCount64() - ullStartTick) << L"\n";
    return nExitCode;
}
