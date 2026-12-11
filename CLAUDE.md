# CLAUDE.md — DVD drive pairing tool

Context and decisions for this project, so future sessions don't re-derive them.

## What this is

A text-console XEX that reimplements the Xbox 360 recovery's "pair the DVD drive" step, so
drives can be swapped between consoles for testing **without reinstalling the OS or
reflashing**. Hardware target: Xbox 360 **Falcon test kit**, or retail with a patched HV.

Scope is explicitly drive⇔console *authentication* pairing (interop/repair on owned hardware).
Not disc copy protection, not unsigned-code execution.

## Build

`build.bat` uses the SDK command-line tools, **no Visual Studio**, and outputs
`bin/PairDvd.xex`. From PowerShell: `& cmd /c ".\build.bat"`.

- **Configurations:** debug is the default (`/Zi /Od`, `/DEBUG`, symbols in `bin\PairDvd.pdb`);
  `build.bat release` is optimized with no symbols. Debug keeps `NDEBUG` and `/LTCG` on because
  the prebuilt `AtgFramework.lib` and the SDK libs it links are release builds; don't define
  `_DEBUG`. Neither configuration traces unless `DVDP_TRACE=1` is set (see Caveats).

**Ground truth:** the SDK (`%XEDK%`) and the Simple 360 NAND Flasher (its source, plus a built
copy and build logs). When the build misbehaves, compare against the flasher before concluding
a tool is broken.

- **Toolchain:** `%XEDK%\bin\win32\{cl,link,imagexex}.exe` (cl is the PowerPC cross-compiler,
  v16 / VS2010). Use the **xbox** include/lib dirs only; `include\win32`'s `xnamath.h` rejects
  Xbox 360.
- **Vendored:** XexTool (`tools`; override with `%XEXTOOL%`). Link the same lib set the flasher
  uses.
- **`HitachiBlobs.h`:** data only (JungleFlasher's drive-side code, its sector-write payload,
  stock hashes and revision fingerprints), included by `DvdPair.cpp`, so `build.bat` doesn't
  list it.
- **`tools/fakedrive`** (not part of the build): `DvdPair.cpp`'s Hitachi check, pairing gate and
  custom-firmware sector write against a fake GDR3120L (`0078`, `0079` with the 79 Unlock CD,
  `0047`, `0059`), built with g++ in WSL by `run.sh` (`HIT_IMAGES` = folder with JungleFlasher's
  `orig*.bin` and the LT+ 2.0/3.0 builds, e.g. `ixtreme-hitachi/build`; `CD79` = the 79 Unlock
  `Image.bin`). Run it after changing the check or the write. It models the write stub on an SST
  part and bricks on `BB/30` with code at `0x5000`.
- **`tools/hitachi_fw.py`** (Python 3, not part of the build): inspects and repairs GDR3120L
  flash images. `info` reports the key slot, boot checksum and any jump into the parameter
  sector (stealth firmware); `rebuild` writes a key into a dump, restores code from a reference
  image and outputs the encrypted image for a programmer. `encrypt`/`decrypt` convert between a
  chip read and a JungleFlasher-style plaintext dump.
