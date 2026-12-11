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
flash chip. On a GDR3120L on `0032`–`0059` the tool now reads the drive's flash the way
JungleFlasher does, on its main screen, and sends `BB/30` only to stock firmware (see
"Detecting custom firmware"). Custom firmware gets the key written into flash sector `0x4000`
the way JungleFlasher's Manual Spoof writes it (see "Pairing custom firmware"); that path has
only run against the fake drive so far. It reads `0078` the same way, and `0079` once
JungleFlasher's 79 Unlock CD has unlocked it, only to report what it finds (`HIT_78_79_CHECK`).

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
dump on a PC reads the flash with its own uploaded code and sees the real contents, and that's
what the tool's check does from the console. The stealth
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
- A failed wait shows the drive's last answer to TEST UNIT READY, like any other drive error.
  Trace builds (`DVDP_TRACE=1`) also show how many waits it took.

This doesn't prevent the stealth-firmware brick: the drive crashes because the unlock erased its
code, not because it was busy.

## Detecting custom firmware (implemented)

`Odd_CheckHitachiFirmware` in `DvdPair.cpp` reads the flash with JungleFlasher 0.1.96's default
"Ram Upload" method (`Form1.method_396`, plus the `method_383` unlock), byte for byte. The
drive-side code and the stock hashes are in `HitachiBlobs.h`. `main.cpp` runs it once, on the
main screen, before the menu ("Reading the drive's firmware, please wait..."), and prints the
verdict as the `Firmware:` line (`STOCK` or `CUSTOM`). On `0032`–`0059`, stock firmware with a
correct checksum pairs with `BB/30`, and custom firmware whose JungleFlasher fingerprint matches
pairs with JungleFlasher's sector write (`Firmware: CUSTOM (key written the JungleFlasher way)`,
see "Pairing custom firmware"). For other custom firmware the tool prints "Custom firmware
detected on Hitachi affected by the ixtreme set key bug. Please restore to stock firmware before
attempting to use PairDvd" and offers only BACK.

**Covered:** JungleFlasher's groups `0032`/`0040`, `0036`, `0046`/`0047`, `0058`/`0059` and
`0078`/`0079` (`0079` only with the 79 Unlock CD in the drive, below). `0027`, `0037` and `0061`
are left out because JungleFlasher doesn't support them and no custom firmware is known.

**`0078` and `0079`.** JungleFlasher reads both with one routine (its "79 / 78" group,
`struct45_0`, `kHitRead79` here). All eight stock builds share that routine's RAM variables. Their
firmware differs from `0032`–`0059` in two ways, the same in all four builds of each revision:

- `E7 'HIT' 01`, `02`, `03` (RAM read/write) and `CC` (RAM poke) go to an error stub
  (`orig79-4b00` dispatcher `@0x9002573E`, stubs `@0x90025823` and `@0x90025A4C`, sense `5/81`).
  That's why JungleFlasher's Classic Ram Peek skips them. LT+ 2.0/3.0 keeps the stubs.
- `0079`'s `3B 06` handler (`@0x90029FE0`) tests bit `0x10` of `0x5BD`. Nothing in the firmware
  sets it, and the poke that sets the `0047`/`0059` flag is disabled, so only code read from a
  disc can: JungleFlasher's "79 Unlock" (enable execute, then `3B 07` runs the audio CD's data from
  the buffer at `0x80000000`). `0078` has no such test. (The MODE SELECT upload handler,
  `@0x9002679C`, tests the bit too, but nothing on `0078`/`0079` runs it: see "Execute mode".)

