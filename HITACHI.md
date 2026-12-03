# Hitachi-LG GDR3120L: notes

Status: **tested, but use caution.** Some GDR3120L drives have paired with the current build, but
another tester has since hit the same `0xC000016B` on the set-key write (see "It happened again"
below). The tool now waits for the drive to be ready before each key write (see "Ready wait");
that's untested on a `0047` so far.

| Revision | Result | Notes |
|---|---|---|
| `0047` | Bricked (original, older build) | set-key timed out after the unlock |
| `0047` | Failed, `0xC000016B` (current build) | no disc in the drive |
| `0059` | Paired | |
| `0079` | Paired | |

Both failures so far are `0047`, and both later revisions tried (`0059`, `0079`) paired. The kernel groups `0046`/`0047` together, separate from
`0058`/`0059` and `0078`/`0079` (the HCDF patch table below), so the older firmware is the leading
suspect. Revisions of the other successful drives weren't recorded. The tool now warns before
pairing a GDR3120L on firmware `0047` or older and asks for X (not A) to confirm.

## It happened again (current build)

A tester's GDR3120L rev `0047` failed with `0xC000016B` on the second `OddModeSelect` in
`OddWriteKey`: the unlock went through, the set-key write didn't. There was no disc in the drive,
which rules out the HCDF/XGD3 theory below for this failure.

What `0xC000016B` means, from `SataChannelTimer` in both the 11775 and 17489 kernels:

1. Every pass-through command gets a fixed **12 s** timeout (`SataCdRomIssueAtapiRequest` sets
   the channel's countdown to 12, ticked by a 1 s timer). The tool can't change it.
2. When it expires the kernel prints "SATA: command timed out" and resets the drive.
3. The reset gets **20 s** (200 × 100 ms, `SataChannelResetDevice`). If the drive is still busy
   at the end, the kernel prints "SATA: reset timed out" and fails the request with
   `0xC000016B` (on a devkit it also hits `DbgBreakPoint`).

So the drive stayed busy for more than 30 s after receiving the key. The recovery runs under the
same limits, so it doesn't get more time than the tool does; whatever differs is the drive's state
when the write arrives. Because the same build paired other GDR3120L drives, the cause looks
state- or revision-dependent rather than a wrong command. Leading suspects, none confirmed:

- **A disc in the drive.** The 17489 kernel's Hitachi-only "HCDF runtime patch" runs patched code
  in the drive's RAM after an XGD3 disc is authenticated (see below). A drive in that state may not
  handle a vendor mode-page write. The recovery always runs with its own (non-XGD3) disc instead.
- **The drive was busy** spinning up or reading when the write arrived. The kernel only waits
  100 ms for the busy bit before each command.
- **Specific firmware revisions** handling the key write differently.

The tool now offers a retry after a failed pairing instead of forcing a reboot, and refuses to pair
while a disc is in the drive (it asks the user to eject the disc and re-run the program).

**Never power the console off after a failed pairing:** it bricks the drive. Retry from the tool
instead. Asking testers for the revision, disc state and debug trace of any failure would narrow
this down.

## What happened

A Hitachi-LG GDR3120L (rev `0047`, Falcon test kit, kernel 2.0.17559.0) was bricked by an older
build of the tool, before the 18-byte sense buffer was added to the pass-through request:

```
[trace] SCSI CDB 55 00 00 .. 00 3A to drive 58 bytes = 0x00000000   <- unlock (BB/30 + 16x FF)
SATA: command timed out.
SATA: reset timed out.
[trace] SCSI CDB 55 00 00 .. 00 3A to drive 58 bytes = 0xC000016B   <- set key (BB/30 + key)
```

The unlock succeeded, the set-key write timed out, and the drive was left unusable. The current
build has since paired Lite-On drives and a number of GDR3120L drives without this problem.

## What the binaries show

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

Possible next step if `0047` still hangs: a fixed settle delay after the unlock, with its length
found by testing.

## Untested guess about the bricked drive

If an XGD3 disc had been authenticated in that drive during the same session, the drive may have
been running the kernel's HCDF patch code ("jump to RAM") when the key write arrived. Testing with
no disc in the drive would rule this out.

## Testing

If a drive hangs:

1. **No disc in the drive** (the tool now checks this). Never power the console off after a
   failed attempt; retry from the tool instead.
2. Use a debug build and record every `SCSI CDB` and `sense` line.
3. **If it still times out** with the ready wait, check the trace for how long the drive took to
   become ready after the unlock, and try a settle delay on a drive that can be lost.
4. **Confirm pairing** by rebooting and reading a disc, since GDR3120L firmware rejects the key
   read (MODE SENSE page `0x25`).
5. Note the revision of every drive tested, and whether it survived.
