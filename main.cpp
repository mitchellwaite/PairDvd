//------------------------------------------------------------------------------
// main.cpp - Xbox 360 DVD Drive Pairing Tool (text console)
// - ATG console, as the Simple 360 NAND Flasher; pairing in DvdPair.cpp.
// - Devkit/test kit, or retail with a patched HV (RGH/JTAG). See CLAUDE.md.
//------------------------------------------------------------------------------
#include <xtl.h>
#include "AtgConsole.h"
#include "AtgInput.h"
#include "AtgUtil.h"
#include "OutputConsole.h"

#include "DvdPair.h"   // C-linkage API
#include <string.h>

extern "C" VOID HalReturnToFirmware(DWORD mode);
#define HalReturnToFirmwareReboot 1

// Kernel version export
struct KRNL_VERSION { WORD Major, Minor, Build, Qfe; };
extern "C" __declspec(dllimport) KRNL_VERSION XboxKrnlVersion;
extern "C" DWORD MmGetPhysicalAddress(void* buffer);

typedef struct _XBOX_HARDWARE_INFO {
	DWORD Flags;
	unsigned char NumberOfProcessors;
	unsigned char PCIBridgeRevisionID;
	unsigned char Reserved[6];
	unsigned short BldrMagic;
	unsigned short BldrFlags;
} XBOX_HARDWARE_INFO;

extern "C" __declspec(dllimport) XBOX_HARDWARE_INFO XboxHardwareInfo;
#define XBOX_HARDWARE_FLAG_NOT_RETAIL   (1 << 4)   // set on devkit/test kernels

// freeboot/RGL syscall 0 backdoor
static int __declspec(naked) HvxGetVersions(unsigned int magic, int op,
                                            unsigned long long source,
                                            unsigned long long dest,
                                            unsigned long long length)
{
    __asm {
        li r0, 0
        sc
        blr
    }
}

// Patch HvxKeysGetKey to allow read access to all keyvault keys. This is present on FreeBoot
// by default but many flavours of RGL do not have this patch
static void PatchDevkitHypervisor()
{
    // Backdoor present? (op 1 returns 1). Without it the copy below would fault.
    if (HvxGetVersions(0x72627472, 1, 0, 0, 0) != 1) {
        dprintf("WARNING: HV syscall backdoor not available; skipping HvxKeysGetKey patch.\n");
        return;
    }

    unsigned char* buf = (unsigned char*)XPhysicalAlloc(0x1000, MAXULONG_PTR, 0, PAGE_READWRITE);
    if (!buf) {
        dprintf("WARNING: could not allocate a buffer for the HV patch.\n");
        return;
    }
    unsigned long long bufPhys = 0x8000000000000000ULL + (unsigned int)MmGetPhysicalAddress(buf);
    *(unsigned int*)buf = 0x48000030;    // ppc: b +0x30
    HvxGetVersions(0x72627472, 5, bufPhys, 0x8000010000000000ULL + 0x7DD4, 4);
    XPhysicalFree(buf);
    dprintf("Successfully applied HvxKeysGetKey patch\n");
}

static void CheckKernel()
{
    BOOL isDevkit = (XboxHardwareInfo.Flags & XBOX_HARDWARE_FLAG_NOT_RETAIL) != 0;
    if (!isDevkit)
        return;
    if (XboxKrnlVersion.Build < 17489) {
        dprintf("WARNING: devkit kernel %u is older than %u; this tool may not be supported.\n",
                XboxKrnlVersion.Build, 17489);
    } else {
        PatchDevkitHypervisor();
    }
}

static ATG::GAMEPAD* g_pad;

// Main screen (user): title, progress messages, rule, drive report + DVD key, rule, menu.
// Nothing else between the rules.
static void PrintRule()
{
    dprintf("--------------------------------------------------------------\n");
}

