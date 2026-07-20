

#define MAXPATH     4096
#define MAXSPRINTF  4096
#define BACKUPVSS_SNAPSHOT_MAX_WCHARBUF_SIZE            (MAXPATH*4) /* This assumed based on path size of MAXPATH (256) for char.
                                                                     So MAXPATH*4 as sizeof(wchar_t) is 2 (for UTF-16) or 4 (for UTF-32) */

#define BACKUPVSS_SNAPSHOT_NO_VOLUME    -1
#define BACKUPVSS_SNAPSHOT_IN_SCOPE      1
#define BACKUPVSS_SNAPSHOT_NOT_IN_SCOPE  0


class TestVSSWriter : public CVssWriterEx2
{
public:

    TestVSSWriter ();
    virtual ~TestVSSWriter ();

    STDMETHODIMP Initialize ();
    STDMETHODIMP Uninitialize ();

    STDMETHODIMP_ (bool) OnIdentify (IVssCreateWriterMetadata *pMetadata);
    STDMETHODIMP_ (bool) OnPrepareBackup (IVssWriterComponents *pComponents);
    STDMETHODIMP_ (bool) OnPrepareSnapshot ();
    STDMETHODIMP_ (bool) OnFreeze ();
    STDMETHODIMP_ (bool) OnThaw ();
    STDMETHODIMP_ (bool) OnPostSnapshot (IVssWriterComponents *pComponents);
    STDMETHODIMP_ (bool) OnAbort ();
    STDMETHODIMP_ (bool) OnBackupComplete (IVssWriterComponents *pComponents);
    STDMETHODIMP_ (bool) OnBackupShutdown (VSS_ID SnapshotSetId);

    STDMETHODIMP_ (bool) OnPreRestore (IVssWriterComponents *pComponents);
    STDMETHODIMP_ (bool) OnPostRestore (IVssWriterComponents *pComponents);
    STDMETHODIMP_ (int)  CheckRequestedVolumesInVssScope();

private:

    wchar_t m_wszDataSnapshotDevice[MAXPATH+1];

    int  m_nBackupInVssScope = BACKUPVSS_SNAPSHOT_IN_SCOPE;

    std::vector<std::wstring> m_SnapshotDevices;

    STDMETHODIMP_ (bool) AddComponents (IVssCreateWriterMetadata *pMetadata);
};