So `0078` reads like `0032`–`0058` (Mode B, then upload and run), and `0079` can only be read
after code from a disc has set the flag. The 21256 kernel has the same limit: for XGD3 discs on
`0078`/`0079` (`SataCdRomActivateHCDFRuntimePatch`) it reads its patch from the disc
(`SataCdRomHLDSDirectRead`), enables execute and jumps to RAM. Before that it sends `E7 'HIT' 01`
and treats a success as modified firmware ("HLDS Read did not fail, indicating firmware
mismatch"). That doesn't catch LT+, which keeps the stub.

**`0079` is checked only with the 79 Unlock CD in the drive.** The tool runs JungleFlasher's 79
Unlock (play, pause, eject, enable execute, run the buffer), then goes straight on to the read, as
JungleFlasher does. Nothing tests the unlock flag first: `0079`'s `3B 06` takes the read's upload
only with the flag set, so a chunk coming back shows the unlock worked. Eight hardware runs on
2026-12-10 were read as failed unlocks and the check was switched off. A re-reading of stock
`0079` on 2026-12-11 showed that the test used then (a bare `55`) can't see the flag on
`0078`/`0079`, and that the good `3B 07` in runs 3–7 means the CD's routine ran. The check came
back on. Run 9 added a `3B 06` flag test after the unlock, and that upload timed out. JungleFlasher's
exact steps have been used since (user), and run 10 unlocked the user's `0079`, read it, and
reported custom firmware. Only the tool's closing wrong-checksum `3B 06` got no answer, as in run
9, so the check now ends as JungleFlasher's does, with nothing sent after the read. Without the CD a
`0079` isn't checked and pairs like any other safe drive. The CD, the drive's buffer, the run log
and the analysis are in [`HITACHI_79_UNLOCK.md`](HITACHI_79_UNLOCK.md).

The key write is safe on every known `0078`/`0079` build, so there the check only reports:
pairing stays offered on custom firmware, a wrong checksum or a failed read. The two are one
group in the tool, `0078/0079` (JungleFlasher's "79 / 78": the same read routine; only `0079`
needs the CD), behind one switch, `HIT_78_79_CHECK`. It was off from 2026-12-10 to 2026-12-11.
`0079` has been checked on a real drive (run 10); `0078` hasn't yet. Real stock drives
match JungleFlasher's images: two factory `0079` dumps hash the same as `orig79-4b00`, with the
checksum word set. `0078` and `0079` have four stock builds each (`origNN-4b00`, `-4c30`,
`-4d20`, `-4e10`), so the check has four hashes for each.

**Sequence** (all through the pass-through IOCTL; CDBs are 12 bytes):

1. Wait for the drive to be ready (`OddWaitReady`).
2. `E7 'HIT' 30 90 90 D0 01`: enable all commands ("Mode B"). The same CDB as JungleFlasher's
   "Send Mode-B" and the 21256 kernel's `SataCdRomHLDSEnableAllCommands`. On `0079`, then the 79
   Unlock (`HITACHI_79_UNLOCK.md`).
3. JungleFlasher's Read from here on (`Form1.method_364`). `0078`/`0079` only: STOP
   (`1B 00 00 00 00 00`); if the drive answers good, a 7 s wait (`method_380`; JungleFlasher sends
   it on every revision, but `0032`–`0059` keep the sequence that was tested on `0047` drives).
   Then, for `0046`/`0047` and `0058`/`0059` only: poke the 12-byte unlock routine to RAM
   `0x80000000`
   (`E7 'HIT' CC <byte> 00 00 <address>`), "enable execute" (`55 10`, 8-byte header
   `00 06 00…`), and run it (`55 10 00 'H' 'L' 00 01 00 00 00 00 01`). It sets bit `0x10` of
   `0x5A5` (`0x5A9` on `0058`/`0059`). Only `0047` and `0059` check that bit, in the `3B 06`
   handler and the upload handler (`orig47 @0x9002A5A1/@0x90026FCC`).
4. For each 1 KB of `0x5000`–`0x3E7FF`: upload the read routine (`E7 'HIT' 3B 06`, 384 bytes the
   first time, then only its first 20 bytes, which hold the chunk size at `+2` and the address
   `0x91000000 + offset` at `+11`; the last two bytes sent are `0x10000` minus the byte sum, LE),
   then run it (`E7 'HIT' 3B 07 … 01`), which returns the chunk. The routine reads through the
   `0x91000000` window, which the stealth hook doesn't intercept, and returns plaintext. `0x0000`–
   `0x4FFF`, including the key, is never read. This works from the 360: the check has been run on
   `0047` drives (user, 2026-12-11).
5. `0032`–`0059`: "disable execute" (bare `55`, no data), then read RAM `0x590`–`0x5AF` with
   `E7 'HIT' 01`. `0078`/`0079`: nothing (user, after run 10). They have no RAM read, a bare `55`
   doesn't leave execute mode there, and their key write works in it ("Execute mode" below), so
   they're left in it, as JungleFlasher leaves them and as the kernel leaves them after its XGD3
   patch. Until run 10 the tool sent an upload whose checksum is wrong on purpose
   (`E7 'HIT' 3B 06 00 00 00 00 00 14` with 18 × `00`, then `01 00`), or the vendor reset
   `E7 0E 'HL'` on a `0079` whose read got nothing back. In the firmware the drive answers that
   upload `4/00/00` and clears execute mode (`vendor_upload_wait` `orig79-4b00
   @0x9002A152`/`@0x9002A157`, table `@0x9003C270`), but on a real `0079` it got no answer (runs 9
   and 10, `HITACHI_79_UNLOCK.md`). Both were removed once pairing in execute mode worked (run 11).

JungleFlasher ignores the drive's status on the pokes, enable/disable execute and the `HL` jump,
and so does the tool, but it reads the flags back to see what happened. `3B 06`, `3B 07`, `E7 30`
and the RAM read must succeed. A failed step is reported with the drive's error (status, CDB,
sense), not the error from the cleanup after it. Trace builds (`DVDP_TRACE=1`) show only the
commands that fail during the read.

