//------------------------------------------------------------------------------
// DvdPair.cpp - pair an Xbox 360 DVD drive (ODD) to the console.
// - Pairing logic from the 11775.3 Xenon recovery (default.xex); see PAIRING_ANALYSIS.md.
// - SCSI commands go through the kernel's pass-through IOCTL, as the recovery sends them.
//------------------------------------------------------------------------------
#include "DvdPair.h"
#include "HitachiBlobs.h"
#include <stdio.h>
#include <string.h>

// DVDP_TRACE=1 build.bat: print each command and status. Never key bytes.
#ifdef DVDP_TRACE_ENABLED
#include "OutputConsole.h"
#define DVDP_TRACE(...) dprintf(__VA_ARGS__)
#else
#define DVDP_TRACE(...)
#endif

//==============================================================================
// Kernel imports. xtl.h doesn't declare these: C linkage, resolved from xboxkrnl.lib by name.
// Struct layouts match the kernel's.
//==============================================================================
extern "C" {
typedef struct _DVDP_STRING {        // ANSI_STRING
    unsigned short Length;
    unsigned short MaximumLength;
    char*          Buffer;
} DVDP_STRING;
typedef struct _DVDP_OBJECT_ATTRIBUTES {   // OBJECT_ATTRIBUTES (Xbox layout)
    void*          RootDirectory;
    DVDP_STRING*   ObjectName;
    unsigned long  Attributes;
} DVDP_OBJECT_ATTRIBUTES;
typedef struct _DVDP_IO_STATUS_BLOCK {
    long           Status;
    unsigned long  Information;
} DVDP_IO_STATUS_BLOCK;
long NtOpenFile(void** FileHandle, unsigned long DesiredAccess,
                DVDP_OBJECT_ATTRIBUTES* ObjectAttributes, DVDP_IO_STATUS_BLOCK* IoStatusBlock,
                unsigned long ShareAccess, unsigned long OpenOptions);
long NtClose(void* Handle);
long NtDeviceIoControlFile(void* FileHandle, void* Event, void* ApcRoutine, void* ApcContext,
                           DVDP_IO_STATUS_BLOCK* IoStatusBlock, unsigned long IoControlCode,
                           void* InputBuffer, unsigned long InputBufferLength,
                           void* OutputBuffer, unsigned long OutputBufferLength);
long NtWaitForSingleObjectEx(void* Handle, char WaitMode, int Alertable, void* Timeout);
long KeDelayExecutionThread(char WaitMode, int Alertable, long long* Interval);
// Read only: the tool never writes the KeyVault. [xboxkrnld]
long XeKeysGetKey(unsigned long Index, void* Buffer, unsigned long* Length);
// SHA-1 over up to three buffers.
void XeCryptSha(const void* Input1, unsigned long Input1Size, const void* Input2,
                unsigned long Input2Size, const void* Input3, unsigned long Input3Size,
                unsigned char* Digest, unsigned long DigestSize);
#ifdef DVDP_TRACE_ENABLED
// Key permissions/length (low 16 bits = length).
unsigned long XeKeysGetKeyProperties(unsigned long Index);
struct DVDP_XBOX_KRNL_VERSION { unsigned short Major, Minor, Build, Qfe; };
__declspec(dllimport) extern DVDP_XBOX_KRNL_VERSION XboxKrnlVersion;
#endif
}

// BB/30 unlock value [recovery sub_920D7B80]
static const unsigned char kUnlockKey[16] =
    { 0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF };

#define DVDP_SUCCESS(s)  ((DVDP_STATUS)(s) >= 0)
#define DVDP_PENDING     (0x00000103L)         // STATUS_PENDING
// A read the drive answered short (what came is in the buffer).
// [21256 SataDiskTransferInterrupt @0x800C2CC0]
#define DVDP_STATUS_DATA_OVERRUN ((DVDP_STATUS)0xC000003CL)
// The tray opened and the volume under the handle was dismounted; the request never reached the
// drive. Reopen (HitSendReopening).
#define DVDP_STATUS_VOLUME_DISMOUNTED ((DVDP_STATUS)0xC000026EL)

#define SCSI_INQUIRY         0x12
#define SCSI_MODE_SELECT10   0x55
#define SCSI_MODE_SENSE10    0x5A

// Mode pages [recovery]; PAGE_SELECT_* carry the PS bit (0x80).
#define ODD_PAGE_SELECT_SET_KEY       0xBB    // length 0x30
#define ODD_PAGE_SELECT_AUTHENTICATE  0xA5    // length 0x10
#define ODD_PAGE_SENSE_DRIVE_KEY      0x25

// Excludes itself: transfer = value + 2.
#define ODD_MODE_DATA_LENGTH_SET_KEY  56      // 8 header + 2 page + 48 data - 2
#define ODD_MODE_DATA_LENGTH_SHORT    24      // 8 header + 2 page + 16 data - 2

//==============================================================================
// Pass-through request and mode parameter list. [xboxkrnld 4C6787B8
// SataCdRomStartScsiPassThrough, SataCdRomSendAP20Sense/Select; recovery sub_920D7A40,
// sub_920D7AC8, sub_920D7CA8]
//==============================================================================

// MODE SELECT/SENSE data. The u16 keeps it even-aligned (kernel requirement).
typedef struct _ODD_MODE_PAGE {
    unsigned short ModeDataLength;   // +0x00 big-endian, excludes this field
    unsigned char  Reserved[6];      // +0x02 rest of the mode header (zero)
    unsigned char  PageCode;         // +0x08
    unsigned char  PageLength;       // +0x09
    unsigned char  Data[48];         // +0x0A key at the start, zero-padded
} ODD_MODE_PAGE;
typedef char ODD_MODE_PAGE_size_check[(sizeof(ODD_MODE_PAGE) == 58) ? 1 : -1];

// 36-byte request handed to IOCTL 0x4D014.
typedef struct _ODD_SCSI_REQUEST {
    unsigned short Length;           // +0x00 = 0x0024 (36)
    unsigned char  Reserved0[5];     // +0x02 = 0
    unsigned char  DataIn;           // +0x07 0 = to drive, 1 = from drive
    unsigned long  DataLength;       // +0x08 even, at most 0x20000
    unsigned long  Reserved1;        // +0x0C = 0
    void*          DataBuffer;       // +0x10 even address
    unsigned char  Cdb[16];          // +0x14
} ODD_SCSI_REQUEST;
typedef char ODD_SCSI_REQUEST_size_check[(sizeof(ODD_SCSI_REQUEST) == 0x24) ? 1 : -1];

// --- Open \Device\CdRom0 as the recovery does -------------------------------
static DVDP_STATUS OddOpen(void** outHandle)
{
    DVDP_STRING name;
    name.Buffer        = (char*)ODD_DEVICE_NAME;
    name.Length        = (unsigned short)strlen(ODD_DEVICE_NAME);
    name.MaximumLength = 64;

    DVDP_OBJECT_ATTRIBUTES oa;
    oa.RootDirectory = 0;
    oa.ObjectName    = &name;
    oa.Attributes    = 64;           // OBJ_CASE_INSENSITIVE [recovery]

    DVDP_IO_STATUS_BLOCK iosb;
    *outHandle = 0;
    // access, share, options [recovery]
    DVDP_STATUS st = NtOpenFile(outHandle, 0x80100000, &oa, &iosb, 1, 0x20);
    DVDP_TRACE("  [trace] NtOpenFile(%s) = 0x%08X\n", ODD_DEVICE_NAME, (unsigned)st);
    return st;
}

// With an output buffer, a rejected command completes with STATUS_SUCCESS + sense
// (SataCdRomFinishRequestSense). Map the sense back to the kernel's NT status.
static DVDP_STATUS OddStatusFromSense(const unsigned char sense[18])
{
    unsigned char key = sense[2] & 0x0F, asc = sense[12];
    switch (key) {
        case 0x0:                                    // no sense
        case 0x1: return 0;                          // recovered error
        case 0x2: return asc == 0x3A ? (DVDP_STATUS)0xC0000013L    // no media in device
                                     : (DVDP_STATUS)0xC00000A3L;   // device not ready
        case 0x3: return (DVDP_STATUS)0xC000009CL;   // medium error (device data error)
        case 0x5:
            if (asc == 0x21) return (DVDP_STATUS)0xC0000015L;      // nonexistent sector
            if (asc == 0x30) return (DVDP_STATUS)0xC0000014L;      // unrecognized media
            if (asc == 0x6F) return (DVDP_STATUS)0xC0000156L;
            return (DVDP_STATUS)0xC0000010L;         // invalid device request
        default:  return (DVDP_STATUS)0xC0000185L;   // I/O device error
    }
}

// Set during the Hitachi flash read: trace failures only.
static int s_quietTrace;

// Odd_GetLastError, and the step name to record with it.
static DVDP_DRIVE_ERROR s_lastError;
static const char*      s_step;

void Odd_ClearLastError(void)
{
    memset(&s_lastError, 0, sizeof(s_lastError));
}

void Odd_GetLastError(DVDP_DRIVE_ERROR* out)
{
    *out = s_lastError;
}

// While set, OddIoctlEx logs every answer (Odd_GetUnlockLog).
static int                s_logOn;
static int                s_logCount;
static DVDP_CMD_LOG_ENTRY s_log[DVDP_CMD_LOG_MAX];

int Odd_GetUnlockLog(DVDP_CMD_LOG_ENTRY* out, int max)
{
    int n = s_logCount < max ? s_logCount : max;
    memcpy(out, s_log, n * sizeof(s_log[0]));
    return n;
}

// --- Synchronous IOCTL [recovery sub_92027480] --------------------------------
// *outRejected: 1 if the failure was the drive's sense (not e.g. a timeout).
static DVDP_STATUS OddIoctlEx(void* handle, ODD_SCSI_REQUEST* req, int* outRejected)
{
    DVDP_IO_STATUS_BLOCK iosb;
    iosb.Status = DVDP_PENDING;
    if (outRejected)
        *outRejected = 0;

    // 18-byte sense output [recovery sub_92089430]; the kernel takes 0 or >= 0x12.
    __declspec(align(4)) unsigned char sense[18];
    memset(sense, 0, sizeof(sense));

    long st = NtDeviceIoControlFile(handle, 0, 0, 0, &iosb, IOCTL_ODD_RAW_CMD,
                                    req, sizeof(ODD_SCSI_REQUEST), sense, sizeof(sense));
    if (st == DVDP_PENDING) {
        st = NtWaitForSingleObjectEx(handle, 1 /*UserMode*/, 0, 0);
        if (DVDP_SUCCESS(st))
            st = iosb.Status;
    }
    // Sense present (0x70/0x71): rejected.
    int rejected = DVDP_SUCCESS(st) && (sense[0] & 0x7E) == 0x70;
    if (!s_quietTrace || !DVDP_SUCCESS(st) || rejected) {
        const unsigned char* c = req->Cdb;
        DVDP_TRACE("  [trace] SCSI CDB %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X"
                   " %s %lu bytes = 0x%08X\n", c[0], c[1], c[2], c[3], c[4], c[5], c[6], c[7],
                   c[8], c[9], c[10], c[11], req->DataIn ? "from drive" : "to drive",
                   req->DataLength, (unsigned)st);
        DVDP_TRACE("  [trace]   sense %02X key %X ASC %02X ASCQ %02X, returned %lu bytes\n",
                   sense[0], sense[2] & 0x0F, sense[12], sense[13], iosb.Information);
    }
    if (s_logOn && s_logCount < DVDP_CMD_LOG_MAX) {
        DVDP_CMD_LOG_ENTRY* e = &s_log[s_logCount++];
        memcpy(e->Cdb, req->Cdb, sizeof(e->Cdb));
        e->Status   = st;
        e->HasSense = rejected;
        e->SenseKey = rejected ? (unsigned char)(sense[2] & 0x0F) : 0;
        e->Asc      = rejected ? sense[12] : 0;
        e->Ascq     = rejected ? sense[13] : 0;
    }
    if (rejected) {
        st = OddStatusFromSense(sense);
        if (outRejected)
            *outRejected = !DVDP_SUCCESS(st);
        DVDP_TRACE("  [trace]   drive returned sense -> 0x%08X\n", (unsigned)st);
    }
    if (!DVDP_SUCCESS(st)) {
        s_lastError.Valid    = 1;
        s_lastError.Step     = s_step;
        memcpy(s_lastError.Cdb, req->Cdb, sizeof(s_lastError.Cdb));
        s_lastError.Status   = st;
        s_lastError.HasSense = rejected;
        s_lastError.SenseKey = rejected ? (unsigned char)(sense[2] & 0x0F) : 0;
        s_lastError.Asc      = rejected ? sense[12] : 0;
        s_lastError.Ascq     = rejected ? sense[13] : 0;
    }
    return st;
}

