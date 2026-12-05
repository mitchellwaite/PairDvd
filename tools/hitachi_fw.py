#!/usr/bin/env python3
"""
hitachi_fw.py - inspect and repair Hitachi-LG GDR-3120L (Xbox 360) flash images.

Layout below was read from the 0047 firmware (JungleFlasher orig47.bin); the boot
block and parameter sector look the same in 0046/0058/0059, but only 0047 was traced.

  0x00000-0x03FFF  boot block (reset code, recovery-mode handler at 0x1000)
  0x04000-0x05FFF  parameter sector (NOT covered by the boot checksum)
      0x4000  4-byte record, valid when (b0+b1+b2) & 0xFF == b3
      0x4F00  16-byte DVD key (0078/0079: 0x4B00, 0x4C30, 0x4D20 or 0x4E10 by build)
      0x4F80  0x80-byte vendor block
  0x06000-0x3E7FF  main firmware, covered by the boot checksum
      0x3E7FC  checksum word: 0 = check skipped, otherwise the LE u32 sum of
               0x6000..0x3E7FF (this word included) must be 0
  Boot: checksum bad -> jumps to the recovery handler (INQUIRY + E7 upload/exec only).

Any in-drive key write (MODE SELECT page 0xBB, unlock or set) erases 0x4000-0x5FFF:
8K-sector chips erase it as one sector, SST/PMC parts get 0x4000 and 0x5000 erased.
iXtreme LT+ 2.0 for 0032-0059 keeps code at 0x5000-0x5A2F and redirects the firmware's
memcpy loop there, so a key write leaves the drive jumping into erased flash.

The chip stores every 32-bit word encrypted (XOR 0x8B8B8B8B + bit shuffle, same as
FirmCrypt). JungleFlasher/Toolbox dumps are plaintext; a programmer read is "raw".

Usage:
  hitachi_fw.py info    <image> [--stock orig47.bin]
  hitachi_fw.py decrypt <raw_in> <plain_out>
  hitachi_fw.py encrypt <plain_in> <raw_out>
  hitachi_fw.py rebuild <image> --key <32 hex> -o <raw_out> [--stock orig47.bin]
                        [--checksum keep|zero|fix] [--plain-out <file>]

  --stock is the reference image: sectors outside 0x4000-0x5FFF that differ are copied
  from it. Use orig47.bin to return to stock, or LTPlus-47-2.0.bin to keep LT+ (its
  0x5000 code is copied back too).
"""
import argparse, re, struct, sys

SIZE = 0x40000
PARAM_LO, PARAM_HI = 0x4000, 0x6000
CK_LO, CK_HI, CK_WORD = 0x6000, 0x3E800, 0x3E7FC
ERASED = 0x74          # what erased flash (raw 0xFF) reads as after decryption

ENC = [22,27,3,10,14,16,1,28,26,7,15,21,5,19,29,12,2,11,24,20,13,18,4,30,9,17,23,0,6,31,8,25]
DEC = [2,8,17,24,30,23,0,13,5,31,20,12,18,10,6,26,21,27,11,16,14,28,7,1,22,3,19,9,29,15,25,4]

def _shuffle(v, bits):
    r = 0
    for b in bits:
        r = (r << 1) | ((v >> b) & 1)
    return r

def encrypt(buf):
    out = bytearray(len(buf))
    for i in range(0, len(buf), 4):
        v = struct.unpack_from('>I', buf, i)[0] ^ 0x8B8B8B8B
        struct.pack_into('>I', out, i, _shuffle(v, ENC))
    return bytes(out)

def decrypt(buf):
    out = bytearray(len(buf))
    for i in range(0, len(buf), 4):
        v = _shuffle(struct.unpack_from('>I', buf, i)[0], DEC) ^ 0x8B8B8B8B
        struct.pack_into('>I', out, i, v)
    return bytes(out)

def load(path):
    data = open(path, 'rb').read()
    if len(data) != SIZE:
        sys.exit(f"{path}: expected {SIZE} bytes, got {len(data)}")
    if b'HL-DT-ST' in data:
        return data, 'plaintext'
    plain = decrypt(data)
    if b'HL-DT-ST' in plain:
        return plain, 'raw (decrypted for analysis)'
    sys.exit(f"{path}: no HL-DT-ST string in either form; not a 3120L image or a bad read")

