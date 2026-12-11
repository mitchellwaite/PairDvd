# DVD Drive Pairing Tool

A text-mode Xbox 360 app that pairs a DVD drive to the console, so drives can be swapped between consoles without reinstalling the OS or reflashing. 

> [!WARNING]
> This has been tested on a console with MTK based drives (Samsung, BenQ, LiteOn) and on
> Hitachi GDR-3120L drives. MTK based drives seem to be fine, and Hitachi 78/79 drives seem to be fine, but Hitachi 32 through 59 drives *will brick* if they're running stealth firmware and get the drive's own key-write command. The tool reads the firmware on those drives (and on 0078) when it starts, and only sends that command to stock firmware. On custom firmware it writes the key into the drive's flash the way JungleFlasher's Manual Spoof does instead; that path hasn't been run on a real drive yet. See the "Hitachi Firmware Safety" section below.

**This only works on consoles with a patched hypervisor that allows access to the DVD key**. A stock hypervisor refuses to hand out the key (`0xC8000002`): the main screen then shows `DVD key: NOT READABLE` and doesn't offer pairing.

This tool does not change the DVD key, it will only read it from the Keyvault and push it to the DVD drive.

## Main screen

```
Xbox 360 DVD Drive Pairing Tool
Successfully applied HvxKeysGetKey patch
Reading the drive's firmware, please wait...
--------------------------------------------------------------
Drive : HL-DT-ST DVD-ROM GDR3120L rev 0047
Family: Hitachi-LG
Firmware: STOCK
DVD key: XXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXX
--------------------------------------------------------------
A = Pair drive to this console (KeyVault key -> drive)
BACK = Exit to dashboard
```

Start-up and progress messages come first. Only the drive report goes between the dash lines.

`Firmware:` is `STOCK` or `CUSTOM` on a Hitachi GDR3120L the tool can check (`0032`–`0059`,
`0078`, and `0079` with the 79 Unlock CD; see below), `known-good` on any other drive whose firmware
revision is in the list, and `UNRECOGNIZED` otherwise. The Hitachi check reads the drive's flash
first ("Reading the drive's firmware, please wait...").

`DVD key:` is the console's KeyVault DVD key, the one pairing writes to the drive. If it can't be
read, the line says `NOT READABLE` with the error, and pairing isn't offered.

## Controls