static DVDP_STATUS OddIoctl(void* handle, ODD_SCSI_REQUEST* req)
{
    return OddIoctlEx(handle, req, 0);
}

static void OddInitRequest(ODD_SCSI_REQUEST* req, int dataIn, void* buffer, unsigned long length)
{
    memset(req, 0, sizeof(*req));
    req->Length     = sizeof(ODD_SCSI_REQUEST);
    req->DataIn     = (unsigned char)dataIn;
    req->DataLength = length;
    req->DataBuffer = buffer;
}

// --- MODE SELECT(10): write one mode page to the drive -----------------------
static DVDP_STATUS OddModeSelect(void* handle, unsigned char pageCode, unsigned char pageLength,
                                 const unsigned char key[DVDP_DVD_KEY_SIZE],
                                 unsigned short modeDataLength)
{
    ODD_MODE_PAGE page;
    memset(&page, 0, sizeof(page));
    page.ModeDataLength = modeDataLength;
    page.PageCode       = pageCode;
    page.PageLength     = pageLength;
    memcpy(page.Data, key, DVDP_DVD_KEY_SIZE);

    unsigned long length = (unsigned long)modeDataLength + 2;
    ODD_SCSI_REQUEST req;
    OddInitRequest(&req, 0, &page, length);
    req.Cdb[0] = SCSI_MODE_SELECT10;
    req.Cdb[7] = (unsigned char)(length >> 8);
    req.Cdb[8] = (unsigned char)length;

    return OddIoctl(handle, &req);
}

// --- MODE SENSE(10): read the 16-byte drive key page -------------------------
static DVDP_STATUS OddReadKeyPage(void* handle, unsigned char outKey[DVDP_DVD_KEY_SIZE])
{
    ODD_MODE_PAGE page;
    memset(&page, 0, sizeof(page));
    page.ModeDataLength = ODD_MODE_DATA_LENGTH_SHORT;

    unsigned long length = ODD_MODE_DATA_LENGTH_SHORT + 2;
    ODD_SCSI_REQUEST req;
    OddInitRequest(&req, 1, &page, length);
    req.Cdb[0] = SCSI_MODE_SENSE10;
    req.Cdb[2] = ODD_PAGE_SENSE_DRIVE_KEY;
    req.Cdb[7] = (unsigned char)(length >> 8);
    req.Cdb[8] = (unsigned char)length;

    DVDP_STATUS st = OddIoctl(handle, &req);
    if (DVDP_SUCCESS(st))
        memcpy(outKey, page.Data, DVDP_DVD_KEY_SIZE);
    return st;
}

// TEST UNIT READY. No media / not ready are answers: callers restore s_lastError for those.
static DVDP_STATUS OddTestUnitReady(void* handle)
{
    ODD_SCSI_REQUEST req;
    OddInitRequest(&req, 0, 0, 0);
    return OddIoctl(handle, &req);
}

// Ready wait before a write (the tool's own; libxenon does the same for Hitachi).
// - TUR up to 80 x 250 ms while not ready / I/O error [kernel SataCdRomInitialize].
// - Any other answer (incl. no media) = responding: ok, not recorded.
// - Timeout or still not ready: fails, left as the drive error.
static DVDP_STATUS OddWaitReady(void* handle)
{
    DVDP_DRIVE_ERROR saved = s_lastError;
    for (int i = 0; i < 80; ++i) {
        DVDP_STATUS st = OddTestUnitReady(handle);
        if ((unsigned)st != 0xC00000A3u && (unsigned)st != 0xC0000185u) {
            DVDP_TRACE("  [trace] drive ready after %d wait(s) (0x%08X)\n", i, (unsigned)st);
            // Timeout: not answering, don't write.
            if ((unsigned)st == 0xC000016Bu || (unsigned)st == 0xC00000B5u)
                return st;
            s_lastError = saved;
            return 0;
        }
        long long interval = -2500000;                // 250 ms, relative
        KeDelayExecutionThread(1 /*UserMode*/, 0, &interval);
    }
    DVDP_TRACE("  [trace] drive still not ready after 80 waits\n");
    return (DVDP_STATUS)0xC00000A3L;
}

// BB/30 + FF (unlock), then BB/30 + key, each after a ready wait. [recovery sub_920D7B80]
static DVDP_STATUS OddWriteKey(void* handle, const unsigned char key[DVDP_DVD_KEY_SIZE])
{
    s_step = "ready wait before unlock";
    DVDP_STATUS st = OddWaitReady(handle);
    if (DVDP_SUCCESS(st)) {
        s_step = "unlock (BB/30 + FF)";
        st = OddModeSelect(handle, ODD_PAGE_SELECT_SET_KEY, 0x30, kUnlockKey,
                           ODD_MODE_DATA_LENGTH_SET_KEY);
    }
    if (DVDP_SUCCESS(st)) {
        s_step = "ready wait before set key";
        st = OddWaitReady(handle);
    }
    if (DVDP_SUCCESS(st)) {
        s_step = "set key (BB/30)";
        st = OddModeSelect(handle, ODD_PAGE_SELECT_SET_KEY, 0x30, key,
                           ODD_MODE_DATA_LENGTH_SET_KEY);
    }
    s_step = 0;
    return st;
}

// A5/10 authenticate. [recovery sub_920D7DD8]
static DVDP_STATUS OddAuthenticateKey(void* handle, const unsigned char key[DVDP_DVD_KEY_SIZE])
{
    s_step = "ready wait before authenticate";
    DVDP_STATUS st = OddWaitReady(handle);
    if (DVDP_SUCCESS(st)) {
        s_step = "authenticate (A5/10)";
        st = OddModeSelect(handle, ODD_PAGE_SELECT_AUTHENTICATE, 0x10, key,
                           ODD_MODE_DATA_LENGTH_SHORT);
    }
    s_step = 0;
    return st;
}

//==============================================================================
// Drive-side public helpers
//==============================================================================

static int HitWriteAllowed(const DVD_DRIVE_INFO* di);
static int HitUseSectorWrite(const DVD_DRIVE_INFO* di);
static DVDP_STATUS HitPairByFlash(const DVD_DRIVE_INFO* di,
                                  const unsigned char key[DVDP_DVD_KEY_SIZE]);
static HITACHI_KEY_WRITE s_hitKeyWrite;

DVDP_STATUS Odd_SetDriveKeyMethod(const unsigned char key[DVDP_DVD_KEY_SIZE],
                                  DVDP_ODD_METHOD method)
{
    // Never write to a covered GDR3120L the firmware check didn't pass.
    memset(&s_hitKeyWrite, 0, sizeof(s_hitKeyWrite));
    DVD_DRIVE_INFO di;
    DVDP_STATUS st = Odd_DetectDrive(&di);
    if (!DVDP_SUCCESS(st))
        return st;
    if (!HitWriteAllowed(&di))
        return DVDP_STATUS_HITACHI_UNVERIFIED;

    // 0032-0059 custom firmware: JungleFlasher's sector write, never BB/30 (user). Key only, so
    // the method doesn't apply.
    if (HitUseSectorWrite(&di)) {
        s_hitKeyWrite.Used = 1;
        return HitPairByFlash(&di, key);
    }

    void* h = 0;
    st = OddOpen(&h);
    if (!DVDP_SUCCESS(st))
        return st;

    st = OddWriteKey(h, key);

    // NEW: also authenticate (the recovery's D4S path uses a separate constant here).
    if (DVDP_SUCCESS(st) && method == DVDP_ODD_NEW)
        st = OddAuthenticateKey(h, key);

    NtClose(h);
    return st;
}

DVDP_STATUS Odd_ReadDriveKey(unsigned char outKey[DVDP_DVD_KEY_SIZE])
{
    void* h = 0;
    DVDP_STATUS st = OddOpen(&h);
    if (!DVDP_SUCCESS(st))
        return st;

    st = OddReadKeyPage(h, outKey);                   // recovery sub_920D7EB8
    NtClose(h);
    return st;
}

DVDP_STATUS Odd_CheckDisc(int* outDiscPresent)
{
    *outDiscPresent = 0;
    void* h = 0;
    DVDP_STATUS st = OddOpen(&h);
    if (!DVDP_SUCCESS(st))
        return st;

    // ready or not ready (spinning up) = disc; 2/3A (0xC0000013) = none.
    DVDP_DRIVE_ERROR saved = s_lastError;
    st = OddTestUnitReady(h);
    NtClose(h);

    if (DVDP_SUCCESS(st) || (unsigned)st == 0xC00000A3u) {
        s_lastError = saved;
        *outDiscPresent = 1;
        return 0;
    }
    if ((unsigned)st == 0xC0000013u) {
        s_lastError = saved;
        return 0;
    }
    return st;                                        // couldn't tell: kept as the drive error
}

//==============================================================================
// Drive identification (INQUIRY)
//==============================================================================

