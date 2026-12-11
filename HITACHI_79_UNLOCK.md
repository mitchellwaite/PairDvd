# GDR3120L `0079`: checking the firmware with the 79 Unlock CD

**Status: the check and pairing work on the 360 (runs 10 and 11, 2026-12-11).** With
JungleFlasher's steps the CD unlocked the user's `0079`, the whole flash read went through, and the
drive reported as `CUSTOM`. The tool's own closing step, the wrong-checksum `3B 06`, then timed out,
as it did in run 9, so pairing was refused ("Run 10"). The user chose to drop it: the check now
ends as JungleFlasher's does, with nothing sent after the read, and `0078`/`0079` pair with
execute mode on (Done, item 8). Run 11 paired the drive that way (user: "it worked"). `0078`
hasn't been tried on hardware.

The goal is to report stock or custom firmware on a `0079`, as the tool does on `0078`. That needs the drive
unlocked first. The eight hardware runs (below) were read as "the unlock never worked", and the
check was switched off. A re-reading of stock `0079` on 2026-12-11 said otherwise. The test behind
that verdict (a bare `55`, then `HitConfirmExecuteOff`) can't see the unlock flag on
`0078`/`0079`. The good `3B 07` in runs 3–7 means the CD's routine ran, and that routine sets the
flag first ("What the runs show"). Run 8 failed for another reason: execute mode never came on. A
second review the same day checked that reading against the disassembly and found it right
("Review").