**Execute mode.** `3B 06` sets bit `0x08` of a RAM flag (`0x59A` on `0032`/`0040`, `0x596` on
`0036`, `0x59E` on `0046`/`0047`, `0x5A2` on `0058`/`0059`, `0x5B6` on `0078`/`0079`).

- **`0032`–`0059`:** while the bit is set, every MODE SELECT goes to the upload handler instead of
  the normal one, so a `BB/30` key write would fail. The upload handler clears the bit when CDB
  bytes 3–4 aren't `HL` (`bclr`: `orig32 @0x90026C7D`, `orig40 @0x90026F99`, `orig36 @0x90026AB7`,
  `orig46 @0x90026FE5`, `orig47 @0x90026FF4`, `orig58 @0x90027256`, `orig59 @0x90027265`) and
  reports error `0x0B` either way. On `0047`/`0059` it does that only once the unlock bit is set.
  The tool requires the bit to read back clear before it allows pairing.
- **`0078`/`0079`:** MODE SELECT never reaches the upload handler. In execute mode it only skips
  its CDB length checks (`atapi_mode_select10`, `orig79-4b00 @0x90025D05`), then applies the list
  as usual, dispatching on the page code at RAM `0x65C` (byte 8 of the list as received). A bare
  `55` sends no list, so it acts on whatever page code an earlier command left there: usually
  error `0x0B`, sense `5/26/00`, and execute mode stays on. The upload handler (`@0x9002679C`) is
  dead code on all eight stock builds (its address appears once, in a comparison); the branch to it
  exists only on `0032`–`0059`. What does leave execute mode: an upload with a wrong checksum (step
  5; on `0079` only with the unlock flag set, and no answer on hardware), the vendor reset
  `E7 0E 'HL'`, an ATA DEVICE RESET or power-off. A `BB/30` key write works in execute mode: its
  58-byte list passes the length checks anyway, and page `3B` goes to `key_write_handler`
  (`mode_select_apply @0x90025D81`, the same in `orig78-4b00`), which tests neither execute mode
  nor Mode B. So the tool pairs these revisions in execute mode. This worked on the user's `0079`
  (run 11, 2026-12-11).

**Mode B stays on.** Nothing turns it off again. In stock `0047` the flag is written only by the
`E7 30` handler and cleared only in the firmware's power-on init (`0x90006662`, reached only from
the entry point at `0x90006041`). The kernel has no disable command either: its HLDS helpers are
enable-all-commands, enable-flash-exe, direct read, `E7` RAM read/write and jump-to-RAM, and it
leaves `0078`/`0079` drives in this mode after every XGD3 disc. The `BB` handler doesn't test the
Mode B flags. The key write has worked with the drive in Mode B on a `0079` (run 11).

**Classification**, in order. Stealth and other custom firmware aren't told apart: no custom
firmware on `0032`–`0059` gets `BB/30`.

| Result | Condition | Pairs on `0032`–`0059`? | Pairs on `0078`/`0079`? |
|---|---|---|---|
| Custom | SHA-1 of `0x6000`–`0x3E7FB` differs from JungleFlasher's stock image(s) for the revision, or anything but `0x74`/`0xFF` in `0x5000`–`0x5FFF` | with JungleFlasher's sector write, if its revision fingerprint matches | yes (`BB/30`) |
| Bad checksum | stock code, but the checksum word is `0` (check disabled) or the sum isn't `0` | no | yes (`BB/30`) |
| Stock | stock code, word set and the sum is `0` | yes (`BB/30`) | yes (`BB/30`) |

