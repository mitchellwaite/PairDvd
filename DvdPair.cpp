//------------------------------------------------------------------------------
// DvdPair.cpp  -  Pair an Xbox 360 DVD drive (ODD) to the console.
//
// Faithful re-implementation of the pairing logic in the 11775.3 Xenon recovery
// (default.xex). See PAIRING_ANALYSIS.md.
//
// Build as part of a DEVKIT / TEST KIT title (XDK). The native calls below are the
// ones the recovery itself uses. The drive is driven with SCSI commands through the
// kernel's pass-through IOCTL, laid out as in the recovery and the kernel's own callers.
//------------------------------------------------------------------------------
#include "DvdPair.h"
#include "HitachiBlobs.h"
#include <stdio.h>
#include <string.h>

// Debug builds print each step and its status. Key bytes are never printed.
#ifdef DVDP_TRACE_ENABLED
#include "OutputConsole.h"
#define DVDP_TRACE(...) dprintf(__VA_ARGS__)
#else
#define DVDP_TRACE(...)
#endif

//==============================================================================
// Native kernel / NT imports.
//
// On the real XDK build (_XBOX) we pull the NT types and APIs from <xtl.h> and only
// declare the handful of kernel exports that have no public header (XeKeys*). When
// built elsewhere (reference/portability), we declare compatible local prototypes so
// the file still parses. Either way the symbols resolve from xboxkrnl.lib.
//==============================================================================
// xtl.h does not declare the NT native APIs or ANSI_STRING/OBJECT_ATTRIBUTES, so we
// declare them ourselves (C linkage -> they resolve against xboxkrnl.lib by name).
// The struct layouts match the kernel's, which is all that matters at the call site.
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
// KeyVault export (no public header; confirmed from xboxkrnld.exe.i64). This tool only
// ever reads the KeyVault.
long XeKeysGetKey(unsigned long Index, void* Buffer, unsigned long* Length);
// SHA-1 over up to three buffers (kernel export; the kernel's SataCdRomActivateHCDFRuntimePatch
// calls it the same way).
void XeCryptSha(const void* Input1, unsigned long Input1Size, const void* Input2,
                unsigned long Input2Size, const void* Input3, unsigned long Input3Size,
                unsigned char* Digest, unsigned long DigestSize);
#ifdef DVDP_TRACE_ENABLED
// Returns the hypervisor's live permission/length dword for a key (low 16 bits = length).
unsigned long XeKeysGetKeyProperties(unsigned long Index);
struct DVDP_XBOX_KRNL_VERSION { unsigned short Major, Minor, Build, Qfe; };
__declspec(dllimport) extern DVDP_XBOX_KRNL_VERSION XboxKrnlVersion;
#endif
}

// Written to the key page to unlock the drive's key slot (recovery sub_920D7B80).
static const unsigned char kUnlockKey[16] =
    { 0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF };

#define DVDP_SUCCESS(s)  ((DVDP_STATUS)(s) >= 0)
#define DVDP_PENDING     (0x00000103L)         // STATUS_PENDING
// STATUS_DATA_OVERRUN. Despite the name, what a read ends with when the drive sends less than
// the data length asked for: the bus master is still active at the interrupt (bit 0 of its
// status, SataDiskTransferInterrupt [21256 xboxkrnld @0x800C2CC0]). What was sent is in the
// buffer.
#define DVDP_STATUS_DATA_OVERRUN ((DVDP_STATUS)0xC000003CL)
// STATUS_VOLUME_DISMOUNTED: the file system under the handle was dismounted (after the tray
// opened), so the request never reached the drive. See HitDiscUnlock.
#define DVDP_STATUS_VOLUME_DISMOUNTED ((DVDP_STATUS)0xC000026EL)

#define SCSI_INQUIRY         0x12
#define SCSI_MODE_SELECT10   0x55
#define SCSI_MODE_SENSE10    0x5A

// Mode pages the recovery uses. PAGE_SELECT_* values carry the PS bit (0x80).
#define ODD_PAGE_SELECT_SET_KEY       0xBB    // length 0x30
#define ODD_PAGE_SELECT_AUTHENTICATE  0xA5    // length 0x10
#define ODD_PAGE_SENSE_DRIVE_KEY      0x25

// ModeDataLength excludes itself, so the transfer is always this value + 2.
#define ODD_MODE_DATA_LENGTH_SET_KEY  56      // 8 header + 2 page + 48 data - 2
#define ODD_MODE_DATA_LENGTH_SHORT    24      // 8 header + 2 page + 16 data - 2

//==============================================================================
// SCSI pass-through request and mode parameter list. [kernel xboxkrnld 4C6787B8:
// SataCdRomStartScsiPassThrough, SataCdRomSendAP20Sense/Select; recovery sub_920D7A40,
// sub_920D7AC8, sub_920D7CA8]
//==============================================================================

// Mode parameter list: the data buffer of MODE SELECT / MODE SENSE. The u16 keeps it on
// an even address, which the kernel requires of pass-through buffers.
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

// --- Open / close \Device\CdRom0 exactly as the recovery does ----------------
static DVDP_STATUS OddOpen(void** outHandle)
{
    DVDP_STRING name;
    name.Buffer        = (char*)ODD_DEVICE_NAME;
    name.Length        = (unsigned short)strlen(ODD_DEVICE_NAME);
    name.MaximumLength = 64;

    DVDP_OBJECT_ATTRIBUTES oa;
    oa.RootDirectory = 0;
    oa.ObjectName    = &name;
    oa.Attributes    = 64;           // OBJ_CASE_INSENSITIVE-ish; value from recovery

    DVDP_IO_STATUS_BLOCK iosb;
    *outHandle = 0;
    // DesiredAccess 0x80100000, ShareAccess 1, OpenOptions 0x20 -> from recovery.
    DVDP_STATUS st = NtOpenFile(outHandle, 0x80100000, &oa, &iosb, 1, 0x20);
    DVDP_TRACE("  [trace] NtOpenFile(%s) = 0x%08X\n", ODD_DEVICE_NAME, (unsigned)st);
    return st;
}

// With an output buffer, the kernel completes a command the drive rejected with STATUS_SUCCESS
// and copies the sense data into that buffer (SataCdRomFinishRequestSense). Turn that sense back
// into the NT status the kernel would have returned without an output buffer.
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

// Set while the Hitachi firmware check reads the flash (hundreds of commands): the trace then
// only shows commands that fail.
static int s_quietTrace;

// Last drive command that failed (Odd_GetLastError), and the step recorded with it.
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

// While s_logOn is set, OddIoctlEx records every command's answer (Odd_GetUnlockLog).
static int                s_logOn;
static int                s_logCount;
static DVDP_CMD_LOG_ENTRY s_log[DVDP_CMD_LOG_MAX];

int Odd_GetUnlockLog(DVDP_CMD_LOG_ENTRY* out, int max)
{
    int n = s_logCount < max ? s_logCount : max;
    memcpy(out, s_log, n * sizeof(s_log[0]));
    return n;
}

