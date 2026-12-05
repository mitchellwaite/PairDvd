# Hitachi-LG GDR3120L: notes

Status: **cause found.** Setting the key bricks a GDR3120L on `0032`–`0059` when the drive is
running "stealth" custom firmware. On those builds the code that the key write erases
includes the firmware's own memcpy. Stock firmware on every revision, and every custom
firmware for `0078`/`0079`, is safe. The per-firmware table is in [README.md](README.md#hitachi-firmware-safety).

| Revision | Result | Notes |
|---|---|---|
| `0047` | Bricked (original, older build) | set-key timed out after the unlock |
| `0047` | Failed, `0xC000016B` (current build) | no disc in the drive |
| `0059` | Paired | |
| `0079` | Paired | |

Both failures are on `0047`. A failure like this needs stealth firmware on the drive. Stock
`0047` handles the key write exactly like stock `0059` (see "Why `0059` and `0079` paired").
The firmware on the two failed drives hasn't been confirmed yet: that needs a read of the
flash chip. The tool warns before pairing a GDR3120L on `0059` or older and asks for X to
confirm; it can't check for stealth firmware itself.

## What the drive does with `BB/30`

Traced in stock `0047` (JungleFlasher `orig47.bin`), disassembled with GNU objdump built for
`mn10300-elf`. Addresses are CPU addresses; flash is mapped at `0x90000000`.

- **Handler.** MODE SELECT page `0x3B` (the `BB` page code minus the PS bit) is dispatched at
  `0x900265f2` to `0x90028239`. It checks a parameter list of 58 bytes and a page length of
  `0x30`, then takes the 16 key bytes from the page data.
- **Unlock (16×`FF`, PS bit set)** has no precondition. It erases the parameter sector and
  writes back the 4-byte record at `0x4000` and the 128-byte vendor block at `0x4F80`, but not
  the key. After an unlock the key slot is blank.
- **Set key** goes ahead if the slot is blank or the drive is unlocked. "Blank" means all 16
  bytes read `0x74` (erased) or `FF` (`0x90028e7e`). The handler copies the key, the record
  and the vendor block into the cache, then erases `0x90004000`. It writes the record, the
  vendor block and the key back, in that order.
- **Erase and write** (`0x9002f46f`, `0x9002f4cc`) copy routines from flash to the cache at
  `0x80000000` and run them with interrupts off. The routines identify the chip, then:
  - Atmel, Macronix and AMIC parts get the 8 KB sector at `0x4000` erased.
  - SST and PMC parts (4 KB sectors) get both `0x4000` and `0x5000` erased.
  - Either way, all of `0x4000`–`0x5FFF` ends up blank.

  The waits inside have no timeouts: one spins on bit 7 of `0xD904`, and one polls
  `0x90000000` until the chip stops toggling, without checking DQ5.
- **Nothing else in `0x4000`–`0x5FFF` is used** by stock firmware. The boot checksum doesn't
  cover it (see "Flash layout"), so a failed key write on stock firmware can't stop the drive
  booting.

## Why stealth firmware bricks

Stealth builds for `0032`–`0059` keep code at `0x5000`–`0x5A2F`, inside the sector the key
write erases. They redirect the firmware's memcpy loop there: on `0047`, `0x90033c32` becomes
`jmp 0x90005000`, and on `0059` it's `0x90033ea3`. Stock firmware calls memcpy from 119 places,
including the key write's own copy helpers.

1. **The unlock succeeds.** Its copies happen before the erase, and the erase/write routines
   run from the cache. The erase wipes the memcpy code, and the command completes.
2. **The set-key times out.** The drive's next memcpy (at the latest, the set-key's copy of the
   key) jumps into blank flash. Blank flash decrypts to `0x74` bytes, which run as
   `mov (a0),d1`. The drive stops answering: 12 s command timeout, 20 s reset timeout,
   `0xC000016B`.
3. **E64 on the next boot.** Stealth builds set the boot checksum word to 0, so the drive never
   falls back to recovery mode. It starts the main firmware, crashes on its first memcpy, and
   the console times out waiting for it.

The memcpy hook is also the stealth feature. When firmware code copies from flash,
`0x5000`–`0x5FFF` reads back blank and every patched spot reads back as stock. A check run
from the console through the drive's own memory reads will see stock firmware. A JungleFlasher
dump on a PC reads the flash with its own uploaded code and sees the real contents. The stealth
flashers write the sector at `0x90005000` explicitly; the non-stealth ones never do.