On `0032`–`0059`, `BB/30` also needs execute mode read back clear, and the sector write needs the
flags read back at all (the drive still answered). On `0078`/`0079` pairing is refused only when
the check stopped on a timeout after Mode B: the drive isn't answering, so it waits for a power
cycle.

The fingerprint is JungleFlasher's (`method_374`): `0 - ` the u32 LE sum of `0xB000`–`0x1AFF8`.
It refuses to write ("Drive rev undetermined, Aborting!", `method_367`) unless the value is the
revision's. The check computes it from its own read, so A is hidden up front for a build
JungleFlasher wouldn't write to. Every stock image and every LT+ 2.0 build gives its revision's
value; the older custom builds weren't checked.

Stealth firmware always lands in Custom: its memcpy hook changes the main code, and its own code
sits at `0x5000`.

JungleFlasher's `origNN.bin` images are templates with the word zeroed; it writes the word when it
restores a drive ("Checksum should be set for a full restore"). Their code is factory code:
`orig46` hashes the same as a factory `0046` dump whose word adds up. JungleFlasher treats a zero
word ("Master Checksum") as a modded drive and also warns about non-stock code with the word set,
so the checksum alone doesn't prove stock, hence the hash.

**Tested off-console:** `DvdPair.cpp` compiled on a PC against a fake drive that decodes these
commands (checksums, parameter fields, unlock gate, execute flag) and serves real images. All
LT+ 2.0 builds for `0032`–`0059` and the stealth `0047` dump are refused as custom, JungleFlasher's
templates as a bad checksum, a factory `0046` dump and restored images pair, and modified code is
refused whether or not its checksum was fixed. A failed unlock, Mode B, or read, a timeout, or
execute mode that doesn't clear all refuse without a key write. A rejected unlock or key write
is reported with its step (`unlock (BB/30 + FF)`, `set key (BB/30)`) and the drive's sense.
Rerun after adding `0078` (36 cases): the four stock builds with the word set read as stock,
JungleFlasher's templates as a bad checksum, all LT+ 2.0/3.0 builds as custom, and all of them
pair; `E7 'HIT' 01` is never sent to `0078`; a stuck execute mode or a timeout mid-read refuses the
key write; a rejected upload or Mode B still pairs. Every `0032`–`0059` case still gives the
same result. Rerun after adding `0079` (54 cases), with the fake drive serving the real 79 Unlock
CD image and modelling `0079`'s gate (no upload and no way out of execute mode until the CD's
code has run): with the CD in, the four stock builds and a factory dump read as stock, the LT+
3.0 builds and a custom dump as custom, a template as a bad checksum, and all pair; the CD is
recognised in either byte order and ends up ejected. Another audio CD or a data disc is never
played or run and leaves the drive unchecked; without a disc a `0079` pairs unchecked as before.
An unlock that doesn't take leaves execute mode on and refuses the key write; a rejected eject
or Mode B stops before execute mode and still pairs. `E7 'HIT' 01` is never sent to `0079`.
(That fake drive got `0078`/`0079`'s execute mode and `55 10` wrong, and was lost with a scratch
folder.)

Rerun on 2026-12-11 with a new fake drive, kept in the repo this time
([`tools/fakedrive`](tools/fakedrive), `run.sh`). It models `0078`/`0079` as above: MODE SELECT in
execute mode, `0x65C`, the wrong-checksum upload, `3B 07` that only answers when the code it runs
ends the command. Rerun the same day for JungleFlasher's steps, and again after runs 10 and 11
for the end of the check: 15 scenarios. (Until the unused `0079` alternatives were removed, each
was also built with the kernel's 16-byte `55 10`, with run 7's spindle stop, and with the play
position read.)

- `0078` stock and LT+ read as stock and custom. Nothing is sent after the read, and both pair,
  with the key written in execute mode.
- A `0079` with the CD unlocks, reads as stock (LT+: custom) and pairs in execute mode. As shipped,
  the commands from Mode B to the read's first chunk are JungleFlasher's, in its order, with
  nothing in between, and nothing follows the read.
- If the drive stops answering after the unlock's `3B 07` (as in run 6), the STOP that follows
  times out, nothing more is sent, and the key write is refused.
- An unlock that ends the command without setting the flag shows up at the read, which gets
  nothing back. Nothing more is sent and the drive pairs, unless the 360 reports the untaken upload
  as a timeout, which refuses the key write.