// Kernel match records, vendor8 + product16 + rev4 [11775.3 xboxkrnld 4C6787B8 table
// @0x80044C28; complete set in 21256 xboxkrnlc 55EFF578]:
// - "HL-DT-ST" "DVD-ROM GDR3120L" 0046 0047 0058 0059 0061 0078 0079
// - "TSSTcorp" "DVD-ROM TS-H943A" ms25 ms28
// - "PBDS    " "VAD6038-64930C"   (BenQ; Lite-On is "PLDS")
// - "PLDS    " "DG-16D2S"         7485 8385 9345
// - "PLDS    " "DG-16D4S"         9504 (J504: 11775.3 recovery)
// - "SATA    " "DVD-ROM"          6243 (BenQ)
// - "HL-DT-ST" "DVD-ROM DL10N"
// DG-16D5S and the other revisions in IsKnownFirmware are user-supplied.
static DVD_DRIVE_FAMILY ClassifyDrive(const DVD_DRIVE_INFO* di)
{
    // Controller varies (can run D2S firmware): matched first, whatever the vendor.
    if (strstr(di->Product, "DG-16D5S")) return DVD_FAMILY_LITEON_D5S;
    if (strstr(di->Product, "DG-16D4S")) return DVD_FAMILY_LITEON_D4S;
    if (strstr(di->Product, "DL10N"))    return DVD_FAMILY_HITACHI_DL10N;

    // BenQ: "PBDS"/"VAD6038"; fw 6243 units report "SATA"/"DVD-ROM" (user-confirmed).
    if (!strncmp(di->Vendor, "PBDS", 4) || !strncmp(di->Vendor, "BENQ", 4) ||
        !strncmp(di->Vendor, "PHILIPS", 7) || strstr(di->Product, "VAD6038") ||
        (!strncmp(di->Vendor, "SATA", 4) &&
         (!strncmp(di->Revision, "6243", 4) || strstr(di->Product, "DVD-ROM"))))
        return DVD_FAMILY_BENQ;
    // Lite-On: "PLDS" (older "LITE-ON").
    if (!strncmp(di->Vendor, "PLDS", 4) || !strncmp(di->Vendor, "LITE-ON", 7)) {
        if (strstr(di->Product, "DG-16D2S") ||
            !strncmp(di->Revision, "7485", 4) || !strncmp(di->Revision, "8385", 4) ||
            !strncmp(di->Revision, "9345", 4))
            return DVD_FAMILY_LITEON_D2S;
        return DVD_FAMILY_LITEON_D2S;        // any other Lite-On: D2S
    }
    if (!strncmp(di->Vendor, "TSSTcorp", 8) || strstr(di->Product, "TS-H943"))
        return DVD_FAMILY_SAMSUNG;
    if (!strncmp(di->Vendor, "HL-DT-ST", 8) || strstr(di->Product, "GDR3120L") ||
        strstr(di->Product, "GDR-3120L"))
        return DVD_FAMILY_HITACHI;
    return DVD_FAMILY_UNKNOWN;
}

// Known-good revisions: the kernels' tables plus user-supplied ones.
static int IsKnownFirmware(DVD_DRIVE_FAMILY fam, const char* rev, const char* product)
{
    const char* const* list = 0;
    static const char* hitachi[] = {"0027","0032","0036","0037","0040","0046","0047","0058",
                                    "0059","0061","0078","0079",0};
    static const char* samsung[] = {"ms25","ms28",0};
    static const char* d2s[]     = {"7485","8385","9345","0251",0};
    static const char* d4s[]     = {"9504","0225","0272","0401","1071","J504",0};
    static const char* d5s[]     = {"1175","1532",0};
    static const char* dl10n[]   = {"0500","0502",0};
    static const char* benq[]    = {"6243","6493","0442","0443",0};  // any VAD6038 too
    switch (fam) {
        case DVD_FAMILY_HITACHI:    list = hitachi; break;
        case DVD_FAMILY_SAMSUNG:    list = samsung; break;
        case DVD_FAMILY_LITEON_D2S: list = d2s;     break;
        case DVD_FAMILY_LITEON_D4S: list = d4s;     break;
        case DVD_FAMILY_LITEON_D5S: list = d5s;     break;
        case DVD_FAMILY_HITACHI_DL10N: list = dl10n; break;
        case DVD_FAMILY_BENQ:
            if (strstr(product, "VAD6038")) return 1;
            list = benq; break;
        default: return 0;
    }
    for (int i = 0; list[i]; ++i)
        if (!strncmp(rev, list[i], 4)) return 1;
    return 0;
}

DVDP_STATUS Odd_DetectDrive(DVD_DRIVE_INFO* outInfo)
{
    memset(outInfo, 0, sizeof(*outInfo));

    void* h = 0;
    DVDP_STATUS st = OddOpen(&h);
    if (!DVDP_SUCCESS(st))
        return st;

    // 12 00 00 00 24 C0 [kernel SataCdRomInitialize, recovery sub_920D7CA8]
    __declspec(align(4)) unsigned char resp[36];
    memset(resp, 0, sizeof(resp));

    ODD_SCSI_REQUEST req;
    OddInitRequest(&req, 1, resp, sizeof(resp));
    req.Cdb[0] = SCSI_INQUIRY;
    req.Cdb[4] = sizeof(resp);
    req.Cdb[5] = 0xC0;

    st = OddIoctl(h, &req);
    NtClose(h);
    if (!DVDP_SUCCESS(st))
        return st;

    memcpy(outInfo->Vendor,   resp + 8,  8);  outInfo->Vendor[8]   = 0;
    memcpy(outInfo->Product,  resp + 16, 16); outInfo->Product[16] = 0;
    memcpy(outInfo->Revision, resp + 32, 4);  outInfo->Revision[4] = 0;
    memcpy(outInfo->Inquiry28, resp + 8, 28); outInfo->Inquiry28[28] = 0;

    outInfo->Family = ClassifyDrive(outInfo);
    outInfo->AskMethod = (outInfo->Family == DVD_FAMILY_LITEON_D4S ||
                          outInfo->Family == DVD_FAMILY_LITEON_D5S ||
                          outInfo->Family == DVD_FAMILY_HITACHI_DL10N);
    outInfo->KnownFirmware = IsKnownFirmware(outInfo->Family, outInfo->Revision,
                                             outInfo->Product);
    return st;
}

//==============================================================================
// Hitachi GDR3120L firmware check (HITACHI.md, "Detecting custom firmware")
// - The key write erases flash 0x4000-0x5FFF; 0032-0059 stealth CFW keeps code at 0x5000 and
//   hides it from ordinary reads.
// - So read as JungleFlasher 0.1.96's "Ram Upload" does (Form1.method_396): upload a routine,
//   run it per 1 KB chunk; it reads the 0x91000000 window, which the stealth doesn't hook.
//==============================================================================

#define HIT_CHUNK        0x400
#define HIT_READ_LO      0x5000     // the check doesn't read 0x0000-0x4FFF (boot, key sector)
#define HIT_READ_HI      0x3E800
#define HIT_CK_LO        0x6000     // checksummed range (sum 0 on stock)
#define HIT_CK_WORD      0x3E7FC    // 0 = check disabled (modified firmware)
#define HIT_FLASH_WINDOW 0x91000000UL
#define HIT_RAM_UPLOAD   0x80000000UL
#define HIT_FLAGS_ADDR   0x0590     // RAM read back after the check (32 bytes)

typedef struct _HIT_GROUP {
    const char*          Revs[2];
    const char*          Name;         // JungleFlasher's label
    const unsigned char* Read;         // 384-byte read routine
    const unsigned char* Unlock;       // 12-byte unlock routine, or 0
    unsigned short       ExecFlag;     // RAM byte, execute-mode bit 0x08; 0 = no RAM read
    unsigned short       UnlockFlag;   // RAM byte, unlock bit 0x10, or 0
    int                  KeyWriteRisk; // 1: stealth CFW exists: BB/30 on stock only, CFW gets the
                                       //    sector write
    const char*          DiscRev;      // revision needing the 79 Unlock CD, or 0
    unsigned short       CmdPhase;     // RAM cmd_phase: the sector-write stub sets it to 4 to end
                                       // its command (+64 in the stub)
} HIT_GROUP;

// - ExecFlag: the MODE SELECT upload handler's bclr 0x08 [orig32 @0x90026C7D, orig40 @0x90026F99,
//   orig36 @0x90026AB7, orig46 @0x90026FE5, orig47 @0x90026FF4, orig58 @0x90027256,
//   orig59 @0x90027265].
// - UnlockFlag: only 0047/0059 test it [orig47 @0x90026FCC, @0x9002A5A1; orig59 @0x9002723D,
//   @0x9002A812], hence JungleFlasher's unlock for them.
// - 0078/0079 (JungleFlasher's "79 / 78"):
//   - E7 'HIT' 01/02/03/CC are error stubs: no RAM read/poke [orig79-4b00 @0x9002573E].
//   - 0079's 3B 06 needs 0x5BD bit 0x10, set only by disc code (79 Unlock CD)
//     [vendor_upload_start_r79 @0x90029FE0].
//   - Key write safe on every build: result only reported. Left in execute mode.
// - HIT_78_79_CHECK 0: 0078/0079 unchecked (known-good). On since 2026-12-11 (user).
// - CmdPhase: JungleFlasher's +64 byte per group, high byte 0x06 [method_404: 32 -> D5,
//   36 -> D1, 47 -> D9, 59 -> DD, 79 -> F1]; cmd_phase in ixtreme-hitachi src/memory.inc.
//   0078/0079 never get the sector write (BB/30 is safe there).
#define HIT_78_79_CHECK 1

static const HIT_GROUP kHitGroups[] = {
    { {"0032", "0040"}, "0032/0040", kHitRead32, 0,            0x059A, 0,      1, 0,      0x06D5 },
    { {"0036", 0      }, "0036",      kHitRead36, 0,            0x0596, 0,      1, 0,      0x06D1 },
    { {"0046", "0047"}, "0046/0047", kHitRead47, kHitUnlock47, 0x059E, 0x05A5, 1, 0,      0x06D9 },
    { {"0058", "0059"}, "0058/0059", kHitRead59, kHitUnlock59, 0x05A2, 0x05A9, 1, 0,      0x06DD },
#if HIT_78_79_CHECK
    { {"0078", "0079"}, "0078/0079", kHitRead79, 0,            0,      0,      0, "0079", 0x06F1 },
#endif
};

static HITACHI_PROGRESS_FN s_hitProgress;

void Odd_SetHitachiProgress(HITACHI_PROGRESS_FN fn)
{
    s_hitProgress = fn;
}

static void HitProgress(HITACHI_STEP step)
{
    if (s_hitProgress)
        s_hitProgress(step);
}

// Last check this session: gates pairing (HitWriteAllowed).
static int  s_hitChecked;
static int  s_hitVerified;      // PairAllowed
static int  s_hitFlashKey;      // FlashKeyWrite: pair with JungleFlasher's sector write
static char s_hitRevision[5];
static int  s_hitOrigValid;     // s_hitOrig holds the first pairing read since the check

// Chunks are read straight into this.
static __declspec(align(128)) unsigned char s_hitFlash[0x40000];

static const HIT_GROUP* HitFindGroup(const DVD_DRIVE_INFO* di)
{
    if (di->Family != DVD_FAMILY_HITACHI || !strstr(di->Product, "GDR3120L"))
        return 0;
    for (int i = 0; i < (int)(sizeof(kHitGroups) / sizeof(kHitGroups[0])); ++i)
        for (int j = 0; j < 2; ++j)
            if (kHitGroups[i].Revs[j] && !strncmp(di->Revision, kHitGroups[i].Revs[j], 4))
                return &kHitGroups[i];
    return 0;
}

int Odd_HitachiCheckApplies(const DVD_DRIVE_INFO* di)
{
    return HitFindGroup(di) != 0;
}