static const char* FamilyName(DVD_DRIVE_FAMILY f)
{
    switch (f) {
        case DVD_FAMILY_SAMSUNG:    return "Samsung (TSSTcorp)";
        case DVD_FAMILY_HITACHI:    return "Hitachi-LG";
        case DVD_FAMILY_BENQ:       return "BenQ (PBDS)";
        case DVD_FAMILY_LITEON_D2S: return "Lite-On DG-16D2S";
        case DVD_FAMILY_LITEON_D4S: return "Lite-On DG-16D4S";
        case DVD_FAMILY_LITEON_D5S: return "Lite-On DG-16D5S";
        case DVD_FAMILY_HITACHI_DL10N: return "Hitachi-LG DL10N";
        default:                    return "UNKNOWN";
    }
}

// Newly pressed buttons this frame.
static WORD PollButtons()
{
    g_pad = ATG::Input::GetMergedInput();
    return g_pad->wPressedButtons;
}

// So one press isn't read twice.
static void WaitAllReleased()
{
    for (;;) {
        g_pad = ATG::Input::GetMergedInput();
        if (g_pad->wButtons == 0)
            return;
        Sleep(16);
    }
}

static void PrintSavedDriveError(const DVDP_DRIVE_ERROR* e)
{
    if (!e->Valid)
        return;
    if (e->Step)
        dprintf("  Drive error 0x%08X in %s:\n", (unsigned)e->Status, e->Step);
    else
        dprintf("  Drive error 0x%08X:\n", (unsigned)e->Status);
    dprintf("    CDB %02X %02X %02X %02X %02X %02X, ", e->Cdb[0], e->Cdb[1], e->Cdb[2], e->Cdb[3],
            e->Cdb[4], e->Cdb[5]);
    if (e->HasSense)
        dprintf("sense %X/%02X/%02X\n", e->SenseKey, e->Asc, e->Ascq);
    else
        dprintf("no sense data\n");
}

// Last failed command (shown without tracing).
static void PrintDriveError()
{
    DVDP_DRIVE_ERROR e;
    Odd_GetLastError(&e);
    PrintSavedDriveError(&e);
}

static void ReportPairStatus(DVDP_STATUS st)
{
    if (st >= 0) {
        dprintf("  OK (0x%08X)\n", (unsigned)st);
    } else {
        dprintf("  FAILED (0x%08X)\n", (unsigned)st);
        PrintDriveError();
    }
}

// Nonzero if a disc is in. The check (except 0079) and pairing need an empty drive.
static int DiscPresent()
{
    int present = 0;
    Odd_ClearLastError();
    DVDP_STATUS st = Odd_CheckDisc(&present);
    if (st < 0) {
        dprintf("Couldn't check for a disc in the drive (0x%08X).\n", (unsigned)st);
        PrintDriveError();
    }
    return present;
}

static void PrintEjectDisc()
{
    dprintf("A disc is in the drive. Eject the disc, then re-run this program.\n");
}

// DiscPresent + eject message.
static int DiscInDrive()
{
    int present = DiscPresent();
    if (present)
        PrintEjectDisc();
    return present;
}

// Failed 0079 check: CD byte order, then each command's answer, 3 per line.
// - E7-30 Mode B, A5 play, 4B pause, 1B-02 eject, 55-10 enable execute, E7-3B07 run,
//   1B stop, E7-3B06 upload.
// - ok, sense key/ASC/ASCQ, or the NT status.
static void PrintUnlockLog(const HITACHI_FW_CHECK* c)
{
    if (c->CdOrder == HITACHI_CD_ORDER_DISC)
        dprintf("  79 CD: routine as on the disc\n");
    else if (c->CdOrder == HITACHI_CD_ORDER_SWAPPED)
        dprintf("  79 CD: routine found only BYTE-SWAPPED\n");
    DVDP_CMD_LOG_ENTRY log[DVDP_CMD_LOG_MAX];
    int n = Odd_GetUnlockLog(log, DVDP_CMD_LOG_MAX);
    for (int i = 0; i < n; ++i) {
        const DVDP_CMD_LOG_ENTRY* e = &log[i];
        dprintf("  ");
        if (e->Cdb[0] == 0xE7 && e->Cdb[4] == 0x3B)
            dprintf("E7-3B%02X", e->Cdb[5]);
        else if (e->Cdb[0] == 0xE7)
            dprintf("E7-%02X", e->Cdb[4]);
        else if (e->Cdb[0] == 0x55 && e->Cdb[1] == 0x10)
            dprintf("55-10");
        else if (e->Cdb[0] == 0x1B && e->Cdb[4])
            dprintf("1B-%02X", e->Cdb[4]);
        else
            dprintf("%02X", e->Cdb[0]);
        if (e->HasSense)
            dprintf(":%X/%02X/%02X", e->SenseKey, e->Asc, e->Ascq);
        else if (e->Status >= 0)
            dprintf(":ok");
        else
            dprintf(":%08X", (unsigned)e->Status);
        if (i % 3 == 2 || i == n - 1)
            dprintf("\n");
    }
}

