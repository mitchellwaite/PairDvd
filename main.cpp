//------------------------------------------------------------------------------
// main.cpp - Xbox 360 DVD Drive Pairing Tool (text console app)
//
// Built on the ATG console sample, same pattern as the Simple 360 NAND Flasher.
// Drives the DvdPair module (DvdPair.cpp) to pair a DVD drive to the console.
//
// DEVKIT / TEST KIT, or patched-HV retail (RGH/JTAG). See CLAUDE.md.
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
    // Probe the syscall-0 backdoor first (op 1 returns 1 when it's present). If it's missing,
    // the memcpy below would do nothing or fault, so don't attempt the patch.
    if (HvxGetVersions(0x72627472, 1, 0, 0, 0) != 1) {
        dprintf("WARNING: HV syscall backdoor not available; skipping HvxKeysGetKey patch.\n");
        dprintf("--------------------------------------------------------------\n");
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
    dprintf("--------------------------------------------------------------\n");
}

static void CheckKernel()
{
    BOOL isDevkit = (XboxHardwareInfo.Flags & XBOX_HARDWARE_FLAG_NOT_RETAIL) != 0;
    if (!isDevkit)
        return;
    if (XboxKrnlVersion.Build < 17489) {
        dprintf("WARNING: devkit kernel %u is older than %u; this tool may not be supported.\n",
                XboxKrnlVersion.Build, 17489);
        dprintf("--------------------------------------------------------------\n");
    } else {
        PatchDevkitHypervisor();
    }
}

static ATG::GAMEPAD* g_pad;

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

// Poll one fresh input frame (edge-triggered buttons in wPressedButtons).
static WORD PollButtons()
{
    g_pad = ATG::Input::GetMergedInput();
    return g_pad->wPressedButtons;
}

// Wait until all buttons are released, so one press isn't read twice.
static void WaitAllReleased()
{
    for (;;) {
        g_pad = ATG::Input::GetMergedInput();
        if (g_pad->wButtons == 0)
            return;
        Sleep(16);
    }
}