int Odd_HitachiCheckNeedsDisc(const DVD_DRIVE_INFO* di)
{
    const HIT_GROUP* g = HitFindGroup(di);
    return g && g->DiscRev && !strncmp(di->Revision, g->DiscRev, 4);
}

static void HitSleep(long milliseconds)
{
    long long interval = -(long long)milliseconds * 10000;    // relative, 100 ns units
    KeDelayExecutionThread(1 /*UserMode*/, 0, &interval);
}

static void PutBE32(unsigned char* p, unsigned long v)
{
    p[0] = (unsigned char)(v >> 24); p[1] = (unsigned char)(v >> 16);
    p[2] = (unsigned char)(v >> 8);  p[3] = (unsigned char)v;
}

static void PutLE32(unsigned char* p, unsigned long v)
{
    p[0] = (unsigned char)v;         p[1] = (unsigned char)(v >> 8);
    p[2] = (unsigned char)(v >> 16); p[3] = (unsigned char)(v >> 24);
}

static unsigned long GetLE32(const unsigned char* p)
{
    return (unsigned long)p[0] | ((unsigned long)p[1] << 8) | ((unsigned long)p[2] << 16) |
           ((unsigned long)p[3] << 24);
}

// E7 'HIT' <sub>: Hitachi vendor commands.
static void HitInitCdb(ODD_SCSI_REQUEST* req, unsigned char sub)
{
    req->Cdb[0] = 0xE7; req->Cdb[1] = 'H'; req->Cdb[2] = 'I'; req->Cdb[3] = 'T';
    req->Cdb[4] = sub;
}

// As JungleFlasher: ignore a check condition, fail only on a transport error.
static DVDP_STATUS HitIoctlIgnoreSense(void* h, ODD_SCSI_REQUEST* req)
{
    DVDP_DRIVE_ERROR saved = s_lastError;
    int rejected;
    DVDP_STATUS st = OddIoctlEx(h, req, &rejected);
    if (!DVDP_SUCCESS(st) && rejected) {
        DVDP_TRACE("  [trace]   check condition ignored, as JungleFlasher does\n");
        s_lastError = saved;
        st = 0;
    }
    return st;
}

// E7 'HIT' 30 90 90 D0 01: Mode B (enable all commands).
// - JungleFlasher's "Send Mode-B"; kernel SataCdRomHLDSEnableAllCommands [21256].
// - On until power-off: cleared only in power-on init [orig47 @0x90006662].
static DVDP_STATUS HitModeB(void* h)
{
    ODD_SCSI_REQUEST req;
    OddInitRequest(&req, 0, 0, 0);
    HitInitCdb(&req, 0x30);
    req.Cdb[5] = 0x90; req.Cdb[6] = 0x90; req.Cdb[7] = 0xD0; req.Cdb[8] = 0x01;
    return OddIoctl(h, &req);
}

// 55 10, 8-byte header 00 06 00..: enable execute, once, answer ignored. [JungleFlasher method_389]
static DVDP_STATUS HitEnableExecuteOnce(void* h)
{
    __declspec(align(4)) unsigned char header[8] = { 0x00, 0x06, 0, 0, 0, 0, 0, 0 };
    ODD_SCSI_REQUEST req;
    OddInitRequest(&req, 0, header, sizeof(header));
    req.Cdb[0] = SCSI_MODE_SELECT10;
    req.Cdb[1] = 0x10;
    req.Cdb[8] = sizeof(header);
    return HitIoctlIgnoreSense(h, &req);
}

// Up to 3 tries on a transport error. [JungleFlasher method_383]
static DVDP_STATUS HitEnableExecute(void* h)
{
    DVDP_STATUS st = 0;
    for (int i = 0; i < 3; ++i) {
        st = HitEnableExecuteOnce(h);
        if (DVDP_SUCCESS(st))
            break;
    }
    return st;
}

// 0046-0059 unlock [JungleFlasher method_383]:
// - poke the routine to 0x80000000 byte by byte (E7 'HIT' CC <byte> 00 00 <addr>);
// - enable execute; run it: 55 10 00 'H' 'L' 00 01 .. 01, no data.
static DVDP_STATUS HitUnlock(void* h, const unsigned char code[12])
{
    DVDP_STATUS st = 0;
    for (int i = 0; i < 12 && DVDP_SUCCESS(st); ++i) {
        ODD_SCSI_REQUEST req;
        OddInitRequest(&req, 0, 0, 0);
        HitInitCdb(&req, 0xCC);
        req.Cdb[5] = code[i];
        PutBE32(&req.Cdb[8], HIT_RAM_UPLOAD + i);
        st = HitIoctlIgnoreSense(h, &req);
    }
    if (DVDP_SUCCESS(st))
        st = HitEnableExecute(h);
    if (DVDP_SUCCESS(st)) {
        ODD_SCSI_REQUEST req;
        OddInitRequest(&req, 0, 0, 0);
        req.Cdb[0] = SCSI_MODE_SELECT10;
        req.Cdb[1] = 0x10;
        req.Cdb[3] = 'H'; req.Cdb[4] = 'L';
        req.Cdb[6] = 0x01;
        req.Cdb[11] = 0x01;
        st = HitIoctlIgnoreSense(h, &req);
    }
    return st;
}

// E7 'HIT' 3B 06 .. <len16>: upload code to 0x80000000. [JungleFlasher method_396]
// - Last 2 bytes: LE 0x10000 - byte sum of the rest.
// - Must answer good: never run after a failed upload.
static DVDP_STATUS HitUpload(void* h, unsigned char* code, unsigned long length)
{
    unsigned long sum = 0;
    for (unsigned long i = 0; i < length - 2; ++i)
        sum += code[i];
    sum = (0x10000 - (sum & 0xFFFF)) & 0xFFFF;
    code[length - 2] = (unsigned char)sum;
    code[length - 1] = (unsigned char)(sum >> 8);

    ODD_SCSI_REQUEST req;
    OddInitRequest(&req, 0, code, length);
    HitInitCdb(&req, 0x3B);
    req.Cdb[5]  = 0x06;
    req.Cdb[10] = (unsigned char)(length >> 8);
    req.Cdb[11] = (unsigned char)length;
    return OddIoctl(h, &req);
}

// E7 'HIT' 3B 07 .. 01: run the upload; returns one chunk. [JungleFlasher method_396;
// kernel SataCdRomHLDSJumpToRam, 21256]
static DVDP_STATUS HitExecute(void* h, void* buffer, unsigned long length)
{
    ODD_SCSI_REQUEST req;
    OddInitRequest(&req, 1, buffer, length);
    HitInitCdb(&req, 0x3B);
    req.Cdb[5]  = 0x07;
    req.Cdb[11] = 0x01;
    return OddIoctl(h, &req);
}

// Bare 55, no data: disable execute, up to 2 tries. [JungleFlasher method_399]
// - 0032-0059 only: the upload handler clears execute mode (not 'HL'); errors either way.
// - Never on 0078/0079: execute mode stays on, and a stale page code at 0x65C gets applied
//   [orig79-4b00 @0x90025D05].
static DVDP_STATUS HitDisableExecute(void* h)
{
    ODD_SCSI_REQUEST req;
    OddInitRequest(&req, 0, 0, 0);
    req.Cdb[0] = SCSI_MODE_SELECT10;
    DVDP_STATUS st = 0;
    for (int i = 0; i < 2; ++i) {
        st = HitIoctlIgnoreSense(h, &req);
        if (DVDP_SUCCESS(st))
            break;
    }
    return st;
}

// E7 'HIT' 01 00 <addr> <len16>: read drive RAM (0032-0059). [kernel SataCdRomSendE7ReadWrite,
// 21256; JungleFlasher "Classic Ram Peek", method_395]
static DVDP_STATUS HitReadRam(void* h, unsigned long address, void* buffer, unsigned short length)
{
    ODD_SCSI_REQUEST req;
    OddInitRequest(&req, 1, buffer, length);
    HitInitCdb(&req, 0x01);
    PutBE32(&req.Cdb[6], address);
    req.Cdb[10] = (unsigned char)(length >> 8);
    req.Cdb[11] = (unsigned char)length;
    return OddIoctl(h, &req);
}

// --- 0079: JungleFlasher's "79 Unlock" audio CD ----------------------------------

#define HIT_CD_SECTOR        2352
#define HIT_CD_CHECK_SECTORS 4

static __declspec(align(128)) unsigned char s_hitCd[HIT_CD_SECTOR * HIT_CD_CHECK_SECTORS];
static int s_hitCdOrder;     // HITACHI_CD_ORDER_*, 0 = not found

// nop (0xCB) + the unlock routine, as read or 16-bit swapped (a good burn reads unswapped).
static int HitHasUnlockCode(const unsigned char* p, unsigned long length, int swapped)
{
    unsigned char want[1 + sizeof(kHitUnlock79)];
    want[0] = 0xCB;
    memcpy(want + 1, kHitUnlock79, sizeof(kHitUnlock79));
    for (unsigned long i = 0; i + sizeof(want) <= length; ++i) {
        unsigned long k = 0;
        while (k < sizeof(want) && p[swapped ? ((i + k) ^ 1) : (i + k)] == want[k])
            ++k;
        if (k == sizeof(want))
            return 1;
    }
    return 0;
}

// Is it the 79 Unlock CD? The tool's own step (JungleFlasher plays any disc), so no other CD's
// audio is ever run as code.
// - Every track audio: READ TOC 43, MSF [kernel SataCdRomStartReadTOC, 21256 @0x800C69B0].
// - First 4 sectors hold the routine: READ CD BE, CD-DA, F0 [SataCdRomStartRawRead @0x800C6D58].
//   It repeats all through the audio, so the read offset doesn't matter.
static DVDP_STATUS HitCheckUnlockDisc(void* h, int* outKind)
{
    *outKind = HITACHI_DISC_NOT_AUDIO;
    s_hitCdOrder = 0;
    __declspec(align(4)) unsigned char toc[4 + 8 * 100];     // kernel's limit
    memset(toc, 0, sizeof(toc));
    ODD_SCSI_REQUEST req;
    OddInitRequest(&req, 1, toc, sizeof(toc));
    req.Cdb[0] = 0x43;
    req.Cdb[1] = 0x02;                                 // MSF
    req.Cdb[7] = (unsigned char)(sizeof(toc) >> 8);
    req.Cdb[8] = (unsigned char)sizeof(toc);
    DVDP_DRIVE_ERROR saved = s_lastError;
    int rejected;
    DVDP_STATUS st = OddIoctlEx(h, &req, &rejected);
    if (st == DVDP_STATUS_DATA_OVERRUN) {
        // Always: the TOC is shorter than asked. Success, as for the kernel
        // [SataCdRomFinishGenericWithOverrun, 21256 @0x800C6998].
        s_lastError = saved;
        st = 0;
    }
    if (!DVDP_SUCCESS(st)) {
        if (!rejected)
            return st;
        s_lastError = saved;                           // no TOC: not a CD
        return 0;
    }
    unsigned long length = (((unsigned long)toc[0] << 8) | toc[1]) + 2;
    if (length > sizeof(toc))
        length = sizeof(toc);
    int tracks = 0;
    for (unsigned long o = 4; o + 8 <= length; o += 8) {
        if (toc[o + 2] == 0xAA)
            continue;                                  // lead-out
        if (toc[o + 1] & 0x04)
            return 0;                                  // a data track
        ++tracks;
    }
    DVDP_TRACE("  [trace] TOC: %d audio track(s)\n", tracks);
    if (tracks == 0)
        return 0;
    *outKind = HITACHI_DISC_OTHER_AUDIO;

    memset(s_hitCd, 0, sizeof(s_hitCd));
    OddInitRequest(&req, 1, s_hitCd, sizeof(s_hitCd));
    req.Cdb[0] = 0xBE;
    req.Cdb[1] = 0x04;                                 // expected sector type: CD-DA
    req.Cdb[8] = HIT_CD_CHECK_SECTORS;                 // from LBA 0
    req.Cdb[9] = 0xF0;                                 // 2352 bytes per sector
    st = OddIoctl(h, &req);
    if (!DVDP_SUCCESS(st))
        return st;
    if (HitHasUnlockCode(s_hitCd, sizeof(s_hitCd), 0))
        s_hitCdOrder = HITACHI_CD_ORDER_DISC;
    else if (HitHasUnlockCode(s_hitCd, sizeof(s_hitCd), 1))
        s_hitCdOrder = HITACHI_CD_ORDER_SWAPPED;
    if (s_hitCdOrder)
        *outKind = HITACHI_DISC_79_UNLOCK;
    DVDP_TRACE("  [trace] 79 Unlock code on the disc: %s\n",
               s_hitCdOrder == HITACHI_CD_ORDER_DISC ? "found" :
               s_hitCdOrder ? "found byte-swapped" : "not found");
    return 0;
}