// --- Synchronous NtDeviceIoControlFile wrapper (recovery sub_92027480) -------
// *outRejected (if given) is set to 1 when a failure came from the drive's sense data (a check
// condition) rather than from the transport (e.g. a timeout).
static DVDP_STATUS OddIoctlEx(void* handle, ODD_SCSI_REQUEST* req, int* outRejected)
{
    DVDP_IO_STATUS_BLOCK iosb;
    iosb.Status = DVDP_PENDING;
    if (outRejected)
        *outRejected = 0;

    // 18-byte sense buffer as the output, like the recovery's old-console sender
    // (sub_92089430). The kernel accepts an output length of 0 or at least 0x12.
    __declspec(align(4)) unsigned char sense[18];
    memset(sense, 0, sizeof(sense));

    long st = NtDeviceIoControlFile(handle, 0, 0, 0, &iosb, IOCTL_ODD_RAW_CMD,
                                    req, sizeof(ODD_SCSI_REQUEST), sense, sizeof(sense));
    if (st == DVDP_PENDING) {
        st = NtWaitForSingleObjectEx(handle, 1 /*UserMode*/, 0, 0);
        if (DVDP_SUCCESS(st))
            st = iosb.Status;
    }
    // Sense data present (fixed-format response code 0x70/0x71): the drive rejected the command.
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

// TEST UNIT READY (all-zero CDB, no data transfer). Its "failures" (no media, not ready) are
// usually answers, so callers put the last drive error back when they can interpret one.
static DVDP_STATUS OddTestUnitReady(void* handle)
{
    ODD_SCSI_REQUEST req;
    OddInitRequest(&req, 0, 0, 0);
    return OddIoctl(handle, &req);
}

// Wait until the drive is ready for a command, as the kernel's own boot loop does
// (SataCdRomInitialize: up to 80 tries, 250 ms apart, while "not ready" (0xC00000A3) or
// "I/O device error" (0xC0000185)). Hitachi drives can hang if a command arrives while they're
// still busy, which libxenon also had to wait for. Any other answer, including "no media"
// (0xC0000013), means the drive is responding. Not in the recovery: the tool's own addition.
// A failure leaves the drive's last answer (a timeout, or "not ready" after 80 tries) as the last
// drive error; any other answer means the drive is responding, and isn't recorded.
static DVDP_STATUS OddWaitReady(void* handle)
{
    DVDP_DRIVE_ERROR saved = s_lastError;
    for (int i = 0; i < 80; ++i) {
        DVDP_STATUS st = OddTestUnitReady(handle);
        if ((unsigned)st != 0xC00000A3u && (unsigned)st != 0xC0000185u) {
            DVDP_TRACE("  [trace] drive ready after %d wait(s) (0x%08X)\n", i, (unsigned)st);
            // A timeout means the drive has stopped responding: don't send it a write.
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

// Unlock (BB/30 + 16x0xFF) then set (BB/30 + key) (recovery sub_920D7B80), waiting for the drive
// to be ready before each write.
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

// A5/10 authenticate with a 16-byte key (recovery sub_920D7DD8).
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
// Drive-side public helpers.
//==============================================================================

static int HitWriteAllowed(const DVD_DRIVE_INFO* di);

DVDP_STATUS Odd_SetDriveKeyMethod(const unsigned char key[DVDP_DVD_KEY_SIZE],
                                  DVDP_ODD_METHOD method)
{
    // Never write to a GDR3120L 0032-0059 that hasn't passed the firmware check.
    DVD_DRIVE_INFO di;
    DVDP_STATUS st = Odd_DetectDrive(&di);
    if (!DVDP_SUCCESS(st))
        return st;
    if (!HitWriteAllowed(&di))
        return DVDP_STATUS_HITACHI_UNVERIFIED;

    void* h = 0;
    st = OddOpen(&h);
    if (!DVDP_SUCCESS(st))
        return st;                                   // "Didn't find a DVD Drive"

    st = OddWriteKey(h, key);

    // NEW method additionally authenticates with the key, matching the extra handshake
    // the recovery's new-console path does for D4S.
    if (DVDP_SUCCESS(st) && method == DVDP_ODD_NEW)
        st = OddAuthenticateKey(h, key);

    NtClose(h);
    return st;                                        // caller logs "Failed to ... ODD"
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

    // Ready = a disc is loaded; "not ready, medium not present" (sense 2/3A, 0xC0000013) = no
    // disc. Plain "not ready" means the drive is still working on a disc (e.g. spinning up),
    // so count that as a disc too.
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
// Drive identification (SCSI INQUIRY 0x12) and console generation.
//==============================================================================

static DVD_DRIVE_FAMILY ClassifyDrive(const DVD_DRIVE_INFO* di)
{
    // INQUIRY vendor (bytes 8..15, fixed 8, space-padded) and product (16..31, 16).
    // These are the exact strings from the kernel's SataCdRom drive-match table. The
    // base set is in this build's kernel (xboxkrnld 4C6787B8, table @0x80044C28 and the
    // SataCdRomVendorPLDS / SataCdRomRevisionPLDS7485/8385 symbols). The COMPLETE set
    // below (BenQ + extra firmware revisions) is verified against the newer SDK kernel
    // ../21256.18_Xenon_Recovery_with_Symbols (xboxkrnlc 55EFF578), whose match table
    // holds these literal 28-char records (vendor8+product16+rev4):
    //   "HL-DT-ST" "DVD-ROM GDR3120L" rev 0046/0047/0058/0059/0061/0078/0079   (Hitachi-LG)
    //   "TSSTcorp" "DVD-ROM TS-H943A" rev ms25/ms28                       (Samsung)
    //   "PBDS    " "VAD6038-64930C"   (no rev)                            (BenQ)
    //   "PLDS    " "DG-16D2S"         rev 7485/8385/9345                  (Lite-On DG-16D2S)
    //   "PLDS    " "DG-16D4S"         rev 9504  (+ "J504" from 11775.3 recovery table)
    //   "SATA    " "DVD-ROM"          rev 6243  (generic SATA fallback)
    //   "HL-DT-ST" "DVD-ROM DL10N"    (Hitachi-LG slim)
    // Note the vendors are distinct: BenQ = "PBDS", Lite-On = "PLDS". DG-16D5S isn't in
    // either kernel's table. The extra GDR3120L, BenQ, D2S, D4S, D5S and DL10N revisions in
    // IsKnownFirmware are user-supplied, not from these tables.

    // These models can have different controller chips running D2S firmware, so the model
    // doesn't tell us the pairing method. Matched first, whatever the vendor string says.
    if (strstr(di->Product, "DG-16D5S")) return DVD_FAMILY_LITEON_D5S;
    if (strstr(di->Product, "DG-16D4S")) return DVD_FAMILY_LITEON_D4S;
    if (strstr(di->Product, "DL10N"))    return DVD_FAMILY_HITACHI_DL10N;

    // BenQ (Philips/BenQ lineage): normally vendor "PBDS" product "VAD6038-64930C".
    // Confirmed on hardware: the firmware-"6243" units report generically as vendor
    // "SATA" product "DVD-ROM" instead (the kernel lists that as a distinct 28-char
    // record right after the VAD6038 one). Treat both as BenQ-class. Older units may
    // also read "PHILIPS"/"BENQ".
    if (!strncmp(di->Vendor, "PBDS", 4) || !strncmp(di->Vendor, "BENQ", 4) ||
        !strncmp(di->Vendor, "PHILIPS", 7) || strstr(di->Product, "VAD6038") ||
        (!strncmp(di->Vendor, "SATA", 4) &&
         (!strncmp(di->Revision, "6243", 4) || strstr(di->Product, "DVD-ROM"))))
        return DVD_FAMILY_BENQ;
    // Lite-On: vendor "PLDS" (older units "LITE-ON").
    if (!strncmp(di->Vendor, "PLDS", 4) || !strncmp(di->Vendor, "LITE-ON", 7)) {
        if (strstr(di->Product, "DG-16D2S") ||
            !strncmp(di->Revision, "7485", 4) || !strncmp(di->Revision, "8385", 4) ||
            !strncmp(di->Revision, "9345", 4))
            return DVD_FAMILY_LITEON_D2S;
        return DVD_FAMILY_LITEON_D2S;        // default any Lite-On to the D2S-class path
    }
    // Samsung / Toshiba-Samsung.
    if (!strncmp(di->Vendor, "TSSTcorp", 8) || strstr(di->Product, "TS-H943"))
        return DVD_FAMILY_SAMSUNG;
    // Hitachi-LG (any GDR3120L firmware: 0046/0047/0058/0059/0078/0079...).
    if (!strncmp(di->Vendor, "HL-DT-ST", 8) || strstr(di->Product, "GDR3120L") ||
        strstr(di->Product, "GDR-3120L"))
        return DVD_FAMILY_HITACHI;
    return DVD_FAMILY_UNKNOWN;
}

// Known-good firmware revisions per family (union of the 11775.3 and 21256.18 kernels).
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
    static const char* benq[]    = {"6243","6493","0442","0443",0};  // + VAD6038 matched by product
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
        default: return 0;          // UNKNOWN family -> firmware not "known-good"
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

    // INQUIRY, CDB 12 00 00 00 24 C0 with a 36-byte buffer. [kernel SataCdRomInitialize,
    // recovery sub_920D7CA8] Vendor/product/revision sit at response offsets 8..35 (the
    // exact 28-byte field the recovery matches).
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
// Hitachi GDR3120L firmware check. See HITACHI.md, "Detecting custom firmware".
//
// The key write erases flash 0x4000-0x5FFF. Stealth custom firmware for 0032-0059 keeps code
// at 0x5000 and hides it from ordinary reads (its memcpy hook), so this reads the flash the way
// JungleFlasher 0.1.96 does by default ("Ram Upload", Form1.method_396): upload a small routine
// to drive RAM and run it once per 1 KB chunk. The routine reads through the 0x91000000 window,
// which the stealth code doesn't intercept, and returns plaintext (JungleFlasher's stock-revision
// fingerprints, computed on these dumps, match the plaintext stock images). 0078 and 0079 are
// read the same way (0079 after JungleFlasher's 79 Unlock CD); the key write is safe on all their
// builds, so there the check only reports what it finds.
//==============================================================================

#define HIT_CHUNK        0x400
#define HIT_READ_LO      0x5000     // 0x0000-0x4FFF (boot block, key sector) is never read
#define HIT_READ_HI      0x3E800
#define HIT_CK_LO        0x6000     // checksummed range; its sum is 0 on stock firmware
#define HIT_CK_WORD      0x3E7FC    // checksum word: 0 = check disabled (modified firmware)
#define HIT_FLASH_WINDOW 0x91000000UL
#define HIT_RAM_UPLOAD   0x80000000UL
#define HIT_FLAGS_ADDR   0x0590     // drive RAM read back after the check (32 bytes)

typedef struct _HIT_GROUP {
    const char*          Revs[2];
    const char*          Name;       // JungleFlasher's label for the group
    const unsigned char* Read;       // 384-byte read routine
    const unsigned char* Unlock;     // 12-byte unlock routine, or 0
    unsigned short       ExecFlag;   // RAM byte with the execute-mode flag (bit 0x08), or 0 if
                                     // the RAM can't be read (see HitConfirmExecuteOff)
    unsigned short       UnlockFlag; // RAM byte with the unlock flag (bit 0x10), or 0
    int                  KeyWriteRisk; // 1 if the key write bricks some custom firmware for these
                                       // revisions (stealth builds): only stock may be paired
    int                  NeedsDisc;  // 1 if only JungleFlasher's "79 Unlock" CD can unlock it
                                     // (HitDiscUnlock); without the CD there's no check
} HIT_GROUP;

// Revisions JungleFlasher's RAM upload supports. Flag addresses are from the stock images' MODE
// SELECT upload handler, which clears execute mode (bclr 0x08) when CDB bytes 3-4 aren't 'HL':
// orig32 @0x90026C7D, orig40 @0x90026F99, orig36 @0x90026AB7, orig46 @0x90026FE5, orig47
// @0x90026FF4, orig58 @0x90027256, orig59 @0x90027265, orig78-4b00 @0x900267BA. Only 0047 and 0059
// test the unlock flag first (btst 0x10, orig47 @0x90026FCC and @0x9002A5A1 in the 3B 06 handler;
// orig59 @0x9002723D, @0x9002A812), which is why JungleFlasher unlocks those groups.
//
// 0078/0079 (JungleFlasher's "79 / 78" group, one read routine): stock firmware makes E7 'HIT' 01,
// 02, 03 (RAM read/write) and CC (RAM poke) an error (orig79-4b00 dispatcher @0x9002573E, stubs
// @0x90025823 and @0x90025A4C; the same in all eight stock builds). 0078 needs no unlock, so its
// flash reads like 0032-0058. 0079's 3B 06 and upload handlers test bit 0x10 of 0x5BD
// (@0x90029FE0, @0x900267A1), which nothing in the firmware sets and the poke can't reach: only code
// on a disc can (JungleFlasher's "79 Unlock" audio CD; the 21256 kernel's XGD3 runtime patch also
// runs code read from the disc). So 0079 could only be checked with that CD in the drive. The key
// write is safe on every known 0078/0079 build, so there the check only reports custom firmware.
//
// HIT_79_UNLOCK: 1 covers 0079 (checked only with the 79 Unlock CD in the drive). The unlock never
// worked on the 360 (HITACHI_79_UNLOCK.md: the hardware runs, what's known and what to try next),
// so it's off: a 0079 isn't covered, shows as known-good and pairs like any other safe drive. The
// code stays and still compiles; nothing reaches it while this is 0.
#define HIT_79_UNLOCK 0

static const HIT_GROUP kHitGroups[] = {
    { {"0032", "0040"}, "0032/0040", kHitRead32, 0,            0x059A, 0,      1, 0 },
    { {"0036", 0      }, "0036",      kHitRead36, 0,            0x0596, 0,      1, 0 },
    { {"0046", "0047"}, "0046/0047", kHitRead47, kHitUnlock47, 0x059E, 0x05A5, 1, 0 },
    { {"0058", "0059"}, "0058/0059", kHitRead59, kHitUnlock59, 0x05A2, 0x05A9, 1, 0 },
    { {"0078", 0      }, "0078",      kHitRead79, 0,            0,      0,      0, 0 },
#if HIT_79_UNLOCK
    { {"0079", 0      }, "0079",      kHitRead79, 0,            0,      0,      0, 1 },
#endif
};

// Result of the last check this session, used to gate pairing (DvdPair_PairConnectedDrive).
static int  s_hitChecked;       // a check has run
static int  s_hitVerified;      // ...and pairing is allowed (HITACHI_FW_CHECK.PairAllowed)
static char s_hitRevision[5];   // revision it ran on

// Flash image being read; each 1 KB chunk is transferred straight into it.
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
    return g && g->NeedsDisc;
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

// CDB E7 'H' 'I' 'T' <sub>: the Hitachi debug commands.
static void HitInitCdb(ODD_SCSI_REQUEST* req, unsigned char sub)
{
    req->Cdb[0] = 0xE7; req->Cdb[1] = 'H'; req->Cdb[2] = 'I'; req->Cdb[3] = 'T';
    req->Cdb[4] = sub;
}

// JungleFlasher sends these commands without looking at the drive's status (it only checks that
// DeviceIoControl succeeded). Do the same: accept a check condition, fail on a transport error.
// What they were meant to do is checked by reading the drive's flags back afterwards.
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

// E7 'HIT' 30 90 90 D0 01: enable all commands ("Mode B"). Same CDB as JungleFlasher's "Send
// Mode-B" and the kernel's SataCdRomHLDSEnableAllCommands [21256 xboxkrnld], which checks the
// status. Nothing turns this off again: the kernel never does (it leaves 0078/0079 drives in
// this mode after an XGD3 disc), and the firmware only clears the flag in its power-on init
// (orig47 @0x90006662, reached only from the entry point at 0x90006041).
static DVDP_STATUS HitModeB(void* h)
{
    ODD_SCSI_REQUEST req;
    OddInitRequest(&req, 0, 0, 0);
    HitInitCdb(&req, 0x30);
    req.Cdb[5] = 0x90; req.Cdb[6] = 0x90; req.Cdb[7] = 0xD0; req.Cdb[8] = 0x01;
    return OddIoctl(h, &req);
}

// MODE SELECT(10) 55 10, 8-byte header 00 06 00..: "Enable Execute". Up to three tries if the
// command doesn't get through. [JungleFlasher method_383]
static DVDP_STATUS HitEnableExecute(void* h)
{
    __declspec(align(4)) unsigned char header[8] = { 0x00, 0x06, 0, 0, 0, 0, 0, 0 };
    ODD_SCSI_REQUEST req;
    OddInitRequest(&req, 0, header, sizeof(header));
    req.Cdb[0] = SCSI_MODE_SELECT10;
    req.Cdb[1] = 0x10;
    req.Cdb[8] = sizeof(header);
    DVDP_STATUS st = 0;
    for (int i = 0; i < 3; ++i) {
        st = HitIoctlIgnoreSense(h, &req);
        if (DVDP_SUCCESS(st))
            break;
    }
    return st;
}

// 0046/0047, 0058/0059: poke the unlock routine into RAM 0x80000000 one byte at a time
// (E7 'HIT' CC <byte> 00 00 <address>), enable execute, then run it with MODE SELECT
// 55 10 00 'H' 'L' 00 01 .. 01 (no data). [JungleFlasher method_383]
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

// E7 'HIT' 3B 06 00 00 00 00 <len16>: upload `length` bytes of code to RAM 0x80000000. The last
// two bytes carry a 16-bit checksum: 0x10000 minus the byte sum of the rest, little-endian.
// The drive must answer with good status: a failed upload must not be followed by an execute.
// [JungleFlasher method_396]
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

// E7 'HIT' 3B 07 00 00 00 00 00 01: run the uploaded code; it returns one chunk of flash. The
// same command as the kernel's SataCdRomHLDSJumpToRam [21256 xboxkrnld]. [JungleFlasher method_396]
static DVDP_STATUS HitExecute(void* h, void* buffer, unsigned long length)
{
    ODD_SCSI_REQUEST req;
    OddInitRequest(&req, 1, buffer, length);
    HitInitCdb(&req, 0x3B);
    req.Cdb[5]  = 0x07;
    req.Cdb[11] = 0x01;
    return OddIoctl(h, &req);
}

// Bare MODE SELECT(10) (55 00 .., no data): "Disable Execute". In execute mode the firmware hands
// MODE SELECT to the upload handler, which clears execute mode when CDB bytes 3-4 aren't 'HL'
// and reports an error either way, so a check condition is expected. Outside execute mode it's
// an empty MODE SELECT. Up to two tries if it doesn't get through. [JungleFlasher method_399]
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

// 0078: the execute flag can't be read back (E7 'HIT' 01 is an error on 0078/0079), so send the
// bare MODE SELECT again and look at the answer. Outside execute mode the firmware takes it as an
// empty parameter list and returns good status (orig78-4b00 @0x90025D0C, @0x90025D76). In execute
// mode it goes to the upload handler, which clears the flag and reports error 0x0B (@0x900267B5),
// sense 5/26/00 (table @0x9003C270). Up to three tries; good status means execute mode is off.
// Returns 0 (off), 1 (still rejected) or -1 (no answer). The tool's own step, not JungleFlasher's.
static int HitConfirmExecuteOff(void* h)
{
    for (int i = 0; i < 3; ++i) {
        ODD_SCSI_REQUEST req;
        OddInitRequest(&req, 0, 0, 0);
        req.Cdb[0] = SCSI_MODE_SELECT10;
        DVDP_DRIVE_ERROR saved = s_lastError;
        int rejected;
        DVDP_STATUS st = OddIoctlEx(h, &req, &rejected);
        DVDP_TRACE("  [trace] confirm execute mode off: 0x%08X\n", (unsigned)st);
        if (DVDP_SUCCESS(st))
            return 0;
        if (!rejected)
            return -1;
        s_lastError = saved;                  // expected while execute mode is still on
    }
    return 1;
}

// E7 'HIT' 01 00 <address> <len16>: read drive RAM. The CDB of the kernel's
// SataCdRomSendE7ReadWrite [21256 xboxkrnld], which reads RAM 0x9AC/0x9B0 this way on
// 0046-0059 in Xbox mode, and of JungleFlasher's "Classic Ram Peek" (method_395).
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
static int s_hitCdOrder;     // HITACHI_CD_ORDER_* from the last disc check, 0 if none found

// The unlock routine behind a nop (0xCB), in the audio as read or with each 16-bit sample
// byte-swapped. Image.cue says BINARY (little-endian samples, the disc's own order) and holds the
// routine as is, so a good burn reads back unswapped; the caller records which order matched.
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

// Is the disc in the drive JungleFlasher's 79 Unlock CD? Every track must be audio (READ TOC 43,
// format 0, MSF, as the kernel's SataCdRomStartReadTOC builds it [21256 xboxkrnld @0x800C69B0]),
// and its first sectors (READ CD BE, CD-DA, flags F0, as SataCdRomStartRawRead does for CD-DA
// [@0x800C6D58]) must hold the unlock routine. It repeats every few hundred bytes all through the
// audio, so the drive's read offset doesn't matter. This keeps the drive from ever running
// another CD's audio as code. The tool's own step: JungleFlasher plays whatever is in the drive.
static DVDP_STATUS HitCheckUnlockDisc(void* h, int* outKind)
{
    *outKind = HITACHI_DISC_NOT_AUDIO;
    s_hitCdOrder = 0;
    __declspec(align(4)) unsigned char toc[4 + 8 * 100];     // the kernel's limit, 804 bytes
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
        // The drive sends only the TOC it has (20 bytes for one track), less than the 804 asked
        // for, so the read always ends this way, with the TOC in the buffer. The kernel's own
        // READ TOC takes it as success (SataCdRomFinishGenericWithOverrun [21256 xboxkrnld
        // @0x800C6998]), and so does this; the TOC's length field says how much is there.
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

// Close *h and open the drive again. *h is 0 if the open fails.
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

// send(*h), and if the volume under *h was dismounted (the request never reached the drive), open
// the drive again and resend, twice at most. A dismount needs a media change, so the new handle
// stays good unless the tray moves again.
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

// The 79 Unlock's last command: E7 'HIT' 3B 07, byte 11 = 1, no data: run what's at 0x80000000.
// [JungleFlasher method_389]
static DVDP_STATUS HitRunBuffer(void* h)
{
    ODD_SCSI_REQUEST req;
    OddInitRequest(&req, 0, 0, 0);
    HitInitCdb(&req, 0x3B);
    req.Cdb[5]  = 0x07;
    req.Cdb[11] = 0x01;
    return OddIoctl(h, &req);
}

// How long the 79 Unlock CD plays before the pause, and how far it must have got. 0x80000000 is
// slot 0 of the drive's CD ring (87 slots of 0xAC8 bytes at DRAM 0, raw sector first; orig79
// rd_stop_and_flush @0x9001E2C9 resets both ring indexes to 0), and play fills the ring from
// wherever its write slot is, at 1x (75 sectors/s). JungleFlasher's 500 ms ("Delay79" default,
// user-adjustable) fills about 40 slots, so it reaches slot 0 only when the ring starts near it,
// as after a fresh disc insert on a PC. On the 360 the disc check below and the system's own look
// at the inserted CD can leave the write slot elsewhere; that's the likely reason a 500 ms play
// left 0x80000000 without the routine on the first 0079 run that got that far (the unlock flag
// stayed clear). 2 s plays about 150 sectors, so every slot is rewritten with the
// CD's audio, which is nops, zeros (clr d0) and the routine (79_Unlock Image.bin: 72% 0xCB, the
// routine every 544 bytes), so wherever 0x80000000 falls, it runs into a copy. The 299-sector play
// lasts 4 s.
#define HIT_79_PLAY_MS      2000
#define HIT_79_MIN_PLAYED   100       // sectors: more than the ring's 87 slots

static char s_hitPlayStep[80];
static unsigned long s_hitPlayedTo;      // last play position read (HitPlayPosition), for the report
static unsigned char s_hitAudioStatus;
static int           s_hitPlayRead;

// READ SUB-CHANNEL (42), SubQ, format 1 (current position), LBA form, 16 bytes: the audio status
// (0x12 = paused) and the absolute LBA the play got to. Mode B only, which the check has sent. Not
// a play-ending command while paused (it stops only a play in progress, 0x5AE bit 0x80).
static DVDP_STATUS HitPlayPosition(void* h, unsigned char* audioStatus, unsigned long* lba)
{
    __declspec(align(4)) unsigned char resp[16];
    memset(resp, 0, sizeof(resp));
    ODD_SCSI_REQUEST req;
    OddInitRequest(&req, 1, resp, sizeof(resp));
    req.Cdb[0] = 0x42;
    req.Cdb[2] = 0x40;                                 // SubQ
    req.Cdb[3] = 0x01;                                 // current position
    req.Cdb[8] = sizeof(resp);
    DVDP_STATUS st = OddIoctl(h, &req);
    *audioStatus = resp[1];
    *lba = ((unsigned long)resp[8] << 24) | ((unsigned long)resp[9] << 16) |
           ((unsigned long)resp[10] << 8) | resp[11];
    DVDP_TRACE("  [trace] 79 Unlock CD: audio status %02X, position %lu\n", resp[1], *lba);
    return st;
}

// How the 79 Unlock CD is stopped between the pause and 55 10. The spindle must be stopped before
// 3B 07: run with the CD still in and paused, 3B 07 came back good and then the drive stopped
// answering (every later command timed out) until it was powered off (hardware run 6).
//   HIT_79_STOP_EJECT: JungleFlasher's order: eject (1B, LoEj), wait 2 s, open the drive again.
//     On the 360 the flag never got set this way (runs 3-5; run 5 with the whole ring refilled
//     and every command answered good), so whatever replaced the audio at 0x80000000 came after
//     the pause, and the tray opening sets off 360-side activity a PC doesn't have (the volume
//     dismount, the handle opened again).
//   HIT_79_STOP_SPIN: spindle stop (1B, no LoEj, no Start), wait 2 s; the tray stays shut, so the
//     360 sees no media removal. orig79 ssu_stop (@0x9002B261) only stops the read engine (on a
//     CD that ends audio play), clears the read state and sets power state 0, so the spindle
//     spins down after the good status. The CD is ejected after the unlock is confirmed, before
//     the flash read uploads its routine to 0x80000000.
#define HIT_79_STOP_EJECT 1
#define HIT_79_STOP_SPIN  2
#define HIT_79_STOP       HIT_79_STOP_SPIN

// How the 79 Unlock CD's audio gets into the ring before 3B 07.
//   HIT_79_FILL_PLAY: JungleFlasher's way, PLAY AUDIO then pause (HitFillByPlay), stopped as
//     HIT_79_STOP says. On the 360 the flag was never set, whether the CD was then ejected or
//     stopped (runs 3-5, 7), even with the play past every slot of the ring. Most likely PLAY
//     never stores the samples: orig79 plays in decoder read mode 6 (cdrd_switch_to_audio,
//     0x5AE bit 0x80) and READ CD reads audio in mode 5, and all the firmware reads back from a
//     slot during play is its sub-code. Then slot 0 keeps the last READ CD's audio, and the disc
//     check's READ CD of LBA 0 starts there: sector 0, zeros then music, the one early sector
//     that runs into no routine.
//   HIT_79_FILL_READ: READ CD of sectors 10-129 (HitFillByRead), then a spindle stop.
#define HIT_79_FILL_PLAY 1
#define HIT_79_FILL_READ 2
#define HIT_79_FILL      HIT_79_FILL_READ

// Eject the 79 Unlock CD (1B, LoEj without Start), wait 2 s, and open the drive again: once the
// tray opens, the 360 dismounts the disc's volume (from outside the kernel; nothing in it calls
// IoDismountVolumeByName), and every request on a handle opened before that then fails with
// STATUS_VOLUME_DISMOUNTED without reaching the drive (RawxPassIrpDownToTargetDevice,
// OdfxFsdDeviceControl [21256 xboxkrnld]). JungleFlasher, on Windows, keeps its handle.
static DVDP_STATUS HitEjectAndReopen(void** h, const char** failedStep)
{
    ODD_SCSI_REQUEST req;
    OddInitRequest(&req, 0, 0, 0);
    req.Cdb[0] = 0x1B;
    req.Cdb[4] = 0x02;                                 // LoEj without Start: eject
    DVDP_STATUS st = OddIoctl(*h, &req);
    if (!DVDP_SUCCESS(st)) {
        *failedStep = "eject the 79 Unlock CD (1B)";
        return st;
    }
    HitSleep(2000);
    st = HitReopen(h);
    if (!DVDP_SUCCESS(st))
        *failedStep = "open the drive again after the eject";
    return st;
}

#if HIT_79_FILL == HIT_79_FILL_PLAY
// HIT_79_FILL_PLAY: the first half of JungleFlasher's default ("automatic") 79 Unlock,
// Form1.method_389 (method_390 sends the same commands over ATA): play the CD from LBA 0 (PLAY
// AUDIO(12) A5, 0x12B sectors) so its audio fills the drive's buffer at 0x80000000 and pause it
// (4B; after 2 s here, 500 ms there, see HIT_79_PLAY_MS). JungleFlasher then ejects it (1B,
// LoEj), waits 2 s, enables execute and runs the buffer (HitDiscUnlock). After the pause, the
// tool's own step: the play position must show the CD paused past sector HIT_79_MIN_PLAYED, or
// nothing is run (the drive never enters execute mode, so no power cycle is needed).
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
    if (!DVDP_SUCCESS(st)) {
        *failedStep = "pause the 79 Unlock CD (4B)";
        return st;
    }
    unsigned char audioStatus;
    unsigned long played;
    st = HitPlayPosition(h, &audioStatus, &played);
    if (!DVDP_SUCCESS(st)) {
        *failedStep = "read the play position (42)";
        return st;
    }
    s_hitPlayedTo    = played;
    s_hitAudioStatus = audioStatus;
    s_hitPlayRead    = 1;
    if (audioStatus != 0x12 || played < HIT_79_MIN_PLAYED) {
        sprintf_s(s_hitPlayStep, sizeof(s_hitPlayStep),
                  "79 Unlock CD played to sector %lu, audio status %02X", played, audioStatus);
        *failedStep = s_hitPlayStep;
        return (DVDP_STATUS)0xC0000001L;                // STATUS_UNSUCCESSFUL
    }
    return 0;
}
#endif

// HIT_79_FILL_READ: READ CD (BE, CD-DA, 2352 bytes a sector, as the disc check) of sectors
// HIT_79_READ_FIRST .. HIT_79_READ_FIRST + HIT_79_READ_COUNT - 1, HIT_CD_CHECK_SECTORS at a time.
// A READ CD has to keep the samples in the ring to send them, so after more than its 87 slots
// of sequential reads every slot holds this CD's audio, wherever the write slot started. The
// normal read path doesn't flush the ring (no rd_stop_and_flush in rd_req_new; orig79 callers
// are resets, attentions, REQUEST SENSE, uploads), so no single read can be aimed at slot 0.
// The range keeps the drive's read-ahead (up to 87 sectors past the last request) below sector
// 220, where 79_Unlock's music starts (Image.bin: sectors 1-219 are nops, zeros and the routine,
// sector 0 is zeros then music, 220-255 music, 256-299 silence).
//
// Every chunk must hold the routine in the disc's byte order (the drive runs its buffer as read),
// and each sector is checked the way 3B 07 would run it from slot 0: past the zeros (clr d0) and
// nops (0xCB) from its first byte, the whole routine must follow within the sector. How many
// pass is reported (s_hitFillRunnable); a few may land mid-routine, so it isn't required.
#define HIT_79_READ_FIRST  10
#define HIT_79_READ_COUNT  120

static int s_hitFillRunnable;   // sectors read by HitFillByRead that run into the routine
static int s_hitFillRead;       // sectors read by HitFillByRead

static int HitSectorRunsRoutine(const unsigned char* p)
{
    unsigned long i = 0;
    while (i < HIT_CD_SECTOR && (p[i] == 0x00 || p[i] == 0xCB))
        ++i;
    return i + sizeof(kHitUnlock79) <= HIT_CD_SECTOR &&
           memcmp(p + i, kHitUnlock79, sizeof(kHitUnlock79)) == 0;
}

static DVDP_STATUS HitFillByRead(void* h, const char** failedStep)
{
    s_hitFillRunnable = 0;
    s_hitFillRead = 0;
    int logged = s_logOn;
    DVDP_STATUS st = 0;
    for (unsigned long lba = HIT_79_READ_FIRST;
         lba < HIT_79_READ_FIRST + HIT_79_READ_COUNT; lba += HIT_CD_CHECK_SECTORS) {
        memset(s_hitCd, 0, sizeof(s_hitCd));
        ODD_SCSI_REQUEST req;
        OddInitRequest(&req, 1, s_hitCd, sizeof(s_hitCd));
        req.Cdb[0] = 0xBE;
        req.Cdb[1] = 0x04;                             // expected sector type: CD-DA
        PutBE32(&req.Cdb[2], lba);
        req.Cdb[8] = HIT_CD_CHECK_SECTORS;
        req.Cdb[9] = 0xF0;                             // 2352 bytes per sector
        st = OddIoctl(h, &req);
        s_logOn = 0;                                   // the unlock log shows the first read only
        s_quietTrace = 1;
        if (!DVDP_SUCCESS(st)) {
            *failedStep = "read the 79 Unlock CD into the buffer (BE)";
            break;
        }
        if (!HitHasUnlockCode(s_hitCd, sizeof(s_hitCd), 0)) {
            *failedStep = "79 Unlock CD: no routine in the sectors read";
            st = (DVDP_STATUS)0xC0000014L;                // STATUS_UNRECOGNIZED_MEDIA
            break;
        }
        for (int k = 0; k < HIT_CD_CHECK_SECTORS; ++k)
            s_hitFillRunnable += HitSectorRunsRoutine(s_hitCd + k * HIT_CD_SECTOR);
        s_hitFillRead += HIT_CD_CHECK_SECTORS;
    }
    s_quietTrace = 0;
    s_logOn = logged;
    DVDP_TRACE("  [trace] 79 Unlock CD read into the buffer: %d of %d sectors run into the routine\n",
               s_hitFillRunnable, s_hitFillRead);
    return st;
}

// Fill the drive's CD ring with the 79 Unlock CD's audio (HIT_79_FILL), stop the CD (HIT_79_STOP;
// a READ CD fill always stops the spindle, the tray stays shut), then enable execute and run
// the buffer: E7 'HIT' 3B 07, no data. 3B 07 only needs execute mode on (orig79 @0x9002A1E1),
// calls 0x80000000 (DRAM 0, the ring's first slot: copy_from_dram @0x90033748 reads DRAM as
// 0x80000000 | offset) with interrupts off and returns good whatever ran; the CD's code sets the
// unlock flag, 0x5BD bit 0x10, which nothing in the firmware clears again. Like JungleFlasher,
// stop at the first command the drive rejects (55 10's answer aside, as there). 55 10 and 3B 07
// are resent on a new handle if the volume was dismounted under it (HitSendReopening). *h is the
// handle to use afterwards (0 if it couldn't be opened).
static DVDP_STATUS HitDiscUnlock(void** h, const char** failedStep)
{
    ODD_SCSI_REQUEST req;
#if HIT_79_FILL == HIT_79_FILL_PLAY
    DVDP_STATUS st = HitFillByPlay(*h, failedStep);
#else
    DVDP_STATUS st = HitFillByRead(*h, failedStep);
#endif
    if (!DVDP_SUCCESS(st))
        return st;
#if HIT_79_FILL == HIT_79_FILL_PLAY && HIT_79_STOP == HIT_79_STOP_EJECT
    st = HitEjectAndReopen(h, failedStep);
#else
    OddInitRequest(&req, 0, 0, 0);
    req.Cdb[0] = 0x1B;                                 // no LoEj, no Start: stop the spindle
    st = OddIoctl(*h, &req);
    if (!DVDP_SUCCESS(st))
        *failedStep = "stop the 79 Unlock CD (1B)";
    else
        HitSleep(2000);                                // the status comes before the spin-down
#endif
    if (!DVDP_SUCCESS(st))
        return st;
    st = HitSendReopening(h, HitEnableExecute);
    if (!DVDP_SUCCESS(st)) {
        *failedStep = "enable execute (55 10)";
        return st;
    }
    st = HitSendReopening(h, HitRunBuffer);
    if (!DVDP_SUCCESS(st))
        *failedStep = "run the 79 Unlock code (E7 3B 07)";
    return st;
}

// A chunk still holding JungleFlasher's fill means the read routine sent nothing back, e.g. after
// an upload the drive turned down without an error (0079's 3B 06 handler just returns without the
// unlock flag, @0x9002A00B). Flash never holds 1 KB of 0x30: erased flash reads 0x74.
static int HitAllFill(const unsigned char* p, unsigned long length)
{
    for (unsigned long i = 0; i < length; ++i)
        if (p[i] != 0x30)
            return 0;
    return 1;
}

// Read 0x5000-0x3E7FF into s_hitFlash, one chunk per upload + execute. The first upload sends
// the whole routine; later ones only resend its first 20 bytes, which hold the parameters
// (JungleFlasher does the same: its routine branches over bytes 17-19).
static DVDP_STATUS HitReadFlash(void* h, const HIT_GROUP* g, const char** failedStep)
{
    static __declspec(align(4)) unsigned char code[384];
    memcpy(code, g->Read, sizeof(code));
    PutLE32(code + 2, HIT_CHUNK);

    const int total = (HIT_READ_HI - HIT_READ_LO) / HIT_CHUNK;
    unsigned long sendLength = sizeof(code);
    unsigned long offset = HIT_READ_LO;
    DVDP_STATUS st = 0;
    s_quietTrace = 1;
    for (int n = 0; n < total; ++n) {
        offset = HIT_READ_LO + (unsigned long)n * HIT_CHUNK;
        PutLE32(code + 11, HIT_FLASH_WINDOW + offset);
        st = HitUpload(h, code, sendLength);
        if (!DVDP_SUCCESS(st)) { *failedStep = "upload read routine (E7 3B 06)"; break; }
        memset(s_hitFlash + offset, 0x30, HIT_CHUNK);   // JungleFlasher's fill
        st = HitExecute(h, s_hitFlash + offset, HIT_CHUNK);
        if (!DVDP_SUCCESS(st)) { *failedStep = "run read routine (E7 3B 07)"; break; }
        if (HitAllFill(s_hitFlash + offset, HIT_CHUNK)) {
            st = (DVDP_STATUS)0xC0000185L;                // STATUS_IO_DEVICE_ERROR
            *failedStep = "read routine returned no data";
            break;
        }
        sendLength = 20;
    }
    s_quietTrace = 0;
    if (!DVDP_SUCCESS(st))
        DVDP_TRACE("  [trace] flash read stopped at offset 0x%05lX\n", offset);
    return st;
}

// Stock means: code identical to JungleFlasher's stock image for this revision, nothing in
// 0x5000-0x5FFF (where stealth firmware keeps its code), and the checksum word set and adding up,
// as on a factory drive or after a full JungleFlasher restore. JungleFlasher itself treats a
// zero word ("Master Checksum") as a modded drive and warns about non-stock code with the word
// set, so the checksum alone isn't enough. Any custom firmware is refused, stealth or not.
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
            out->StockCode = 1;                          // 0078/0079: four stock builds each
            break;
        }
        out->StockCode = 0;
    }

    out->ChecksumWord = GetLE32(f + HIT_CK_WORD);
    unsigned long sum = 0;
    for (unsigned long o = HIT_CK_LO; o < HIT_READ_HI; o += 4)
        sum += GetLE32(f + o);
    out->ChecksumSum = sum;

    // Erased flash reads as 0x74 (JungleFlasher's reference images use 0xFF). On stock firmware the
    // parameter sector's contents (record, key, vendor block) all sit below 0x5000.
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

DVDP_STATUS Odd_CheckHitachiFirmware(const DVD_DRIVE_INFO* di, HITACHI_FW_CHECK* out)
{
    memset(out, 0, sizeof(*out));
    s_logCount = 0;
    out->Result      = HITACHI_FW_READ_FAILED;
    out->UnlockBit   = -1;
    out->ExecuteMode = -1;
    s_hitChecked  = 1;
    s_hitVerified = 0;
    memcpy(s_hitRevision, di->Revision, sizeof(s_hitRevision));

    const HIT_GROUP* g = HitFindGroup(di);
    if (!g) {
        out->FailedStep = "revision not covered";
        out->Status = (DVDP_STATUS)0xC00000BBL;           // STATUS_NOT_SUPPORTED
        return out->Status;
    }
    out->Group = g->Name;
    out->KeyWriteRisk = g->KeyWriteRisk;
    DVDP_TRACE("  [trace] Hitachi check: rev %s, group %s\n", di->Revision, g->Name);

    void* h = 0;
    DVDP_STATUS st = OddOpen(&h);
    if (!DVDP_SUCCESS(st)) {
        out->FailedStep = "open drive";
        out->Status = st;
        out->PairAllowed = !g->KeyWriteRisk;              // nothing was sent to the drive
        s_hitVerified = out->PairAllowed;
        return st;
    }

    const char* failed = 0;
    st = OddWaitReady(h);
    if (!DVDP_SUCCESS(st))
        failed = "wait for drive ready";
    if (!failed && g->NeedsDisc) {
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
    s_logOn = g->NeedsDisc;                               // Mode B .. unlock test (Odd_GetUnlockLog)
    s_hitPlayRead = 0;
    s_hitFillRead = 0;
    s_hitFillRunnable = 0;
    if (!failed) {
        st = HitModeB(h);
        if (!DVDP_SUCCESS(st))
            failed = "enable all commands (E7 30)";
    }
    int modeB = !failed;
    out->ModeB = modeB;
    if (!failed && g->NeedsDisc) {
        st = HitDiscUnlock(&h, &failed);
        out->PlayRead    = s_hitPlayRead;
        out->PlayedTo    = s_hitPlayedTo;
        out->AudioStatus = s_hitAudioStatus;
        out->FillRead     = s_hitFillRead;
        out->FillRunnable = s_hitFillRunnable;
        if (!failed) {
            // The unlock flag can't be read back (no RAM read on 0079), but without it the upload
            // handler reports error 0x0B and leaves execute mode on (orig79 @0x900267A1), and 3B 07
            // doesn't turn it off, so leaving it confirms the unlock. Reading without the flag
            // would be worse than useless: 3B 06 accepts nothing (@0x9002A00B), then 3B 07 runs
            // whatever the buffer holds.
            HitDisableExecute(h);
            int exec = HitConfirmExecuteOff(h);
            if (exec != 0) {
                failed = "79 Unlock didn't take (execute mode still on)";
                st = exec < 0 ? (DVDP_STATUS)0xC0000185L : (DVDP_STATUS)0xC0000010L;
            }
#if HIT_79_FILL != HIT_79_FILL_PLAY || HIT_79_STOP != HIT_79_STOP_EJECT
            // The flash read uploads its routine to 0x80000000, the CD ring's first slot, so the
            // CD must not be able to put anything more there: eject it now, as JungleFlasher has
            // by this point. The unlock flag stays set.
            if (!failed)
                st = HitEjectAndReopen(&h, &failed);
#endif
        }
    }
    s_logOn = 0;
    if (!failed && g->Unlock) {
        st = HitUnlock(h, g->Unlock);
        if (!DVDP_SUCCESS(st))
            failed = "unlock (E7 CC / 55 10 HL)";
    }
    if (!failed)
        st = HitReadFlash(h, g, &failed);

    // Leave execute mode and check that it's off, whatever happened after Mode B. Skipped after a
    // timeout: the drive isn't answering, and each command would wait out the timeout again.
    // After a failure the drive error shown is the failed step's, not the cleanup's.
    // On 0079 the handle may be one opened after the eject, or none if that open failed.
    DVDP_DRIVE_ERROR stepError = s_lastError;
    if (modeB && (unsigned)st != 0xC000016Bu && (h || DVDP_SUCCESS(HitReopen(&h)))) {
        DVDP_STATUS cs = HitSendReopening(&h, HitDisableExecute);
        DVDP_TRACE("  [trace] disable execute = 0x%08X\n", (unsigned)cs);
        if (g->ExecFlag) {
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
        } else {
            out->ExecuteMode = HitConfirmExecuteOff(h);
        }
    }
    if (h)
        NtClose(h);

    if (failed) {
        s_lastError = stepError;
        out->FailedStep = failed;
        out->Status = st;
    } else {
        HitClassify(di, out);
        DVDP_TRACE("  [trace] Hitachi check: result %d, stock code %d, 0x5000 erased %d, "
                   "word 0x%08lX, sum 0x%08lX\n", out->Result, out->StockCode, out->ParamErased,
                   out->ChecksumWord, out->ChecksumSum);
    }

    // 0032-0059: only stock firmware, with execute mode read back off. 0078/0079 (the key write is
    // safe on every known build): any result, as long as execute mode is confirmed off, or the
    // check never got as far as Mode B (nothing in the drive changed).
    if (g->KeyWriteRisk)
        out->PairAllowed = (out->Result == HITACHI_FW_STOCK && out->ExecuteMode == 0);
    else
        out->PairAllowed = (!modeB || out->ExecuteMode == 0);
    s_hitVerified = out->PairAllowed;
    return failed ? st : 0;
}

// GDR3120L 0032-0059 and 0078: the key may only be written after Odd_CheckHitachiFirmware allowed
// it (out->PairAllowed). Also refused while the last check this session didn't allow it,
// whatever INQUIRY says now (the drive is in Mode B after a check), and for any method.
// 0079 is only checked with the 79 Unlock CD (and only with HIT_79_UNLOCK), so without a check it
// pairs as before.
static int HitWriteAllowed(const DVD_DRIVE_INFO* di)
{
    const HIT_GROUP* g = HitFindGroup(di);
    if (!s_hitChecked)
        return !g || g->NeedsDisc;
    return s_hitVerified && !strncmp(s_hitRevision, di->Revision, 4);
}

//==============================================================================
// Console-side (KeyVault) public helper.
//==============================================================================

#ifdef DVDP_TRACE_ENABLED
// Show what this console's hypervisor says about a key, and try reading it. The console
// serial (0x14) is the control: a stock hypervisor allows reading it but not the DVD key.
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
        // Say whether the key came back blank, without printing it.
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
// High-level flow.
//==============================================================================

DVDP_STATUS DvdPair_PairConnectedDrive(DVDP_ODD_METHOD method)
{
    DVD_DRIVE_INFO di;
    DVDP_STATUS st = Odd_DetectDrive(&di);
    if (!DVDP_SUCCESS(st))
        return st;                       // no drive / INQUIRY failed

    // Checked again in Odd_SetDriveKeyMethod; here so the KeyVault isn't read for nothing.
    if (!HitWriteAllowed(&di))
        return DVDP_STATUS_HITACHI_UNVERIFIED;

    if (method == DVDP_ODD_AUTO) {
        // Don't guess for a model that can use either method (checked first, because these
        // can also have unrecognized firmware) or an unrecognized firmware revision. Report
        // it so the caller can ask the user and re-call. Nothing written yet.
        if (di.AskMethod)
            return DVDP_STATUS_CHOOSE_METHOD;
        if (!di.KnownFirmware)
            return DVDP_STATUS_UNKNOWN_FIRMWARE;
        method = DVDP_ODD_OLD;
    }
    // (An explicit DVDP_ODD_OLD / _NEW overrides all of the above.)

    unsigned char key[DVDP_DVD_KEY_SIZE];
    st = Dvd_GetConsoleKey(key);
    if (!DVDP_SUCCESS(st))
        return st;
    return Odd_SetDriveKeyMethod(key, method);
}
