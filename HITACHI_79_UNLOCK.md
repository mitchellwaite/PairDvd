# GDR3120L `0079`: checking the firmware with the 79 Unlock CD (paused)

**Status: paused, switched off.** The goal was to report stock or custom firmware on a `0079`, as
the tool does on `0078`. That needs the drive unlocked first, and the unlock never worked on the
360 (8 hardware runs, below). With `HIT_79_UNLOCK 0` in `DvdPair.cpp` (the default) a `0079` isn't
covered by the check: the main screen shows `Firmware: known-good` and it pairs like any other
safe drive. The key write is safe on every known `0079` build, stock or custom, so nothing is lost
by not checking. `0078` is still checked, for reporting only.

All the code is still there and still compiles; only the `0079` entry of `kHitGroups` is left out.
To resume, set `HIT_79_UNLOCK 1`, then try the first item under "Next steps".

## Why `0079` needs an unlock

`0079`'s `3B 06` handler (`orig79-4b00 @0x90029FE0`) and MODE SELECT upload handler (`@0x900267A1`)
test bit `0x10` of RAM `0x5BD`. Nothing in the firmware sets it, and the RAM poke (`E7 'HIT' CC`)
that unlocks `0047`/`0059` is stubbed out on `0078`/`0079`, as is the RAM read (`E7 'HIT' 01`).
Only code read from a disc can set it: JungleFlasher's "79 Unlock" audio CD. The 21256 kernel does
the same for XGD3 discs (`SataCdRomActivateHCDFRuntimePatch`): it reads its patch from the disc,
enables execute and jumps to RAM. Nothing clears the bit again once set (only `PREVENT/ALLOW`
writes the whole byte, and it keeps bit `0x10`).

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

## JungleFlasher's unlock

The automatic unlock (`Form1.method_389`; `method_390` is the same over ATA) doesn't check the
disc at all:

1. `A5` PLAY AUDIO(12), LBA 0, `0x12B` sectors (checks sense)
2. sleep `Delay79` (registry, default 500 ms)
3. `4B` pause
4. `1B` with LoEj (eject)
5. sleep 2000 ms
6. `55 10` + 8 bytes `00 06 00 00 00 00 00 00` ("enable execute"; only checks that
   `DeviceIoControl` succeeded)
7. `E7 48 49 54 3B 07 00 00 00 00 00 01` (run the buffer at `0x80000000`; checks sense)

Manual mode: play, 200 ms, pause, the user ejects, then `55 10` + `3B 07`. JungleFlasher's Mode B
(`E7 30`) is a separate step, sent while the drive powers on, so on a PC the drive is in Mode B
too.

## Firmware facts (orig79-4b00)

Symbols: `mn10300-elf-nm` on `ixtreme-hitachi/build/obj/stock-0079-4b00.elf` (filter out the
`.Loc` labels). The workbench's `annotations/` use another build's addresses.

- **`3B 07`** (`@0x9002A1C0`–`0x9002A217`): needs a nonzero length in the CDB and execute mode
  (`btst 8,(0x5B6)`), else error `0x0A` (sense `5/24/00`). Then `and 0xFDFF,psw` (the firmware's
  usual interrupt mask), an output bit (`@0x90009BF6`, probably the LED) and `calls 0x80000000`.
  The status is sent after the call returns, so a good `3B 07` only proves the code returned.
- **`0x80000000` is DRAM offset 0**, the first slot of the CD ring (`copy_from_dram @0x90033748`
  reads DRAM as `0x80000000 | offset`). The ring is 87 slots of `0xAC8` bytes (raw 2352-byte
  sector first, then C2 and sub-code; descriptors at DRAM `0x3A9F8`).
- **The ring is only flushed** (indexes back to 0, `rd_stop_and_flush @0x9001E2C9`) by resets,
  attentions, REQUEST SENSE with an attention pending, uploads and CD-Text; a new read
  (`rd_req_new`) carries on from the current write slot.
- **PLAY vs READ CD:** play runs the decoder in read mode 6, READ CD of audio in mode 5
  (`cdrd_switch_to_audio`). During play the firmware only reads each slot's sub-Q back from DRAM.
  Runs 5 and 7 suggest PLAY doesn't store the samples at all (unconfirmed).
- **Execute mode** is bit `0x08` of `0x5B6`. It's set in `mode_select_commit` (`@0x90026417`), but
  only if `btst 0xBF,(0x65C)` is clear, and by `vendor_upload_start_nocheck` (`@0x9002A01B`).
  `0x65C` is byte 8 of MODE SELECT's receive buffer (`0x654`), the first byte after the 8-byte
  header. **JungleFlasher's 8-byte `55 10` never writes it, so whether execute mode comes on
  depends on whatever an earlier data-out command left there.** The kernel's
  `SataCdRomHLDSEnableFlashExe` sends 16 bytes instead (`SataCdRomHLDSSpecialModeSelect
  @0x801C0C48`: `00 06 48 4C 00 00 00 00 00 06 48 4C 00 00 00 00`), so that byte is `00`.
- **Leaving execute mode:** a MODE SELECT in execute mode goes to the upload handler
  (`@0x9002679C`). Without the unlock flag it reports `0x0B` (sense `5/26/00`) and leaves execute
  mode on; with it, it clears execute mode (`@0x900267C9`) unless the received bytes at DRAM
  `0x3CC04`/`05` are `HL`. A bare `55` outside execute mode returns good (`@0x90025D18` ->
  `@0x90025D76`). So after one bare `55`, a second one returns good only if the flag is set
  (`HitConfirmExecuteOff`).
- **Unit attention:** MODE SELECT first runs `atapi_check_attention` (`@0x9001B565`): in Mode B a
  pending medium change (`0x179` bit `0x20`) rejects the command once with `6/28/00`. A disc load
  or a reset sets it; opening the tray clears it.