DVDP_STATUS Odd_CheckHitachiUnlockDisc(int* outKind)
{
    *outKind = HITACHI_DISC_NOT_AUDIO;
    void* h = 0;
    DVDP_STATUS st = OddOpen(&h);
    if (!DVDP_SUCCESS(st))
        return st;
    st = OddWaitReady(h);
    if (DVDP_SUCCESS(st))
        st = HitCheckUnlockDisc(h, outKind);
    NtClose(h);
    return st;
}

// Close and reopen; *h = 0 if the open fails.
static DVDP_STATUS HitReopen(void** h)
{
    if (*h)
        NtClose(*h);
    *h = 0;
    DVDP_STATUS st = OddOpen(h);
    if (!DVDP_SUCCESS(st))
        *h = 0;
    return st;
}

// send(*h); on a dismount, reopen and resend (2 retries). New handles stay good until the tray moves.
static DVDP_STATUS HitSendReopening(void** h, DVDP_STATUS (*send)(void*))
{
    DVDP_DRIVE_ERROR saved = s_lastError;
    DVDP_STATUS st = send(*h);
    for (int i = 0; i < 2 && st == DVDP_STATUS_VOLUME_DISMOUNTED; ++i) {
        DVDP_TRACE("  [trace] volume dismounted under the handle: opening the drive again\n");
        s_lastError = saved;
        st = HitReopen(h);
        if (DVDP_SUCCESS(st))
            st = send(*h);
    }
    return st;
}

// --- 0078/0079: execute mode ------------------------------------------------------
// - Left on, as JungleFlasher and the kernel's XGD3 patch leave it; the key write works in it
//   (run 11).
// - Ways out, not used (HITACHI_79_UNLOCK.md): a wrong-checksum 3B 06 (no answer on hardware,
//   runs 9-10), the vendor reset E7 0E 'HL'.

// --- 0079: JungleFlasher's 79 Unlock -------------------------------------------------
// JungleFlasher's steps only (user); worked in runs 10-11. Alternatives from runs 4-9 removed.

// E7 'HIT' 3B 07 .. 01, no data: run 0x80000000. [JungleFlasher method_389]
static DVDP_STATUS HitRunBuffer(void* h)
{
    ODD_SCSI_REQUEST req;
    OddInitRequest(&req, 0, 0, 0);
    HitInitCdb(&req, 0x3B);
    req.Cdb[5]  = 0x07;
    req.Cdb[11] = 0x01;
    return OddIoctl(h, &req);
}

// Play time before the pause: JungleFlasher's "Delay79" default, ~37 sectors at 1x.
// - 0x80000000 = slot 0 of the CD ring [orig79 rd_stop_and_flush @0x9001E2C9].
// - The audio is nops/zeros with the routine every 544 bytes: runs into a copy from anywhere.
#define HIT_79_PLAY_MS      500

// Eject (1B, LoEj), wait 2 s, reopen.
// - The tray opening dismounts the volume: old handles fail with VOLUME_DISMOUNTED
//   [21256 RawxPassIrpDownToTargetDevice, OdfxFsdDeviceControl].
// - The CD must be out before 3B 07: paused but in, the drive hung after it (run 6).
static DVDP_STATUS HitEjectAndReopen(void** h, const char** failedStep)
{
    ODD_SCSI_REQUEST req;
    OddInitRequest(&req, 0, 0, 0);
    req.Cdb[0] = 0x1B;
    req.Cdb[4] = 0x02;                                 // LoEj, no Start: eject
    DVDP_STATUS st = OddIoctl(*h, &req);
    if (!DVDP_SUCCESS(st)) {
        *failedStep = "eject the 79 Unlock CD (1B)";
        return st;
    }
    HitProgress(HITACHI_STEP_CD_EJECTED);
    HitSleep(2000);
    st = HitReopen(h);
    if (!DVDP_SUCCESS(st))
        *failedStep = "open the drive again after the eject";
    return st;
}

// PLAY AUDIO(12) from LBA 0, 0x12B sectors, then pause (4B): fills 0x80000000 with the audio.
// [JungleFlasher method_389]
static DVDP_STATUS HitFillByPlay(void* h, const char** failedStep)
{
    ODD_SCSI_REQUEST req;
    OddInitRequest(&req, 0, 0, 0);
    req.Cdb[0] = 0xA5;
    req.Cdb[8] = 0x01;
    req.Cdb[9] = 0x2B;
    DVDP_STATUS st = OddIoctl(h, &req);
    if (!DVDP_SUCCESS(st)) {
        *failedStep = "play the 79 Unlock CD (A5)";
        return st;
    }
    HitSleep(HIT_79_PLAY_MS);
    OddInitRequest(&req, 0, 0, 0);
    req.Cdb[0] = 0x4B;                                 // resume bit clear: pause
    st = OddIoctl(h, &req);
    if (!DVDP_SUCCESS(st))
        *failedStep = "pause the 79 Unlock CD (4B)";
    return st;
}

// JungleFlasher's 79 Unlock: play/pause, eject, 55 10 (answer ignored), 3B 07.
// - 55 10 turns execute mode on only if 0x65C holds 00/40 [mode_select_commit orig79-4b00
//   @0x90026417]; it does after the eject.
// - 3B 07 needs execute mode (else 5/24/00, nothing runs) [@0x9002A1E1]. The CD's code sets
//   0x5BD bit 0x10 (the unlock flag) and ends the command.
// - Good status only once the code ends the command; anything else times out. It doesn't prove
//   the flag: the read's uploads do (0079's 3B 06 needs it).
// - Stops at the first rejected command (except 55 10). 55 10 and 3B 07 reopen on a dismount.
// - *execMaybeOn: set once 55 10 is sent; cleared if 3B 07 gets 5/24/00 [@0x9002A1F9].
static DVDP_STATUS HitDiscUnlock(void** h, const char** failedStep, int* execMaybeOn)
{
    DVDP_STATUS st = HitFillByPlay(*h, failedStep);
    if (!DVDP_SUCCESS(st))
        return st;
    st = HitEjectAndReopen(h, failedStep);
    if (!DVDP_SUCCESS(st))
        return st;
    *execMaybeOn = 1;
    st = HitSendReopening(h, HitEnableExecuteOnce);
    if (!DVDP_SUCCESS(st)) {
        *failedStep = "enable execute (55 10)";        // transport error (sense is ignored)
        return st;
    }
    st = HitSendReopening(h, HitRunBuffer);
    if (!DVDP_SUCCESS(st)) {
        *failedStep = "run the 79 Unlock code (E7 3B 07)";
        if (s_lastError.HasSense && s_lastError.SenseKey == 5 && s_lastError.Asc == 0x24)
            *execMaybeOn = 0;
    }
    return st;
}

// STOP (1B, no LoEj/Start), then 7 s if good. [JungleFlasher method_380, start of its Read]
// - 0078/0079 only: 0032-0059 keep the sequence tested on 0047 (user).
// - Answer ignored except a timeout (on 0079: the drive hung after the unlock, as in run 6).
static DVDP_STATUS HitSendStop(void* h)
{
    ODD_SCSI_REQUEST req;
    OddInitRequest(&req, 0, 0, 0);
    req.Cdb[0] = 0x1B;
    return OddIoctl(h, &req);
}

static DVDP_STATUS HitStopDisc(void** h)
{
    DVDP_DRIVE_ERROR saved = s_lastError;
    DVDP_STATUS st = HitSendReopening(h, HitSendStop);
    DVDP_TRACE("  [trace] stop (1B) = 0x%08X\n", (unsigned)st);
    if (DVDP_SUCCESS(st)) {
        HitSleep(7000);
        return 0;
    }
    if ((unsigned)st == 0xC000016Bu)
        return st;
    s_lastError = saved;
    return 0;
}

// Chunk still all fill (0x30): nothing came back (e.g. 0079 without the flag takes no upload
// [@0x9002A00B]). Erased flash reads 0x74, never 0x30.
static int HitAllFill(const unsigned char* p, unsigned long length)
{
    for (unsigned long i = 0; i < length; ++i)
        if (p[i] != 0x30)
            return 0;
    return 1;
}

// Read [lo, hi) into dest + offset, one upload + run per 1 KB chunk. [JungleFlasher method_396]
// - Check: 0x5000-0x3E7FF. Custom-firmware key write: 0x00000-0x3FFFF, and 0x3F000-0x3FFFF.
// - First upload: whole routine; then only its first 20 bytes (the parameters), as JungleFlasher.
//   Each call starts with the whole routine (a sector write replaces it at 0x80000000).
// - Stops at the first rejected upload or run (JungleFlasher doesn't).
// - s_hitChunksRead > 0 on 0079 proves the unlock flag.
// - The unlock log keeps the first chunk's two commands.
static int s_hitChunksRead;

