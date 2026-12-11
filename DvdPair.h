//------------------------------------------------------------------------------
// DvdPair.h - pair an Xbox 360 DVD drive (ODD) to the console.
// - From the 11775.3 Xenon recovery (default.xex); see PAIRING_ANALYSIS.md.
// - Reads the KeyVault DVD key (XeKeysGetKey) and writes it to the drive only.
// - XeKeys* are checked by the hypervisor: needs a devkit/test kit, or retail with a patched HV.
// - Drive<->console authentication pairing only; no copy protection or code signing.
//------------------------------------------------------------------------------
#ifndef DVDPAIR_H
#define DVDPAIR_H

#ifdef __cplusplus
extern "C" {
#endif

// NTSTATUS-style: >= 0 success.
typedef long DVDP_STATUS;

// AUTO path, unknown firmware revision: nothing written; re-call with OLD or NEW.
#define DVDP_STATUS_UNKNOWN_FIRMWARE  ((DVDP_STATUS)0xE0000001L)

// AUTO path, DG-16D4S/D5S or DL10N (controller varies): nothing written; re-call with OLD or NEW.
#define DVDP_STATUS_CHOOSE_METHOD     ((DVDP_STATUS)0xE0000002L)

typedef enum {
    DVDP_ODD_AUTO = 0,  // OLD, or defer to the caller (unknown fw, D4S/D5S/DL10N)
    DVDP_ODD_OLD,       // BB/30 unlock(FF) + BB/30 set  [recovery sub_920894C8]
    DVDP_ODD_NEW        // OLD + A5/10 authenticate      [recovery sub_92089088]
} DVDP_ODD_METHOD;

#define DVDP_DVD_KEY_SIZE   16
#define KV_INDEX_DVD_KEY    0x1A            // [recovery]
#define ODD_DEVICE_NAME     "\\Device\\CdRom0"
#define IOCTL_ODD_RAW_CMD   0x0004D014      // SCSI pass-through [recovery]

// --- Drive identification ---------------------------------------------------

// INQUIRY strings from the kernel's SataCdRom tables unless noted.
typedef enum {
    DVD_FAMILY_UNKNOWN = 0,
    DVD_FAMILY_SAMSUNG,         // "TSSTcorp" / "DVD-ROM TS-H943A"
    DVD_FAMILY_HITACHI,         // "HL-DT-ST" / "DVD-ROM GDR3120L"
    DVD_FAMILY_BENQ,            // "PBDS" / "VAD6038-64930C"; fw 6243 reports "SATA" / "DVD-ROM"
    DVD_FAMILY_LITEON_D2S,      // "PLDS" / "DG-16D2S"
    DVD_FAMILY_LITEON_D4S,      // "PLDS" / "DG-16D4S"
    DVD_FAMILY_LITEON_D5S,      // "DG-16D5S" (user-supplied, not in the kernel)
    DVD_FAMILY_HITACHI_DL10N    // "HL-DT-ST" / "DVD-ROM DL10N" (slim)
} DVD_DRIVE_FAMILY;

typedef struct _DVD_DRIVE_INFO {
    char             Vendor[9];     // INQUIRY 8..15
    char             Product[17];   // INQUIRY 16..31
    char             Revision[5];   // INQUIRY 32..35
    char             Inquiry28[29]; // the 28 bytes the recovery matches
    DVD_DRIVE_FAMILY Family;
    int              AskMethod;     // 1: D4S/D5S/DL10N, either method may apply
    int              KnownFirmware; // 1: Revision is known-good for Family
} DVD_DRIVE_INFO;

// INQUIRY and classify.
DVDP_STATUS Odd_DetectDrive(DVD_DRIVE_INFO* outInfo);

// --- High level -------------------------------------------------------------

// Detect the drive and write the KeyVault DVD key to it (KeyVault only read).
// - AUTO: OLD, or returns CHOOSE_METHOD / UNKNOWN_FIRMWARE without writing.
// - OLD/NEW: forced.
// - Any method: HITACHI_UNVERIFIED, without writing, for a covered GDR3120L the check didn't pass.
// - GDR3120L 0032-0059 the check found custom firmware on: written into the flash as
//   JungleFlasher's Manual Spoof does, whatever the method (Odd_GetHitachiKeyWrite).
DVDP_STATUS DvdPair_PairConnectedDrive(DVDP_ODD_METHOD method);

// Write the key with a given method (no KeyVault read). Same Hitachi gate and paths as above.
DVDP_STATUS Odd_SetDriveKeyMethod(const unsigned char key[DVDP_DVD_KEY_SIZE],
                                  DVDP_ODD_METHOD method);

// --- Building blocks ----------------------------------------------------------

// KeyVault DVD key (needs the patched HV: key 0x1A isn't readable otherwise).
DVDP_STATUS Dvd_GetConsoleKey(unsigned char outKey[DVDP_DVD_KEY_SIZE]);

// TEST UNIT READY: 1 = disc loaded or spinning up, 0 = no media (incl. open tray).
// Fails (with 0) if the answer can't be read.
DVDP_STATUS Odd_CheckDisc(int* outDiscPresent);

// MODE SENSE page 0x25 (drive key). Some drives reject it (5/24/00); says nothing about pairing.
DVDP_STATUS Odd_ReadDriveKey(unsigned char outKey[DVDP_DVD_KEY_SIZE]);

// Last failed drive command, for the UI. Expected answers (e.g. no media while waiting) aren't
// recorded. Clear before an operation, get after it fails.
typedef struct _DVDP_DRIVE_ERROR {
    int           Valid;      // 0: nothing failed since the clear
    const char*   Step;       // name where the CDB is ambiguous (e.g. unlock vs set key), else 0
    unsigned char Cdb[6];
    DVDP_STATUS   Status;
    int           HasSense;   // 0: e.g. a timeout
    unsigned char SenseKey, Asc, Ascq;
} DVDP_DRIVE_ERROR;
void Odd_ClearLastError(void);
void Odd_GetLastError(DVDP_DRIVE_ERROR* out);

// --- Drive tray -------------------------------------------------------------------
// Only a GDR3120L in Mode B is asked (MECHANISM STATUS, START STOP UNIT); not the SMC, which
// misses tray moves in Mode B.

// 1 = the drive reports its tray open; 0 = closed, or not a GDR3120L in Mode B.
int Dvd_IsTrayOpen(void);

// Close the tray (1B LoEj + Start), then read it back. 1 once the drive reports it closed;
// a failed command is the last drive error.
int Dvd_CloseTray(void);

// --- Hitachi GDR3120L firmware check ------------------------------------------
// - 0032-0059: the drive's key write (BB/30) erases flash 0x4000-0x5FFF, where stealth CFW keeps
//   code (brick). Stock pairs with BB/30; custom firmware never gets it: the key is written into
//   flash sector 0x4000 as JungleFlasher's Manual Spoof does (user, 2026-12-11).
// - 0078/0079 (HIT_78_79_CHECK): key write safe on every build; the result is only reported.
//   0079 needs JungleFlasher's 79 Unlock CD.
// - Reads the flash as JungleFlasher 0.1.96 does. HITACHI.md, HITACHI_79_UNLOCK.md.

// A covered GDR3120L that isn't PairAllowed (or wasn't checked). Nothing written.
#define DVDP_STATUS_HITACHI_UNVERIFIED ((DVDP_STATUS)0xE0000003L)

// Custom-firmware key write: the flash read before writing isn't what it should be (revision
// fingerprint, the check's read, or a sector other than the key's changed). Nothing written.
#define DVDP_STATUS_HITACHI_DUMP_MISMATCH ((DVDP_STATUS)0xE0000004L)

// Custom-firmware key write: a flash read-back doesn't match what was written (the stability
// test, or the final compare).
#define DVDP_STATUS_HITACHI_VERIFY_FAILED ((DVDP_STATUS)0xE0000005L)

typedef enum {
    HITACHI_FW_STOCK = 0,      // stock code, 0x5000-0x5FFF erased, checksum set and good
    HITACHI_FW_CUSTOM,         // code differs, or 0x5000-0x5FFF not erased
    HITACHI_FW_BAD_CHECKSUM,   // stock code, checksum word 0 or wrong
    HITACHI_FW_READ_FAILED     // see FailedStep, Status
} HITACHI_FW_RESULT;

typedef struct _HITACHI_FW_CHECK {
    HITACHI_FW_RESULT Result;
    const char*   Group;          // JungleFlasher's group, e.g. "0046/0047"
    const char*   FailedStep;     // READ_FAILED only
    DVDP_STATUS   Status;
    int           StockCode;      // 0x6000-0x3E7FB matches the stock SHA-1
    int           ParamErased;    // 0x5000-0x5FFF all 0x74/0xFF
    unsigned long ChecksumWord;   // LE u32 at 0x3E7FC (0 = check disabled)
    unsigned long ChecksumSum;    // u32 sum of 0x6000-0x3E7FF (0 = good)
    int           ModeB;          // 1 once E7 30 succeeded (on until power-off)
    int           UnlockBit;      // 1/0, -1 unknown. 0032-0059: read from RAM; 0079: 1 once a
                                  // read chunk came back
    int           ExecuteMode;    // at the end: 1/0, -1 unknown. 0032-0059: read from RAM;
                                  // 0078/0079: left on, 1 once an upload was taken
    int           KeyWriteRisk;   // 1: 0032-0059 (BB/30 on stock only); 0: 0078/0079
    int           Fingerprint;    // 0032-0059: 1/0, JungleFlasher's revision fingerprint of the
                                  // read matches the INQUIRY revision; -1 not computed
    int           FlashKeyWrite;  // 1: CUSTOM 0032-0059 pairs with JungleFlasher's sector write:
                                  // fingerprint matches, execute mode read back
    int           PairAllowed;    // 0032-0059: STOCK and execute mode off, or FlashKeyWrite;
                                  // 0078/0079: unless the drive stopped answering
    int           CdOrder;        // 0079: HITACHI_CD_ORDER_*, 0 = not checked
} HITACHI_FW_CHECK;

// Byte order the 79 Unlock routine was found in. Only DISC can run.
#define HITACHI_CD_ORDER_DISC     1   // as in Image.bin: fe 80 bd 05 10 (bset 0x10,(0x5BD))
#define HITACHI_CD_ORDER_SWAPPED  2   // 16-bit samples swapped (bad burn?)

// 0079: each command from Mode B to the read's first upload/run, for the failure report.
typedef struct _DVDP_CMD_LOG_ENTRY {
    unsigned char Cdb[6];
    DVDP_STATUS   Status;         // before mapping from sense
    int           HasSense;
    unsigned char SenseKey, Asc, Ascq;
} DVDP_CMD_LOG_ENTRY;
#define DVDP_CMD_LOG_MAX 20
// Copies up to max entries; returns the count.
int Odd_GetUnlockLog(DVDP_CMD_LOG_ENTRY* out, int max);

// Revisions the check covers: 0032 0036 0040 0046 0047 0058 0059 (+ 0078 0079, HIT_78_79_CHECK).
int Odd_HitachiCheckApplies(const DVD_DRIVE_INFO* di);

// 0079 only: checked only with the 79 Unlock CD in; without it, not checked and pairs.
int Odd_HitachiCheckNeedsDisc(const DVD_DRIVE_INFO* di);

typedef enum {
    HITACHI_DISC_NOT_AUDIO = 0,   // no TOC or a data track
    HITACHI_DISC_OTHER_AUDIO,     // audio, no unlock code
    HITACHI_DISC_79_UNLOCK
} HITACHI_DISC_KIND;

// READ TOC + READ CD of the first sectors, after a ready wait. Read-only: safe with any disc.
DVDP_STATUS Odd_CheckHitachiUnlockDisc(int* outKind);

// Read flash 0x5000-0x3E7FF (the key sector is read only when pairing CFW) and classify it.
// - Mode B first (stays on until power-off).
// - 0079: disc check, then JungleFlasher's 79 Unlock (play, pause, eject, 55 10, 3B 07).
// - 0078/0079: JungleFlasher's STOP + 7 s before the read; nothing after (left in execute mode).
// - 230 upload/run pairs. Returns 0 once read (verdict in out->Result), else the failing status.
DVDP_STATUS Odd_CheckHitachiFirmware(const DVD_DRIVE_INFO* di, HITACHI_FW_CHECK* out);

// Progress callback (0 = none): the 0079 check, and the custom-firmware key write.
typedef enum {
    HITACHI_STEP_CD_EJECTED = 1,  // CD ejected; tray stays open (shut, it would refill the buffer)
    HITACHI_STEP_UNLOCKED,        // 3B 07 good, CD out; the flash read starts
    HITACHI_STEP_FLASH_READ,      // key write: reading the whole flash
    HITACHI_STEP_FLASH_TEST,      // key write: stability test on sector 0x3F000
    HITACHI_STEP_FLASH_WRITE,     // key write: writing sector 0x4000
    HITACHI_STEP_FLASH_VERIFY     // key write: reading the whole flash back
} HITACHI_STEP;
typedef void (*HITACHI_PROGRESS_FN)(HITACHI_STEP step);
void Odd_SetHitachiProgress(HITACHI_PROGRESS_FN fn);

// The last pairing's custom-firmware key write (0032-0059 CFW). JungleFlasher's Manual Spoof
// ("Flashing Keys to"): STOP, unlock, read the flash, stability test on 0x3F000, write sector
// 0x4000 with the key at 0x4F00, read the flash back. HITACHI.md, "Pairing custom firmware".
typedef struct _HITACHI_KEY_WRITE {
    int         Used;             // 1: the last pairing went this way
    const char* FailedStep;       // 0 once written and read back (or AlreadySet)
    int         SectorsWritten;   // sector writes run (3B 07 sent); 0 = flash untouched
    int         AlreadySet;       // the flash already held this key: nothing written
} HITACHI_KEY_WRITE;
void Odd_GetHitachiKeyWrite(HITACHI_KEY_WRITE* out);

#ifdef __cplusplus
}
#endif
#endif // DVDPAIR_H