- **ATG framework:** `atg/Common` (override with `%ATG_DIR%`) is git-ignored except
  `AtgConsole.cpp`/`.h` and `AtgResource.cpp`, which differ from stock (the flasher's changes).
  Stock `AtgConsole` has no `Display()` and stock `AtgResource.cpp` can't load `embed:\font`.
  `AtgFramework-installer.bat` copies missing files from the SDK, never overwriting, then builds
  `AtgFramework.lib` if it's missing (the SDK has no prebuilt lib), using the settings from the
  Release_LTCG configuration of the SDK's `AtgFramework2010.vcxproj`.
- **Font:** embedded the way the flasher does it: `link /XEX:NO`, then
  `imagexex /CONFIG:xex.xml /section:font=font.xpr,RO`. At runtime `embed:\font` =
  `XGetModuleSection(module,"font")`. The switch is the flasher's
  `<AdditionalSections>font=...,RO`; neither project's `xex.xml` has a `<section>` element.
  - **`/XEX:NO` is critical.** Without it `link` writes a finished XEX to the `.exe` (magic
    `XEX2`, with the PE as `.pe`), and `imagexex /section` silently embeds nothing when given
    that as `/IN`. Don't conclude from this that `imagexex` can't embed sections.
  - **Verify with XexTool, not grep** (the intermediate XEX is compressed): `XexTool -l` must
    list `font` under Resources, and `XexTool -d <dir>` must dump a file identical to `font.xpr`.
- **Post-process:** `XexTool -r a -m d -e u -c u` removes all XEX restrictions and forces the
  output to **devkit, unencrypted, uncompressed**. The `font` resource survives this.
- **Launching:** the 360 only auto-launches `default.xex`, so `PairDvd.xex` must be launched by
  path. Set `NAME=Default` in `build.bat` for folder auto-launch.
- **NT/XeKeys APIs:** `DvdPair.cpp` declares them itself (C linkage) because `<xtl.h>` doesn't
  declare `NtOpenFile`/`ANSI_STRING`. They resolve from `xboxkrnl.lib` by
  name, and the local struct layouts match the kernel's.

## Key findings (from the binaries)

- **Pairing = one 16-byte DVD key written to two places:** the console KeyVault and the drive.
- **KeyVault side:** the DVD key is **KeyVault index `0x1A`**. `XeKeysSetKey(0x1A, key, 16)` then
  `XeKeysSaveKeyVault`. (`XeKeysSetKey` -> `HvxKeysMarshal(0x36,...)`, `XeKeysSaveKeyVault` ->
  `HvxKeysMarshal(0x35,...)`. Index 0x16 = game region, 0x36 = cert.)
- **Key `0x1A` is write-only: `XeKeysGetKey(0x1A)` returns `0xC8000002`.** Confirmed on the
  user's console (kernel 2.0.17559.0, RGH/JTAG-patched HV): properties `0x28110010`, while the
  serial (`0x14`, properties `0x0903000C`) reads fine. In the 21256 HV image, `HvxKeysGetKey`
  only allows a read when the properties have `0x01000000` or `0x02000000` set; the HV patch
  doesn't change that. This is why the recovery always generates a new key instead of reusing
  the old one. A tool that keeps the console's key must get it some other way.
- **Drive side:** open `\Device\CdRom0` (`NtOpenFile`, access `0x80100000`, share 1, openopt
  `0x20`); SCSI commands via `NtDeviceIoControlFile`, **IOCTL `0x0004D014`**, the kernel's SCSI
  pass-through. Its 36-byte request holds the direction (`+0x07`), data length (`+0x08`), data
  buffer (`+0x10`) and **CDB (`+0x14`)**; layout in `PAIRING_ANALYSIS.md`.
  - INQUIRY is CDB `12 00 00 00 24 C0`. Everything else is a vendor mode page: MODE SELECT(10)
    (`0x55`) to write, MODE SENSE(10) (`0x5A`) to read. Don't send reads with `0x55`: that
    caused "SATA: command timed out" and `0xC000016B`.
  - Mode parameter list: `[u16 mode data length][6 rsvd][page code][page length][data...]`,
    transferred as mode data length + 2 (58 bytes for page `BB`).
  - `BB/30` + 16×`0xFF` = unlock; `BB/30` + key = set key; `A5/10` + key = authenticate; MODE
    SENSE page `0x25` = read current 16-byte drive key/id.
- **Hitachi GDR3120L: the key write erases the whole parameter sector (`0x4000`–`0x5FFF`).**
  The drive's own handler (`[fw 0047 @0x90028239]`) erases it and writes back the record,
  vendor block and key. Stock firmware keeps nothing else there, so stock is safe on every
  revision. Stealth custom firmware for `0032`–`0059` (Xtreme/iXtreme Stealth builds,
  iXtreme 1.51, LT+ 1.1/2.0) keeps code at `0x5000` and redirects the firmware's memcpy to it,
  so the unlock erases it and the drive crashes on its next memcpy. That's the `0047` brick
  (unlock OK, set-key `0xC000016B`, E64 on the next boot). Every `0078`/`0079` build is safe.
  The stealth hides itself from the firmware's own (memcpy) reads, so the tool reads the flash
  with JungleFlasher's uploaded routine instead (Decision 9). Details and the per-firmware
  results (354 images checked) are in `HITACHI.md` and the README table.
- **JungleFlasher's Manual Spoof doesn't use `BB/30`: it writes flash sectors itself.**
  "Flashing Keys to" (`Form1.method_364`, `int_14 == 1`) dumps the flash, edits the key in its
  copy, runs a stability test on sector `0x3F000`, writes only the 4 KB sectors that changed and
  dumps again to compare. Each sector write (`method_404`) is one 6,280-byte `3B 06` upload (stub
  + the drive's own erase/program routines + the FirmCrypt-encrypted sector) and a `3B 07`. The
  routines are the firmware's, with the second 4 KB erase SST/PMC parts get NOPed out, so on the
  SST chips these drives use (SST39SF020/VF020, user) writing sector `0x4000` never touches
  `0x5000`. The stub never sets `cmd_error`: only the read-back shows a failed write. `BB/30`'s
  handler keeps no RAM copy of the key, so a direct write is equivalent. Details in `HITACHI.md`,
  "Pairing custom firmware".
- **Hitachi `0078`/`0079`: no RAM peek/poke, and only `0079` needs an unlock.** In all eight
  stock builds, `E7 'HIT' 01/02/03` (RAM read/write) and `CC` (poke) go to an error stub
  (`[orig79-4b00 @0x9002573E]`, stubs `@0x90025823`/`@0x90025A4C`). `0078`'s upload path has no
  unlock test, so JungleFlasher's Ram Upload reads it like `0032`–`0058`. `0079`'s `3B 06` tests
  bit `0x10` of `0x5BD`, which nothing in the firmware sets, so only code from a disc can unlock
  it (JungleFlasher's "79 Unlock" audio CD; the 21256 kernel's XGD3 runtime patch also runs code
  read from the disc, `SataCdRomActivateHCDFRuntimePatch`). The kernel also treats a working
  `E7 01` on `0078`/`0079` as modified firmware; LT+ keeps it stubbed.
- **The 0079 unlock is back on (2026-12-11) and worked in hardware run 10.** Eight runs on
  2026-12-10 were read as failures, but their test (a bare `55`) can't see the flag on
  `0078`/`0079`. A good `3B 07` means the CD's routine ran: status goes out only once the code at
  `0x80000000` writes 4 to `cmd_phase` (`0x6F1`), which the routine does after setting the flag.
  The tool sends **JungleFlasher's exact steps** (user, after run 9): its 79 Unlock (play 500 ms,
  pause, eject, 8-byte `55 10` with the answer ignored, `3B 07`), then its Read (STOP, 7 s if
  good, the upload/run loop). It doesn't test the flag: a chunk coming back shows it. The CD, the
  firmware facts, the run log and what to record on the next run are in `HITACHI_79_UNLOCK.md`.
- **The 0079 check works from the 360 (run 10, 2026-12-11):** unlocked, read, reported `CUSTOM`.
  **The wrong-checksum `3B 06` probe doesn't:** it got no answer at the end of run 10 and right after
  the unlock in run 9; every good-checksum upload works (also on `0047`, user). The drive's error
  path looks ordinary (error 7 → `4/00/00`). The 360 retries any `4/00`/`4/08` sense up to 4 times
  (`SataCdRomFinishRequestSense` [21256 @0x800C6520]; limit from `SataCdRomStartIo`, 0 only for
  IOCTL `0x4D018`). The kernel itself leaves `0078`/`0079` in execute mode after its XGD3 patch
  (`SataCdRomActivateHCDFRuntimePatch`: Mode B, direct reads, 16-byte `55 10`, `3B 07`, nothing
  after). So the check now ends the same way, and these revisions pair in execute mode
  (Decision 10).
- **Hitachi Mode B (`E7 'HIT' 30`) is never turned off.** The firmware clears it only in its
  power-on init (`[fw 0047 @0x90006662]`); the kernel has no disable and leaves `0078`/`0079` in
  it after XGD3 discs. The `BB` handler doesn't test it.
- **Execute mode (`3B 06`) differs by revision.**
  - **`0032`–`0059`:** while it's set, MODE SELECT goes to the upload handler. So it must be cleared
    (bare `55`) and read back before a key write.
  - **`0078`/`0079`:** MODE SELECT in execute mode only skips its length checks
    (`[orig78-4b00/orig79-4b00 @0x90025D05]`), then receives the list and applies the page code it
    puts at RAM `0x65C` (`mode_select_apply @0x90025D81`). The upload handler is dead code there. So
    a bare `55` never leaves execute mode, and it can act on a stale page code. Don't send one on
    these revisions.
  - **The key write works in execute mode on `0078`/`0079`:** a 58-byte `BB` list passes the length
    checks anyway, page `3B` goes to `key_write_handler`, which tests neither execute mode nor
    Mode B. So the tool leaves them in it, as JungleFlasher and the kernel do (Decision 10). It
    worked on the user's `0079` (run 11, 2026-12-11).
  - **Ways out on `0078`/`0079`** (firmware facts only; the tool sends none, and the code for the
    first two was removed after run 11, user):
    - an upload whose checksum is wrong on purpose (`3B 06`, 18 × `00` then `01 00`). The firmware
      answers `4/00/00` with execute mode cleared `[@0x9002A157]`, but on hardware it got no
      answer (runs 9, 10). `0079` takes it only with the unlock flag set; without the flag it
      answers good and takes nothing.
    - `E7 0E 'HL'` (vendor reset: clears execute mode, closes an open tray, `6/29/00` next), an ATA
      reset, or power-off.
## Decisions

0. **The tool never writes to the console.** It only reads the KeyVault key and writes it to the
   drive. There is no `XeKeysSetKey`/`XeKeysSaveKeyVault` call, so no full re-pair and no D4S
   provisioning, at the user's request. Don't add KeyVault writes back.
1. **"Old vs new" is the console, not the drive.** Gate is
   `XboxHardwareInfo.Flags & 0xF0000000 >= 0x40000000` -> new writer `sub_92089088`, else old
   writer `sub_920894C8`. The Falcon is "old" and uses plain `BB/30` for *every* drive. The
   only drive-model special case is the Lite-On **DG-16D4S**, only on new boards, and it writes
   *fixed Microsoft test constants*, so it's provisioning rather than general pairing. The tool
   doesn't implement it or check the console generation.
2. **Universal command set.** `BB`/`A5`/`0x25` are MS-mandated vendor commands common to all
   licensed 360 drives, and the IOCTL is raw passthrough. Drive *brand* only affects
   detection/reporting.
3. **Drive identification uses the kernel's exact INQUIRY strings** (table in
   `PAIRING_ANALYSIS.md`): Hitachi `HL-DT-ST`/`DVD-ROM GDR3120L`, Samsung
   `TSSTcorp`/`DVD-ROM TS-H943A`, BenQ `PBDS`/`VAD6038-64930C`, Lite-On `PLDS`/`DG-16D2S` &
   `DG-16D4S`. **BenQ is `PBDS`, Lite-On is `PLDS`: one letter apart, kept distinct.**
