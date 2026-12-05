# DVD Drive Pairing Tool

A text-mode Xbox 360 app that pairs a DVD drive to the console, so drives can be swapped between consoles without reinstalling the OS or reflashing. 

> [!WARNING]
> This has been tested on a console with MTK based drives (Samsung, BenQ, LiteOn) and on
> Hitachi GDR-3120L drives. MTK based drives seem to be fine, and Hitachi 78/79 drives seem to be fine, but Hitachi 32 through 59 drives *will brick* if they're running stealth firmware. See the "Hitachi Firmware Safety" section below.

**This only works on consoles with a patched hypervisor that allows access to the DVD key**. A stock hypervisor refuses to hand out the key (`0xC8000002`).

This tool does not change the DVD key, it will only read it from the Keyvault and push it to the DVD drive.

## Controls

- **A** — pair drive to this console (writes the console's current KeyVault DVD key into the
  drive; KeyVault untouched). On a DG-16D4S, DG-16D5S, DL10N or unrecognized firmware it asks
  X=OLD / Y=NEW. After a successful pairing the tool only offers "Press A to reboot"; after a
  failed one it only offers A = retry (no reboot). On a Hitachi GDR3120L with firmware `0047` or
  older it first warns and asks for X to confirm.
- **X** — read and print the drive's current key. Not every drive supports this: `0xC0000010`
  means the drive rejected the request, not that it can't be paired.
- **BACK** — return to the dashboard (no reboot).

## Supported drives

| Manufacturer | Model | Firmware revisions | Pairing path |
|---|---|---|---|
| Hitachi-LG | GDR3120L | `0027` `0032` `0036` `0037` `0040` `0046` `0047` `0058` `0059` `0061` `0078` `0079` | OLD (See table below for safety ) |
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

The table below indicates whether a given firmware revision is safe. If you're not sure whether your Hitachi drive uses custom firmware, *assume 78 and 79 are safe and 32 through 59 as unsafe.*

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