**Affected builds** (every build checked from each release, `0032`–`0059`): Maximus/garyOPA
Xtreme 1.5/2.2 Stealth and 1.6/2.3 Stealth (incl. Rev2), C4EVA 2.4 Stealth, iXtreme 1.2 and
1.4 Stealth, iXtreme 1.51, and iXtreme LT+ 1.1 and 2.0. They all start the same routine at
`0x5000`; only its tables of hidden addresses differ between builds.

**Not affected:** stock firmware; Xtreme 1.0–1.4 and 2.0/2.1; the non-stealth builds in the
same packs; the Birdy, media-check and F900 patches; and every `0078`/`0079` build (Xtreme
1.5/1.6, iXtreme 1.2/1.4/1.51, C4EVA 2.4, LT+ 1.1/2.0/2.0b/3.0). The `0078`/`0079` builds keep
their code at `0x3000`–`0x3FFF` and leave memcpy alone. LT+ reads settings from `0x4F84` and
`0x4F86`, which the key write preserves.

**Checked:** 354 distinct images, covering all of the above on every revision they were
released for. The PPF patches and Birdy scripts were applied to stock to get the full images.
Each image was compared with its stock image for code in `0x4000`–`0x5FFF`, jumps or pointers
into it, a patched memcpy, and changes to the key-write handler and flash routines. Only the
memcpy redirect turned up; no build changes the key-write code.

**Not checked:** `0027`, `0037` and `0061` (no firmware available); the DL10N, whose LTU/LTU2
images are encrypted MediaTek firmware.

## Why `0059` and `0079` paired

In stock `0047` and `0059`, the `BB/30` handler and the erase/write routines are identical apart
from RAM variable addresses. `0079`'s routines add support for one more flash vendor (ID
`0x1C`). The boot checksum code is the same in all three. So the revision alone doesn't explain
the failures; the firmware on the drive does. The `0059` and `0079` drives that paired were
stock, or ran a build that leaves `0x5000` alone.

## Flash layout (`0047`)

The chip is 256 KB, parallel (SST39VF020 on the drives looked at, TSOP32), mapped at
`0x90000000`.

| Range | Contents |
|---|---|
| `0x00000`–`0x03FFF` | Boot code; recovery handler at `0x1000`. Custom firmware also uses `0x3000`–`0x3FFF`. |
| `0x04000`–`0x05FFF` | Parameter sector: 4-byte record at `0x4000` (valid when `(b0+b1+b2) & 0xFF == b3`), DVD key, vendor block at `0x4F80`. |
| `0x06000`–`0x3E7FF` | Main firmware, covered by the boot checksum. |
| `0x3E7FC` | Checksum word: 0 means no check; otherwise the 32-bit sum of `0x6000`–`0x3E7FF` must be 0. |

- **Key offset:** `0x4F00` on `0032`–`0059`. On `0078`/`0079` it depends on the build:
  `0x4B00`, `0x4C30`, `0x4D20` or `0x4E10` (the `-4b00`…`-4e10` suffixes on firmware files).
- **Boot** (`0x90000090`): checksum OK or disabled → main firmware at `0x90006040`, checksum bad
  → recovery handler at `0x90001000`. The recovery handler answers INQUIRY, `E7 … 3B 06`
  (upload to cache) and `E7 … 3B 07` (run it), and nothing else.
- **Encryption:** the chip stores every 32-bit word XORed with `0x8B8B8B8B` and bit-shuffled
  (FirmCrypt). The CPU decrypts on read, so JungleFlasher dumps are plaintext and erased flash
  reads as `0x74`. A programmer read is the encrypted form, and anything written with a
  programmer must be encrypted first.

## Recovering a bricked drive

The drive can't run commands, and recovery mode isn't reachable because the checksum is
disabled. So:

1. **Read the flash chip** with a programmer (TSOP32 adapter, SST39VF020 is a 2.7–3.6 V part).
2. **Decrypt it and check it** against the stock and custom images: is the code intact, is the
   memcpy hook pointing at an erased `0x5000`, what state is the key slot in?
3. **Rebuild it:** restore `0x5000`–`0x5FFF` from the matching custom image (to keep it) or
   restore the code from stock. Put the console's DVD key in the key slot. KeyVault key `0x1A`
   can't be read through the HV, so take it from a decrypted KeyVault (NAND dump + CPU key,
   offset `0x100`).
4. **Encrypt the image and write it back.**

[`tools/hitachi_fw.py`](tools/hitachi_fw.py) does steps 2–4: `info` checks a dump (and flags
the memcpy hook), and `rebuild` restores the code, sets the key and encrypts the result. It
reads each build's key offset from the image.

## Kernel timeouts (`0xC000016B`)

From `SataChannelTimer` in the 11775 and 17489 kernels:

1. Every pass-through command gets a fixed **12 s** timeout (`SataCdRomIssueAtapiRequest` sets
   the channel's countdown to 12, ticked by a 1 s timer). The tool can't change it.
2. When it expires the kernel prints "SATA: command timed out" and resets the drive.
3. The reset gets **20 s** (200 × 100 ms, `SataChannelResetDevice`). If the drive is still busy
   at the end, the kernel prints "SATA: reset timed out" and fails the request with
   `0xC000016B` (on a devkit it also hits `DbgBreakPoint`).

The original failure, from an older build before the 18-byte sense buffer was added (Falcon
test kit, kernel 2.0.17559.0):

```
[trace] SCSI CDB 55 00 00 .. 00 3A to drive 58 bytes = 0x00000000   <- unlock (BB/30 + 16x FF)
SATA: command timed out.
SATA: reset timed out.
[trace] SCSI CDB 55 00 00 .. 00 3A to drive 58 bytes = 0xC000016B   <- set key (BB/30 + key)
```

That matches the stealth sequence above. Retrying from the tool can't help after this: the drive
has stopped running its firmware.

## What the console binaries show

- **The recovery (11775.3) has no Hitachi path.** Its only drive-model strings are two DG-16D4S
  entries. The old-console writer (`sub_920894C8`, used on a Falcon) opens the drive, sends unlock
  and set-key back-to-back through `sub_92089430`, and closes it: no delay, readiness check or
  retry, for any drive.
- **The kernel waits only briefly per command.** Before every ATAPI request,
  `SataCdRomSelectDeviceAndSpinWhileBusy` spins up to 100 ms (1000 × 100 µs) for the busy bit to
  clear. This applies to the tool's commands too.
- **The kernel has a longer ready wait, but only at boot.** `SataCdRomInitialize` (11775) and
  `SataCdRomInitializeContinue` (21256) issue IOCTL `0x24800` up to 80 times, 250 ms apart
  (about 20 s), while it returns `0xC00000A3` (device not ready) or `0xC0000185` (I/O device
  error). It's skipped when `XboxHardwareInfo & 0x2000` is set.
- **The 21256 kernel's Hitachi-specific code is for XGD3 game discs, not pairing.** An "HCDF
  runtime patch" table matches all six kernel-listed GDR3120L revisions (`0046`/`0047`,
  `0058`/`0059`, `0078`/`0079`) by full INQUIRY string. It's activated only when authenticating an
  XGD3 disc (`SataCdRomXGD2AuthenticationSequence` → `SataCdRomActivateHCDFRuntimePatch`), using
  Hitachi vendor commands (`E7` read/write, enable flash exe, jump to RAM).

## Ready wait (implemented)

A similar hang was seen with libxenon, where Hitachi drives hung unless the code waited for the
drive to be ready before sending a command. Neither the recovery nor the kernel waits between
unlock and set-key, so this is the tool's own addition (`OddWaitReady` in `DvdPair.cpp`):

- **Before each key write** (unlock, set key, and A5/10 on the NEW path) the tool sends TEST UNIT
  READY and repeats it while the drive answers "not ready" (`0xC00000A3`) or "I/O device error"
  (`0xC0000185`), up to 80 times, 250 ms apart: the kernel's own boot-time limits.
- Any other answer, including "no media" (`0xC0000013`), counts as ready.
- If the drive never becomes ready, or the check itself times out (`0xC000016B`/`0xC00000B5`), the
  write isn't sent and pairing fails, so the retry prompt appears.
- Debug builds trace each check and how many waits it took.

This doesn't prevent the stealth-firmware brick: the drive crashes because the unlock erased its
code, not because it was busy.

## Earlier theories (ruled out)

- **A disc in the drive** (the kernel's HCDF patch running in drive RAM): the second failure had
  no disc. The tool still refuses to pair with a disc in the drive.
- **The drive was busy** when the write arrived: the ready wait addresses this, but it isn't the
  cause of the stealth brick.
- **Revision-specific handling of the key write:** the handler and flash routines are the same in
  stock `0047` and `0059`.

## Testing

Before pairing a GDR3120L:

1. **`0032`–`0059`:** dump the firmware with JungleFlasher on a PC and check it for stealth
   firmware (`tools/hitachi_fw.py info` reports a `param code` hook). Don't pair a drive running
   stealth firmware. If the firmware can't be checked, treat the drive as unsafe.
2. **`0078`/`0079`:** safe with stock and every known custom firmware.
3. **No disc in the drive** (the tool checks this). Use a debug build and record every
   `SCSI CDB` and `sense` line.
4. **Confirm pairing** by rebooting and reading a disc, since GDR3120L firmware rejects the key
   read (MODE SENSE page `0x25`).
5. Note the revision and firmware of every drive tested, and whether it survived.