4. **BenQ fw-6243 units report as `SATA`/`DVD-ROM`** on real hardware (user-confirmed), so they're
   matched explicitly as BenQ instead of UNKNOWN.
5. **DG-16D4S, DG-16D5S and DL10N (`HL-DT-ST`/`DVD-ROM DL10N`) always ask for a method.** These
   models can have different controller chips running D2S firmware (user-reported), so on any
   console AUTO returns `DVDP_STATUS_CHOOSE_METHOD` (writes nothing) and the UI offers OLD and
   NEW. The D5S is no longer refused; a unit with unwritable flash just fails at the write.
   Known revisions (user-supplied unless a kernel/recovery lists them, as for `9504`/`J504`): D4S
   `9504` `0225` `0272` `0401` `1071` `J504`; D5S `1175` `1532`; DL10N `0500` `0502`. A known
   revision only changes the `Firmware:` line; these models still ask. Other user-supplied
   revisions: GDR3120L `0027` `0032` `0036` `0037` `0040`, D2S `0251`, BenQ `6493` (common) `0442` `0443`. Every VAD6038 revision uses the OLD path
   (user-confirmed), so a `VAD6038` product string stays known-good on any revision; only the
   D4S/D5S/DL10N can need either path, depending on the drive's controller.
6. **Unrecognized firmware is not guessed.** `Odd_DetectDrive` sets `KnownFirmware`; the AUTO
   path returns `DVDP_STATUS_UNKNOWN_FIRMWARE` (writes nothing) so the UI can ask the user to
   pick `DVDP_ODD_OLD` (BB/30 unlock+set) or `DVDP_ODD_NEW` (+ A5/10 authenticate) and re-call
   `DvdPair_PairConnectedDrive`. Explicit OLD/NEW overrides detection.