- **STOP** (`1B` without LoEj/Start, `ssu_stop @0x9002B261`) stops the read engine (that ends audio
  play), clears the read state and sets power state 0; the spindle spins down after the good
  status.
- **No way to look at DRAM:** `E7 'HIT' 01` is stubbed, and READ BUFFER (`3C`) only reads a
  128-byte vendor block from flash.
- **The 360 kernel** resets the drive (`SataChannelResetDevice`, COMRESET) only after a command
  timeout (`SataCdRomFinishGeneric`, `0xC00000B5`).

## Hardware runs (user's 0079, Falcon, 2026-12-10)

| Run | Sequence | Result |
|---|---|---|
| 1 | disc check | `0xC000003C` on READ TOC (short transfer). Fixed: the TOC read takes the overrun, as the kernel does. |
| 2 | JungleFlasher's order | play, pause, eject OK; `55 10` failed with `0xC000026E` (volume dismounted when the tray opened). Fixed: open the drive again after the eject. |
| 3 | JungleFlasher's order, 500 ms | all commands good; bare `55` x4 `5/26/00`: execute mode on, flag clear. |
| 4 | 2 s play, position checked | same as 3. |
| 5 | same, with the unlock log | `E7-30 A5 4B 42 1B 55-10 E7-3B07` all good, played to sector 154, paused, routine in disc order; bare `55` x4 `5/26/00`. |
| 6 | no eject (CD paused) | `3B 07` good, then every command timed out (`0xC000016B`, about 32 s each) until power-off. The spindle must be stopped before `3B 07`. |
| 7 | spindle stop, tray shut | same as 5, no hang: the tray opening (and the 360's reaction to it) isn't the cause. |
| 8 | READ CD of sectors 10–129, stop, `55 10`, `3B 07` | 120 of 120 sectors read run into the routine; `E7-30 BE 1B 55-10` good, then **`3B 07` refused, `5/24/00`: execute mode never came on**. Nothing ran, so no power cycle was needed. |

Runs 3–7 had execute mode on and ran `3B 07`, but the flag stayed clear: what was at `0x80000000`
wasn't a path into the routine. Run 8 had the right data in the ring (if READ CD stores what it
returns, as it must), but `55 10` came back good without turning execute mode on: see the
`0x65C` byte above.

## Ruled out

- The disc (it unlocks with JungleFlasher; byte order checked on the 360).
- The play not reaching slot 0 (a 2 s play past every slot, position read back).
- The tray opening and the 360's reaction to it (run 7, tray shut).
- Mode B (JungleFlasher's users send it too).
- Anything clearing the flag afterwards, a unit attention eating `55 10` after the eject, a
  stale CPU cache (the firmware never touches the cache registers), a 360-side drive reset.

## Next steps

1. **Send `55 10` with the kernel's 16-byte list** (`00 06 48 4C 00 00 00 00 00 06 48 4C 00 00 00
   00`) before `3B 07`, so `0x65C` is `00` and execute mode is sure to come on. Keep the READ CD
   fill. `HitEnableExecute` is shared with the `0046`–`0059` unlock (`HitUnlock`), so give `0079`
   its own sender or check the change against those groups (fake-drive tests). If execute mode
   doesn't come on, `3B 07` refuses with `5/24/00`, as in run 8, and nothing runs.
2. If the flag still doesn't take, find out what the ring holds after READ CD: whether the slot
   data at offset 0 is exactly what READ CD returned (the 2352 bytes are first in the slot), and
   whether a STOP leaves the data alone.
3. Retry PLAY with the 16-byte `55 10` too: runs 3–7 had execute mode on, so this doesn't explain
   them, but it would settle whether PLAY stores samples.

## How the code is laid out (`DvdPair.cpp`, `main.cpp`)

- Switches: `HIT_79_UNLOCK` (0 = `0079` not covered), `HIT_79_FILL` (`HIT_79_FILL_READ`: READ CD
  fill, `HitFillByRead`; `HIT_79_FILL_PLAY`: JungleFlasher's play, `HitFillByPlay`, with
  `HIT_79_PLAY_MS`, `HIT_79_MIN_PLAYED`), `HIT_79_STOP` (`HIT_79_STOP_SPIN` or
  `HIT_79_STOP_EJECT`, for the play only).
- `Odd_CheckHitachiUnlockDisc` / `HitCheckUnlockDisc`: the disc must be all audio (READ TOC,
  overrun accepted) with the routine in its first 4 sectors (READ CD), so no other disc is ever
  run as code. `CdOrder` records the byte order found.
- `HitDiscUnlock`: fill, stop (or eject and `HitEjectAndReopen`), `55 10`, `3B 07`, each resent on
  a new handle after a dismount (`HitSendReopening`).
- `Odd_CheckHitachiFirmware`: after the unlock, a bare `55` then `HitConfirmExecuteOff`; on
  success, eject and reopen (the flash read uploads to `0x80000000`), then the `0078` read and
  four `0079` hashes.
- Diagnostics: `Odd_GetUnlockLog` records every command from Mode B to the flag test;
  `main.cpp`'s `PrintUnlockLog` prints them three to a line, with the play position, the fill
  count and the byte order.
- `main.cpp`'s `ShowDrive` has the `0079` screens ("Looking for the 79 Unlock CD", "Take the 79
  Unlock CD out and close the tray before pairing"); they're reached only through
  `Odd_HitachiCheckNeedsDisc`, which is 0 while `HIT_79_UNLOCK` is 0.
- Tested off-console (WSL fake drive, 54 cases) before the hardware runs, with PLAY; the fake
  drive's model of the ring and of `55 10` is what turned out wrong.