// The drive's answer to the last command that failed, so errors show up without tracing.
static void PrintDriveError()
{
    DVDP_DRIVE_ERROR e;
    Odd_GetLastError(&e);
    if (!e.Valid)
        return;
    if (e.Step)
        dprintf("  Drive error 0x%08X in %s:\n", (unsigned)e.Status, e.Step);
    else
        dprintf("  Drive error 0x%08X:\n", (unsigned)e.Status);
    dprintf("    CDB %02X %02X %02X %02X %02X %02X, ", e.Cdb[0], e.Cdb[1], e.Cdb[2], e.Cdb[3],
            e.Cdb[4], e.Cdb[5]);
    if (e.HasSense)
        dprintf("sense %X/%02X/%02X\n", e.SenseKey, e.Asc, e.Ascq);
    else
        dprintf("no sense data\n");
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

// Returns nonzero if a disc is in the drive. A disc can leave the drive busy or running
// disc-specific code, so the firmware check and pairing only run with the drive empty.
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

// DiscPresent, and tells the user to eject the disc.
static int DiscInDrive()
{
    int present = DiscPresent();
    if (present)
        PrintEjectDisc();
    return present;
}

// After a failed 0079 check: the byte order the 79 Unlock routine had on the disc, where the play
// got to, and the drive's answer to each command from Mode B to the unlock-flag test, so it can be
// diagnosed without a trace build. Three commands to a line, to keep the main screen from
// scrolling: "E7-30" Mode B, "55-10" enable execute, "55" a bare MODE SELECT, "E7-3B07" run the
// buffer; "ok" is good status, x/xx/xx the sense key/ASC/ASCQ, else the NT status.
static void PrintUnlockLog(const HITACHI_FW_CHECK* c)
{
    if (c->CdOrder == HITACHI_CD_ORDER_DISC)
        dprintf("  79 CD: routine as on the disc\n");
    else if (c->CdOrder == HITACHI_CD_ORDER_SWAPPED)
        dprintf("  79 CD: routine found only BYTE-SWAPPED\n");
    if (c->PlayRead)
        dprintf("  79 CD played to sector %lu, audio status %02X\n", c->PlayedTo,
                (unsigned)c->AudioStatus);
    if (c->FillRead)
        dprintf("  79 CD read: %d of %d sectors run into the routine\n", c->FillRunnable,
                c->FillRead);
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

// The "Firmware:" line for a Hitachi GDR3120L the firmware check covers, and why pairing isn't
// offered if it isn't. Returns c->PairAllowed.
static int PrintFirmwareCheck(const HITACHI_FW_CHECK* c)
{
    switch (c->Result) {
        case HITACHI_FW_STOCK:
            dprintf("Firmware: STOCK\n");
            break;
        case HITACHI_FW_CUSTOM:
            dprintf("Firmware: CUSTOM\n");
            break;
        case HITACHI_FW_BAD_CHECKSUM:
            dprintf("Firmware: STOCK, checksum WRONG\n");
            dprintf("  word 0x%08lX, sum 0x%08lX\n", c->ChecksumWord, c->ChecksumSum);
            break;
        default:
            dprintf("Firmware: check FAILED (0x%08X)\n", (unsigned)c->Status);
            dprintf("  Step: %s\n", c->FailedStep);
            PrintDriveError();
            PrintUnlockLog(c);
            break;
    }
    if (c->PairAllowed) {
        if (c->Result == HITACHI_FW_CUSTOM)
            dprintf("Pairing is safe with every known %s firmware.\n", c->Group);
        return 1;
    }
    if (c->KeyWriteRisk && c->Result == HITACHI_FW_CUSTOM) {
        // The user's wording, wrapped by hand: the console breaks long lines mid-word.
        dprintf("Custom firmware detected on Hitachi affected by the ixtreme\n");
        dprintf("set key bug. Please restore to stock firmware before\n");
        dprintf("attempting to use PairDvd\n");
    } else if (c->KeyWriteRisk && c->Result == HITACHI_FW_BAD_CHECKSUM) {
        dprintf("Use JungleFlasher's Fix Checksum before pairing this drive.\n");
    } else if (c->KeyWriteRisk && c->Result == HITACHI_FW_READ_FAILED) {
        dprintf("Pairing needs a successful firmware check. No key was\n");
        dprintf("written, so turning the console off and on is safe.\n");
    } else {
        dprintf("The drive didn't leave execute mode. No key was written,\n");
        dprintf("so turn the console off and on and try again.\n");
    }
    return 0;
}

// The main screen's drive report. On a Hitachi GDR3120L 0032-0059, 0078 or 0079 it first reads
// the drive's flash (Odd_CheckHitachiFirmware, as JungleFlasher does) and reports stock or custom
// firmware. On 0032-0059 the key write erases flash 0x4000-0x5FFF, which bricks drives running
// stealth custom firmware (it keeps code at 0x5000), so pairing is only offered on stock firmware
// with a correct checksum. On 0078/0079 the key write is safe with every known build, so the
// result is only reported. 0079 isn't checked (HIT_79_UNLOCK in DvdPair.cpp is off): it shows as
// known-good and pairs like any other safe drive. With the switch on, it's read only with
// JungleFlasher's "79 Unlock" audio CD in the drive (the needsDisc branches below), which unlocks
// it; the check then ejects the CD. JungleFlasher doesn't support 0027/0037/0061. Sets *outDiscIn
// if a disc is (still) in the drive. Returns nonzero to offer pairing.
static int ShowDrive(int* outDiscIn)
{
    *outDiscIn = 0;
    DVD_DRIVE_INFO di;
    Odd_ClearLastError();
    DVDP_STATUS st = Odd_DetectDrive(&di);
    if (st < 0) {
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
        dprintf("Looking for the 79 Unlock CD, please wait...\n");
        Odd_ClearLastError();
        discSt = Odd_CheckHitachiUnlockDisc(&discKind);
    }
    int runCheck = checkApplies && (needsDisc ? discKind == HITACHI_DISC_79_UNLOCK : !discIn);
    HITACHI_FW_CHECK c;
    if (runCheck) {
        if (needsDisc)
            dprintf("Found it. Unlocking the drive and reading its firmware...\n");
        else
            dprintf("Reading the drive's firmware, please wait...\n");
        Odd_ClearLastError();
        Odd_CheckHitachiFirmware(&di, &c);
    }

    dprintf("Drive : %s %s rev %s\n", di.Vendor, di.Product, di.Revision);
    dprintf("Family: %s\n", FamilyName(di.Family));
    int canPair = !discIn;
    if (runCheck) {
        canPair = PrintFirmwareCheck(&c);
    } else if (needsDisc && discSt < 0) {
        dprintf("Firmware: not checked (couldn't read the disc)\n");
        PrintDriveError();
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
    if (runCheck && needsDisc) {
        // The check ejects the CD once the unlock is confirmed, so it's still in if the unlock or
        // a step before it failed.
        // Asked after the report, since DiscPresent clears the drive error the report printed.
        discIn = DiscPresent();
        if (!discIn)
            dprintf("Take the 79 Unlock CD out and close the tray before pairing.\n");
        canPair = canPair && !discIn;
    }
    if (discIn)
        PrintEjectDisc();
    *outDiscIn = discIn;
    return canPair;
}

// Run a pairing attempt; if it defers to the user, let them pick the method. A covered Hitachi
// was checked on the main screen, and
// DvdPair_PairConnectedDrive refuses it unless that check allowed pairing. Returns nonzero once an attempt has run (its result in *outStatus), 0 if
// cancelled.
static int DoPair(DVDP_STATUS* outStatus)
{
    dprintf("\n");
    if (DiscInDrive()) {
        WaitAllReleased();
        return 0;
    }
    dprintf("Pairing drive to this console (KeyVault key -> drive)...\n");
    Odd_ClearLastError();
    DVDP_STATUS st = DvdPair_PairConnectedDrive(DVDP_ODD_AUTO);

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
        // Only if the drive answers INQUIRY differently after the check. Nothing was written.
        dprintf("  Refused: this drive hasn't passed the Hitachi firmware check.\n");
        dprintf("  Nothing was written.\n");
        WaitAllReleased();
        return 0;
    }
    ReportPairStatus(st);
    WaitAllReleased();
    *outStatus = st;
    return 1;
}

// After a successful pairing the only way on is a reboot, so the console picks up the drive.
static void WaitForRebootPress()
{
    dprintf("\nPress A to reboot.\n");
    for (;;) {
        if (PollButtons() & XINPUT_GAMEPAD_A)
            HalReturnToFirmware(HalReturnToFirmwareReboot);
        Sleep(16);
    }
}

// Pair, and on failure offer only a retry. Rebooting after a failed write can brick the drive,
// and the drive may be left unlocked, so neither a reboot nor the menu is offered; the Guide
// button is the only other way out.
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
            return;                          // cancelled before anything ran: back to the menu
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

// The main screen's "DVD key:" line, the last line of the drive report: the console's KeyVault
// DVD key (index 0x1A), read the way pairing reads it. Read after CheckKernel, which patches a
// devkit's HvxKeysGetKey. A stock hypervisor refuses it (0xC8000002), and pairing can't work
// without it, so the main screen only offers pairing if this returns nonzero.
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
    dprintf("--------------------------------------------------------------\n");
    CheckKernel();
    int discBlocked;
    int canPair = ShowDrive(&discBlocked);
    int haveKey = ShowConsoleKey();            // read even when the drive report refuses pairing
    canPair = canPair && haveKey;
    dprintf("--------------------------------------------------------------\n");
    if (canPair)
        dprintf("A = Pair drive to this console (KeyVault key -> drive)\n");
    dprintf("BACK = Exit to dashboard\n");

    // X (read the drive's key, MODE SENSE page 0x25) still works but isn't listed: the drives
    // tested so far reject it. Kept for testing a drive that supports it.
    for (;;) {
        WORD b = PollButtons();
        if (canPair && (b & XINPUT_GAMEPAD_A))            PairWithRetry();
        else if (!discBlocked && (b & XINPUT_GAMEPAD_X))  DoReadKey();
        else if (b & XINPUT_GAMEPAD_BACK) {
            // Nothing has been written from the main menu, so no reboot is needed.
            XLaunchNewImage(XLAUNCH_KEYWORD_DEFAULT_APP, 0);
            dprintf("Couldn't return to the dashboard.\n");
        }
        Sleep(16);
    }
}