7. **The privilege boundary is the hypervisor, not a kernel gate.** `XeKeys*` are exported on
   retail and devkit alike, and the kernel is a thin marshaller to the HV. Enforcement is
   HV-side, keyed off the XEX's signed system flags (the recovery is "Manufacturing
   Utility/Support Tool"). The tool runs on a devkit/testkit, or on retail with a patched HV
   (RGH/JTAG) that neutralizes those checks. The user runs such a patch.
8. **Exiting.** BACK on the main menu returns to the dashboard
   (`XLaunchNewImage(XLAUNCH_KEYWORD_DEFAULT_APP, 0)`, as the NAND flasher does), since nothing
   has been written. After a successful pairing the only option is "Press A to reboot"; after a
   failed one, only A = retry (caveats).
   - **A closes the tray before rebooting** (user: nothing before A; booting with the tray part
     open can start the drive's firmware in an odd mode). Only a GDR3120L in Mode B is asked:
     on A, MECHANISM STATUS (`BD`, byte 1 bit 4 = door open); if open, "Closing the drive
     tray...", START STOP UNIT `1B` LoEj + Start (not immediate: answers once closed), then
     `BD` again. Once it reads closed: " Closed. Rebooting.", 2 s so the log stays readable (user),
     then the reboot; otherwise the drive error and "Close the drive tray, then press A to
     reboot". Any other drive, or a GDR3120L not in Mode B
     (`0079` without the CD), reboots at once: in normal mode the GDR3120L refuses both
     commands (`1B` `5/81/00`, `BD` invalid opcode) [orig79-4b00 `atapi_start_stop_unit`
     @0x9002B1CC, `ssu_load` @0x9002B425, `atapi_mechanism_status` @0x9002A9F2; no per-build
     branches in the ixtreme-hitachi source].
   - **Not the SMC** (user: "we know it doesn't work"). On hardware (2026-12-11, `0079` after the
     79 Unlock) the SMC's tray query (`0A`) read `62` (closed) with the tray open, and the console
     rebooted. Cause, from the firmware: the drive's tray line to the console (port `0xD98C` bit
     0) drops while the tray moves in normal mode, but stock Mode B holds it high
     (`tray_apply_status`; LT+ patch 2 undoes this), and the tool sets Mode B before the 79
     Unlock's eject. So the SMC never saw the tray open. The SMC path (`HalOpenCloseODDTray`,
     query `0A`) was removed. The drive-side close worked on the user's `0079` (2026-12-11, tray
     left open after the 79 Unlock: closed, then rebooted).