- **A** — pair drive to this console (writes the console's current KeyVault DVD key into the
  drive; KeyVault untouched). On a DG-16D4S, DG-16D5S, DL10N or unrecognized firmware it asks
  X=OLD / Y=NEW. After a successful pairing the tool only offers "Press A to reboot". On a
  Hitachi GDR3120L the firmware check left in Mode B, A first asks the drive whether its tray is
  open and, if so, closes it and reboots once the drive reports it closed (booting with the tray
  part open can start the drive's firmware in an odd mode). Other drives reboot at once. After a
  failed pairing it only offers A = retry (no reboot). Not offered if the console's DVD key
  can't be read, with a disc in the drive, without a drive, or on a Hitachi `0032`–`0059` whose
  firmware it can't pair (see below).
- **BACK** — return to the dashboard (no reboot).

X still reads and prints the drive's current key, for testing, but isn't listed: the drives
tried so far reject the request (`0xC0000010`), which doesn't mean they can't be paired.

## Supported drives

| Manufacturer | Model | Firmware revisions | Pairing path |
|---|---|---|---|
| Hitachi-LG | GDR3120L | `0027` `0032` `0036` `0037` `0040` `0046` `0047` `0058` `0059` `0061` `0078` `0079` | OLD; custom firmware on `0032`–`0059`: JungleFlasher's flash write (see below) |
| Hitachi-LG | DL10N | `0500` `0502` | Asks: OLD or NEW |
| Samsung | TS-H943A | `ms25` `ms28` | OLD |
| BenQ | VAD6038 | `6243` `6493` `0442` `0443` | OLD (every revision) |
| Lite-On | DG-16D2S | `7485` `8385` `9345` `0251` | OLD |
| Lite-On | DG-16D4S | `9504` `0225` `0272` `0401` `1071` `J504` | Asks: OLD or NEW |
| Lite-On | DG-16D5S | `1175` `1532` | Asks: OLD or NEW |

- **OLD** is `BB/30` unlock + set key. **NEW** adds an `A5/10` authenticate with the same key.
- A revision that isn't listed is reported as `UNRECOGNIZED`, and the tool asks for OLD or NEW
  instead of guessing.

## Hitachi firmware safety

The set-key command makes the drive's own firmware erase the flash area that holds the DVD key (`0x4000–0x5FFF`) and write the key back. Stock firmware keeps nothing else there, but "stealth" custom firmware for revisions 0032–0059 does: Xtreme/iXtreme Stealth builds, iXtreme 1.51, and iXtreme LT+ 1.1 and 2.0 put their hiding code at `0x5000` and point the firmware's memcpy at it. Setting the key erases that code, so the drive's next memcpy crashes it.

### The firmware check

On the main screen, for a GDR3120L on `0032`, `0036`, `0040`, `0046`, `0047`, `0058` or `0059`, the tool reads the drive's flash the way JungleFlasher does: it uploads JungleFlasher's read routine to the drive and runs it for each 1 KB, which sees through the stealth code. This takes a little while. The `Firmware:` line then shows:

- `STOCK` if the code matches one of JungleFlasher's stock images for that revision and nothing is in `0x5000`–`0x5FFF`, else `CUSTOM`. Stealth and other custom firmware aren't told apart.
- `STOCK, checksum WRONG` (with the checksum word and sum) if the code is stock but the checksum word is zero (the check disabled) or doesn't add up.
- `check FAILED` with the step and the drive's error if the read didn't work.

On `0032`–`0059` the drive's own key write (`BB/30`) goes **only to stock firmware with a correct checksum**, and only once the drive has left upload ("execute") mode again. Custom firmware never gets it, even the builds marked safe in the table below. Instead the `Firmware:` line reads `CUSTOM (key written the JungleFlasher way)`, and A writes the key into the flash as JungleFlasher's Manual Spoof does (see "Pairing custom firmware" below).

That needs JungleFlasher's revision fingerprint to match: JungleFlasher won't write to a drive whose code it doesn't recognize, and neither does the tool. Stock and every iXtreme LT+ 2.0 build match; other custom builds weren't checked. If it doesn't match, A isn't offered and the tool says:

```
Custom firmware detected on Hitachi affected by the ixtreme
set key bug. Please restore to stock firmware before
attempting to use PairDvd
```

For a wrong checksum A isn't offered either: use JungleFlasher's Fix Checksum first.

### Pairing custom firmware (`0032`–`0059`)

The drive's key write erases `0x4000`–`0x5FFF`, which takes the stealth code with it. JungleFlasher's Manual Spoof doesn't use that command: it reads the flash, changes the key in its copy, and rewrites only the 4 KB sector that changed (`0x4000`–`0x4FFF`) with its own uploaded flash routine. The stealth code at `0x5000` is never erased. The tool sends JungleFlasher's commands and code, in its order:

1. STOP, then 7 s; the unlock (`0046`–`0059`).
2. `Reading the drive's flash, please wait...`: the whole 256 KB, as for the check. It must give JungleFlasher's fingerprint for the revision and match what the check read.
3. The console's key goes into the copy at `0x4F00`; only that sector may now differ. If the drive already holds the key, nothing is written.
4. `Testing a flash write (sector 3F000)...`: JungleFlasher's stability test writes a test string to an unused sector, reads it back, then restores the sector.
5. `Writing the key (sector 4000)...`: the record, the key and the vendor block, as read from the drive.
6. `Reading the flash back, please wait...`: the whole flash again, compared with what should be there.

The flash routine never reports an error, so the read-back is the only proof the key went in. A retry always rebuilds the sector from the first read, never from a half-written one. The only flash chips seen on these drives are SST parts, which have 4 KB sectors; JungleFlasher's routine relies on that too.

This path has only been tested against the off-console fake drive (`tools/fakedrive`), not on a real drive yet.

On `0078` and `0079` the key write is safe with every known firmware, so the check only reports what it finds: A is offered on custom firmware too. As JungleFlasher does, the tool leaves them in upload mode after the read: the key write works the same in that mode, and the 360 kernel leaves them in it too after an XGD3 disc. A is hidden only if the drive stopped answering during the check. (`HIT_78_79_CHECK` in `DvdPair.cpp` switches both off; they then show as `Firmware: known-good` and pair like any other safe drive.) A custom `0078`/`0079` shows as `Firmware: CUSTOM (Pairing safe on 78/79)`. The `0079` check and pairing after it have worked on a real drive; `0078` hasn't been tried yet.

`0079` is checked only with JungleFlasher's "79 Unlock" audio CD in the drive. Its firmware only accepts the upload after an unlock that only code read from a disc can do. The tool does what JungleFlasher does: it plays the CD, ejects it, runs the code it left in the drive's buffer, then reads the firmware. The read only works if the unlock took. The screen shows `Unlocking the drive, please wait... Unlocked, remove the unlock CD`: take the CD out of the open tray, and don't close the tray on it while the firmware is being read. Without the CD, a `0079` shows as `Firmware: known-good (not checked: no 79 Unlock CD)` and pairs like any other safe drive. The unlock's history and what to look for on a test run are in [HITACHI_79_UNLOCK.md](HITACHI_79_UNLOCK.md).

If a step fails, the tool shows the drive's error: the NT status, the command (CDB) and the sense data, plus the step for commands that look the same (the unlock and the key write are both MODE SELECT). Every other failure in the tool shows it too.

When it's done, the check takes `0032`–`0059` drives out of upload mode (`0078`/`0079` stay in it, see above). Every checked drive stays in "Mode B" (all commands enabled) until it's powered off. The 360 kernel does the same to `0078`/`0079` drives when it plays an XGD3 disc.

Not checked:

- `0079` without the 79 Unlock CD (see above). It's safe with every known firmware.
- `0027`, `0037` and `0061`: JungleFlasher doesn't support them, and there's no known custom firmware.
- Any other drive with a disc in it (`Firmware: not checked (disc in drive)`).

### Which firmware bricks

The table below shows which firmware the drive's own key write (`BB/30`) bricks. The tool sends it only to stock firmware on `0032`–`0059` (any firmware on `0078`/`0079`); custom firmware on `0032`–`0059` gets JungleFlasher's flash write instead.

✅ safe · ❌ bricks the drive · — no release for that revision

| Firmware | 0032 | 0036 | 0040 | 0046 | 0047 | 0058 | 0059 | 0078 | 0079 |
|---|:-:|:-:|:-:|:-:|:-:|:-:|:-:|:-:|:-:|
| Stock | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ |
| Xtreme 1.0–1.1 (C4E) | ✅ | ✅ | — | ✅ | ✅ | — | ✅ | — | — |
| Xtreme 1.2 / 1.2r1 (garyOPA) | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | — | — |
| Xtreme 1.3 (garyOPA) | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | — | — |
| Xtreme 1.4 (OPA 7-in-1) | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | — | — |
| Xtreme 2.0 / 2.1 (OPA 7-in-1) | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | — | — |
| Birdy flasher patches (Xtreme 1.2/1.3/2.0, Geremia) | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | — | — |
| Media check / F900 patches | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | — | — |
| Maximus/garyOPA Xtreme 1.5 / 2.2¹ | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | — |
| Maximus/garyOPA Xtreme 1.5 / 2.2 **Stealth** | ❌ | ❌ | ❌ | ❌ | ❌ | ❌ | ❌ | — | — |
| Maximus/garyOPA Xtreme 1.6 / 2.3, C4EVA 2.4¹ | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ |
| Maximus/garyOPA Xtreme 1.6 / 2.3 **Stealth**, C4EVA 2.4 **Stealth** | ❌ | ❌ | ❌ | ❌ | ❌ | ❌ | ❌ | — | — |
| iXtreme 1.2 (incl. rev2, Sense Fix) | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ |
| iXtreme 1.2 **Stealth** | ❌ | ❌ | ❌ | ❌ | ❌ | ❌ | ❌ | — | — |
| iXtreme 1.4 | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ |
| iXtreme 1.4 **Stealth** | ❌ | ❌ | ❌ | ❌ | ❌ | ❌ | ❌ | — | — |
| iXtreme 1.51 | ❌ | ❌ | ❌ | ❌ | ❌ | ❌ | ❌ | ✅ | ✅ |
| iXtreme LT+ 1.1 | ❌ | ❌ | ❌ | ❌ | ❌ | ❌ | ❌ | ✅ | ✅ |
| iXtreme LT+ 2.0 / 2.0b | ❌ | ❌ | ❌ | ❌ | ❌ | ❌ | ❌ | ✅ | ✅ |
| iXtreme LT+ 3.0 | — | — | — | — | — | — | — | ✅ | ✅ |

## Notes

- This reproduces the pairing step of the 11775.3 recovery; see [PAIRING_ANALYSIS.md](PAIRING_ANALYSIS.md) for how that works.
- See [HITACHI.md](HITACHI.md) for notes on the GDR-3120L.