`HIT_78_79_CHECK` is 1 again, which covers the whole `0078/0079` group (one `kHitGroups` entry,
JungleFlasher's "79 / 78"; its `DiscRev` marks `0079` as the one that needs the CD). Run 9 used
run 3's sequence with a `3B 06` flag test after `3B 07` and the kernel's 16-byte `55 10`. The flag
test timed out ("Run 9"). The user then asked for **JungleFlasher's exact steps**: its 79 Unlock,
then its Read, with no flag test in between ("JungleFlasher's unlock and read").

Without the CD in the drive a `0079` isn't checked: the main screen shows `Firmware: known-good`
and it pairs like any other safe drive. The key write is safe on every known `0079` build, stock or
custom, so the check only reports.

## Why `0079` needs an unlock

`0079`'s `3B 06` handler (`vendor_upload_start_r79`, `orig79-4b00 @0x90029FE0`) tests bit `0x10`
of RAM `0x5BD`. (The MODE SELECT upload handler, `@0x9002679C`, tests it too, but nothing on
`0078`/`0079` ever runs that handler: see "MODE SELECT in execute mode" below.) Nothing in the
firmware sets the bit, and the RAM poke (`E7 'HIT' CC`) that unlocks `0047`/`0059` is stubbed out
on `0078`/`0079`, as is the RAM read (`E7 'HIT' 01`). Only code read from a disc can set it:
JungleFlasher's "79 Unlock" audio CD. The 21256 kernel does the same for XGD3 discs
(`SataCdRomActivateHCDFRuntimePatch`): it reads its patch from the disc, enables execute and jumps
to RAM. Nothing clears the bit again once set (only `PREVENT/ALLOW` writes the whole byte, and it
keeps bit `0x10`).

## The 79 Unlock CD

JungleFlasher's `79_Unlock.rar` (`Image.bin`/`.cue`, cue `BINARY`, plus CD-Text "Success") is one
300-sector audio track. It carries the 12-byte routine `fe 80 bd 05 10 80 04 02 f1 06 f0 fc`
(`bset 0x10,(0x5BD); mov 4,d0; movbu d0,(0x6F1); rets`, `kHitUnlock79`) about 960 times, each after
a run of about 532 nops (`0xCB`), every 544 bytes. Run sector by sector from the first byte (zeros
are `clr d0`, harmless):

| Sectors | Contents | Runs into the routine? |
|---|---|---|
| 0 | 264 zero bytes, then music | **no** |
| 1–219 | nops, zeros and the routine | yes (about 2% of arbitrary start offsets land mid-routine) |
| 220–255 | music | no |
| 256–299 | silence | no |

The user's burned copy reads back in the image's byte order, and unlocks `0079` drives with
JungleFlasher on a PC.

`0x6F1` is `cmd_phase`. Writing 4 there is what lets the `3B 07` that ran the routine finish with
good status (see `3B 07` below).

## JungleFlasher's unlock and read

The automatic unlock (`Form1.method_389`; `method_390` is the same over ATA) doesn't check the
disc at all:

1. `A5` PLAY AUDIO(12), LBA 0, `0x12B` sectors (checks sense)
2. sleep `Delay79` (registry, default 500 ms)
3. `4B` pause
4. `1B` with LoEj (eject)
5. sleep 2000 ms
6. `55 10` + 8 bytes `00 06 00 00 00 00 00 00` ("enable execute", sent once; only checks that
   `DeviceIoControl` succeeded)
7. `E7 48 49 54 3B 07 00 00 00 00 00 01` (run the buffer at `0x80000000`; checks sense), then
   "Done!"

Manual mode: play, 200 ms, pause, the user ejects, then `55 10` + `3B 07`. JungleFlasher's Mode B
(`E7 30`) is a separate step, sent while the drive powers on, so on a PC the drive is in Mode B
too.

Then the user takes the CD out and presses Read (`method_364`), the same for every revision:

1. `1B 00 00 00 00 00` (STOP, `method_380`); if the drive answers good, sleep 7000 ms ("Stopping
   the Disk - No disk is required, remove next time...")
2. `method_383`: the RAM-poke unlock and its `55 10`, only for `0047` and `0059`; nothing for the
   "79 / 78" group
3. `method_396` ("Intel", the default): for each 1 KB chunk, `E7 48 49 54 3B 06 00 00 00 00
   <len16>` with the read routine (384 bytes the first time, its first 20 bytes after), then
   `E7 48 49 54 3B 07 00 00 00 00 00 01` reading 1 KB. Neither command's sense is checked.

Nothing tests the unlock flag: if it didn't take, the first upload is the first thing to fail.
Nothing leaves execute mode afterwards either.

**What the tool sends now:** the disc check (TEST UNIT READY, READ TOC,
READ CD of 4 sectors; read-only, so no other disc is ever run as code), `E7 30`, then exactly the
steps above, with these differences:

- After the eject the 360 dismounts the volume, so the drive is opened again (`HitEjectAndReopen`).
  Commands that still get `0xC000026E` are resent on the new handle.
- There's no human pause between the unlock and the Read: the CD is still in the open tray during
  the read.
- The read covers `0x5000`–`0x3E7FF` (JungleFlasher reads from `0x0000`). It stops at the first
  upload or run the drive rejects.
- Nothing after the read, as in JungleFlasher (since run 10). Before, the tool's own cleanup
  followed: the wrong-checksum `3B 06` once an upload had gone through, else the vendor reset
  `E7 0E 'HL'`. Its code was removed after run 11.

## Firmware facts (orig79-4b00)

Symbols: `mn10300-elf-nm` on `ixtreme-hitachi/build/obj/stock-0079-4b00.elf` (filter out the
`.Loc` labels); disassemble with `mn10300-elf-objdump -d` on the same file. That build matches
JungleFlasher's `orig79-4b00.bin` byte for byte. The workbench's `annotations/` use another build's
addresses.

- **`3B 07`** (`vendor_upload_exec @0x9002A164`): needs a nonzero length in the CDB and execute
  mode (`btst 8,(0x5B6)` `@0x9002A1E1`), else error `0x0A` (sense `5/24/00`). Then
  `vendor_jump_to_dram` (`@0x9002A202`): `and 0xFDFF,psw` (the firmware's usual interrupt mask), an
  output bit (`@0x90009BF6`, probably the LED) and `calls 0x80000000`.
- **A good `3B 07` means the code it ran ended the command.** After the call `vendor_upload_exec`
  returns 1 (`@0x9002A1F5`). For a 1, `atapi_vendor_e7` doesn't set `cmd_phase` (`0x6F1`) to 4
  (`@0x90025814`–`@0x90025819`), so the command stays in phase 2. The main loop (`main_task_poll`,
  `@0x9001AE49`) then runs phase 2's handler again (`cmd_phase_run_atapi @0x9001AF16`, still
  `atapi_vendor_e7`): the same `3B 07`, calling `0x80000000` again. Status goes out only once
  something writes 4 to `0x6F1`, and the CD's routine does that right after `bset 0x10,(0x5BD)`.
  Code that returns without doing it is called over and over, and the `3B 07` times out. Code that
  crashes never answers either.
- **`0x80000000` is DRAM offset 0**, the first slot of the CD ring (`copy_from_dram @0x90033748`
  reads DRAM as `0x80000000 | offset`). The ring is 87 slots of `0xAC8` bytes (raw 2352-byte
  sector first, then C2 and sub-code; descriptors at DRAM `0x3A9F8`).
- **The ring is only flushed** (indexes back to 0, `rd_stop_and_flush @0x9001E2C9`) by resets,
  attentions, REQUEST SENSE with an attention pending, uploads and CD-Text; a new read
  (`rd_req_new`) carries on from the current write slot.
- **PLAY vs READ CD:** play runs the decoder in read mode 6, READ CD of audio in mode 5
  (`cdrd_switch_to_audio`). During play the firmware only reads each slot's sub-Q back from DRAM.
  Even so, runs 3–7 say PLAY does leave the CD's audio in slot 0: their `3B 07` came back good,
  which needs the routine (above). This replaces the earlier theory that PLAY stores no samples.
- **Execute mode** is bit `0x08` of `0x5B6`. It's set in `mode_select_commit` (`@0x90026417`), but
  only if `btst 0xBF,(0x65C)` is clear, and by `3B 06` (`@0x9002A01B`). `0x65C` is byte 8 of MODE
  SELECT's receive buffer (`0x654`), the first byte after the 8-byte header. **JungleFlasher's
  8-byte `55 10` never writes it, so whether execute mode comes on depends on whatever an earlier
  command left there.** The kernel's `SataCdRomHLDSEnableFlashExe` sends 16 bytes instead
  (`SataCdRomHLDSSpecialModeSelect @0x801C0C48`: `00 06 48 4C 00 00 00 00 00 06 48 4C 00 00 00
  00`). That list is page `00`, length 6, `HL`, which `msel_page00_hl` (`@0x90025E8F`) accepts;
  `mode_select_commit` then sees `00` at `0x65C` and turns execute mode on. Both forms need Mode B:
  outside it, every page but `01`/`20`/`3B`/`3C`/`3E`/`39` is rejected with `0x0B` (`@0x90025DEF`).
- **What writes `0x65C`** (direct stores; a buffer copy could also):
  - READ SUB-CHANNEL clears it: `atapi_read_subchannel` zeroes 24 bytes from `0x654`
    (`@0x90028D18`). A current-position reply in LBA form (as the tool's position read in runs 4–9 asked for) then writes
    the top byte of the absolute LBA there (`msf_to_lba_be`, `@0x90028F2C`). That byte is `00`
    anywhere from LBA 0 on, and `FF` only in the 2 s before it.
  - REQUEST SENSE writes `00` (`@0x90025591`: the top byte of the command-specific information,
    which is at most 16 bits). So the kernel's own REQUEST SENSE after any rejected command leaves
    it `00`.
  - MODE SENSE pages `01`, `20`, `3B`, `3D`, `3E` and `39` leave their page code there.
  - So do READ TOC format 1, READ DISC INFORMATION on a CD, READ FORMAT CAPACITIES, a CSS REPORT
    KEY, the READ DVD STRUCTURE list and READ SUB-CHANNEL's MCN and ISRC.
- **MODE SELECT in execute mode** (`atapi_mode_select10 @0x90025CF4`) only skips the CDB length
  checks (`btst 8,(0x5B6)` `@0x90025D05`, `bne` `@0x90025D0A`). It then receives the list and runs
  `mode_select_apply` (`@0x90025D65`) as usual. **It never goes to the upload handler.**
  - On all four stock `0079` builds (and on `0078`), the handler's address (`0x9002679C` here)
    appears once in the image, in a comparison in `xfer_out_needs_copy` (`@0x9001BF4B`). Its
    clearing of execute mode (`@0x900267C9`) is dead code.
  - The branch to it exists only on `0032`–`0059`, where the bare `55` "disable execute" does
    work.
- **A bare `55` in execute mode:**
  - The empty data-out finishes at once (`xfer_out_start @0x9001BE05`), and `mode_select_apply`
    dispatches on whatever is at `0x65C`, with a list length of 0.
  - For `00` or `40`, or any other page that isn't `01`, `20`, `3B`, `3C`, `3E` or `39`, the answer
    is error `0x0B`, sense `5/26/00` (Mode B: `@0x90025E08` → `@0x90025E44`). It doesn't matter
    whether the unlock flag is set, and execute mode stays on.
  - Outside execute mode a bare `55` returns good (`@0x90025D18` → `@0x90025D76`).
  - So on `0078`/`0079`, `HitConfirmExecuteOff`'s answers say nothing about the flag.
- **`3B 06` does tell whether the flag is set:**
  - **Flag clear:** `vendor_upload_start_r79` returns at once (`beq @0x90029FE5` →
    `@0x9002A00B`). The answer is good status, and the drive takes no data.
  - **Flag set:** the upload runs. It turns execute mode on (`@0x9002A01B`) and the data goes to
    DRAM `0x80000000`. At the end, `vendor_upload_wait` checks the checksum. If it's wrong, the
    answer is error 7 (`@0x9002A152`), sense `4/00/00` (`sense_code_table @0x9003C270`; Mode B
    doesn't remap 7, see `sense_remap_modeb @0x9001BA03`). It also turns execute mode off (`bclr 8`
    `@0x9002A157`), so no `3B 07` can run what was sent.
  - `0078`'s `3B 06` has no flag test, so there a wrong checksum always gives `4/00/00` and turns
    execute mode off.
- **Other ways out of execute mode:**
  - `E7 0E 'HL'` (CDB `E7 0E 48 4C`, then zeros; `@0x90025720` → `vendor_e7_hl_reset`). It calls
    `reset_clear_cmd_flags` (`@0x90025CDA`), which clears bit `0x08` (`@0x90030B50`). It also stops
    reading and raises the reset unit attention: the next command gets `6/29/00`.
  - ATA DEVICE RESET calls the same routine (`@0x90030A8F`).
  - Power-off.
  - Nothing else clears the bit.
- **Unit attention:** MODE SELECT first runs `atapi_check_attention` (`@0x9001B565`): in Mode B a
  pending medium change (`0x179` bit `0x20`) rejects the command once with `6/28/00`. A disc load
  or a reset sets it; opening the tray clears it.
- **STOP** (`1B` without LoEj/Start, `ssu_stop @0x9002B261`) stops the read engine (that ends audio
  play), clears the read state and sets power state 0; the spindle spins down after the good
  status.
- **No way to look at DRAM:** `E7 'HIT' 01` is stubbed, and READ BUFFER (`3C`) only reads a
  128-byte vendor block from flash. For the unlock flag, use the `3B 06` probe above.
- **`3B 06` sizes its transfer by the ATAPI byte count; MODE SELECT doesn't in DMA mode.**
  - `vendor_upload_chunk` (`@0x9002A02F`) takes the byte count the host sent with the PACKET
    command (`0xCC72`/`0xCC71`), rounds it to `(count + 1) & 0xFFFE`, and receives the upload in
    chunks of that size. It never looks at the DMA bit.
  - The generic data-out start used by MODE SELECT (`xfer_out_start @0x9001BDF9`) takes the whole
    length in one go when the command is DMA (`ata_features` bit 0, `@0x9001BE0D`) or the count is
    0.
  - A count of 0 or `0xFFFF` gives 0-byte chunks, which never finish. A count smaller than the
    upload splits it into several chunks of one DMA transfer.
  - When the drive starts a data transfer it writes the chunk length into its byte count registers
    (`@0x9001BD87`).
  - The same code shape (count high byte, `asl 8`, store, count low byte) is in every stock
    image, `orig32` to `orig79`, five times each.
- **The 360 never sets the byte count for a packet command.** `SataCdRomIssueAtapiRequest`
  [21256 xboxkrnld `@0x800C2D28`] writes the features register (`0x7FEA1201`: 1 = DMA when there's
  data). `SataCdRomWritePacket` (`@0x800C2BD8`) writes the command (`0xA0`) and the CDB, and
  `SataCdRomSelectDeviceAndSpinWhileBusy` the device register. Nothing in that path writes
  `0x7FEA1204`/`1205`, so the drive gets whatever those registers last held. Windows' ATAPI
  drivers set the count from the transfer length.
- **But uploads do work from the 360:** the tool's check reads `0047` drives on the 360 (user,
  2026-12-11), and its first 384-byte upload comes right after the 8-byte `55 10`. So whatever
  count the 360 sends is large enough, and it isn't the length of the last data transfer. The
  byte count doesn't explain run 9.
- **The 360 kernel** resets the drive (`SataChannelResetDevice`, COMRESET) only after a command
  timeout (`SataCdRomFinishGeneric`, `0xC00000B5`).

## Hardware runs (user's 0079, Falcon, 2026-12-10)

As recorded at the time. The "flag clear" readings are corrected in the next section.

| Run | Sequence | Result |
|---|---|---|
| 1 | disc check | `0xC000003C` on READ TOC (short transfer). Fixed: the TOC read takes the overrun, as the kernel does. |
| 2 | JungleFlasher's order | play, pause, eject OK; `55 10` failed with `0xC000026E` (volume dismounted when the tray opened). Fixed: open the drive again after the eject. |
| 3 | JungleFlasher's order, 500 ms | all commands good; bare `55` x4 `5/26/00`: read then as execute mode on, flag clear. |
| 4 | 2 s play, position checked | same as 3. |
| 5 | same, with the unlock log | `E7-30 A5 4B 42 1B 55-10 E7-3B07` all good, played to sector 154, paused, routine in disc order; bare `55` x4 `5/26/00`. |
| 6 | no eject (CD paused) | `3B 07` good, then every command timed out (`0xC000016B`, about 32 s each) until power-off. The spindle must be stopped before `3B 07`. |
| 7 | spindle stop, tray shut | same as 5, no hang. |
| 8 | READ CD of sectors 10–129, stop, `55 10`, `3B 07` | 120 of 120 sectors read run into the routine; `E7-30 BE 1B 55-10` good, then **`3B 07` refused, `5/24/00`: execute mode never came on**. Nothing ran, so no power cycle was needed. |
| 9 (2026-12-11) | run 3's order, position read, the kernel's 16-byte `55 10`, then the `3B 06` flag test | Played to sector 41, paused, routine in disc order; `E7-30 A5 4B 42 1B 55-10 E7-3B07` all good, then **the flag test timed out** (`0xC000016B`, no sense). Execute mode unconfirmed, so pairing waited for a power cycle. See "Run 9". |
| 10 (2026-12-11) | JungleFlasher's steps (8-byte `55 10`, no position read, STOP + 7 s, the read) | **Unlocked, read, `Firmware: CUSTOM`.** Then the closing wrong-checksum probe got no answer after a long pause: "Execute mode wasn't confirmed off", pairing refused. See "Run 10". |
| 11 (2026-12-11) | as run 10, with nothing sent after the read | **Checked and paired** in Mode B and execute mode, CD taken out and tray closed before A (user: "it worked"). |
| 12 (2026-12-11) | as run 11, tray left open, then A with the SMC tray check | Paired; **the SMC read the tray closed and the console rebooted with it open.** Stock Mode B holds the drive's tray line high while the tray moves, so the SMC missed the eject (CLAUDE.md Decision 8). The tool now asks the drive (`BD`, `1B` load). |
| 13 (2026-12-11) | as run 12, with the drive-side tray check (`BD`, `1B` load, `BD`) | **The tray closed, then the console rebooted** (user: "it worked"). |

## What the runs show (re-read 2026-12-11)

- **Runs 3, 4, 5 and 7 most likely unlocked the drive.** Their `3B 07` came back good. On stock
  `0079` that needs the code at `0x80000000` to write 4 to `0x6F1` ("Firmware facts", `3B 07`),
  which is what the CD's routine does after setting the flag. The only way to get that answer
  without the flag is to start inside a copy of the routine, past its `bset`: about 2% per run.
  Run 6's `3B 07` was good too.
- **The "flag clear" verdict came from a test that can't see the flag.**
  - For the 8-byte `55 10` to turn execute mode on, `0x65C` had to be `00` or `40`.
  - Nothing after it writes there: `3B 07` copies its CDB to DRAM `0x80010010`, and the routine
    only touches `0x5BD` and `0x6F1`.
  - So each bare `55` was page 0 with a list length of 0, which gives `5/26/00` whether or not the
    flag is set. The kernel's REQUEST SENSE after each rejection writes `00` to `0x65C`, so all
    four answers were the same.
- **PLAY does fill slot 0.** The theory that PLAY stores no samples, so slot 0 kept sector 0 from
  the disc check, doesn't fit. Sector 0 is zeros then music, which wouldn't end the command, so
  those `3B 07`s would have timed out.
- **Run 8's failure was real, and the switch to READ CD caused it.**
  - In runs 3–7 the play-position read (`42`, in run 5's log) came just before `55 10`. READ
    SUB-CHANNEL leaves `0x65C` at `00` at any position past LBA 0 (run 5 reached sector 154).
  - The READ CD fill sends no `42`, so `0x65C` held whatever an earlier command had left (for
    example, a page code from a MODE SENSE), and the 8-byte `55 10` didn't turn execute mode on.
  - Which command wrote that byte isn't known.
- **Run 6's hang isn't explained by this.** The routine ran (good `3B 07`); what stopped the drive
  afterwards, with the CD still paused, is open. Stopping the spindle first (run 7) avoided it.
- **Why the bare `55` was trusted:** the idea that MODE SELECT goes to the upload handler in
  execute mode comes from `0032`–`0059`, where it's right. The fake drive applied it to
  `0078`/`0079` too, which is why the off-console tests passed.

## Review (2026-12-11)

Checked against `stock-0079-4b00.elf` (and `stock-0078-4b00.elf` where noted):

- **The firmware facts above hold:**
  - `3B 07` and `cmd_phase`. A return of 1 from `vendor_upload_exec` skips the write of 4 at
    `@0x9002581B`, and `cmd_phase_run_atapi` calls `atapi_handler` again.
  - MODE SELECT in execute mode: the `bne` at `@0x90025D0A` skips the length checks, then
    `mode_select_apply` runs as usual.
  - The 16-byte list: `msel_page00_hl` returns 0 for length 8 and `06 'H' 'L'`, and then
    `mode_select_commit` runs. That commit also loads `upload_len` from `0x660`, which is `0` in
    this list and unused by `3B 07`.
  - `3B 06`: the flag test is at `@0x90029FE0`; `0078` calls `vendor_upload_start_nocheck` instead.
    The checksum is the byte sum plus the LE16 of the last two bytes, and it must be 0.
  - `E7 0E 'HL'`: `reset_clear_cmd_flags` is called unconditionally (`@0x90025CDA`), and
    `atapi_vendor_e7` still sends status afterwards (`@0x9002581B`).
- **`E7 0E 'HL'` also closes an open tray** (`tray_close_request @0x90025C63`, when
  `servo_activity` is 13). After a failed unlock with the CD ejected, the CD goes back in. The
  main screen then asks for it to be taken out.
- **A stale `0x3B` at `0x65C` is harmless to JungleFlasher's 8-byte `55 10`.** `key_write_handler`
  with a header-only list (CDB length 8) answers good and writes nothing (`@0x90027A07` →
  `@0x90027C8B`). Execute mode just stays off.
- **PLAY doesn't flush the ring.** There's no call to `rd_stop_and_flush` between
  `atapi_play_audio_msf` and `atapi_play_track_relative` (`@0x90024D12`–`@0x90025133`). So where
  a play's audio lands in the ring is still open. A play from LBA 0 that started writing at slot 0
  would put sector 0 there (zeros, then music), and JungleFlasher's unlock couldn't work. That it
  works on a PC, and gave a good `3B 07` here, says slot 0 gets a later sector (read-ahead
  wrapping the ring, or a write slot left elsewhere by earlier reads).

## Run 9 (2026-12-11)

The screen: `Firmware: check FAILED (0xC000016B)`, step "test the unlock flag (E7 3B 06)", drive
error `0xC000016B` on `E7 48 49 54 3B 06` with no sense. The CD played to sector 41 and paused,
with the routine in disc order. The log read `E7-30 A5 4B 42 1B 55-10 E7-3B07` all `ok`, then
`E7-3B06:C000016B`.

- **`3B 07` was good again,** as in runs 3–7: the CD's routine ran.
- **Why the probe timed out isn't known.** `3B 06` uploads work from the 360 on `0047` (user), so
  it isn't the upload as such. What's left:
  1. **The drive stopped answering after `3B 07`,** as in run 6, and the probe was just the next
     command. Run 6 had the CD still spinning; here it was ejected, and runs 3–5 and 7 answered
     the commands after `3B 07` (bare `55`s).
  2. **The flag was clear** (the routine started past its `bset`, about 2%), and the 360 timed out
     the 20 bytes the drive never took. A transfer the drive cuts short normally comes back as
     `0xC000003C`, as every READ TOC does, so this is the less likely one.
  3. **Something specific to `0079`'s upload** right after the CD's routine ran.
- **Run 10 can tell the first one apart.** JungleFlasher's next command after `3B 07` is the
  STOP, which carries no data. If the drive stopped answering, the STOP times out ("stop the disc
  (1B)"). If the STOP answers and the read's first upload times out, it's 2 or 3.
- **Run 10 answered it:** after the same unlock, the STOP and the whole read worked, and only the
  same wrong-checksum probe at the end timed out. Run 9's timeout was the probe itself (see
  "Run 10").

## Run 10 (2026-12-11)

JungleFlasher's steps, as shipped. The screen: `Firmware: CUSTOM`, "Unlocked by the 79 Unlock CD",
then "Execute mode wasn't confirmed off. No key was written, so turn the console off and on and try
again." The user saw a long pause before the result.

- **The first full `0079` check from the 360.** The unlock took (a read chunk came back, so the
  flag was set), JungleFlasher's 8-byte `55 10` turned execute mode on without a position read (as
  in run 3), and all 229 chunks were read. The user's drive runs custom firmware.
- **The closing probe got no answer** (`ExecuteMode` -1: no sense, no overrun; most likely the
  same `0xC000016B` as run 9, after the 12 s timeout and the 20 s reset). It's the only failing
  command in both runs, and the only `3B 06` that ends in an error: the read's uploads, which carry
  the right checksum, all went through.
- **On the drive, the wrong checksum looks ordinary:** `vendor_upload_wait` sets error 7 and clears
  execute mode (`@0x9002A152`/`@0x9002A157`), then sets `cmd_phase` to 4 like a good upload
  (`@0x9002A15C`), and `atapi_send_status` (`@0x9001AFB2`) sends it as `4/00/00` with nothing
  unusual on that path.
- **The 360 retries hardware errors.** `SataCdRomFinishRequestSense` [21256 xboxkrnld
  `@0x800C6520`] resends any command answered with sense key 4 and ASC `00` or `08` until its retry
  count reaches the limit. `SataCdRomStartIo` (`@0x800C9080`) sets the count to 0 and the limit to
  4; a retry (`SataChannelRetryCurrentPacket`, `@0x800CB148`) goes back through
  `SataCdRomDispatchIo`, which doesn't reset it. So the probe is sent up to 5 times, each followed
  by a REQUEST SENSE. Only IOCTL `0x4D018` turns that off (`SataCdRomStartScsiPassThrough` sets the
  limit to 0 for it; the tool uses `0x4D014`). Why the retries would end in a timeout isn't known,
  but the probe is the one command the tool sends that the kernel retries this way.
- **The kernel itself leaves `0078`/`0079` in execute mode.** For an XGD3 disc,
  `SataCdRomActivateHCDFRuntimePatch` (`@0x800C4F58`, method 1, when `E7 'HIT' 01` fails) sends
  Mode B, two direct reads of the patch from the disc, `SataCdRomHLDSEnableFlashExe` (the 16-byte
  `55 10`) and `SataCdRomHLDSJumpToRam` (`3B 07`), and nothing after. The console then carries on
  with execute mode on. JungleFlasher sends nothing after its read either.
- **The key write works in execute mode** on `0078`/`0079` (checked again after run 10, in
  `orig78-4b00` and `orig79-4b00`): `atapi_mode_select10` only skips its length checks there
  (`@0x90025D05`; the tool's 58-byte list passes them anyway), receives the list as usual, and
  `mode_select_apply` (`@0x90025D81`) sends page `3B` to `key_write_handler` (`@0x90027A00` on
  `0079`, `@0x900279F1` on `0078`), which tests neither execute mode nor Mode B.
- **The user's choice:** "Pair in execute mode" (Done, item 8).

## Ruled out

These were ruled out while looking for a failure that probably didn't happen. They still hold:

- The disc (it unlocks with JungleFlasher; byte order checked on the 360).
- The play not reaching slot 0 (a 2 s play past every slot, position read back).
- The tray opening and the 360's reaction to it (run 7, tray shut).
- Mode B (JungleFlasher's users send it too).
- Anything clearing the flag afterwards, a unit attention eating `55 10` after the eject, a
  stale CPU cache (the firmware never touches the cache registers), a 360-side drive reset.

## Done (2026-12-11)

The earlier "Next steps" 1–3, 5 and 6, then (after run 9) item 7, and (after run 10) item 8.
Item 7 undid the flag test in item 1 and made JungleFlasher's 8-byte `55 10` the default again;
item 3's 16-byte list is still a switch. Item 8 replaced item 2.

1. **The flag test** (`HitLeaveExecute`, right after `3B 07`; removed after run 9): `E7 48 49 54
   3B 06 00 00 00 00 00 14` with 18 × `00`, then `01 00`.
   - **`4/00/00`:** the flag is set and execute mode is off. On to the flash read.
   - **Any other answer** (good status, an overrun, other sense): the flag is clear. The step
     reads "79 Unlock didn't take (unlock flag clear)". The cleanup sends `E7 0E 'HL'` and a TEST
     UNIT READY for the `6/29/00`.
   - **No answer** (e.g. a timeout): the step reads "test the unlock flag (E7 3B 06)", and nothing
     more is sent.
   - The probe, the reset and the TEST UNIT READY are all in the unlock log.
2. **The same probe ends every `0078`/`0079` check** in place of the bare `55`, so it confirms
   execute mode off (`4/00/00`).
   - For `0079` without the flag, the vendor reset is sent instead, and execute mode stays
     unconfirmed.
   - `PairAllowed` for the group: the probe answered `4/00/00`, nothing that turns execute mode on
     was sent (no `55 10` or upload, `55 10` rejected, or `3B 07` refused with `5/24/00`), or the
     check never
     reached Mode B.
   - After a failed unlock, pairing waits for a power cycle.
3. **The kernel's 16-byte `55 10`** (then selectable against JungleFlasher's 8-byte one; removed
   after run 11). Its answer was checked, and it was sent again on a unit attention.
   `HitEnableExecute` is unchanged for `0046`–`0059`.
4. (Run 7's sequence.) Not done: the user chose run 3's for the next run.
5. **The fake drive** is rebuilt and now kept in the repo: [`tools/fakedrive`](tools/fakedrive)
   (`run.sh`; results in `HITACHI.md`, "Tested off-console").
6. **The claim is corrected** in `HITACHI.md`, `CLAUDE.md` and the `DvdPair.cpp` comments.
7. **JungleFlasher's exact steps** (after run 9, user: "follow the exact same steps as
   JungleFlasher"). The changes:
   - No flag test after `3B 07`: the read's uploads show the flag (a chunk back means it's set,
     `UnlockBit` 1).
   - JungleFlasher's 8-byte `55 10`, sent once with its answer ignored (`HitEnableExecuteOnce`).
   - No position read after the pause (run 3 had none either).
   - JungleFlasher's STOP and 7 s wait before the read, on `0078`/`0079` only (`HitStopDisc`).
     `0032`–`0059` keep the sequence that was tested on `0047` drives (user).
   - The sequence is in "JungleFlasher's unlock and read". The fake drive checks it command for
     command.
8. **Pair in execute mode** (after run 10, user's choice over another way out). Nothing is sent
   after the read on `0078`/`0079`, as JungleFlasher and the kernel's XGD3 patch leave the drive.
   - `ExecuteMode` is 1 once a read upload was taken (on `0079`, a chunk came back), -1 on a
     `0079` whose read got nothing back, 0 if nothing that turns it on was sent.
   - `PairAllowed` for the group: any result, unless the check stopped on a timeout after Mode B.
     The screen then says "The drive stopped answering", and nothing is written.
   - The probe and the vendor reset were first kept behind a switch, `HIT_78_79_LEAVE_EXEC`
     (off). After run 11 paired the drive in execute mode, the switch and their code were removed
     (user: "we know *this* path works"), along with the fake drive's fifth variant.
9. **The unused `0079` alternatives are removed** (after run 11, user). The READ CD fill
   (`HitFillByRead`, run 8), the spindle stop (run 7), the kernel's 16-byte `55 10` (run 9), the
   play position read (`HitPlayPosition`, runs 4–9) and the `HIT_79_FILL`/`HIT_79_STOP`/
   `HIT_79_EXEC`/`HIT_79_PLAY_CHECK` switches that chose them are gone, with the report fields
   they filled (`PlayRead`, `PlayedTo`, `AudioStatus`, `FillRead`, `FillRunnable`). The fake drive
   builds the shipped path only. The fill, the spindle stop and the position read are in commit
   `ef80f7a`; the 16-byte list was never committed, and its bytes are in "Firmware facts".

## Next steps

Runs 10 and 11 were JungleFlasher's steps (play 500 ms, pause, eject, 8-byte `55 10` with the
answer ignored, `3B 07`, no position read) with execute mode left on: the
unlock, the read and pairing work on `0079`. After run 11 the main screen was reworked (user): the
progress messages above the report, each with its result on the same line.

1. **The new screen on the `0079`:** check that the lines read "Looking for the 79 Unlock CD,
   please wait... Found it." and "Unlocking the drive, please wait... Unlocked, remove the unlock
   CD" (the second comes about 2 s after the tray opens), that neither wraps, and that the report
   reads `Firmware: CUSTOM (Pairing safe on 78/79)`.
2. **`0078` on a real drive:** the same read and the same ending, with no CD.
3. **If PLAY turns out unreliable,** the READ CD fill (run 8), with the 16-byte `55 10`. Both
   would have to be added back (Done, item 9).
4. **If a key write in execute mode ever fails,** don't power off (CLAUDE.md, caveats). The
   fallbacks are the two untested ways out: the probe through IOCTL `0x4D018`, so the kernel
   doesn't retry it, or the vendor reset `E7 0E 'HL'`, which closes the open tray and isn't read
   back.

## How the code is laid out (`DvdPair.cpp`, `main.cpp`)

- Switch: `HIT_78_79_CHECK`: 1 covers `0078` and `0079`; 0 leaves both unchecked.
- `Odd_CheckHitachiUnlockDisc` / `HitCheckUnlockDisc`: the disc must be all audio (READ TOC,
  overrun accepted) with the routine in its first 4 sectors (READ CD), so no other disc is ever
  run as code. `CdOrder` records the byte order found.
- `HitDiscUnlock`: play and pause (`HitFillByPlay`, `HIT_79_PLAY_MS`), eject and reopen
  (`HitEjectAndReopen`), the 8-byte `55 10` with its answer ignored (`HitEnableExecuteOnce`),
  `3B 07`; `55 10` and `3B 07` are resent on a new handle after a dismount (`HitSendReopening`).
  It reports whether execute mode may be on.
- `HitStopDisc`: JungleFlasher's STOP and 7 s wait, before the `0078`/`0079` read.
- `Odd_CheckHitachiFirmware`, after the unlock:
  - the STOP;
  - the read (`HitReadFlash`) and the four `0079` hashes. A chunk back sets `UnlockBit` to 1;
  - nothing after: `ExecuteMode` 1 once an upload was taken, and the drive pairs in execute mode
    unless the check stopped on a timeout.
  - A bare `55` is never sent on `0078`/`0079`.
- Diagnostics: `Odd_GetUnlockLog` records every command from Mode B to the read's first upload
  and run. `main.cpp`'s `PrintUnlockLog` prints them three to a line after a failure, with the byte
  order.
- Progress: `Odd_SetHitachiProgress` takes a function the check calls right after the eject
  (`HITACHI_STEP_CD_EJECTED`, from `HitEjectAndReopen`) and once the unlock has run with the CD
  ejected, just before the read (`HITACHI_STEP_UNLOCKED`). The fake drive checks both points.
- `main.cpp`'s `ShowDrive` prints the `0079` messages above the drive report, each result on its
  message's line: "Looking for the 79 Unlock CD, please wait... Found it.", "Unlocking the drive,
  please wait... Unlocked, remove the unlock CD" (from `HitachiProgress`; `Failed, remove the
  unlock CD` or `Failed` if the unlock stops first), then "Reading the drive's firmware, please
  wait...". It's reached through `Odd_HitachiCheckNeedsDisc`.
- Tested off-console before the hardware runs (54 cases, with PLAY), with a fake drive whose
  `0078`/`0079` execute mode and 8-byte `55 10` were wrong. Rebuilt on 2026-12-11 with those
  fixed (`tools/fakedrive`), again for JungleFlasher's steps, and after runs 10 and 11 for pairing
  in execute mode: 15 scenarios (`HITACHI.md`, "Tested off-console").