// "Firmware:" line for a checked GDR3120L, and why pairing is off if it is. Returns PairAllowed.
static int PrintFirmwareCheck(const HITACHI_FW_CHECK* c, const DVDP_DRIVE_ERROR* err)
{
    switch (c->Result) {
        case HITACHI_FW_STOCK:
            dprintf("Firmware: STOCK\n");
            break;
        case HITACHI_FW_CUSTOM:
            // 78/79: user's wording. 0032-0059: the key goes in as JungleFlasher writes it.
            if (!c->KeyWriteRisk)
                dprintf("Firmware: CUSTOM (Pairing safe on 78/79)\n");
            else if (c->FlashKeyWrite)
                dprintf("Firmware: CUSTOM (key written the JungleFlasher way)\n");
            else
                dprintf("Firmware: CUSTOM\n");
            break;
        case HITACHI_FW_BAD_CHECKSUM:
            dprintf("Firmware: STOCK, checksum WRONG\n");
            dprintf("  word 0x%08lX, sum 0x%08lX\n", c->ChecksumWord, c->ChecksumSum);
            break;
        default:
            dprintf("Firmware: check FAILED (0x%08X)\n", (unsigned)c->Status);
            dprintf("  Step: %s\n", c->FailedStep);
            PrintSavedDriveError(err);
            PrintUnlockLog(c);
            break;
    }
    if (c->PairAllowed)
        return 1;
    if (c->KeyWriteRisk && c->Result == HITACHI_FW_CUSTOM && c->Fingerprint != 1) {
        // Not a build JungleFlasher's fingerprint knows: its write would abort too.
        // user's wording, hand-wrapped (the console breaks mid-word)
        dprintf("Custom firmware detected on Hitachi affected by the ixtreme\n");
        dprintf("set key bug. Please restore to stock firmware before\n");
        dprintf("attempting to use PairDvd\n");
    } else if (c->KeyWriteRisk && c->Result == HITACHI_FW_BAD_CHECKSUM) {
        dprintf("Use JungleFlasher's Fix Checksum before pairing this drive.\n");
    } else if (c->KeyWriteRisk && c->Result == HITACHI_FW_READ_FAILED) {
        dprintf("Pairing needs a successful firmware check. No key was\n");
        dprintf("written, so turning the console off and on is safe.\n");
    } else {
        // 0078/0079: refused only when the drive stopped answering
        dprintf("The drive stopped answering. No key was written,\n");
        dprintf("so turn the console off and on and try again.\n");
    }
    return 0;
}

static int s_unlockLineOpen;    // "Unlocking the drive..." awaits its result
static int s_cdEjected;

// 0079 progress: each result on its message's line (user's wording).
static void HitachiProgress(HITACHI_STEP step)
{
    if (step == HITACHI_STEP_CD_EJECTED) {
        s_cdEjected = 1;
    } else if (step == HITACHI_STEP_UNLOCKED && s_unlockLineOpen) {
        dprintf(" Unlocked, remove the unlock CD\n");
        s_unlockLineOpen = 0;
        dprintf("Reading the drive's firmware, please wait...\n");
    }
}