- With a stale page code at `0x65C` after the eject, JungleFlasher's 8-byte `55 10` doesn't turn
  execute mode on (the kernel's 16-byte list would), so `3B 07` is refused with `5/24/00`,
  nothing runs, and the drive pairs. By default the fake leaves `00` there after the eject, as run
  3 (8-byte list, no position read) implies.
- A unit attention on `55 10` is ignored, as JungleFlasher ignores its answer: `3B 07` is then
  refused with `5/24/00`, and the drive pairs. A rejected `55 10` leads to a `3B 07` refused with `5/24/00`, execute mode known off, and the drive pairs.
- A `3B 07` that runs music times out, and nothing more is sent.
- A play that doesn't get going: `3B 07` runs what the disc check left in the buffer, times out,
  and the key write is refused, as it would be under JungleFlasher.
- A `0079` without a disc pairs unchecked.
- A `0059` still reads as stock through its RAM-read path, with no STOP sent.

`E7 'HIT' 01` is never sent to `0078`/`0079`. Where the play's audio lands in the drive's ring
isn't known from the firmware, so the fake takes it from hardware runs 3–7.

## Pairing custom firmware (`0032`–`0059`)

Decided 2026-12-11 (user): "I don't want to use the stock DVD pairing routine on custom firmware,
but the way JungleFlasher does it is fine." So custom firmware on `0032`–`0059` never gets
`BB/30`; the key goes into the flash the way JungleFlasher 0.1.96's Manual Spoof writes it
("Flashing Keys to", `Form1.method_364` with `int_14 == 1`). Code: `HitFlashKey` and
`HitPairByFlash` in `DvdPair.cpp`, data in `HitachiBlobs.h`. **Not run on a real drive yet.**

**What JungleFlasher does**, in order (Win32 "Ram Upload" method):

1. STOP, and 7 s if it answered good (`method_380`); the `0046`/`0047`, `0058`/`0059` unlock
   (`method_383`).
2. Dump `0x00000`–`0x3FFFF` with the read routine (`method_396`), check the revision fingerprint
   (`method_374`/`method_367`).
3. Put the key into its copy of the image (`method_47`, drive type 2 = Hitachi: it writes back
   its ID blocks, the key at the key offset and the checksum word as parsed, so a key-only change
   leaves only the key's bytes different).
4. Diff the dump and the image in 4 KB sectors (`method_370`); stop if more than 3 differ.
5. Stability test: the dump's `0x3F000` with `"Jungle Flasher  was here test   flash"` at
   `0x3F030`, written; `0x3F000` read back (4 × 1 KB) and compared ("Read back mis-compare,
   Restore Aborted"); the sector restored from the dump. Then a "continue?" prompt.
6. Write each differing sector (`method_403` → `method_404`); `0x3E000` (the checksum word's
   sector) goes first when it's the last in the list.
7. Dump everything again and compare ("Read back mis-compare, Flash process has errors").

**The sector write** (`method_404`) uploads one 6,280-byte block with `E7 'HIT' 3B 06` and runs it
with `E7 'HIT' 3B 07` (no data):

| Offset | Size | Contents |
|---|---|---|
| `+0` | 74 | stub (`struct54_0`): sector address at `+8` and `+30`, byte count at `+48` (LE u32), `cmd_phase` address at `+64` (LE u16) |
| `+74` | 1,136 | erase routine (`struct44_0`): chip ID, sector erase (`0x30`) at `flash_target`, blank check, 5 tries |
| `+1210` | 972 | program routine (`struct57_0`): byte program with read-back, 10 tries per byte |
| `+2182` | 4,096 | the sector, FirmCrypt-encrypted (`method_391`) |
| `+6278` | 2 | the upload checksum |

- The stub masks interrupts, erases, programs if the erase passed its blank check, writes 4 to
  `cmd_phase` (which ends the command with good status) and unmasks interrupts. It never sets
  `cmd_error`, so a failed erase or program also answers good: only a read-back shows it.
- The routines are the drive's own flash code (`flash_erase_sector_cmd` and its helpers, around
  `[orig47 @0x9002FB8E]`), with one change: for SST (`0xBF`) and PMC (`0x9D`) parts the firmware
  erases `flash_target` and `flash_target + 0x1000`; JungleFlasher replaced the second erase with
  NOPs. On those 4 KB-sector parts a write of sector `0x4000` erases `0x4000`–`0x4FFF` only, so
  stealth code at `0x5000` survives. Atmel, Macronix and AMIC parts would erase an 8 KB block, but
  only SST39SF020/SST39VF020 chips have been seen on these drives (user).
- It uses `0046`/`0047`'s RAM variables on every revision (`flash_count 0x92C`, `flash_result
  0x92E`, `flash_target 0x934`, `flash_src 0x938`); on the other revisions those addresses hold
  other variables (e.g. `upload_len` on `0058`/`0059`). JungleFlasher has always sent it this way;
  only `cmd_phase` is patched per group (`0x6D5`, `0x6D1`, `0x6D9`, `0x6DD`).
- `BB/30`'s handler keeps no RAM copy of the key: it writes the flash and clears the
  unlocked/authenticated flags, and authentication reads the key slot. A direct flash write
  leaves the drive in the same state apart from those flags.

**What the tool adds**, all host side (no commands before the write that JungleFlasher doesn't
send):

- A ready wait first, and at the end, as after the check, disable execute and read the flags.
- The read must match the check's read of `0x5000`–`0x3E7FF`.
- The image is built from the first read since the check, so a retry never takes a half-written
  sector as its base. Only `0x4000`, or `0x3F000` left behind by a failed stability test, may
  differ from it; anything else stops the write.
- If the key is already in the flash, nothing is written (JungleFlasher would still run its
  stability test).
- The test sector is restored from the first read (JungleFlasher restores what it just read).
- No "continue?" prompt: A was the go-ahead.

**Tested off-console** (`tools/fakedrive`, 2026-12-11; the fake models the stub on an SST part and
decrypts with the decrypt table, so the round trip checks the tool's encryption, and it bricks on
`BB/30` with code at `0x5000`): LT+ 2.0 `0047` and `0059` pair with three sector writes
(`0x3F000`, `0x3F000`, `0x4000`), no `BB/30`, and the flash ends up identical apart from the 16
key bytes; a drive already holding the key gets no write; a write that doesn't take stops at the
stability test, and a retry works; a corrupted vendor-block byte is caught by the read-back and a
retry restores it from the first read; a code byte changed after the check, or a build with the
wrong fingerprint, gets nothing written; a write that hangs stops with only the test sector
touched. Stock `0047` and `0059` still pair with `BB/30`.

**First hardware run:** use a drive with a known JungleFlasher dump (the LT+ 2.0 `0047` is
ideal). Build with `DVDP_TRACE=1`, record every line from "Pairing drive" on, and the
`Firmware:` line before it. Untested so far: a 6,280-byte upload from the 360 (the read routine
is 384 bytes) and a `3B 07` that writes flash. Afterwards, dump the drive with JungleFlasher and
compare it with the dump from before: only the 16 key bytes should differ.

## Earlier theories (ruled out)

- **A disc in the drive** (the kernel's HCDF patch running in drive RAM): the second failure had
  no disc. The tool still refuses to pair with a disc in the drive.
- **The drive was busy** when the write arrived: the ready wait addresses this, but it isn't the
  cause of the stealth brick.
- **Revision-specific handling of the key write:** the handler and flash routines are the same in
  stock `0047` and `0059`.

## Testing

Before pairing a GDR3120L:

1. **`0032`–`0059`:** the tool checks the firmware on its main screen, before A is
   offered. Record the `Firmware:` line and anything under it. For a first test of the check, a
   drive with a known JungleFlasher dump is best (`tools/hitachi_fw.py info` on the dump should
   agree). Tested on `0047` drives (user, 2026-12-11). On custom firmware, pairing writes the key
   the JungleFlasher way: see "Pairing custom firmware" for what to record on its first run.
2. **`0078`/`0079`:** safe with stock and every known custom firmware; the check only reports.
   `0078` is checked with the drive empty, `0079` only with the 79 Unlock CD in the drive (without
   it, it pairs unchecked). Both pair with the drive left in execute mode. On `0079` the check
   worked in run 10 and pairing after it in run 11; `0078` hasn't run on a real drive yet: record
   the `Firmware:` line and the pairing result (`HITACHI_79_UNLOCK.md`, "Next steps").
3. **No disc in the drive** when pairing (the tool checks this). Record any `Drive error` lines. For every
   command, build with `DVDP_TRACE=1` and record every `SCSI CDB` and `sense` line.
4. **Confirm pairing** by rebooting and reading a disc, since GDR3120L firmware rejects the key
   read (MODE SENSE page `0x25`).
5. Note the revision and firmware of every drive tested, and whether it survived.
