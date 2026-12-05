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
  `_DEBUG`.

**Ground truth:** the SDK (`%XEDK%`) and the Simple 360 NAND Flasher (its source, plus a built
copy and build logs). When the build misbehaves, compare against the flasher before concluding
a tool is broken.

- **Toolchain:** `%XEDK%\bin\win32\{cl,link,imagexex}.exe` (cl is the PowerPC cross-compiler,
  v16 / VS2010). Use the **xbox** include/lib dirs only; `include\win32`'s `xnamath.h` rejects
  Xbox 360.
- **Vendored:** XexTool (`tools`; override with `%XEXTOOL%`). Link the same lib set the flasher
  uses.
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
  The stealth hides itself from memory reads, so the tool can't detect it. Details and the
  per-firmware results (354 images checked) are in `HITACHI.md` and the README table.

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
   has been written. After a pairing attempt runs (success or failure, not a cancel), the only
   option is "Press A to reboot".

## Caveats / open items

- **Pairing (A) needs the DVD key to be readable.** On a stock HV, A stops at
  `XeKeysGetKey(0x1A)` (see Key findings). With the user's updated HV patch the read succeeds.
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
  - **Warning before pairing a GDR3120L on `0059` or older** (`ConfirmOldHitachi` in
    `main.cpp`): X to continue, B to cancel. `0061`, `0078` and `0079` aren't warned. No
    firmware for `0061` (or `0027`/`0037`) was available to check.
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
- **Pairing is refused with a disc in the drive.** `Odd_CheckDisc` sends TEST UNIT READY; no
  media (2/3A) = empty, ready or not-ready = disc. The tool asks the user to eject and re-run.
- **Debug builds trace each step** (`DVDP_TRACE_ENABLED`, set by `build.bat` in debug): device
  open, every SCSI CDB and status, kernel version, and key properties/read status. Use that output
  instead of guessing which call failed. Key bytes are never printed.
- **Reading the drive key (X) doesn't work on every drive.** A tested drive rejected MODE SENSE
  page `0x25` with `0xC0000010` (sense `5`/`0x24`, invalid field in CDB), while INQUIRY worked.
  The recovery only reads this page for a DG-16D4S, so this is probably firmware-specific, but
  the supported revisions are unknown. Keep the feature, and don't treat this failure as a
  pairing failure or use the read to verify a pairing.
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
  `Hendi48/gdr-tools` on GitHub has FirmCrypt, flashsec and a recovery-mode flasher.

## Conventions

- Keep findings traceable: when a constant/string comes from a binary, cite the source
  (`[kernel]`/`[recovery]`/build id) in a comment, as done in `ClassifyDrive`.
- Git commit messages end with a `Co-Authored-By: <model name> <noreply@anthropic.com>` trailer
  naming the model currently in use (e.g. `Claude Opus 5.5`).