static DVDP_STATUS HitReadRange(void* h, const HIT_GROUP* g, unsigned char* dest,
                                unsigned long lo, unsigned long hi, const char** failedStep)
{
    static __declspec(align(4)) unsigned char code[384];
    memcpy(code, g->Read, sizeof(code));
    PutLE32(code + 2, HIT_CHUNK);

    const int total = (int)((hi - lo) / HIT_CHUNK);
    unsigned long sendLength = sizeof(code);
    unsigned long offset = lo;
    DVDP_STATUS st = 0;
    int logged = s_logOn;
    s_hitChunksRead = 0;
    s_quietTrace = 1;
    for (int n = 0; n < total; ++n) {
        if (n == 1)
            s_logOn = 0;
        offset = lo + (unsigned long)n * HIT_CHUNK;
        PutLE32(code + 11, HIT_FLASH_WINDOW + offset);
        st = HitUpload(h, code, sendLength);
        if (!DVDP_SUCCESS(st)) { *failedStep = "upload read routine (E7 3B 06)"; break; }
        memset(dest + offset, 0x30, HIT_CHUNK);         // JungleFlasher's fill
        st = HitExecute(h, dest + offset, HIT_CHUNK);
        if (!DVDP_SUCCESS(st)) { *failedStep = "run read routine (E7 3B 07)"; break; }
        if (HitAllFill(dest + offset, HIT_CHUNK)) {
            st = (DVDP_STATUS)0xC0000185L;                // STATUS_IO_DEVICE_ERROR
            *failedStep = "read routine returned no data";
            break;
        }
        ++s_hitChunksRead;
        sendLength = 20;
    }
    s_quietTrace = 0;
    s_logOn = logged;
    if (!DVDP_SUCCESS(st))
        DVDP_TRACE("  [trace] flash read stopped at offset 0x%05lX\n", offset);
    return st;
}

// STOCK = code matches JungleFlasher's stock SHA-1, 0x5000-0x5FFF erased, checksum word set and
// summing to 0. The checksum alone isn't enough (CFW can set it).
static void HitClassify(const DVD_DRIVE_INFO* di, HITACHI_FW_CHECK* out)
{
    const unsigned char* f = s_hitFlash;
    unsigned char sha[20];
    XeCryptSha(f + HIT_CK_LO, HIT_CK_WORD - HIT_CK_LO, 0, 0, 0, 0, sha, sizeof(sha));
    out->StockCode = -1;                                 // no hash for this revision
    for (int i = 0; i < (int)(sizeof(kHitStockSha1) / sizeof(kHitStockSha1[0])); ++i) {
        if (strncmp(di->Revision, kHitStockSha1[i].Revision, 4))
            continue;
        if (!memcmp(sha, kHitStockSha1[i].Sha1, sizeof(sha))) {
            out->StockCode = 1;                          // several builds per revision
            break;
        }
        out->StockCode = 0;
    }

    out->ChecksumWord = GetLE32(f + HIT_CK_WORD);
    unsigned long sum = 0;
    for (unsigned long o = HIT_CK_LO; o < HIT_READ_HI; o += 4)
        sum += GetLE32(f + o);
    out->ChecksumSum = sum;

    // Erased = 0x74 (0xFF in JungleFlasher's images). Stock keeps nothing here.
    out->ParamErased = 1;
    for (unsigned long o = HIT_READ_LO; o < HIT_CK_LO; ++o)
        if (f[o] != 0x74 && f[o] != 0xFF)
            out->ParamErased = 0;

    if (out->StockCode != 1 || !out->ParamErased)
        out->Result = HITACHI_FW_CUSTOM;
    else if (out->ChecksumWord == 0 || out->ChecksumSum != 0)
        out->Result = HITACHI_FW_BAD_CHECKSUM;
    else
        out->Result = HITACHI_FW_STOCK;
}

// JungleFlasher's revision fingerprint: 0 - the u32 LE sum of 0xB000-0x1AFF8 [method_374]. It
// won't write unless the dump gives its revision's value [method_367, "Drive rev undetermined,
// Aborting!"]. 1 match, 0 no match, -1 no value for the revision.
static int HitFingerprintMatches(const char* revision, const unsigned char* image)
{
    unsigned long sum = 0;
    for (unsigned long o = 0xB000; o < 0x1AFFC; o += 4)
        sum += GetLE32(image + o);
    unsigned long value = 0UL - sum;
    for (int i = 0; i < (int)(sizeof(kHitFingerprint) / sizeof(kHitFingerprint[0])); ++i)
        if (!strncmp(revision, kHitFingerprint[i].Revision, 4))
            return value == kHitFingerprint[i].Value;
    return -1;
}

DVDP_STATUS Odd_CheckHitachiFirmware(const DVD_DRIVE_INFO* di, HITACHI_FW_CHECK* out)
{
    memset(out, 0, sizeof(*out));
    s_logCount = 0;
    out->Result      = HITACHI_FW_READ_FAILED;
    out->UnlockBit   = -1;
    out->ExecuteMode = -1;
    out->Fingerprint = -1;
    s_hitChecked  = 1;
    s_hitVerified = 0;
    s_hitFlashKey = 0;
    s_hitOrigValid = 0;
    memcpy(s_hitRevision, di->Revision, sizeof(s_hitRevision));

    const HIT_GROUP* g = HitFindGroup(di);
    if (!g) {
        out->FailedStep = "revision not covered";
        out->Status = (DVDP_STATUS)0xC00000BBL;           // STATUS_NOT_SUPPORTED
        return out->Status;
    }
    out->Group = g->Name;
    out->KeyWriteRisk = g->KeyWriteRisk;
    int needsDisc = Odd_HitachiCheckNeedsDisc(di);
    DVDP_TRACE("  [trace] Hitachi check: rev %s, group %s\n", di->Revision, g->Name);

    void* h = 0;
    DVDP_STATUS st = OddOpen(&h);
    if (!DVDP_SUCCESS(st)) {
        out->FailedStep = "open drive";
        out->Status = st;
        out->PairAllowed = !g->KeyWriteRisk;              // nothing sent
        s_hitVerified = out->PairAllowed;
        return st;
    }

    const char* failed = 0;
    st = OddWaitReady(h);
    if (!DVDP_SUCCESS(st))
        failed = "wait for drive ready";
    if (!failed && needsDisc) {
        int kind;
        st = HitCheckUnlockDisc(h, &kind);
        out->CdOrder = s_hitCdOrder;
        if (!DVDP_SUCCESS(st)) {
            failed = "read the disc (43/BE)";
        } else if (kind != HITACHI_DISC_79_UNLOCK) {
            failed = "look for the 79 Unlock CD";
            st = (DVDP_STATUS)0xC0000014L;                // STATUS_UNRECOGNIZED_MEDIA
        }
    }
    s_logOn = needsDisc;                    // Mode B .. first read chunk
    if (!failed) {
        st = HitModeB(h);
        if (!DVDP_SUCCESS(st))
            failed = "enable all commands (E7 30)";
    }
    int modeB = !failed;
    out->ModeB = modeB;
    // 0078/0079 (no RAM read):
    // - execMaybeOn: something that turns execute mode on was sent;
    // - uploadsTaken: 3B 06 takes uploads (0078 always; 0079 once a chunk came back).
    int execMaybeOn = 0;
    int uploadsTaken = !needsDisc;
    if (!failed && needsDisc)
        st = HitDiscUnlock(&h, &failed, &execMaybeOn);
    // JungleFlasher's Read (method_364): STOP (0078/0079), unlock (0046-0059), read.
    if (!failed && needsDisc)
        HitProgress(HITACHI_STEP_UNLOCKED);
    if (!failed && !g->ExecFlag) {
        st = HitStopDisc(&h);
        if (!DVDP_SUCCESS(st))
            failed = "stop the disc (1B)";
    }
    if (!failed && g->Unlock) {
        st = HitUnlock(h, g->Unlock);
        if (!DVDP_SUCCESS(st))
            failed = "unlock (E7 CC / 55 10 HL)";
    }
    if (!failed) {
        execMaybeOn = 1;                                  // each 3B 06 turns it on
        st = HitReadRange(h, g, s_hitFlash, HIT_READ_LO, HIT_READ_HI, &failed);
        if (needsDisc && s_hitChunksRead > 0) {
            out->UnlockBit = 1;
            uploadsTaken = 1;
        }
    }
    s_logOn = 0;

    // Execute mode at the end.
    // - Nothing sent after a timeout (each command would time out again).
    // - The error shown is the failed step's, not the cleanup's.
    // - h may be 0 if the reopen after the eject failed.
    DVDP_DRIVE_ERROR stepError = s_lastError;
    int hung = modeB && (unsigned)st == 0xC000016Bu;
    if (modeB && !hung && !g->ExecFlag) {
        // 0078/0079: nothing sent, left in execute mode (-1 if the read got nothing back).
        if (!execMaybeOn)
            out->ExecuteMode = 0;
        else if (uploadsTaken)
            out->ExecuteMode = 1;
    } else if (modeB && !hung && (h || DVDP_SUCCESS(HitReopen(&h)))) {
        // 0032-0059: disable execute, read the flags back.
        DVDP_STATUS cs = HitSendReopening(&h, HitDisableExecute);
        DVDP_TRACE("  [trace] disable execute = 0x%08X\n", (unsigned)cs);
        __declspec(align(4)) unsigned char ram[32];
        memset(ram, 0, sizeof(ram));
        cs = HitReadRam(h, HIT_FLAGS_ADDR, ram, sizeof(ram));
        if (DVDP_SUCCESS(cs)) {
            out->ExecuteMode = (ram[g->ExecFlag - HIT_FLAGS_ADDR] & 0x08) ? 1 : 0;
            if (g->UnlockFlag)
                out->UnlockBit = (ram[g->UnlockFlag - HIT_FLAGS_ADDR] & 0x10) ? 1 : 0;
        }
        DVDP_TRACE("  [trace] flags read = 0x%08X: execute mode %d, unlock %d\n",
                   (unsigned)cs, out->ExecuteMode, out->UnlockBit);
    }
    if (h)
        NtClose(h);

    if (failed) {
        s_lastError = stepError;
        out->FailedStep = failed;
        out->Status = st;
    } else {
        HitClassify(di, out);
        if (g->KeyWriteRisk)
            out->Fingerprint = HitFingerprintMatches(di->Revision, s_hitFlash);
        DVDP_TRACE("  [trace] Hitachi check: result %d, stock code %d, 0x5000 erased %d, "
                   "word 0x%08lX, sum 0x%08lX, fingerprint %d\n", out->Result, out->StockCode,
                   out->ParamErased, out->ChecksumWord, out->ChecksumSum, out->Fingerprint);
    }

    // - 0032-0059 STOCK: BB/30, with execute mode read back off.
    // - 0032-0059 CUSTOM: never BB/30; JungleFlasher's sector write (user, 2026-12-11), if its
    //   fingerprint check passes. It doesn't need execute mode off; the flags read back shows the
    //   drive still answered.
    // - 0078/0079: any result, unless the drive stopped answering (power cycle).
    //   The key write works in execute mode: MODE SELECT only skips its length checks
    //   [orig78/79-4b00 @0x90025D05]; page 3B -> key_write_handler, which tests neither mode
    //   [mode_select_apply @0x90025D81]. Paired that way in run 11.
    if (g->KeyWriteRisk) {
        out->FlashKeyWrite = (out->Result == HITACHI_FW_CUSTOM && out->Fingerprint == 1 &&
                              out->ExecuteMode >= 0);
        out->PairAllowed = (out->Result == HITACHI_FW_STOCK && out->ExecuteMode == 0) ||
                           out->FlashKeyWrite;
    } else {
        out->PairAllowed = !hung;
    }
    s_hitVerified = out->PairAllowed;
    s_hitFlashKey = out->FlashKeyWrite;
    return failed ? st : 0;
}