9. **Hitachi GDR3120L `0032`–`0059`: `BB/30` only on verified stock firmware** (user: "I don't
   want to be responsible for a brick"). `Odd_CheckHitachiFirmware` reads `0x5000`–`0x3E7FF`
   exactly as JungleFlasher 0.1.96's "Ram Upload" does (blobs and stock SHA-1s in
   `HitachiBlobs.h`; mirror JungleFlasher, not gdr-tools). Three results (user: no stealth vs.
   non-stealth distinction; checksum errors grouped):
   `HITACHI_FW_CUSTOM` = code SHA-1 differs from JungleFlasher's `origNN.bin` or anything in
   `0x5000`–`0x5FFF`; `HITACHI_FW_BAD_CHECKSUM` = stock code but the word is 0 or the sum isn't 0;
   `HITACHI_FW_STOCK` = neither. STOCK with execute mode read back clear pairs with `BB/30`.
   - **CUSTOM pairs the JungleFlasher way** (user, 2026-12-11: "I don't want to use the stock DVD
     pairing routine on custom firmware, but the way JungleFlasher does it is fine"; this replaced
     "I don't want to use PairDvd on *any* custom firmware"). `HitFlashKey` sends Manual Spoof's
     steps: STOP + 7 s, unlock, read `0x00000`–`0x3FFFF`, fingerprint, stability test on `0x3F000`,
     write sector `0x4000` with the key at `0x4F00`, read everything back. Never `BB/30`. Allowed
     only if JungleFlasher's revision fingerprint (`method_374`) matches at check time
     (`FlashKeyWrite`); otherwise A is hidden with the user's message (Decision 10). Host-side
     additions only: the read must match the check's, the image comes from the first read since
     the check (retries never build on a half-written sector), nothing is written if the key is
     already there, and afterwards execute mode is disabled as after the check. Not run on
     hardware yet (fake drive only).
   - BAD_CHECKSUM and a failed check are refused before any write. JungleFlasher's `origNN.bin`
     are templates with the word zeroed (it writes the word on restore), so a real stock drive
     always has it set (user).
   - Pairing is gated in `DvdPair.cpp` too (`HitWriteAllowed`, `DVDP_STATUS_HITACHI_UNVERIFIED`),
     for any method. While it reads, the UI prints one "please wait" line (user: no
     JungleFlasher-style dots). Revisions JungleFlasher doesn't cover (`0027`, `0037`, `0061`)
     aren't checked or warned (user).