// Progress messages, then the opening rule and the drive report. Returns nonzero to offer pairing.
// - Covered GDR3120L: firmware check first (0079 only with the 79 Unlock CD; the check ejects it).
// - *outDiscIn: a disc is (still) in.
static int ShowDrive(int* outDiscIn)
{
    *outDiscIn = 0;
    DVD_DRIVE_INFO di;
    Odd_ClearLastError();
    DVDP_STATUS st = Odd_DetectDrive(&di);
    if (st < 0) {
        PrintRule();
        dprintf("No DVD drive detected (0x%08X).\n", (unsigned)st);
        PrintDriveError();
        return 0;
    }
    int discIn = DiscPresent();
    int checkApplies = Odd_HitachiCheckApplies(&di);
    int needsDisc = Odd_HitachiCheckNeedsDisc(&di);
    int discKind = HITACHI_DISC_NOT_AUDIO;
    DVDP_STATUS discSt = 0;
    if (needsDisc && discIn) {
        dprintf("Looking for the 79 Unlock CD, please wait...");
        Odd_ClearLastError();
        discSt = Odd_CheckHitachiUnlockDisc(&discKind);
        if (discSt < 0)
            dprintf(" Couldn't read it.\n");
        else if (discKind == HITACHI_DISC_79_UNLOCK)
            dprintf(" Found it.\n");
        else
            dprintf(" Not found.\n");
    }
    int runCheck = checkApplies && (needsDisc ? discKind == HITACHI_DISC_79_UNLOCK : !discIn);
    HITACHI_FW_CHECK c;
    if (runCheck) {
        if (needsDisc) {
            dprintf("Unlocking the drive, please wait...");
            s_unlockLineOpen = 1;
            s_cdEjected = 0;
        } else {
            dprintf("Reading the drive's firmware, please wait...\n");
        }
        Odd_ClearLastError();
        Odd_SetHitachiProgress(HitachiProgress);
        Odd_CheckHitachiFirmware(&di, &c);
        Odd_SetHitachiProgress(0);
        if (s_unlockLineOpen) {
            // stopped before the read; the report says where
            dprintf(s_cdEjected ? " Failed, remove the unlock CD\n" : " Failed\n");
            s_unlockLineOpen = 0;
        }
    }
    // Saved: DiscPresent clears it.
    DVDP_DRIVE_ERROR err;
    Odd_GetLastError(&err);
    if (runCheck && needsDisc)
        discIn = DiscPresent();                // still in if the check failed before the eject

    PrintRule();
    dprintf("Drive : %s %s rev %s\n", di.Vendor, di.Product, di.Revision);
    dprintf("Family: %s\n", FamilyName(di.Family));
    int canPair = !discIn;
    if (runCheck) {
        canPair = PrintFirmwareCheck(&c, &err) && !discIn;
    } else if (needsDisc && discSt < 0) {
        dprintf("Firmware: not checked (couldn't read the disc)\n");
        PrintSavedDriveError(&err);
    } else if (needsDisc && discIn) {
        dprintf("Firmware: not checked (disc isn't the 79 Unlock CD)\n");
    } else if (needsDisc) {
        dprintf("Firmware: known-good (not checked: no 79 Unlock CD)\n");
        dprintf("  To check it, re-run with the 79 Unlock CD in the drive.\n");
    } else if (checkApplies) {
        dprintf("Firmware: not checked (disc in drive)\n");
    } else {
        dprintf("Firmware: %s\n", di.KnownFirmware ? "known-good" : "UNRECOGNIZED");
    }
    if (di.AskMethod) {
        dprintf("Caution for slim DVD drives:\n");
        dprintf("- LTU2 drives use the 'old' pairing method\n");
        dprintf("- pairing may fail if the drive has a locked flash.\n");
        dprintf("- drive auth may fail after pairing if an fcrt is in use\n");
    }
    *outDiscIn = discIn;                       // main prints the eject message
    return canPair;
}

// Custom-firmware key write (0032-0059): one line per step.
static void KeyWriteProgress(HITACHI_STEP step)
{
    switch (step) {
        case HITACHI_STEP_FLASH_READ:   dprintf("  Reading the drive's flash, please wait...\n"); break;
        case HITACHI_STEP_FLASH_TEST:   dprintf("  Testing a flash write (sector 3F000)...\n"); break;
        case HITACHI_STEP_FLASH_WRITE:  dprintf("  Writing the key (sector 4000)...\n"); break;
        case HITACHI_STEP_FLASH_VERIFY: dprintf("  Reading the flash back, please wait...\n"); break;
        default: break;
    }
}