def revision(p):
    i = p.find(b'HL-DT-STDVD-ROM GDR3120L')
    return p[i+24:i+28].decode('ascii', 'replace') if i >= 0 else '????'

def key_offset(rev, p=None):
    """Key slot offset. Read from the firmware's own blank-key check when the image is given
    (0078/0079 builds use 0x4B00, 0x4C30, 0x4D20 or 0x4E10); fall back to the revision."""
    if p is not None:
        m = re.search(rb'\xfc\xdd(....)\x94\x08\x88\xca\x0e\xf0\x44\xa5\x74', bytes(p), re.S)
        if m:
            return struct.unpack('<I', m.group(1))[0] - 0x90000000
    return 0x4E10 if rev in ('0078', '0079') else 0x4F00

def param_hooks(p):
    """jmp/call disp32 from the main firmware into 0x4000-0x5FFF (stock has none)."""
    hits = []
    for i in range(CK_LO, CK_HI - 5):
        if p[i] in (0xDC, 0xDD):
            t = (0x90000000 + i + struct.unpack_from('<i', p, i + 1)[0]) & 0xFFFFFFFF
            if 0x90000000 + PARAM_LO <= t < 0x90000000 + PARAM_HI:
                hits.append((0x90000000 + i, t))
    return hits

def checksum_state(p):
    word = struct.unpack_from('<I', p, CK_WORD)[0]
    total = sum(struct.unpack_from('<%dI' % ((CK_HI - CK_LO) // 4), p, CK_LO)) & 0xFFFFFFFF
    if word == 0:
        return word, total, 'check disabled (word is 0): boots main firmware'
    if total == 0:
        return word, total, 'checksum OK: boots main firmware'
    return word, total, 'CHECKSUM BAD: drive would boot into recovery mode'

def key_state(k):
    if all(b == ERASED for b in k): return 'blank (erased)'
    if all(b == 0xFF for b in k):   return 'all FF (blank)'
    if all(b == 0 for b in k):      return 'all zero (template placeholder)'
    if any(b == ERASED for b in k): return 'present, but contains 0x74 bytes: may be half-written'
    return 'present'

def cmd_info(a):
    p, form = load(a.image)
    rev = revision(p)
    ko = key_offset(rev, p)
    print(f"file      : {a.image} ({form})")
    print(f"revision  : {rev}" + ("" if rev == '0047' else "  (layout traced on 0047 only)"))
    rec = p[0x4000:0x4004]
    ok = (rec[0] + rec[1] + rec[2]) & 0xFF == rec[3]
    print(f"0x4000    : {rec.hex()}  ({'valid record' if ok else 'not valid, firmware uses defaults'})")
    k = p[ko:ko+16]
    print(f"key @{ko:#06x}: {k.hex().upper()}  -> {key_state(k)}")
    blk = p[0x4F80:0x5000]
    print(f"0x4F80 blk: {'erased' if all(b == ERASED for b in blk) else blk[:24].hex() + '...'}")
    erased_param = sum(1 for b in p[PARAM_LO:PARAM_HI] if b == ERASED)
    print(f"param area: {erased_param}/{PARAM_HI-PARAM_LO} bytes erased")
    word, total, msg = checksum_state(p)
    print(f"checksum  : word={word:#010x} sum={total:#010x} -> {msg}")
    hooks = param_hooks(p)
    if not hooks:
        print("param code: none (stock layout, safe for in-drive key writes)")
    for src, dst in hooks:
        off = dst - 0x90000000
        dead = all(b == ERASED for b in p[off:off + 16])
        print(f"param code: {src:#x} jumps to {dst:#x} -> " + (
            "TARGET ERASED: firmware jumps into blank flash and hangs (failed in-drive key write on LT+ 2.0-style firmware)"
            if dead else "hacked firmware keeps code here; an in-drive key write will erase it"))
    if a.stock:
        s, _ = load(a.stock)
        if revision(s) != rev:
            print(f"reference : revision {revision(s)} != {rev}, comparison skipped")
        else:
            bad = []
            for off in range(0, SIZE, 0x1000):
                if PARAM_LO <= off < PARAM_HI:
                    continue
                a_, b_ = bytearray(p[off:off+0x1000]), bytearray(s[off:off+0x1000])
                if off == CK_WORD & ~0xFFF:   # ignore the checksum word itself
                    a_[0x7FC:0x800] = b_[0x7FC:0x800] = b'\0\0\0\0'
                if a_ != b_:
                    bad.append(off)
            print("reference : " + ("code and boot block match the reference image" if not bad else
                  "DIFFERENT 4K sectors: " + ', '.join(f'{o:#07x}' for o in bad)))

def cmd_crypt(a, fn):
    data = open(a.src, 'rb').read()
    open(a.dst, 'wb').write(fn(data))
    print(f"wrote {a.dst}")

def cmd_rebuild(a):
    p, form = load(a.image)
    p = bytearray(p)
    rev = revision(p)
    ko = key_offset(rev, p)
    key = bytes.fromhex(a.key.replace(' ', ''))
    if len(key) != 16:
        sys.exit("--key must be 16 bytes (32 hex digits)")
    if a.stock:
        s, _ = load(a.stock)
        if revision(s) != rev:
            sys.exit(f"stock is {revision(s)}, image is {rev}")
        # take boot block + code from stock if they differ (keeps the image's param area)
        for off in range(0, SIZE, 0x1000):
            if not (PARAM_LO <= off < PARAM_HI) and p[off:off+0x1000] != s[off:off+0x1000]:
                if off == CK_WORD & ~0xFFF and p[off:off+0x7FC] == s[off:off+0x7FC]:
                    continue
                print(f"restoring sector {off:#07x} from the reference image")
                p[off:off+0x1000] = s[off:off+0x1000]
        if not all(b == ERASED for b in s[0x5000:0x6000]):
            print("copying 0x5000-0x5FFF code from the reference image (LT+ 2.0-style layout)")
            p[0x5000:0x6000] = s[0x5000:0x6000]
    rec = p[0x4000:0x4004]
    if (rec[0] + rec[1] + rec[2]) & 0xFF != rec[3] and rec != b'\xff\xff\xff\xff':
        p[0x4000:0x4004] = b'\xff\xff\xff\xff'    # what stock images carry
    blk = p[0x4F80:0x5000]
    if all(b == ERASED for b in blk):
        p[0x4F80:0x5000] = bytes(0x14) + b'\xff' * 0x6C   # stock template contents
    p[ko:ko+16] = key
    if a.checksum == 'zero':
        p[CK_WORD:CK_WORD+4] = bytes(4)
    elif a.checksum == 'fix':
        p[CK_WORD:CK_WORD+4] = bytes(4)
        total = sum(struct.unpack_from('<%dI' % ((CK_HI - CK_LO) // 4), p, CK_LO)) & 0xFFFFFFFF
        struct.pack_into('<I', p, CK_WORD, (-total) & 0xFFFFFFFF)
    for src, dst in param_hooks(p):
        if all(b == ERASED for b in p[dst - 0x90000000:dst - 0x90000000 + 16]):
            sys.exit(f"{src:#x} still jumps into erased {dst:#x}: pass --stock with the stock image "
                     "(to go back to stock) or the matching LT+ image (to keep LT+)")
    word, total, msg = checksum_state(p)
    print(f"key @{ko:#06x} set to {key.hex().upper()}")
    print(f"checksum: word={word:#010x} -> {msg}")
    if a.plain_out:
        open(a.plain_out, 'wb').write(p)
        print(f"wrote plaintext {a.plain_out}")
    raw = encrypt(bytes(p))
    assert decrypt(raw) == bytes(p)
    open(a.out, 'wb').write(raw)
    print(f"wrote {a.out} (encrypted, ready for the programmer)")

def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sp = ap.add_subparsers(dest='cmd', required=True)
    i = sp.add_parser('info'); i.add_argument('image'); i.add_argument('--stock')
    d = sp.add_parser('decrypt'); d.add_argument('src'); d.add_argument('dst')
    e = sp.add_parser('encrypt'); e.add_argument('src'); e.add_argument('dst')
    r = sp.add_parser('rebuild'); r.add_argument('image'); r.add_argument('--key', required=True)
    r.add_argument('-o', '--out', required=True); r.add_argument('--stock')
    r.add_argument('--checksum', choices=['keep', 'zero', 'fix'], default='keep')
    r.add_argument('--plain-out')
    a = ap.parse_args()
    if a.cmd == 'info': cmd_info(a)
    elif a.cmd == 'decrypt': cmd_crypt(a, decrypt)
    elif a.cmd == 'encrypt': cmd_crypt(a, encrypt)
    elif a.cmd == 'rebuild': cmd_rebuild(a)

if __name__ == '__main__':
    main()