10. **The firmware check runs on the main screen** (user), before the menu, as
   `Drive:`/`Family:`/`Firmware:`. `Firmware:` is `STOCK` or `CUSTOM` on a checked Hitachi,
   else `known-good`/`UNRECOGNIZED`. On `0032`–`0059` custom firmware reads `Firmware: CUSTOM (key
   written the JungleFlasher way)` and offers A (Decision 9). Custom firmware whose fingerprint
   JungleFlasher doesn't know hides "A = Pair" and prints the user's exact message ("Custom
   firmware detected on Hitachi affected by the ixtreme set key bug. Please restore to stock
   firmware before attempting to use PairDvd", wrapped by hand); only BACK is offered. A wrong
   checksum, a failed check or a stuck execute mode also hide A, with a one-line reason. The old
   X-to-confirm prompt is gone: the report is on screen before A is pressed.
   - **Custom-firmware pairing output:** "Reading the drive's flash, please wait...", "Testing a
     flash write (sector 3F000)...", "Writing the key (sector 4000)...", "Reading the flash back,
     please wait...". On failure: the step, the drive error, and "Nothing was written to the
     drive's flash." when no sector write ran.
   - **Screen layout** (user, after run 11): the title, then start-up and progress messages (HV
     patch, "Looking for the 79 Unlock CD", "Unlocking the drive", "Reading the drive's
     firmware"), then a dash line, the drive report (`Drive:`, `Family:`, `Firmware:` and the
     lines that explain it, `DVD key:`) and a dash line, then "A disc is in the drive..." if one
     is, and the menu. Nothing but the drive report goes between the dash lines (`PrintRule`,
     `ShowDrive`).
   - **`0079` progress** (user): each result goes on its message's line, in the user's words:
     "Looking for the 79 Unlock CD, please wait... Found it." (else `Not found.` / `Couldn't read
     it.`), then "Unlocking the drive, please wait... Unlocked, remove the unlock CD", then
     "Reading the drive's firmware, please wait..." on its own line. "Unlocked" comes once the
     CD's code has run (`3B 07` good) and the CD is ejected; a chunk coming back in the read is
     what proves the flag. An unlock that stops before that ends the line with `Failed, remove
     the unlock CD` once the CD is ejected, else `Failed`. `DvdPair.cpp` reports both points
     through `Odd_SetHitachiProgress` (`HITACHI_STEP_CD_EJECTED`, `HITACHI_STEP_UNLOCKED`). The
     unlock line is 547 px in the console font: it fits 720p (1152 px of safe area) but would
     wrap on a 480p display (544 px). There is no "leave the tray open" warning (shut on the CD,
     the tray would spin it into the drive's buffer mid-read), and the old "Take the 79 Unlock
     CD out and close the tray" and "Unlocked by the 79 Unlock CD" lines are gone.
   - **Custom firmware on `0078`/`0079`** reads `Firmware: CUSTOM (Pairing safe on 78/79)` (the
     user's wording), in place of the old "Pairing is safe with every known ... firmware" line.
   - **`0078`/`0079` are checked again** (`HIT_78_79_CHECK 1`). The user's ask: report CFW on
     78/79 even though the key write is safe. Off 2026-12-10/11 ("skip 78/79 since the key write
     is safe"; "assume a 79 drive is safe"). Back on 2026-12-11 (user: "re-enable the 78/79
     codepath and start from what we did in step 3", read as hardware run 3's sequence). After run
     9 (user: "I want you to follow the exact same steps as JungleFlasher"): no flag test, no play
     position read, JungleFlasher's 8-byte `55 10`, and its STOP + 7 s before the read. The STOP
     is on `0078`/`0079` only: `0032`–`0059` keep the sequence tested on `0047` (user: "The code
     that existed prior to this 79 effort *was* tested on 0047 drives so we know it works fine").
   - They're one group, `0078/0079`, like JungleFlasher's "79 / 78" (user: same routines, only
     0079 needs the unlock CD). There are four stock hashes per revision (one per key-offset build)
     and one read routine.
   - Pairing stays offered on custom firmware. `0078` is read with the drive empty, no unlock.
     `0079` is read only with the 79 Unlock CD in the drive (the group's `DiscRev`); without the CD
     it isn't checked and pairs.
   - **They pair in execute mode** (user, after run 10, choosing "Pair in execute mode" over
     another way out). Nothing is sent after the read, as JungleFlasher and the kernel's XGD3 patch
     leave the drive, and the key write works there (Key findings). `ExecuteMode` is 1 after a read
     whose uploads were taken. Pairing is refused only when the check stopped on a timeout after
     Mode B ("The drive stopped answering"; nothing written, power cycle). The old ending, the
     wrong-checksum `3B 06` that got no answer in runs 9 and 10 (or the vendor reset), was kept
     behind a switch until run 11 showed pairing in execute mode works; then its code was removed
     (user: "we know *this* path works").
   - The `0079` unlock is JungleFlasher's only. The alternatives tried in runs 4–9 (READ CD fill,
     spindle stop, the kernel's 16-byte `55 10`, the play position read) were behind `HIT_79_*`
     switches until runs 10 and 11 confirmed JungleFlasher's steps; then the switches and their
     code were removed (user). Their results, the run log and what to record next are in
     `HITACHI_79_UNLOCK.md`.
11. **Reading the drive key (X) is hidden** (user: it doesn't really work; keep it for testing a
   drive that supports it). X still runs `DoReadKey` from the main menu; it just isn't listed.
12. **The main screen reads the console's DVD key and prints it** (user), as `DVD key:` at the
   end of the drive report, the last line before the closing dash line (user) (`ShowConsoleKey`;
   `CheckKernel`'s devkit HV patch runs before it). If `XeKeysGetKey(0x1A)` fails, the line says
   `NOT READABLE` with
   the status and A is hidden (user: refuse pairing without the key). The drive report and
   firmware check run either way. Pairing reads the key again before writing it.

## Caveats / open items

- **Pairing (A) needs the DVD key to be readable.** On a stock HV `XeKeysGetKey(0x1A)` fails (see
  Key findings), so the main screen hides A (Decision 12). With the user's updated HV patch the
  read succeeds.
- **Hardware results (user-reported):**
  - **Lite-On: pairing worked**, with the 18-byte sense output buffer passed to the IOCTL (as the
    recovery's old-console sender `sub_92089430` does).
  - **Hitachi GDR3120L rev `0047`: bricked.** Before the sense buffer was added, the unlock
    (`BB/30` + 16×`FF`) succeeded, then the set-key write timed out ("SATA: command timed out",
    "reset timed out", `0xC000016B`), and the drive was left unusable.
  - **Hitachi GDR3120L with the current build:** revs `0059` and `0079` paired; rev `0047` failed again with
    `0xC000016B` on the set-key write (no disc in the drive).
  - **Cause:** stealth custom firmware on the `0047` drives (see Key findings). It matches both
    failures exactly; the firmware on those drives hasn't been confirmed by a chip read yet.
  - **Firmware check on a GDR3120L `0032`–`0059`, `0078` and `0079`** (`ShowDrive` in
    `main.cpp`, Decisions 9 and 10). The `0032`–`0059` check (as it was before the `0079` work)
    has been tested on `0047` drives and works (user, 2026-12-11). Also tested off-console
    (`tools/fakedrive`, serving real images, incl. LT+ builds and the failure paths). On the
    user's `0079` with the 79 Unlock CD: run 10 unlocked and read it (`CUSTOM`), and run 11 paired
    it right after the check, with the drive in Mode B and execute mode (user: "it worked",
    2026-12-11). Not yet confirmed on hardware: the `0078` read and pairing.
  - **Custom-firmware sector write (`0032`–`0059`, Decision 9): not run on hardware yet.**
    Tested against the fake drive only (LT+ 2.0 `0047`/`0059`, failure paths). Untested from the
    360: a 6,280-byte upload and a `3B 07` that writes flash. First run: a drive with a known
    JungleFlasher dump, `DVDP_TRACE=1`, then a JungleFlasher dump to compare (`HITACHI.md`).
  - **`0079` with the 79 Unlock CD: eight runs on 2026-12-10, read then as failures**, probably
    wrongly (Key findings). Run 9 (2026-12-11): `3B 07` ok, then the flag test's `3B 06` timed out.
    Run 10, JungleFlasher's exact steps: unlocked and read (`CUSTOM`), then the closing probe timed
    out and pairing was refused. The probe is gone since (Decision 10). Run 11: checked and paired.
    Run log and next steps in `HITACHI_79_UNLOCK.md`.
  - **Ready wait before every key write** (`OddWaitReady`): TEST UNIT READY repeated while
    `0xC00000A3`/`0xC0000185`, up to 80 × 250 ms (the kernel's boot loop limits); a timeout or
    never-ready aborts without writing. Added for Hitachi (libxenon had to do the same); not in
    the recovery. It doesn't prevent the stealth-firmware brick: that drive has crashed, not
    stalled.
- **Never reboot or power off after a failed pairing** (user: it bricks the drive). The failure
  prompt only offers A = retry; the Guide button is the only other way out. Don't add a reboot
  option there. For the stealth-firmware case the drive is already dead once the unlock has
  run; the reboot only shows it (E64). Recovery then means reprogramming the flash chip
  (`HITACHI.md`, `tools/hitachi_fw.py`).
- **Pass-through errors come back as STATUS_SUCCESS + sense.** With an output buffer, the kernel's
  `SataCdRomFinishRequestSense` copies 18 sense bytes into it and completes with status 0.
  `OddIoctl` maps sense (response code 0x70/0x71) back to the NT status the kernel would return
  (`OddStatusFromSense`, e.g. 2/3A -> `0xC0000013`, 5/xx -> `0xC0000010`). Timeouts still fail
  with `0xC000016B`: 12 s per command, then a 20 s reset window (`SataChannelTimer`).
- **A read the drive answers with less than the data length fails with `0xC000003C`**
  (STATUS_DATA_OVERRUN, from `SataDiskTransferInterrupt`: bus master still active at the
  interrupt), with what was sent in the buffer. READ TOC always does (804 bytes asked, 20 sent
  for one track), so the 79 Unlock CD check takes it as success, as the
  kernel's own READ TOC and READ DVD STRUCTURE do (`SataCdRomFinishGenericWithOverrun` [21256 @0x800C6998]). The tool's
  other reads ask for fixed-size answers (INQUIRY, the key page, RAM and flash chunks, READ CD
  sectors), so a `0xC000003C` from one of those is still a failure.
- **Ejecting invalidates the handle: `0xC000026E` (STATUS_VOLUME_DISMOUNTED).** Opening
  `\Device\CdRom0` mounts a file system on it; once the tray opens, the 360 dismounts that volume
  (not the kernel itself: nothing in it calls `IoDismountVolumeByName`, probably XAM), and every
  request on a handle opened before then fails in the file system (`RawxPassIrpDownToTargetDevice`,
  `OdfxFsdDeviceControl` [21256]) without reaching the drive. JungleFlasher on Windows keeps its
  handle across the eject. So the 79 Unlock opens the drive again after its eject
  (`HitEjectAndReopen`), and `55 10` and `3B 07` resend on a new handle if they still get
  `0xC000026E` (`HitSendReopening`). Any new code that ejects must do
  the same.
- **Pairing is refused with a disc in the drive.** `Odd_CheckDisc` sends TEST UNIT READY; no
  media (2/3A) = empty, ready or not-ready = disc. The tool asks the user to eject and re-run.
- **Failures always show the drive's error; tracing is opt-in** (user: tracing off, but error
  codes still visible). `OddIoctlEx` records the last failed command (`Odd_GetLastError`: NT
  status, first 6 CDB bytes, sense key/ASC/ASCQ, and a step name where the CDB is ambiguous, e.g.
  `unlock (BB/30 + FF)` vs `set key (BB/30)`). Answers the code interprets (TEST UNIT READY's
  no-media/not-ready, check conditions JungleFlasher ignores) are put back, and the Hitachi check
  reports its failed step's error, not the cleanup's. `main.cpp` clears it before each operation
  and prints it on failure (`PrintDriveError`). `DVDP_TRACE=1 build.bat` defines
  `DVDP_TRACE_ENABLED` (either configuration): device open, every SCSI CDB (12 bytes) and status,
  kernel version, and key properties/read status; during the Hitachi flash read (~460 commands)
  only failing commands are traced. Tracing never prints key bytes (the main screen's `DVD key:`
  line does, on purpose).
- **Reading the drive key (X, hidden from the menu, Decision 11) doesn't work on every drive.** A
  tested drive rejected MODE SENSE page `0x25` with `0xC0000010` (sense `5`/`0x24`, invalid field
  in CDB), while INQUIRY worked. The recovery only reads this page for a DG-16D4S, so this is
  probably firmware-specific, but the supported revisions are unknown. Keep the feature, and
  don't treat this failure as a pairing failure or use the read to verify a pairing.
- `DVDP_ODD_NEW` authenticates (`A5/10`) with the *same* key it sets. The recovery's D4S flow
  authenticates with a separate constant; add an auth-key parameter if that's ever needed.

## Reference sources (not in this repo)

- `11775.3_Xenon_Recovery` (from the 11775.3 TK SDK): the recovery analyzed (`default.xex`, no
  PDB). Its kernel is `xboxkrnld.exe` build `4C6787B8`: `XeKeysSetKey`, keyvault marshal,
  SataCdRom table @`0x80044C28`, `SataCdRomVendorPLDS`/`...Revision7485`/`8385`.
- `21256.18_Xenon_Recovery_with_Symbols`: newer kernel `xboxkrnlc.exe` build
  `55EFF578`, with the complete drive-match table (BenQ `PBDS`/`VAD6038`, full
  Hitachi/Samsung/Lite-On revs, `SATA`/`DVD-ROM`/`6243`).
- Method: basefile dumped with xorloser `XexTool v6.6 -b` (devkit zero-key), imports named via
  `XexTool -i` + `x360_imports.idc`, disassembled with IDA 9.4 Pro headless
  (`idat.exe -A -S<script>`) and the Hex-Rays PPC decompiler.
- GDR3120L firmware: JungleFlasher 0.1.96's stock images (`firmware/Stock Firmware/Hitachi
  (Phat)`) and LT+ builds, plus an archive of older Hitachi releases (Xtreme, iXtreme,
  Maximus/garyOPA, C4EVA, LT+ 1.1, Birdy patches). The drive CPU is a Panasonic MN103
  (MN10300); IDA has no module for it, so disassemble with GNU binutils built with
  `--target=mn10300-elf` (`objdump -D -b binary -m mn10300 --adjust-vma=0x90000000`).
  `Hendi48/gdr-tools` on GitHub has FirmCrypt, flashsec and a recovery-mode flasher, but is
  outdated: follow JungleFlasher. JungleFlasher's Hitachi code is in the deobfuscated build's
  `ns0/Form1.cs` (decompile with ILSpy's `ICSharpCode.Decompiler.dll`); its code blobs are
  native data in `-Module-.cs` (`struct45_*` read routines, `struct52_*` unlocks).

## Conventions

- Keep findings traceable: when a constant/string comes from a binary, cite the source
  (`[kernel]`/`[recovery]`/build id) in a comment, as done in `ClassifyDrive`.
- Git commit messages end with a `Co-Authored-By: <model name> <noreply@anthropic.com>` trailer
  naming the model currently in use (e.g. `Claude Opus 5.5`).