// Covered revisions: only after a check that set PairAllowed (any method).
// - After any check, the last result rules, whatever INQUIRY says now.
// - Unchecked 0079 (no CD) pairs.
static int HitWriteAllowed(const DVD_DRIVE_INFO* di)
{
    const HIT_GROUP* g = HitFindGroup(di);
    if (!s_hitChecked)
        return !g || Odd_HitachiCheckNeedsDisc(di);
    return s_hitVerified && !strncmp(s_hitRevision, di->Revision, 4);
}

//==============================================================================
// 0032-0059 custom firmware: the key goes into the flash the way JungleFlasher 0.1.96's Manual
// Spoof writes it ("Flashing Keys to", Form1.method_364 with int_14 == 1), never with BB/30
// (user, 2026-12-11: "I don't want to use the stock DVD pairing routine on custom firmware, but
// the way JungleFlasher does it is fine").
// - BB/30 erases 0x4000-0x5FFF, where stealth CFW keeps code (HITACHI.md). This erases and
//   rewrites the 4 KB sector 0x4000-0x4FFF only: record, key (0x4F00), vendor block, as read.
//   SST parts (the only ones seen on these drives, user) have 4 KB sectors: 0x5000 is untouched.
// - JungleFlasher's steps: STOP + 7 s, unlock (0046-0059), read 0x00000-0x3FFFF, revision
//   fingerprint, key into the image, 4 KB sector diff, stability test on 0x3F000 (write its test
//   string, read the sector back, restore it), write the changed sectors, read everything back
//   and compare. Its "continue?" prompt after the test isn't asked: A was the go-ahead.
// - The tool's own, host side only (no extra commands before the write):
//   - the read must match the check's read of 0x5000-0x3E7FF;
//   - the image is built from the first read since the check, so a retry never takes a
//     half-written sector as its base; only 0x4000, or 0x3F000 left by a failed test, may differ;
//   - if the key is already there, nothing is written (no stability test either);
//   - a ready wait first, and afterwards, as after the check, disable execute and read the flags.
// - The key's bytes never go to the trace.
//==============================================================================

#define HIT_FLASH_SIZE   0x40000UL
#define HIT_SECTOR       0x1000UL
#define HIT_KEY_SECTOR   0x4000UL
#define HIT_KEY_SLOT     0x4F00UL       // 0032-0059 [orig47 key_slot; hitachi_fw.py key_offset]
#define HIT_TEST_SECTOR  0x3F000UL      // JungleFlasher's stability-test sector (0x9003F000)
#define HIT_TEST_STRING  0x3F030UL      // where its test string goes (258096)
#define HIT_FLASH_CPU    0x90000000UL   // the flash as the drive's CPU addresses it
#define HIT_WRITE_DATA   2182           // stub + erase + program routines
#define HIT_WRITE_LENGTH (HIT_WRITE_DATA + HIT_SECTOR + 2)   // 6280: sector + checksum

typedef char HIT_WRITE_layout_check[(sizeof(kHitWriteStub) + sizeof(kHitWriteErase) +
                                     sizeof(kHitWriteProgram) == HIT_WRITE_DATA) ? 1 : -1];

static __declspec(align(128)) unsigned char s_hitDump[0x40000];     // this attempt's reads
static __declspec(align(128)) unsigned char s_hitOrig[0x40000];     // first read since the check
static __declspec(align(128)) unsigned char s_hitTarget[0x40000];   // s_hitOrig + the key
static __declspec(align(4))   unsigned char s_hitPayload[HIT_WRITE_LENGTH];

void Odd_GetHitachiKeyWrite(HITACHI_KEY_WRITE* out)
{
    *out = s_hitKeyWrite;
}

// The check's verdict for this drive: CUSTOM 0032-0059 whose fingerprint matched.
static int HitUseSectorWrite(const DVD_DRIVE_INFO* di)
{
    const HIT_GROUP* g = HitFindGroup(di);
    return g && g->KeyWriteRisk && s_hitChecked && s_hitFlashKey &&
           !strncmp(s_hitRevision, di->Revision, 4);
}

// FirmCrypt, as the chip stores words: each big-endian u32 XOR 0x8B8B8B8B, then bit kEnc[i] goes
// to bit 31 - i. The drive's CPU undoes it on reads. [JungleFlasher method_391/method_32;
// tools/hitachi_fw.py encrypt]
static void HitEncrypt(const unsigned char* in, unsigned char* out, unsigned long length)
{
    static const unsigned char kEnc[32] = { 22,27,3,10,14,16,1,28,26,7,15,21,5,19,29,12,
                                            2,11,24,20,13,18,4,30,9,17,23,0,6,31,8,25 };
    for (unsigned long i = 0; i < length; i += 4) {
        unsigned long v = ((unsigned long)in[i] << 24) | ((unsigned long)in[i + 1] << 16) |
                          ((unsigned long)in[i + 2] << 8) | in[i + 3];
        v ^= 0x8B8B8B8BUL;
        unsigned long r = 0;
        for (int b = 0; b < 32; ++b)
            r = (r << 1) | ((v >> kEnc[b]) & 1);
        PutBE32(out + i, r);
    }
}

// Write one 4 KB sector (plaintext `sector`) at flash `offset`. [JungleFlasher method_404]
// - Upload stub + routines + encrypted sector (3B 06, 6280 bytes), then run it (3B 07, no data).
// - Good status says nothing about the flash (the stub never reports): the caller reads back.
static DVDP_STATUS HitWriteSector(void* h, const HIT_GROUP* g, const unsigned char* sector,
                                  unsigned long offset, const char** failedStep)
{
    unsigned char* p = s_hitPayload;
    memset(p, 0, sizeof(s_hitPayload));
    memcpy(p, kHitWriteStub, sizeof(kHitWriteStub));
    PutLE32(p + 8,  HIT_FLASH_CPU + offset);            // erase: flash_target
    PutLE32(p + 30, HIT_FLASH_CPU + offset);            // program: flash_target
    PutLE32(p + 48, HIT_SECTOR);                        // program: flash_count
    p[64] = (unsigned char)g->CmdPhase;                 // movbu d0,(cmd_phase)
    p[65] = (unsigned char)(g->CmdPhase >> 8);
    memcpy(p + sizeof(kHitWriteStub), kHitWriteErase, sizeof(kHitWriteErase));
    memcpy(p + sizeof(kHitWriteStub) + sizeof(kHitWriteErase), kHitWriteProgram,
           sizeof(kHitWriteProgram));
    HitEncrypt(sector, p + HIT_WRITE_DATA, HIT_SECTOR);
    DVDP_TRACE("  [trace] sector write 0x%05lX\n", offset);

    DVDP_STATUS st = HitUpload(h, p, HIT_WRITE_LENGTH);
    if (!DVDP_SUCCESS(st)) {
        *failedStep = "upload sector write (E7 3B 06)";
        return st;
    }
    ++s_hitKeyWrite.SectorsWritten;                     // from here the flash may change
    st = HitRunBuffer(h);
    if (!DVDP_SUCCESS(st))
        *failedStep = "run sector write (E7 3B 07)";
    return st;
}

static int HitSectorDiffers(const unsigned char* a, const unsigned char* b, unsigned long offset)
{
    return memcmp(a + offset, b + offset, HIT_SECTOR) != 0;
}

// JungleFlasher's Manual Spoof for the key only. Returns 0 once the key is in the flash and read
// back; on failure *failedStep names the step.
static DVDP_STATUS HitFlashKey(void** h, const HIT_GROUP* g, const DVD_DRIVE_INFO* di,
                               const unsigned char key[DVDP_DVD_KEY_SIZE], const char** failedStep)
{
    const char* failed = 0;
    DVDP_STATUS st = HitStopDisc(h);                    // [method_380]
    if (!DVDP_SUCCESS(st))
        failed = "stop the disc (1B)";
    if (!failed && g->Unlock) {                         // [method_382 -> method_383]
        st = HitUnlock(*h, g->Unlock);
        if (!DVDP_SUCCESS(st))
            failed = "unlock (E7 CC / 55 10 HL)";
    }

    // "Dumping Flash:" [method_393 -> method_396]
    if (!failed) {
        HitProgress(HITACHI_STEP_FLASH_READ);
        st = HitReadRange(*h, g, s_hitDump, 0, HIT_FLASH_SIZE, &failed);
    }
    // [method_374, method_367]
    if (!failed && HitFingerprintMatches(di->Revision, s_hitDump) != 1) {
        st = DVDP_STATUS_HITACHI_DUMP_MISMATCH;
        failed = "revision fingerprint (JungleFlasher's)";
    }
    if (!failed && !s_hitOrigValid) {
        if (memcmp(s_hitDump + HIT_READ_LO, s_hitFlash + HIT_READ_LO, HIT_READ_HI - HIT_READ_LO)) {
            st = DVDP_STATUS_HITACHI_DUMP_MISMATCH;
            failed = "compare with the firmware check's read";
        } else {
            memcpy(s_hitOrig, s_hitDump, HIT_FLASH_SIZE);
            s_hitOrigValid = 1;
        }
    }

    // The key into the image, then the 4 KB sectors that differ [method_47 (key at +296),
    // method_370]. JungleFlasher stops at more than 3; here only the key's sector, or the test
    // sector after a failed test, may.
    int differs[HIT_FLASH_SIZE / HIT_SECTOR];
    int changed = 0;
    if (!failed) {
        memcpy(s_hitTarget, s_hitOrig, HIT_FLASH_SIZE);
        memcpy(s_hitTarget + HIT_KEY_SLOT, key, DVDP_DVD_KEY_SIZE);
        for (unsigned long o = 0; o < HIT_FLASH_SIZE; o += HIT_SECTOR) {
            int d = HitSectorDiffers(s_hitDump, s_hitTarget, o);
            differs[o / HIT_SECTOR] = d;
            changed += d;
            if (d && o != HIT_KEY_SECTOR && o != HIT_TEST_SECTOR) {
                DVDP_TRACE("  [trace] sector 0x%05lX differs from the first read\n", o);
                st = DVDP_STATUS_HITACHI_DUMP_MISMATCH;
                failed = "compare with the first read (another sector changed)";
                break;
            }
        }
    }
    if (!failed && changed == 0) {
        s_hitKeyWrite.AlreadySet = 1;                   // nothing to write
        *failedStep = 0;
        return 0;
    }

    // "Flash Stability Test": the read's 0x3F000 with JungleFlasher's string at 0x3F030, read
    // back ("Read back mis-compare, Restore Aborted"), then the sector restored. Restored from the
    // first read (JungleFlasher restores what it just read).
    static __declspec(align(4)) unsigned char test[HIT_SECTOR];
    if (!failed) {
        HitProgress(HITACHI_STEP_FLASH_TEST);
        memcpy(test, s_hitDump + HIT_TEST_SECTOR, HIT_SECTOR);
        memcpy(test + (HIT_TEST_STRING - HIT_TEST_SECTOR), kHitWriteTest, sizeof(kHitWriteTest));
        st = HitWriteSector(*h, g, test, HIT_TEST_SECTOR, &failed);
    }
    if (!failed) {
        st = HitReadRange(*h, g, s_hitDump, HIT_TEST_SECTOR, HIT_TEST_SECTOR + HIT_SECTOR, &failed);
        if (!failed && memcmp(s_hitDump + HIT_TEST_SECTOR, test, HIT_SECTOR)) {
            st = DVDP_STATUS_HITACHI_VERIFY_FAILED;
            failed = "stability test read-back (sector 3F000)";
        }
    }
    if (!failed)
        st = HitWriteSector(*h, g, s_hitTarget + HIT_TEST_SECTOR, HIT_TEST_SECTOR, &failed);

    // The changed sectors, in address order (JungleFlasher writes 0x3E000 first; it never
    // changes here).
    for (unsigned long o = 0; !failed && o < HIT_FLASH_SIZE; o += HIT_SECTOR) {
        if (!differs[o / HIT_SECTOR])
            continue;
        if (o == HIT_KEY_SECTOR)
            HitProgress(HITACHI_STEP_FLASH_WRITE);
        st = HitWriteSector(*h, g, s_hitTarget + o, o, &failed);
    }

    // "Write verify test..": read everything back ("Read back mis-compare, Flash process has
    // errors").
    if (!failed) {
        HitProgress(HITACHI_STEP_FLASH_VERIFY);
        st = HitReadRange(*h, g, s_hitDump, 0, HIT_FLASH_SIZE, &failed);
        if (!failed && memcmp(s_hitDump, s_hitTarget, HIT_FLASH_SIZE)) {
            st = DVDP_STATUS_HITACHI_VERIFY_FAILED;
            failed = "read-back compare (whole flash)";
        }
    }
    *failedStep = failed;
    return failed ? st : 0;
}