// Pairing result. Custom-firmware key write: the step that failed, and whether the flash was
// touched.
static void ReportPair(DVDP_STATUS st)
{
    HITACHI_KEY_WRITE w;
    Odd_GetHitachiKeyWrite(&w);
    if (w.Used && w.AlreadySet)
        dprintf("  The drive already holds this console's key: nothing written.\n");
    if (!w.Used || st >= 0) {
        ReportPairStatus(st);
        return;
    }
    dprintf("  FAILED (0x%08X)\n", (unsigned)st);
    if (w.FailedStep)
        dprintf("  Step: %s\n", w.FailedStep);
    if ((unsigned)st == (unsigned)DVDP_STATUS_HITACHI_DUMP_MISMATCH)
        dprintf("  The flash read isn't what the firmware check read.\n");
    else if ((unsigned)st == (unsigned)DVDP_STATUS_HITACHI_VERIFY_FAILED)
        dprintf("  The flash read back doesn't match what was written.\n");
    PrintDriveError();
    if (w.SectorsWritten == 0)
        dprintf("  Nothing was written to the drive's flash.\n");
}

// One pairing attempt; the user picks OLD/NEW if AUTO defers.
// Returns nonzero once an attempt ran (*outStatus), 0 if cancelled.
static int DoPair(DVDP_STATUS* outStatus)
{
    dprintf("\n");
    if (DiscInDrive()) {
        WaitAllReleased();
        return 0;
    }
    dprintf("Pairing drive to this console (KeyVault key -> drive)...\n");
    Odd_ClearLastError();
    Odd_SetHitachiProgress(KeyWriteProgress);
    DVDP_STATUS st = DvdPair_PairConnectedDrive(DVDP_ODD_AUTO);
    Odd_SetHitachiProgress(0);

    int chooseMethod = ((unsigned)st == (unsigned)DVDP_STATUS_CHOOSE_METHOD);
    if (chooseMethod || (unsigned)st == (unsigned)DVDP_STATUS_UNKNOWN_FIRMWARE) {
        if (chooseMethod)
            dprintf("  This drive model can use either method - choose one:\n");
        else
            dprintf("  Firmware not in the known list - choose a method:\n");
        dprintf("    X = OLD path (BB/30 unlock + set)\n");
        dprintf("    Y = NEW path (+ A5/10 authenticate)\n");
        dprintf("    B = cancel\n");
        WaitAllReleased();
        Odd_ClearLastError();
        for (;;) {
            WORD b = PollButtons();
            if (b & XINPUT_GAMEPAD_X) {
                dprintf("  Trying OLD path...\n");
                st = DvdPair_PairConnectedDrive(DVDP_ODD_OLD); break;
            }
            if (b & XINPUT_GAMEPAD_Y) {
                dprintf("  Trying NEW path...\n");
                st = DvdPair_PairConnectedDrive(DVDP_ODD_NEW); break;
            }
            if (b & XINPUT_GAMEPAD_B) { dprintf("  Cancelled.\n"); WaitAllReleased(); return 0; }
            Sleep(16);
        }
    }
    if ((unsigned)st == (unsigned)DVDP_STATUS_HITACHI_UNVERIFIED) {
        // only if INQUIRY changed since the check
        dprintf("  Refused: this drive hasn't passed the Hitachi firmware check.\n");
        dprintf("  Nothing was written.\n");
        WaitAllReleased();
        return 0;
    }
    ReportPair(st);
    WaitAllReleased();
    *outStatus = st;
    return 1;
}

