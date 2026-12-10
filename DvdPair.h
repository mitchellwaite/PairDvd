//------------------------------------------------------------------------------
// DvdPair.h  -  Pair an Xbox 360 DVD drive (ODD) to the console from the dashboard.
//
// Reverse-engineered from the 11775.3 Xenon recovery (default.xex). See
// PAIRING_ANALYSIS.md for the full analysis.
//
// The console's KeyVault is only read (XeKeysGetKey); the key is written to the drive
// alone. XeKeys* are exported by BOTH retail and devkit kernels (by ordinal), and the
// kernel side is only a thin marshaller to the hypervisor, so enforcement lives in the
// HYPERVISOR, driven by the XEX's signed system flags. So this runs on:
//   - a devkit / test kit, or
//   - a retail console whose HV privilege checks are patched out (RGH/JTAG).
//
// This performs drive<->console authentication pairing (interop/repair). It does
// not touch disc copy protection or code signing.
//------------------------------------------------------------------------------
#ifndef DVDPAIR_H
#define DVDPAIR_H

#ifdef __cplusplus
extern "C" {
#endif

// NTSTATUS-style return. >= 0 success, < 0 failure (e.g. 0xC00000xx).
typedef long DVDP_STATUS;

// Returned by the AUTO pairing path when the drive's firmware revision is not in the
// known list: the caller should ask the user whether to try the OLD or NEW method and
// re-call with that method explicitly. (Customer-defined error code; DVDP_SUCCESS is false.)
#define DVDP_STATUS_UNKNOWN_FIRMWARE  ((DVDP_STATUS)0xE0000001L)

// Returned by the AUTO pairing path for a DG-16D4S, DG-16D5S or DL10N, which can have
// different controller chips running D2S firmware. Nothing is written: the caller should
// ask the user and re-call with DVDP_ODD_OLD or DVDP_ODD_NEW.
#define DVDP_STATUS_CHOOSE_METHOD     ((DVDP_STATUS)0xE0000002L)

// Which ODD key-set sequence to use.
typedef enum {
    DVDP_ODD_AUTO = 0,  // old path, or defer to the caller on unknown fw / D4S / D5S / DL10N
    DVDP_ODD_OLD,       // old path: BB/30 unlock(FF) + BB/30 set  (recovery sub_920894C8)
    DVDP_ODD_NEW        // new path: BB/30 unlock + BB/30 set + A5/10 authenticate (sub_92089088)
} DVDP_ODD_METHOD;

#define DVDP_DVD_KEY_SIZE   16

// KeyVault key index of the DVD authentication key (confirmed from recovery).
#define KV_INDEX_DVD_KEY    0x1A

// ODD command transport (confirmed from recovery).
#define ODD_DEVICE_NAME     "\\Device\\CdRom0"
#define IOCTL_ODD_RAW_CMD   0x0004D014

// --- Drive identification ---------------------------------------------------

typedef enum {
    DVD_FAMILY_UNKNOWN = 0,
    // Identifiers verified against this build's kernel SataCdRom driver unless noted.
    DVD_FAMILY_SAMSUNG,         // vendor "TSSTcorp", product "DVD-ROM TS-H943A", fw ms25/ms28
    DVD_FAMILY_HITACHI,         // vendor "HL-DT-ST", product "DVD-ROM GDR3120L", 12 known fw revs
    DVD_FAMILY_BENQ,            // "PBDS    "/"VAD6038-64930C"; fw-6243 units report "SATA"/"DVD-ROM"; fw 6243/6493/0442/0443
    DVD_FAMILY_LITEON_D2S,      // vendor "PLDS    ", product "DG-16D2S", fw 7485/8385/9345/0251
    DVD_FAMILY_LITEON_D4S,      // vendor "PLDS    ", product "DG-16D4S", fw 9504/0225/0272/0401/1071/J504
    DVD_FAMILY_LITEON_D5S,      // product "DG-16D5S", fw 1175/1532; not in the kernel tables
    DVD_FAMILY_HITACHI_DL10N    // vendor "HL-DT-ST", product "DVD-ROM DL10N" (slim), fw 0500/0502
} DVD_DRIVE_FAMILY;

typedef struct _DVD_DRIVE_INFO {
    char             Vendor[9];     // INQUIRY bytes 8..15  + NUL
    char             Product[17];   // INQUIRY bytes 16..31 + NUL
    char             Revision[5];   // INQUIRY bytes 32..35 + NUL
    char             Inquiry28[29]; // the raw 28-byte field the recovery matches + NUL
    DVD_DRIVE_FAMILY Family;
    int              AskMethod;     // 1 if the model can use either pairing method (D4S/D5S/DL10N)
    int              KnownFirmware; // 1 if Revision is a known-good rev for Family (else unknown)
} DVD_DRIVE_INFO;

// Send SCSI INQUIRY (0x12) to \Device\CdRom0 and classify the drive.
DVDP_STATUS Odd_DetectDrive(DVD_DRIVE_INFO* outInfo);

// --- High level -------------------------------------------------------------

// Detect the connected drive and write the console's KeyVault DVD key into it, using the
// given method. The KeyVault is only read, never changed.
// DVDP_ODD_AUTO uses the old path, but returns without writing anything so the caller can
// re-call with DVDP_ODD_OLD or DVDP_ODD_NEW in these cases:
//   - DVDP_STATUS_CHOOSE_METHOD: DG-16D4S, DG-16D5S or DL10N, on any console.
//   - DVDP_STATUS_UNKNOWN_FIRMWARE: unrecognized firmware revision.
// DVDP_ODD_OLD or DVDP_ODD_NEW force that sequence regardless of what was detected.
// Any method returns DVDP_STATUS_HITACHI_UNVERIFIED, without writing, for a GDR3120L 0032-0059
// or 0078 that Odd_CheckHitachiFirmware hasn't allowed to pair (and, with HIT_79_UNLOCK on in
// DvdPair.cpp, for a 0079 whose check, run only with the 79 Unlock CD, didn't allow it).
DVDP_STATUS DvdPair_PairConnectedDrive(DVDP_ODD_METHOD method);

// Write the DVD key to the drive using a specific sequence (no detection, no KeyVault).
DVDP_STATUS Odd_SetDriveKeyMethod(const unsigned char key[DVDP_DVD_KEY_SIZE],
                                  DVDP_ODD_METHOD method);

// --- Building blocks (exposed for testing) ---------------------------------

// Read the DVD key currently stored in the console KeyVault.
DVDP_STATUS Dvd_GetConsoleKey(unsigned char outKey[DVDP_DVD_KEY_SIZE]);

// Check whether a disc is in the drive (TEST UNIT READY). Sets *outDiscPresent to 1 if a disc
// is loaded or spinning up, 0 if the drive reports no media (including an open tray). Returns
// a failure status, with *outDiscPresent = 0, if the drive's answer couldn't be interpreted.
DVDP_STATUS Odd_CheckDisc(int* outDiscPresent);

// Drive-side: read the drive's current key / identity (MODE SENSE page 0x25).
// Not every drive supports this: some reject it with 0xC0000010 (sense 5/24h, invalid
// field in CDB). That says nothing about whether the drive can be paired.
DVDP_STATUS Odd_ReadDriveKey(unsigned char outKey[DVDP_DVD_KEY_SIZE]);

// The last drive command that failed, so the UI can show the drive's own error without tracing.
// Failures the code expects and handles (e.g. "no media" while waiting for the drive) aren't
// recorded. Odd_ClearLastError before an operation; Odd_GetLastError after it fails.
typedef struct _DVDP_DRIVE_ERROR {
    int           Valid;      // 0 = no drive command failed since the last clear
    const char*   Step;       // what was being sent, where the CDB doesn't say (e.g. unlock vs
                              // set key, both MODE SELECT 55), else 0
    unsigned char Cdb[6];     // first 6 CDB bytes (enough to tell E7 'HIT' subcommands apart)
    DVDP_STATUS   Status;     // NT status the command ended with
    int           HasSense;   // 1 if the drive returned sense data (else e.g. a timeout)
    unsigned char SenseKey, Asc, Ascq;
} DVDP_DRIVE_ERROR;
void Odd_ClearLastError(void);
void Odd_GetLastError(DVDP_DRIVE_ERROR* out);

// --- Hitachi GDR3120L firmware check ------------------------------------------
// On 0032-0059 the key write erases flash 0x4000-0x5FFF, where stealth custom firmware keeps
// code: pairing bricks those drives. This reads the flash the way JungleFlasher 0.1.96 does
// and checks that it's stock; any custom firmware is refused. 0078 and 0079 are read the same
// way, but the key write is safe on all their builds, so there the result is only reported.
// 0079 isn't covered: it can only be read after JungleFlasher's "79 Unlock" audio CD unlocks it,
// which doesn't work on the 360 yet (HIT_79_UNLOCK in DvdPair.cpp, off; HITACHI_79_UNLOCK.md).
// See HITACHI.md, "Detecting custom firmware".

// Returned by DvdPair_PairConnectedDrive and Odd_SetDriveKeyMethod for a covered GDR3120L that
// Odd_CheckHitachiFirmware hasn't allowed to pair (PairAllowed), or before any check has run.
// Nothing is written.
#define DVDP_STATUS_HITACHI_UNVERIFIED ((DVDP_STATUS)0xE0000003L)

// On 0032-0059 only HITACHI_FW_STOCK allows pairing; on 0078/0079 any result can (PairAllowed).
typedef enum {
    HITACHI_FW_STOCK = 0,      // stock code, 0x5000-0x5FFF erased, checksum word set and adding up
    HITACHI_FW_CUSTOM,         // code differs from stock, or 0x5000-0x5FFF isn't erased
    HITACHI_FW_BAD_CHECKSUM,   // stock code, but the checksum word is 0 or doesn't add up
    HITACHI_FW_READ_FAILED     // a step failed: see FailedStep and Status
} HITACHI_FW_RESULT;

typedef struct _HITACHI_FW_CHECK {
    HITACHI_FW_RESULT Result;
    const char*   Group;          // JungleFlasher's revision group, e.g. "0046/0047"
    const char*   FailedStep;     // the step that failed (HITACHI_FW_READ_FAILED), else 0
    DVDP_STATUS   Status;         // that step's status
    int           StockCode;      // 1 if 0x6000-0x3E7FB matches JungleFlasher's stock image (SHA-1)
    int           ParamErased;    // 1 if 0x5000-0x5FFF is erased (0x74/0xFF), as on stock
    unsigned long ChecksumWord;   // little-endian u32 at 0x3E7FC (0 = check disabled)
    unsigned long ChecksumSum;    // u32 sum of 0x6000-0x3E7FF (0 when the word is right)
    int           ModeB;          // 1 once "enable all commands" succeeded (stays on until power-off)
    int           UnlockBit;      // 0046-0059: unlock flag read back (1/0); -1 = n/a or unread
    int           ExecuteMode;    // execute mode after leaving it: 1 = still on, 0 = off, -1 = unknown
                                  // (read from RAM on 0032-0059; on 0078/0079, from a second
                                  // "disable execute", since their firmware has no RAM read)
    int           KeyWriteRisk;   // 1 (0032-0059): the key write bricks some custom firmware, so
                                  // only stock firmware may be paired. 0 (0078/0079): safe on every
                                  // build
    int           PairAllowed;    // 1 if the key may be written: stock with execute mode off
                                  // (0032-0059); execute mode off or never entered (0078/0079)
    int           CdOrder;        // 0079: where the disc check found the 79 Unlock routine:
                                  // HITACHI_CD_ORDER_*, 0 if the disc wasn't checked
    int           PlayRead;       // 0079: 1 if the play position was read after the pause
    unsigned long PlayedTo;       //   the absolute sector it showed (READ SUB-CHANNEL)
    unsigned char AudioStatus;    //   and the audio status (0x12 = paused)
    int           FillRead;       // 0079: sectors READ CD put in the drive's buffer (0 if none)
    int           FillRunnable;   //   how many of them, run from their first byte, reach the routine
} HITACHI_FW_CHECK;

// Byte order of the 79 Unlock routine in the audio READ CD returned. The drive runs its buffer as
// read, so only the disc's own order (as in 79_Unlock Image.bin) can work.
#define HITACHI_CD_ORDER_DISC     1   // as in the image: fe 80 bd 05 10 ... (bset 0x10,(0x5BD))
#define HITACHI_CD_ORDER_SWAPPED  2   // only with each 16-bit sample byte-swapped (a bad burn?)

// The drive's answer to each command of the last 79 Unlock (Odd_CheckHitachiFirmware on 0079),
// from Mode B to the test of the unlock flag, so a failure can be shown without tracing.
typedef struct _DVDP_CMD_LOG_ENTRY {
    unsigned char Cdb[6];
    DVDP_STATUS   Status;         // NT status, before any mapping from sense
    int           HasSense;       // 1 if the drive returned sense data
    unsigned char SenseKey, Asc, Ascq;
} DVDP_CMD_LOG_ENTRY;
#define DVDP_CMD_LOG_MAX 20
// Copies up to max entries to out; returns how many there are.
int Odd_GetUnlockLog(DVDP_CMD_LOG_ENTRY* out, int max);

// Nonzero for a GDR3120L revision the check covers: 0032, 0036, 0040, 0046, 0047, 0058, 0059
// and 0078 (what JungleFlasher's RAM upload reads; 0079 too with HIT_79_UNLOCK on).
int Odd_HitachiCheckApplies(const DVD_DRIVE_INFO* di);

// Nonzero for 0079 while HIT_79_UNLOCK is on (else always 0): the check can only read it with
// JungleFlasher's "79 Unlock" audio CD in the drive (Odd_CheckHitachiUnlockDisc). Without the CD
// there's no check, and pairing is allowed as on any other safe drive. Every other covered
// revision is checked with the drive empty.
int Odd_HitachiCheckNeedsDisc(const DVD_DRIVE_INFO* di);

typedef enum {
    HITACHI_DISC_NOT_AUDIO = 0,   // no TOC, or a data track: not an audio CD
    HITACHI_DISC_OTHER_AUDIO,     // an audio CD without the unlock code
    HITACHI_DISC_79_UNLOCK        // JungleFlasher's "79 Unlock" CD
} HITACHI_DISC_KIND;

// Which disc is in the drive (READ TOC, then READ CD of its first sectors). Waits for the drive
// to be ready first. Sends nothing else, so it's safe with any disc and any drive.
DVDP_STATUS Odd_CheckHitachiUnlockDisc(int* outKind);

// Read the drive's flash 0x5000-0x3E7FF (never the key sector) and classify it in *out. Sends
// "enable all commands" (Mode B) first; the drive stays in that mode until it loses power.
// On 0079 (HIT_79_UNLOCK only) it first checks that the disc is the 79 Unlock CD, reads part of
// it into the drive's buffer, stops it, runs its code (that's the unlock) and ejects it; the tray
// is left open.
// Takes a while (230 upload/run pairs). Returns 0 once the flash was read (the verdict is
// out->Result), else the failing step's status. A covered drive can only be paired after a
// check that sets out->PairAllowed.
DVDP_STATUS Odd_CheckHitachiFirmware(const DVD_DRIVE_INFO* di, HITACHI_FW_CHECK* out);

#ifdef __cplusplus
}
#endif
#endif // DVDPAIR_H