// Pair a CUSTOM 0032-0059 drive: ready wait, HitFlashKey, then disable execute and read the flags
// back, as after the check (not after a timeout). The failed step's error stays the drive error.
static DVDP_STATUS HitPairByFlash(const DVD_DRIVE_INFO* di,
                                  const unsigned char key[DVDP_DVD_KEY_SIZE])
{
    const HIT_GROUP* g = HitFindGroup(di);
    const char* failed = 0;
    void* h = 0;
    DVDP_STATUS st = OddOpen(&h);
    if (!DVDP_SUCCESS(st)) {
        s_hitKeyWrite.FailedStep = "open drive";
        return st;
    }
    st = OddWaitReady(h);
    if (!DVDP_SUCCESS(st))
        failed = "wait for drive ready";
    else
        st = HitFlashKey(&h, g, di, key, &failed);

    DVDP_DRIVE_ERROR stepError = s_lastError;
    if ((unsigned)st != 0xC000016Bu && (h || DVDP_SUCCESS(HitReopen(&h)))) {
        DVDP_STATUS cs = HitSendReopening(&h, HitDisableExecute);
        DVDP_TRACE("  [trace] disable execute = 0x%08X\n", (unsigned)cs);
        __declspec(align(4)) unsigned char ram[32];
        memset(ram, 0, sizeof(ram));
        cs = HitReadRam(h, HIT_FLAGS_ADDR, ram, sizeof(ram));
        DVDP_TRACE("  [trace] flags read = 0x%08X: execute mode %d\n", (unsigned)cs,
                   DVDP_SUCCESS(cs) ? (ram[g->ExecFlag - HIT_FLAGS_ADDR] & 0x08) != 0 : -1);
        (void)cs;
    }
    s_lastError = stepError;
    if (h)
        NtClose(h);
    s_hitKeyWrite.FailedStep = failed;
    DVDP_TRACE("  [trace] key write: %s, %d sector write(s)%s\n", failed ? failed : "done",
               s_hitKeyWrite.SectorsWritten, s_hitKeyWrite.AlreadySet ? ", key already set" : "");
    return failed ? st : 0;
}

//==============================================================================
// Console side (KeyVault, read only)
//==============================================================================

#ifdef DVDP_TRACE_ENABLED
// Trace a key's properties and read status. Serial (0x14) = control: readable on a stock HV.
static void TraceKeyAccess(unsigned long index, unsigned long size)
{
    unsigned char buf[32];
    unsigned long len = size;
    unsigned long props = XeKeysGetKeyProperties(index);
    long st = XeKeysGetKey(index, buf, &len);
    DVDP_TRACE("  [trace] Key 0x%02X: properties 0x%08lX, XeKeysGetKey = 0x%08X, length %lu\n",
               index, props, (unsigned)st, len);
}
#endif

DVDP_STATUS Dvd_GetConsoleKey(unsigned char outKey[DVDP_DVD_KEY_SIZE])
{
#ifdef DVDP_TRACE_ENABLED
    DVDP_TRACE("  [trace] Kernel %u.%u.%u.%u\n", XboxKrnlVersion.Major, XboxKrnlVersion.Minor,
               XboxKrnlVersion.Build, XboxKrnlVersion.Qfe);
    TraceKeyAccess(0x14, 12);
#endif
    unsigned long len = DVDP_DVD_KEY_SIZE;
    DVDP_STATUS st = XeKeysGetKey(KV_INDEX_DVD_KEY, outKey, &len);
    DVDP_TRACE("  [trace] Dvd_GetConsoleKey: XeKeysGetKey(0x%02X) = 0x%08X, length %lu\n",
               KV_INDEX_DVD_KEY, (unsigned)st, len);
#ifdef DVDP_TRACE_ENABLED
    DVDP_TRACE("  [trace] Key 0x%02X: properties 0x%08lX\n", KV_INDEX_DVD_KEY,
               XeKeysGetKeyProperties(KV_INDEX_DVD_KEY));
    if (DVDP_SUCCESS(st)) {
        // Blank or not, never the bytes.
        int zero = 1, ff = 1;
        for (int i = 0; i < DVDP_DVD_KEY_SIZE; ++i) {
            if (outKey[i] != 0x00) zero = 0;
            if (outKey[i] != 0xFF) ff = 0;
        }
        DVDP_TRACE("  [trace] Console key contents: %s\n",
                   zero ? "ALL ZERO" : ff ? "ALL FF" : "non-blank");
    }
#endif
    return st;
}

//==============================================================================
// Drive tray. Booting with the tray part open can start the drive's firmware in an odd mode
// (user), so it's closed before the reboot.
// - GDR3120L in Mode B only (the check leaves it there): it answers MECHANISM STATUS and START
//   STOP UNIT. Other drives aren't asked.
// - Not the SMC: stock Mode B holds the drive's tray line to the console high while the tray
//   moves, so the SMC misses it [tray_apply_status, ixtreme-hitachi]. After the 79 Unlock's eject
//   it read closed with the tray open (hardware, 2026-12-11).
//==============================================================================

// MECHANISM STATUS (BD), 8-byte header; byte 1 bit 4 = door open (tray opening or open).
// GDR3120L: Mode B only, else invalid opcode. [orig79-4b00 atapi_mechanism_status @0x9002A9F2;
// same code in every build]
static int s_trayDoorOpen;
static DVDP_STATUS HitMechanismStatus(void* h)
{
    __declspec(align(4)) unsigned char header[8];
    memset(header, 0, sizeof(header));
    ODD_SCSI_REQUEST req;
    OddInitRequest(&req, 1, header, sizeof(header));
    req.Cdb[0] = 0xBD;
    req.Cdb[9] = sizeof(header);                       // allocation length
    DVDP_STATUS st = OddIoctl(h, &req);
    s_trayDoorOpen = (header[1] & 0x10) != 0;
    return st;
}

// START STOP UNIT, LoEj + Start, not immediate: answers once the tray is closed or the close
// stopped. GDR3120L: Mode B only, else 5/81/00. [orig79-4b00 ssu_load @0x9002B425,
// ssu_load_wait @0x9002B4AB; same code in every build]
static DVDP_STATUS HitLoadTray(void* h)
{
    ODD_SCSI_REQUEST req;
    OddInitRequest(&req, 0, 0, 0);
    req.Cdb[0] = 0x1B;
    req.Cdb[4] = 0x03;                                 // LoEj + Start: load
    return OddIoctl(h, &req);
}

// 1 closed, 0 open, -1 can't tell (not a GDR3120L in Mode B). Opens *h; the caller closes it.
static int HitTrayClosed(void** h)
{
    DVDP_DRIVE_ERROR saved = s_lastError;
    DVD_DRIVE_INFO di;
    *h = 0;
    if (!DVDP_SUCCESS(Odd_DetectDrive(&di)) || di.Family != DVD_FAMILY_HITACHI ||
        !DVDP_SUCCESS(OddOpen(h))) {
        *h = 0;
        s_lastError = saved;
        return -1;
    }
    DVDP_STATUS st = HitSendReopening(h, HitMechanismStatus);
    // A pending reset attention fails one command; a timeout isn't retried.
    if (!DVDP_SUCCESS(st) && (unsigned)st != 0xC000016Bu && *h)
        st = HitSendReopening(h, HitMechanismStatus);
    if (!DVDP_SUCCESS(st)) {
        s_lastError = saved;                           // not in Mode B: an answer
        return -1;
    }
    DVDP_TRACE("  [trace] drive reports the tray %s\n", s_trayDoorOpen ? "open" : "closed");
    return !s_trayDoorOpen;
}

int Dvd_IsTrayOpen(void)
{
    void* h;
    int closed = HitTrayClosed(&h);
    if (h)
        NtClose(h);
    return closed == 0;
}

int Dvd_CloseTray(void)
{
    void* h;
    int closed = HitTrayClosed(&h);
    if (closed == 0) {
        DVDP_STATUS st = HitSendReopening(&h, HitLoadTray);
        // The tray moved: the handle may need reopening.
        if (DVDP_SUCCESS(st))
            st = HitSendReopening(&h, HitMechanismStatus);
        closed = DVDP_SUCCESS(st) && !s_trayDoorOpen;
        DVDP_TRACE("  [trace] close (1B) = 0x%08X, tray %s\n", (unsigned)st,
                   closed ? "closed" : "not closed");
    }
    if (h)
        NtClose(h);
    return closed == 1;
}

//==============================================================================
// High-level flow
//==============================================================================

DVDP_STATUS DvdPair_PairConnectedDrive(DVDP_ODD_METHOD method)
{
    memset(&s_hitKeyWrite, 0, sizeof(s_hitKeyWrite));  // no stale report if refused early
    DVD_DRIVE_INFO di;
    DVDP_STATUS st = Odd_DetectDrive(&di);
    if (!DVDP_SUCCESS(st))
        return st;

    // Also checked in Odd_SetDriveKeyMethod; here to skip the KeyVault read.
    if (!HitWriteAllowed(&di))
        return DVDP_STATUS_HITACHI_UNVERIFIED;

    if (method == DVDP_ODD_AUTO) {
        // Don't guess: either-method models first (their fw may be unknown too), then unknown fw.
        if (di.AskMethod)
            return DVDP_STATUS_CHOOSE_METHOD;
        if (!di.KnownFirmware)
            return DVDP_STATUS_UNKNOWN_FIRMWARE;
        method = DVDP_ODD_OLD;
    }

    unsigned char key[DVDP_DVD_KEY_SIZE];
    st = Dvd_GetConsoleKey(key);
    if (!DVDP_SUCCESS(st))
        return st;
    return Odd_SetDriveKeyMethod(key, method);
}