// After a successful pairing: A reboots, closing the tray first if the drive reports it open
// (user: booting with it part open can start the drive's firmware in an odd mode).
static void WaitForRebootPress()
{
    dprintf("\nPress A to reboot.\n");
    for (;;) {
        WaitAllReleased();
        while (!(PollButtons() & XINPUT_GAMEPAD_A))
            Sleep(16);
        if (!Dvd_IsTrayOpen())
            HalReturnToFirmware(HalReturnToFirmwareReboot);
        dprintf("Closing the drive tray...");
        Odd_ClearLastError();
        if (Dvd_CloseTray()) {
            dprintf(" Closed. Rebooting.\n");
            Sleep(2000);                     // leave the log on screen (user)
            HalReturnToFirmware(HalReturnToFirmwareReboot);
        }
        dprintf(" Not closed.\n");
        PrintDriveError();
        dprintf("Close the drive tray, then press A to reboot.\n");
    }
}

// On failure, retry only: a reboot after a failed write can brick the drive (user). No reboot or
// menu option; Guide is the only other way out.
static void PairWithRetry()
{
    int attempted = 0;
    DVDP_STATUS st = 0;
    for (;;) {
        DVDP_STATUS result;
        if (DoPair(&result)) {
            attempted = 1;
            st = result;
        } else if (!attempted) {
            return;                          // cancelled: back to the menu
        }
        if (st >= 0)
            WaitForRebootPress();            // doesn't return

        dprintf("\nPairing failed. Do NOT reboot or power off the console.\n");
        dprintf("A = Retry pairing\n");
        WaitAllReleased();
        for (;;) {
            if (PollButtons() & XINPUT_GAMEPAD_A) { WaitAllReleased(); break; }
            Sleep(16);
        }
    }
}

static void DoReadKey()
{
    unsigned char key[DVDP_DVD_KEY_SIZE];
    dprintf("\nReading current drive key...\n");
    Odd_ClearLastError();
    DVDP_STATUS st = Odd_ReadDriveKey(key);
    if (st < 0) {
        dprintf("  FAILED (0x%08X)\n", (unsigned)st);
        PrintDriveError();
        WaitAllReleased();
        return;
    }
    dprintf("  Drive key: ");
    for (int i = 0; i < DVDP_DVD_KEY_SIZE; ++i) dprintf("%02X", key[i]);
    dprintf("\n");
    WaitAllReleased();
}

// "DVD key:" line (KeyVault 0x1A), last in the report. Needs CheckKernel's HV patch first; a stock
// HV refuses it (0xC8000002). Returns 0 if unreadable: no pairing.
static int ShowConsoleKey()
{
    unsigned char key[DVDP_DVD_KEY_SIZE];
    DVDP_STATUS st = Dvd_GetConsoleKey(key);
    if (st < 0) {
        dprintf("DVD key: NOT READABLE (0x%08X)\n", (unsigned)st);
        dprintf("  Pairing needs the console's DVD key, and this\n");
        dprintf("  hypervisor won't give it out. Pairing is off.\n");
        return 0;
    }
    dprintf("DVD key: ");
    for (int i = 0; i < DVDP_DVD_KEY_SIZE; ++i) dprintf("%02X", key[i]);
    dprintf("\n");
    return 1;
}

VOID __cdecl main()
{
    MakeConsole("embed:\\font", CONSOLE_COLOR_BLACK, CONSOLE_COLOR_GOLD);

    dprintf("Xbox 360 DVD Drive Pairing Tool\n");
    CheckKernel();
    int discBlocked;
    int canPair = ShowDrive(&discBlocked);
    int haveKey = ShowConsoleKey();            // shown even when pairing is off
    canPair = canPair && haveKey;
    PrintRule();
    if (discBlocked)
        PrintEjectDisc();
    if (canPair)
        dprintf("A = Pair drive to this console (KeyVault key -> drive)\n");
    dprintf("BACK = Exit to dashboard\n");

    // X = read the drive key (page 0x25): unlisted, most drives reject it; kept for testing.
    for (;;) {
        WORD b = PollButtons();
        if (canPair && (b & XINPUT_GAMEPAD_A))            PairWithRetry();
        else if (!discBlocked && (b & XINPUT_GAMEPAD_X))  DoReadKey();
        else if (b & XINPUT_GAMEPAD_BACK) {
            // nothing written yet: no reboot needed
            XLaunchNewImage(XLAUNCH_KEYWORD_DEFAULT_APP, 0);
            dprintf("Couldn't return to the dashboard.\n");
        }
        Sleep(16);
    }
}
