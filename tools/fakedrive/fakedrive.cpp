// fakedrive.cpp - off-console test of DvdPair.cpp's GDR3120L check and pairing gate.
// - Not in the XEX build. run.sh builds it with g++ (long -> int for the 360's 32-bit types).
// - Models stock firmware (HITACHI_79_UNLOCK.md, "Firmware facts"):
//   - 0078/0079: no RAM read/poke. MODE SELECT in execute mode applies the page code at 0x65C
//     (b65C); a bare 55 never leaves it. 55 10 (8 bytes) turns it on only if b65C is 00/40.
//   - 0079: 3B 06 without the unlock flag answers good and takes nothing.
//   - 3B 07 answers only if the code ends the command (CD routine yes, music hangs).
//   - The kernel's REQUEST SENSE writes 00 to b65C.
//   - 0047/0059: RAM read/poke work; MODE SELECT in execute mode goes to the upload handler.
//     BB/30 erases 0x4000-0x5FFF; with stealth code at 0x5000 the drive stops answering after it.
//   - JungleFlasher's sector-write stub (0047/0059): an SST part, 4 KB sectors. Decrypted with
//     the decrypt table (not DvdPair.cpp's encrypt), so the round trip checks HitEncrypt.
// - PLAY's slot-0 contents aren't known from the firmware: the fake puts sector 10 there
//   (runs 3-7 say audio gets there; Knobs.PlayFillsSlot0).
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdint>
#include <vector>
#include <string>

#define __declspec(x)
#define sprintf_s snprintf
#include "DvdPair.cpp"

// ---------------------------------------------------------------------------------------------
// SHA-1 (XeCryptSha stand-in)
static void Sha1(const unsigned char* p, size_t n, unsigned char out[20])
{
    uint32_t h[5] = { 0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0 };
    std::vector<unsigned char> m(p, p + n);
    uint64_t bits = (uint64_t)n * 8;
    m.push_back(0x80);
    while (m.size() % 64 != 56) m.push_back(0);
    for (int i = 7; i >= 0; --i) m.push_back((unsigned char)(bits >> (i * 8)));
    for (size_t o = 0; o < m.size(); o += 64) {
        uint32_t w[80];
        for (int i = 0; i < 16; ++i)
            w[i] = (m[o + 4 * i] << 24) | (m[o + 4 * i + 1] << 16) | (m[o + 4 * i + 2] << 8) | m[o + 4 * i + 3];
        for (int i = 16; i < 80; ++i) { uint32_t t = w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16]; w[i] = (t << 1) | (t >> 31); }
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
        for (int i = 0; i < 80; ++i) {
            uint32_t f, k;
            if (i < 20) { f = (b & c) | (~b & d); k = 0x5A827999; }
            else if (i < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1; }
            else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDC; }
            else { f = b ^ c ^ d; k = 0xCA62C1D6; }
            uint32_t t = ((a << 5) | (a >> 27)) + f + e + k + w[i];
            e = d; d = c; c = (b << 30) | (b >> 2); b = a; a = t;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
    }
    for (int i = 0; i < 5; ++i)
        for (int j = 0; j < 4; ++j) out[i * 4 + j] = (unsigned char)(h[i] >> (24 - 8 * j));
}

// ---------------------------------------------------------------------------------------------
// The fake drive

enum UntakenData { UNTAKEN_GOOD, UNTAKEN_OVERRUN, UNTAKEN_TIMEOUT };

struct Knobs {
    bool PlayFillsSlot0 = true;     // PLAY writes its sectors to the ring, reaching slot 0
    int  PlayStartDelayMs = 0;      // the play position stays 0 this long after A5
    int  EjectWrites65C = 0x00;     // left at 0x65C after the eject (-1: nothing); 00 fits run 3
    bool MidRoutine = false;        // 3B 07 starts past the routine's bset: ends the command, no flag
    UntakenData NoData = UNTAKEN_GOOD; // how the 360 reports a data-out the drive doesn't take
    int  Ua5510 = 0;                // 55 10 is answered 6/28/00 this many times first
    bool Reject5510 = false;        // 55 10 is answered 5/26/00
    bool HangAfterUnlock = false;   // stops answering after the CD's routine ran (run 6)
    bool TrayStuck = false;         // 1B LoEj + Start answers good, the tray stays open
    bool WriteIgnored = false;      // sector writes answer good, the flash doesn't change
    int  CorruptAt = -1;            // the first sector write covering this offset flips its byte
    bool WriteHang = false;         // a sector write erases, then the drive stops answering
};

static const int kSlots = 87, kSector = 2352;

struct Drive {
    int Rev = 79;                    // 78, 79, 47 or 59
    Knobs K;
    std::vector<unsigned char> Flash; // 0x40000 plaintext image
    std::vector<unsigned char> Cd;    // 79 Unlock CD (300 sectors), empty = some other audio CD
    bool CdOnTray = false;            // a CD in the drive (tray open or shut)
    bool TrayOpen = false;
    bool Spinning = false;
    bool ModeB = false, Exec = false, Flag = false;
    unsigned char B65C = 0x01, Buf654[128] = {0};
    std::vector<unsigned char> Ring = std::vector<unsigned char>(kSlots * kSector, 0);
    int WriteSlot = 0;
    bool Playing = false, Paused = false;
    uint32_t PlayStart = 0, PlayEnd = 0, PlayPos = 0;
    long long PlayT0 = 0;
    int Ua = 0;                       // pending unit attention ASC (0x28) or 0
    bool Hung = false;
    int MountGen = 1;
    unsigned char Key[16] = {0}; int KeyWrites = 0;
    std::vector<unsigned> SectorWrites;   // offsets the write stub ran on
    unsigned char Ram[0x40] = {0};    // 0059: RAM 0x590..0x5CF
    std::vector<std::string> Log;
    int E7ReadsSent = 0;
    std::string LastCdb;              // the last command, logged or not
} D;

static long long g_now = 0;         // virtual ms

static void RingWrite(const unsigned char* sector)
{
    memcpy(&D.Ring[D.WriteSlot * kSector], sector, kSector);
    D.WriteSlot = (D.WriteSlot + 1) % kSlots;
}

static void AdvancePlay()
{
    if (!D.Playing)
        return;
    long long t = g_now - D.PlayT0 - D.K.PlayStartDelayMs;
    uint32_t target = t <= 0 ? D.PlayStart : D.PlayStart + (uint32_t)(t * 75 / 1000);
    if (target > D.PlayEnd) target = D.PlayEnd;
    while (D.PlayPos < target) {
        if (D.K.PlayFillsSlot0 && !D.Cd.empty())
            RingWrite(&D.Cd[D.PlayPos * kSector]);
        ++D.PlayPos;
    }
    if (D.PlayPos >= D.PlayEnd)
        D.Playing = false;
}

static bool Pre78() { return D.Rev == 47 || D.Rev == 59; }
static const unsigned char* UnlockCode() { return D.Rev == 47 ? kHitUnlock47 : kHitUnlock59; }

// What 3B 07 does with what's at 0x80000000 (slot 0).
static bool Slot0IsReadRoutine()
{
    return memcmp(&D.Ring[20], kHitRead79 + 20, 382 - 20) == 0 ||
           memcmp(&D.Ring[20], kHitRead59 + 20, 382 - 20) == 0 ||
           memcmp(&D.Ring[20], kHitRead47 + 20, 382 - 20) == 0;
}

// JungleFlasher's sector write: the stub (but its patched fields) and both routines.
static bool Slot0IsWriteStub()
{
    static const int same[][2] = { {0, 8}, {12, 30}, {34, 48}, {52, 64}, {66, 74} };
    for (int i = 0; i < 5; ++i)
        if (memcmp(&D.Ring[same[i][0]], kHitWriteStub + same[i][0], same[i][1] - same[i][0]))
            return false;
    return memcmp(&D.Ring[74], kHitWriteErase, sizeof(kHitWriteErase)) == 0 &&
           memcmp(&D.Ring[1210], kHitWriteProgram, sizeof(kHitWriteProgram)) == 0;
}

// FirmCrypt decrypt [tools/hitachi_fw.py DEC]: bit DEC[i] of the stored word goes to bit 31 - i,
// then XOR 0x8B8B8B8B.
static void Decrypt(const unsigned char* in, unsigned char* out, unsigned n)
{
    static const int dec[32] = { 2,8,17,24,30,23,0,13,5,31,20,12,18,10,6,26,21,27,11,16,14,28,
                                 7,1,22,3,19,9,29,15,25,4 };
    for (unsigned i = 0; i < n; i += 4) {
        uint32_t v = ((uint32_t)in[i] << 24) | (in[i + 1] << 16) | (in[i + 2] << 8) | in[i + 3], r = 0;
        for (int b = 0; b < 32; ++b) r = (r << 1) | ((v >> dec[b]) & 1);
        r ^= 0x8B8B8B8Bu;
        out[i] = (unsigned char)(r >> 24); out[i + 1] = (unsigned char)(r >> 16);
        out[i + 2] = (unsigned char)(r >> 8); out[i + 3] = (unsigned char)r;
    }
}

static bool Slot0RunsUnlock()
{
    const unsigned char* p = &D.Ring[0];
    int i = 0;
    while (i < kSector && (p[i] == 0x00 || p[i] == 0xCB)) ++i;
    return i + 12 <= kSector && memcmp(p + i, kHitUnlock79, 12) == 0;
}


// ---- host side (kernel) ----

struct Result {
    int Status = 0;                   // NT status
    int SenseKey = -1, Asc = 0, Ascq = 0;
    unsigned DataIn = 0;
};

static Result Check(int key, int asc, int ascq = 0)
{
    Result r; r.SenseKey = key; r.Asc = asc; r.Ascq = ascq;
    return r;
}
static Result Err(int code)
{
    switch (code) {
        case 0x0B: return Check(5, 0x26);
        case 0x0A: return Check(5, 0x24);
        case 0x07: return Check(4, 0x00);
        default:   return Check(5, 0x20);
    }
}
static Result Timeout() { Result r; r.Status = (int)0xC000016B; return r; }

static unsigned BE32(const unsigned char* p) { return (p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3]; }
static unsigned LE32(const unsigned char* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((unsigned)p[3] << 24); }

static Result Commit()
{
    if ((D.B65C & 0xBF) == 0)
        D.Exec = true;
    return Result();
}

static Result ModeSelect(const unsigned char* c, const unsigned char* data, unsigned dataLen)
{
    unsigned len = (c[7] << 8) | c[8];
    if (Pre78() && D.Exec) {
        // 0032-0059: the upload handler.
        if (c[3] == 'H' && c[4] == 'L') {
            if (memcmp(&D.Ring[0], UnlockCode(), 12) == 0) D.Flag = true;
            return Err(0x0B);
        }
        D.Exec = false;
        return Err(0x0B);
    }
    if (Pre78() && c[1] == 0x10 && len == 8) {          // JungleFlasher's enable execute
        D.Exec = true;
        return Result();
    }
    if (!D.Exec) {
        if (c[7] != 0) return Err(0x0B);
        if (len == 0) return Result();
        if (len > 120) return Err(0x0B);
    }
    memcpy(D.Buf654, data, len < dataLen ? len : dataLen);
    if (len > 8) D.B65C = data[8];
    unsigned cdb8 = c[8];
    unsigned page = D.B65C & 0x3F;
    if (page == 0x3B) {                                  // key_write_handler
        if (cdb8 < 8) return Err(0x0B);
        if (cdb8 == 8) return Result();
        if (Pre78() && D.Exec) return Err(0x0B);
        memcpy(D.Key, data + 10, 16);
        ++D.KeyWrites;
        if (Pre78()) {
            // key_write_handler: erase 0x4000-0x5FFF, write back record, vendor block, key.
            bool code5000 = false;
            for (int o = 0x5000; o < 0x6000; ++o)
                if (D.Flash[o] != 0x74 && D.Flash[o] != 0xFF) code5000 = true;
            unsigned char rec[4], vend[0x80];
            memcpy(rec, &D.Flash[0x4000], 4); memcpy(vend, &D.Flash[0x4F80], 0x80);
            memset(&D.Flash[0x4000], 0x74, 0x2000);
            memcpy(&D.Flash[0x4000], rec, 4); memcpy(&D.Flash[0x4F80], vend, 0x80);
            bool unlock = true;
            for (int i = 0; i < 16; ++i) if (D.Key[i] != 0xFF) unlock = false;
            if (!unlock) memcpy(&D.Flash[0x4F00], D.Key, 16);
            if (code5000) D.Hung = true;                // stealth memcpy jumps into erased flash
        }
        return Result();
    }
    if (page == 0x01 || page == 0x20 || page == 0x3C || page == 0x3E || page == 0x39)
        return Result();                                  // not modelled
    if (page == 0x3A || !D.ModeB) return Err(0x0B);
    if (cdb8 == 8) return Commit();
    if (cdb8 < 8) return Err(0x0B);
    cdb8 -= 8;
    if ((D.B65C & 0xBF) != 0) return Err(0x0A);           // not in the page table
    // msel_page00_hl
    if (cdb8 != 8) return Err(0x0B);
    if (D.Buf654[9] != 6 || D.Buf654[10] != 'H' || D.Buf654[11] != 'L') return Err(0x0A);
    return Commit();
}

static Result Execute(const unsigned char* c, unsigned char* data, unsigned dataLen, bool dataIn)
{
    AdvancePlay();
    if (D.Hung) return Timeout();
    if (D.Ua && c[0] != 0x12) {
        int asc = D.Ua; D.Ua = 0;
        return Check(6, asc);
    }
    switch (c[0]) {
    case 0x12: {                                        // INQUIRY
        memset(data, 0, dataLen);
        data[0] = 0x05; data[4] = 31;
        memcpy(data + 8, "HL-DT-ST", 8);
        memcpy(data + 16, "DVD-ROM GDR3120L", 16);
        char rev[5]; snprintf(rev, sizeof(rev), "%04d", D.Rev);
        memcpy(data + 32, rev, 4);
        Result r; r.DataIn = 36; return r;
    }
    case 0x00:                                          // TEST UNIT READY
        if (D.TrayOpen || !D.CdOnTray) return Check(2, 0x3A);
        return Result();
    case 0x43: {                                        // READ TOC
        if (D.TrayOpen || !D.CdOnTray) return Check(2, 0x3A);
        static const unsigned char toc[20] = { 0, 18, 1, 1, 0, 0x10, 1, 0, 0, 0, 2, 0,
                                               0, 0x10, 0xAA, 0, 0, 4, 2, 0 };
        memcpy(data, toc, 20);
        Result r; r.Status = (int)0xC000003C; r.DataIn = 20; return r;
    }
    case 0xBE: {                                        // READ CD
        if (D.TrayOpen || !D.CdOnTray) return Check(2, 0x3A);
        unsigned lba = BE32(c + 2), n = c[8];
        D.Spinning = true; D.Playing = false;
        for (unsigned i = 0; i < n; ++i) {
            const unsigned char* s = D.Cd.empty() ? 0 : &D.Cd[(lba + i) * kSector];
            static unsigned char music[kSector];
            for (int k = 0; k < kSector; ++k) music[k] = (unsigned char)(k * 7 + lba);
            if (!s) s = music;
            RingWrite(s);
            if ((i + 1) * kSector <= dataLen) memcpy(data + i * kSector, s, kSector);
        }
        Result r; r.DataIn = n * kSector; return r;
    }
    case 0xA5:                                          // PLAY AUDIO(12)
        if (D.TrayOpen || !D.CdOnTray) return Check(2, 0x3A);
        D.PlayStart = BE32(c + 2); D.PlayEnd = D.PlayStart + BE32(c + 6);
        D.PlayPos = D.PlayStart; D.PlayT0 = g_now; D.Playing = true; D.Paused = false;
        D.Spinning = true;
        if (D.K.PlayFillsSlot0) D.WriteSlot = kSlots - 10;
        return Result();
    case 0x4B:                                          // PAUSE/RESUME
        if (c[8] & 1) { D.Playing = true; D.PlayT0 = g_now; }
        else { D.Playing = false; D.Paused = true; }
        return Result();
    case 0x42: {                                        // READ SUB-CHANNEL
        if (!D.ModeB) return Err(0x11);
        memset(data, 0, dataLen);
        data[1] = D.Playing ? 0x11 : D.Paused ? 0x12 : 0x15;
        data[8] = (unsigned char)(D.PlayPos >> 24); data[9] = (unsigned char)(D.PlayPos >> 16);
        data[10] = (unsigned char)(D.PlayPos >> 8); data[11] = (unsigned char)D.PlayPos;
        memset(D.Buf654, 0, 24);
        D.B65C = data[8];
        Result r; r.DataIn = 16; return r;
    }
    case 0x1B:                                          // START STOP UNIT: Mode B only
        if (!D.ModeB) return Check(5, 0x81);            // [atapi_start_stop_unit]
        D.Playing = false; D.Paused = false; D.Spinning = false;
        if ((c[4] & 3) == 2) {                          // eject
            D.TrayOpen = true; ++D.MountGen;
            if (D.Ua == 0x28) D.Ua = 0;
            if (D.K.EjectWrites65C >= 0) D.B65C = (unsigned char)D.K.EjectWrites65C;
        } else if ((c[4] & 3) == 3 && D.TrayOpen && !D.K.TrayStuck) {   // load
            D.TrayOpen = false; ++D.MountGen;
            if (D.CdOnTray) { D.Ua = 0x28; D.Spinning = true; }
        }
        return Result();
    case 0xBD: {                                        // MECHANISM STATUS: Mode B only
        if (!D.ModeB) return Err(0x14);                 // invalid opcode
        memset(data, 0, dataLen);
        if (dataLen > 1) data[1] = D.TrayOpen ? 0x10 : 0x00;   // door open
        Result r; r.DataIn = dataLen < 8 ? dataLen : 8; return r;
    }
    case 0x55:
        if (c[1] == 0x10 && D.K.Ua5510 > 0) { --D.K.Ua5510; return Check(6, 0x28); }
        if (c[1] == 0x10 && D.K.Reject5510) return Err(0x0B);
        return ModeSelect(c, data, dataLen);
    case 0xE7:
        if (c[1] != 'H' || c[2] != 'I' || c[3] != 'T') return Err(0x11);
        switch (c[4]) {
        case 0x30:
            if (c[5] == 0x90 && c[6] == 0x90 && c[7] == 0xD0 && c[8] == 0x01) D.ModeB = true;
            return Result();
        case 0x01:
            ++D.E7ReadsSent;
            if (!Pre78()) return Err(0x11);
            {
                unsigned a = BE32(c + 6), n = (c[10] << 8) | c[11];
                D.Ram[(D.Rev == 47 ? 0x59E : 0x5A2) - 0x590] = D.Exec ? 0x08 : 0;
                D.Ram[(D.Rev == 47 ? 0x5A5 : 0x5A9) - 0x590] = D.Flag ? 0x10 : 0;
                for (unsigned i = 0; i < n && i < dataLen; ++i)
                    data[i] = (a + i >= 0x590 && a + i < 0x5D0) ? D.Ram[a + i - 0x590] : 0;
                Result r; r.DataIn = n; return r;
            }
        case 0xCC:
            if (!Pre78()) return Err(0x11);
            { unsigned a = BE32(c + 8); if (a >= 0x80000000u && a < 0x80000000u + 64) D.Ring[a - 0x80000000u] = c[5]; }
            return Result();
        case 0x3B: {
            unsigned len = BE32(c + 8);
            if (c[5] == 0x06) {
                if ((D.Rev == 79 || Pre78()) && !D.Flag) {
                    if (D.K.NoData == UNTAKEN_TIMEOUT) return Timeout();
                    Result r; if (D.K.NoData == UNTAKEN_OVERRUN) r.Status = (int)0xC000003C;
                    return r;
                }
                D.Exec = true;
                if (len == 0) return Result();
                memcpy(&D.Ring[0], data, len < dataLen ? len : dataLen);
                unsigned sum = 0;
                for (unsigned i = 0; i + 2 < len; ++i) sum += data[i];
                sum = (sum + (data[len - 2] | (data[len - 1] << 8))) & 0xFFFF;
                if (sum) { D.Exec = false; return Err(0x07); }
                return Result();
            }
            if (c[5] == 0x07) {
                if (len == 0) return Result();
                if (!D.Exec) return Err(0x0A);
                if (Slot0IsReadRoutine()) {
                    unsigned n = LE32(&D.Ring[2]), a = LE32(&D.Ring[11]) - 0x91000000u;
                    for (unsigned i = 0; i < n && i < dataLen; ++i) data[i] = D.Flash[a + i];
                    Result r; r.DataIn = n; return r;
                }
                if (Slot0IsWriteStub()) {
                    // cmd_phase the stub ends the command with [memory.inc]
                    unsigned want = D.Rev == 47 ? 0x06D9 : D.Rev == 59 ? 0x06DD : 0x06F1;
                    if ((D.Ring[64] | (D.Ring[65] << 8)) != want) { D.Hung = true; return Timeout(); }
                    unsigned a = LE32(&D.Ring[8]) - 0x90000000u, n = LE32(&D.Ring[48]);
                    if (a != LE32(&D.Ring[30]) - 0x90000000u || n != 0x1000 || (a & 0xFFF) || a >= 0x40000) {
                        fprintf(stderr, "malformed sector write\n"); exit(2);
                    }
                    D.SectorWrites.push_back(a);
                    if (D.K.WriteIgnored) return Result();
                    memset(&D.Flash[a], 0x74, 0x1000);             // SST: one 4 KB sector
                    if (D.K.WriteHang) { D.Hung = true; return Timeout(); }
                    Decrypt(&D.Ring[2182], &D.Flash[a], n);
                    if (D.K.CorruptAt >= (int)a && D.K.CorruptAt < (int)(a + n)) {
                        D.Flash[D.K.CorruptAt] ^= 0x01;
                        D.K.CorruptAt = -1;
                    }
                    return Result();
                }
                bool ends = Slot0RunsUnlock() || D.K.MidRoutine;
                if (Slot0RunsUnlock() && !D.K.MidRoutine) D.Flag = true;
                if (!ends) { D.Hung = true; return Timeout(); }
                if (D.Spinning || D.K.HangAfterUnlock) D.Hung = true;   // run 6: answers, then stops
                return Result();
            }
            return Err(0x11);
        }
        default:
            return Err(0x11);
        }
    default:
        return Err(0x11);
    }
}

// ---- kernel stubs ----
struct HandleRec { int Gen; bool Open; };
static std::vector<HandleRec> g_handles;

extern "C" {
int NtOpenFile(void** h, unsigned int, DVDP_OBJECT_ATTRIBUTES*, DVDP_IO_STATUS_BLOCK* io,
               unsigned int, unsigned int)
{
    g_handles.push_back({ D.MountGen, true });
    *h = (void*)(intptr_t)g_handles.size();
    if (io) io->Status = 0;
    return 0;
}
int NtClose(void* h)
{
    g_handles[(intptr_t)h - 1].Open = false;
    return 0;
}
int NtWaitForSingleObjectEx(void*, char, int, void*) { return 0; }
int KeDelayExecutionThread(char, int, long long* interval)
{
    g_now += -*interval / 10000;
    AdvancePlay();
    return 0;
}
int XeKeysGetKey(unsigned int, void* buf, unsigned int* len)
{
    memset(buf, 0x5A, 16); *len = 16; return 0;
}
void XeCryptSha(const void* a, unsigned int n, const void*, unsigned int, const void*, unsigned int,
                unsigned char* digest, unsigned int)
{
    Sha1((const unsigned char*)a, n, digest);
}
int NtDeviceIoControlFile(void* h, void*, void*, void*, DVDP_IO_STATUS_BLOCK* io, unsigned int code,
                          void* in, unsigned int, void* out, unsigned int outLen)
{
    HandleRec& hr = g_handles[(intptr_t)h - 1];
    if (!hr.Open) { fprintf(stderr, "request on a closed handle\n"); exit(2); }
    if (code != IOCTL_ODD_RAW_CMD) { fprintf(stderr, "bad ioctl\n"); exit(2); }
    ODD_SCSI_REQUEST* req = (ODD_SCSI_REQUEST*)in;
    const unsigned char* c = req->Cdb;
    char line[160];
    int n = snprintf(line, sizeof(line), "%02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X",
                     c[0], c[1], c[2], c[3], c[4], c[5], c[6], c[7], c[8], c[9], c[10], c[11]);
    D.LastCdb = line;
    g_now += 1;
    Result r;
    if (hr.Gen != D.MountGen) {
        r.Status = (int)0xC000026E;                      // dismounted: never reaches the drive
    } else {
        r = Execute(c, (unsigned char*)req->DataBuffer, req->DataLength, req->DataIn != 0);
        if (r.Status == (int)0xC000016B) g_now += 32000;
        // short read: STATUS_DATA_OVERRUN (SataDiskTransferInterrupt)
        if (req->DataIn && r.Status == 0 && r.SenseKey < 0 && r.DataIn < req->DataLength)
            r.Status = (int)0xC000003C;
    }
    unsigned char* sense = (unsigned char*)out;
    if (outLen >= 18) memset(sense, 0, 18);
    if (r.SenseKey >= 0) {
        sense[0] = 0x70; sense[2] = (unsigned char)r.SenseKey; sense[12] = (unsigned char)r.Asc;
        sense[13] = (unsigned char)r.Ascq;
        D.B65C = 0;                                      // the kernel's REQUEST SENSE
        snprintf(line + n, sizeof(line) - n, " -> %X/%02X/%02X", r.SenseKey, r.Asc, r.Ascq);
    } else {
        snprintf(line + n, sizeof(line) - n, " -> %08X", (unsigned)r.Status);
    }
    if (D.Log.size() < 2000 && !(c[0] == 0xE7 && c[4] == 0x3B && D.Log.size() > 40 &&
                                 r.SenseKey < 0 && r.Status == 0))
        D.Log.push_back(line);
    io->Status = r.Status;
    io->Information = r.DataIn;
    return r.Status;
}
}

// ---------------------------------------------------------------------------------------------
// Scenarios

static std::vector<unsigned char> Load(const std::string& path, size_t size)
{
    std::vector<unsigned char> v(size, 0);
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) { fprintf(stderr, "can't open %s\n", path.c_str()); exit(2); }
    size_t got = fread(v.data(), 1, size, f);
    fclose(f);
    if (got != size) { fprintf(stderr, "%s: short read\n", path.c_str()); exit(2); }
    return v;
}

// origNN.bin have the checksum word zeroed: set it as on a factory drive.
static void FixWord(std::vector<unsigned char>& f)
{
    uint32_t sum = 0;
    memset(&f[0x3E7FC], 0, 4);
    for (size_t o = 0x6000; o < 0x3E800; o += 4) sum += LE32(&f[o]);
    uint32_t w = (uint32_t)(0 - sum);
    f[0x3E7FC] = (unsigned char)w; f[0x3E7FD] = (unsigned char)(w >> 8);
    f[0x3E7FE] = (unsigned char)(w >> 16); f[0x3E7FF] = (unsigned char)(w >> 24);
}

static std::string g_img, g_cd;
static int g_fail;

static void Reset(int rev, const char* image, bool fixWord, bool cd, Knobs k = Knobs())
{
    D = Drive();
    D.Rev = rev; D.K = k;
    D.Flash = Load(g_img + "/" + image, 0x40000);
    if (fixWord) FixWord(D.Flash);
    if (cd) { D.Cd = Load(g_cd, 300 * kSector); D.CdOnTray = true; D.Spinning = true; }
    g_handles.clear();
    g_now = 0;
    // A new session: the check's state is per run of the tool.
    s_hitChecked = 0; s_hitVerified = 0; s_hitFlashKey = 0; s_hitOrigValid = 0;
}

static void Expect(bool ok, const char* what)
{
    printf("    %s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++g_fail;
}

static const char* ResultName(int r)
{
    return r == HITACHI_FW_STOCK ? "STOCK" : r == HITACHI_FW_CUSTOM ? "CUSTOM" :
           r == HITACHI_FW_BAD_CHECKSUM ? "BAD_CHECKSUM" : "READ_FAILED";
}

// The check's progress calls (Odd_SetHitachiProgress), each with the command sent just before it.
static std::vector<std::string> g_steps;

static void OnProgress(HITACHI_STEP step)
{
    g_steps.push_back(std::string(step == HITACHI_STEP_CD_EJECTED ? "ejected" :
                                  step == HITACHI_STEP_UNLOCKED ? "unlocked" :
                                  step == HITACHI_STEP_FLASH_READ ? "flash read" :
                                  step == HITACHI_STEP_FLASH_TEST ? "flash test" :
                                  step == HITACHI_STEP_FLASH_WRITE ? "flash write" :
                                  step == HITACHI_STEP_FLASH_VERIFY ? "flash verify" : "?") +
                      " after " + D.LastCdb.substr(0, 17));
}

// What main.cpp's ShowDrive and DoPair do, then the user takes the CD out and closes the tray.
static HITACHI_FW_CHECK RunCheck(bool verbose)
{
    g_steps.clear();
    Odd_SetHitachiProgress(OnProgress);
    DVD_DRIVE_INFO di;
    Odd_DetectDrive(&di);
    HITACHI_FW_CHECK c;
    memset(&c, 0, sizeof(c));
    c.Result = (HITACHI_FW_RESULT)-1;
    int discIn = 0;
    Odd_CheckDisc(&discIn);
    int needsDisc = Odd_HitachiCheckNeedsDisc(&di);
    int kind = HITACHI_DISC_NOT_AUDIO;
    if (needsDisc && discIn)
        Odd_CheckHitachiUnlockDisc(&kind);
    int run = Odd_HitachiCheckApplies(&di) && (needsDisc ? kind == HITACHI_DISC_79_UNLOCK : !discIn);
    if (run) {
        D.Log.clear();
        Odd_CheckHitachiFirmware(&di, &c);
        printf("    result %s, step \"%s\", status %08X, ModeB %d, UnlockBit %d, ExecuteMode %d, "
               "PairAllowed %d\n", ResultName(c.Result),
               c.FailedStep ? c.FailedStep : "-", (unsigned)c.Status, c.ModeB, c.UnlockBit,
               c.ExecuteMode, c.PairAllowed);
        DVDP_CMD_LOG_ENTRY log[DVDP_CMD_LOG_MAX];
        int n = Odd_GetUnlockLog(log, DVDP_CMD_LOG_MAX);
        if (n) {
            printf("    unlock log:");
            for (int i = 0; i < n; ++i) {
                printf(" %02X.%02X.%02X", log[i].Cdb[0], log[i].Cdb[4], log[i].Cdb[5]);
                if (log[i].HasSense) printf(":%X/%02X/%02X", log[i].SenseKey, log[i].Asc, log[i].Ascq);
                else printf(":%s", log[i].Status >= 0 ? "ok" : "err");
            }
            printf("\n");
        }
    } else {
        printf("    not checked (needsDisc %d, discIn %d, kind %d)\n", needsDisc, discIn, kind);
    }
    Odd_SetHitachiProgress(0);
    if (verbose)
        for (size_t i = 0; i < g_steps.size(); ++i) printf("    progress: %s\n", g_steps[i].c_str());
    if (verbose)
        for (size_t i = 0; i < D.Log.size(); ++i) printf("      %s\n", D.Log[i].c_str());
    // The user takes the CD out and closes the tray.
    D.CdOnTray = false; D.TrayOpen = false; D.Spinning = false; D.Playing = false;
    return c;
}

// From Mode B on, exactly these CDB prefixes, in order.
static bool SentInOrder(const std::vector<std::string>& cdbs)
{
    size_t i = 0;
    while (i < D.Log.size() && D.Log[i].compare(0, 14, "E7 48 49 54 30") != 0)
        ++i;
    for (size_t k = 0; k < cdbs.size(); ++k, ++i)
        if (i >= D.Log.size() || D.Log[i].compare(0, cdbs[k].size(), cdbs[k]) != 0) {
            printf("    expected \"%s\", sent \"%s\"\n", cdbs[k].c_str(),
                   i < D.Log.size() ? D.Log[i].c_str() : "(nothing)");
            return false;
        }
    return true;
}

// Whether the last command the check sent starts with this CDB prefix.
static bool SentLast(const char* prefix)
{
    return D.LastCdb.compare(0, strlen(prefix), prefix) == 0;
}

// Whether a command starting with this CDB prefix was logged from index `from` on.
static bool LoggedSince(size_t from, const char* prefix)
{
    for (size_t i = from; i < D.Log.size(); ++i)
        if (D.Log[i].compare(0, strlen(prefix), prefix) == 0) return true;
    return false;
}

static bool LastErrorSet()
{
    DVDP_DRIVE_ERROR e;
    Odd_GetLastError(&e);
    return e.Valid != 0;
}

static const char kRun[] = "E7 48 49 54 3B 07";      // 3B 07: the read's last command
static const char kUpload[] = "E7 48 49 54 3B 06";   // 3B 06: upload the read routine

static int TryPair()
{
    int before = D.KeyWrites;
    int st = DvdPair_PairConnectedDrive(DVDP_ODD_AUTO);
    printf("    pair: %08X, key writes %d\n", (unsigned)st, D.KeyWrites - before);
    return D.KeyWrites - before;
}

// Pairing a 0032-0059 CFW drive: what DoPair does, with the sector writes the stub ran.
static int PairCfw(HITACHI_KEY_WRITE* w)
{
    g_steps.clear();
    D.SectorWrites.clear();
    Odd_SetHitachiProgress(OnProgress);
    Odd_ClearLastError();
    int st = DvdPair_PairConnectedDrive(DVDP_ODD_AUTO);
    Odd_SetHitachiProgress(0);
    Odd_GetHitachiKeyWrite(w);
    printf("    pair: %08X, step \"%s\", sector writes %d, already set %d, BB/30 writes %d, ran on:",
           (unsigned)st, w->FailedStep ? w->FailedStep : "-", w->SectorsWritten, w->AlreadySet,
           D.KeyWrites);
    for (size_t i = 0; i < D.SectorWrites.size(); ++i) printf(" %05X", D.SectorWrites[i]);
    printf("\n");
    return st;
}

// The flash is `before`, with the console's key (XeKeysGetKey stub: 16 x 0x5A) at 0x4F00 if asked.
static bool FlashIs(const std::vector<unsigned char>& before, bool withKey)
{
    std::vector<unsigned char> want = before;
    if (withKey) memset(&want[0x4F00], 0x5A, 16);
    return D.Flash == want;
}

static bool WritesWere(const std::vector<unsigned>& want)
{
    return D.SectorWrites == want;
}

// Progress step names, without the command each came after.
static std::string StepNames()
{
    std::string s;
    for (size_t i = 0; i < g_steps.size(); ++i)
        s += (i ? ", " : "") + g_steps[i].substr(0, g_steps[i].find(" after"));
    return s;
}

static int IndexSince(size_t from, const char* prefix)
{
    for (size_t i = from; i < D.Log.size(); ++i)
        if (D.Log[i].compare(0, strlen(prefix), prefix) == 0) return (int)i;
    return -1;
}

int main(int argc, char** argv)
{
    if (argc < 3) { fprintf(stderr, "usage: fakedrive <image dir> <79 Unlock Image.bin> [-v]\n"); return 2; }
    g_img = argv[1]; g_cd = argv[2];
    bool v = argc > 3 && !strcmp(argv[3], "-v");
    HITACHI_FW_CHECK c;
    Knobs k;

    printf("0078 stock, drive empty\n");
    Reset(78, "orig78-4b00.bin", true, false);
    c = RunCheck(v);
    Expect(c.Result == HITACHI_FW_STOCK && c.ExecuteMode == 1 && c.PairAllowed, "STOCK, execute mode on, pairs");
    Expect(D.Exec && D.E7ReadsSent == 0 && SentLast(kRun),
           "left in execute mode, nothing sent after the read (JungleFlasher); no E7 01 sent");
    Expect(g_steps.empty(), "no 79 Unlock progress messages");
    Expect(TryPair() == 2, "key written (unlock + set)");

    printf("0078 LT+ 3.0, drive empty\n");
    Reset(78, "LTPlus-78-4b00-3.0.bin", false, false);
    c = RunCheck(v);
    Expect(c.Result == HITACHI_FW_CUSTOM && c.PairAllowed, "CUSTOM, pairs (key write safe)");
    Expect(TryPair() == 2, "key written");

    printf("0079 stock, 79 Unlock CD (JungleFlasher's steps)\n");
    Reset(79, "orig79-4b00.bin", true, true);
    c = RunCheck(v);
    Expect(c.Result == HITACHI_FW_STOCK && c.UnlockBit == 1 && c.ExecuteMode == 1 && c.PairAllowed,
           "unlocked, STOCK, execute mode on, pairs");
    Expect(D.Flag && D.Exec && !D.Hung && D.E7ReadsSent == 0 && SentLast(kRun),
           "flag set, left in execute mode, nothing sent after the read, no hang, no E7 01");
    Expect(SentInOrder({ "E7 48 49 54 30 90 90 D0 01",            // Mode B
                         "A5 00 00 00 00 00 00 00 01 2B",         // play from LBA 0, 0x12B sectors
                         "4B 00 00 00 00 00 00 00 00",            // pause
                         "1B 00 00 00 02 00",                     // eject
                         "55 10 00 00 00 00 00 00 08 00",         // enable execute, 8 bytes
                         "E7 48 49 54 3B 07 00 00 00 00 00 01",   // run the buffer
                         "1B 00 00 00 00 00",                     // Read: stop
                         "E7 48 49 54 3B 06 00 00 00 00 01 80",   // upload the read routine
                         "E7 48 49 54 3B 07 00 00 00 00 00 01" }),
           "JungleFlasher's commands, in its order, nothing in between");
    Expect(g_steps.size() == 2 && g_steps[0] == "ejected after 1B 00 00 00 02 00" &&
           g_steps[1] == "unlocked after E7 48 49 54 3B 07",
           "progress: the eject, then unlocked (remove the CD) after the unlock's 3B 07");
    Expect(TryPair() == 2, "key written after the CD is out");

    printf("0079 LT+ 3.0, 79 Unlock CD\n");
    Reset(79, "LTPlus-79-4b00-3.0.bin", false, true);
    c = RunCheck(v);
    Expect(c.Result == HITACHI_FW_CUSTOM && c.PairAllowed, "CUSTOM, pairs");

    printf("0079 stock, 79 Unlock CD, the drive stops answering after 3B 07 (as in run 6)\n");
    k = Knobs(); k.HangAfterUnlock = true;
    Reset(79, "orig79-4b00.bin", true, true, k);
    c = RunCheck(v);
    Expect(c.Result == HITACHI_FW_READ_FAILED && (unsigned)c.Status == 0xC000016Bu &&
           c.UnlockBit == -1 && !c.PairAllowed, "the next command times out, refused");
    Expect(c.FailedStep && !strcmp(c.FailedStep, "stop the disc (1B)") &&
           D.Log.size() > 0 && D.Log.back().compare(0, 17, "1B 00 00 00 00 00") == 0,
           "it's the STOP (no data), and nothing is sent after it");

    printf("0079, 79 Unlock CD, the 360's eject leaves 0x3B at 0x65C\n");
    k = Knobs(); k.EjectWrites65C = 0x3B;
    Reset(79, "orig79-4b00.bin", true, true, k);
    c = RunCheck(v);
    Expect(c.Result == HITACHI_FW_READ_FAILED && c.ExecuteMode == 0 && c.PairAllowed && D.KeyWrites == 0,
           "3B 07 refused 5/24/00, nothing ran, execute mode known off, pairs");

    printf("0079, 79 Unlock CD, 3B 07 ends the command without the flag\n");
    k = Knobs(); k.MidRoutine = true;
    Reset(79, "orig79-4b00.bin", true, true, k);
    c = RunCheck(v);
    Expect(c.Result == HITACHI_FW_READ_FAILED && c.UnlockBit == -1 && c.ExecuteMode == -1 && c.PairAllowed,
           "the read gets nothing back, execute mode maybe on, pairs");
    Expect(D.Exec && !D.Hung && D.E7ReadsSent == 0 && SentLast(kRun),
           "nothing sent after the failed run, still answering");
    Expect(TryPair() == 2, "key written in execute mode");

    printf("0079, flag clear, the 360 reports the untaken upload as an overrun\n");
    k = Knobs(); k.MidRoutine = true; k.NoData = UNTAKEN_OVERRUN;
    Reset(79, "orig79-4b00.bin", true, true, k);
    c = RunCheck(v);
    Expect(c.UnlockBit == -1 && c.PairAllowed && SentLast(kUpload) &&
           c.FailedStep && !strcmp(c.FailedStep, "upload read routine (E7 3B 06)"),
           "the read's first upload fails, nothing more sent, pairs");

    printf("0079, flag clear, the untaken upload times out\n");
    k = Knobs(); k.MidRoutine = true; k.NoData = UNTAKEN_TIMEOUT;
    Reset(79, "orig79-4b00.bin", true, true, k);
    c = RunCheck(v);
    Expect(c.UnlockBit == -1 && !c.PairAllowed && (unsigned)c.Status == 0xC000016Bu,
           "no answer, nothing more sent, refused");

    printf("0079, 79 Unlock CD, PLAY leaves no audio at 0x80000000\n");
    k = Knobs(); k.PlayFillsSlot0 = false;
    Reset(79, "orig79-4b00.bin", true, true, k);
    c = RunCheck(v);
    Expect(c.Result == HITACHI_FW_READ_FAILED && (unsigned)c.Status == 0xC000016Bu && !c.PairAllowed,
           "3B 07 times out, no cleanup sent, refused");

    printf("0079, 79 Unlock CD, the play doesn't get going\n");
    k = Knobs(); k.PlayStartDelayMs = 450;
    Reset(79, "orig79-4b00.bin", true, true, k);
    c = RunCheck(v);
    Expect(c.Result == HITACHI_FW_READ_FAILED && (unsigned)c.Status == 0xC000016Bu && !c.PairAllowed,
           "3B 07 runs what the disc check left, times out, refused (as under JungleFlasher)");

    printf("0079, 79 Unlock CD, 55 10 answered with a unit attention once\n");
    k = Knobs(); k.Ua5510 = 1;
    Reset(79, "orig79-4b00.bin", true, true, k);
    c = RunCheck(v);
    Expect(c.Result == HITACHI_FW_READ_FAILED && c.ExecuteMode == 0 && c.PairAllowed,
           "answer ignored (JungleFlasher): 3B 07 refused, pairs");

    printf("0079, 79 Unlock CD, 55 10 rejected\n");
    k = Knobs(); k.Reject5510 = true;
    Reset(79, "orig79-4b00.bin", true, true, k);
    c = RunCheck(v);
    Expect(c.Result == HITACHI_FW_READ_FAILED && c.ExecuteMode == 0 && c.PairAllowed && !D.Exec,
           "stopped before 3B 07 (or 3B 07 refused), execute mode known off, pairs");
    Expect(g_steps.size() == 1 && g_steps[0].compare(0, 7, "ejected") == 0,
           "progress: the eject only, no unlocked (the line ends Failed, remove the unlock CD)");

    printf("0079 without a disc\n");
    Reset(79, "orig79-4b00.bin", true, false);
    c = RunCheck(v);
    Expect(TryPair() == 2, "not checked, pairs as before");

    printf("0079 paired with the tray left open after the 79 Unlock: closed before the reboot\n");
    Reset(79, "orig79-4b00.bin", true, true);
    c = RunCheck(v);
    D.TrayOpen = true;                                   // CD taken out, tray left open
    Expect(TryPair() == 2, "key written with the tray open");
    Expect(Dvd_IsTrayOpen() == 1, "A: the drive reports the tray open");
    size_t mark = D.Log.size();
    Odd_ClearLastError();
    Expect(Dvd_CloseTray() == 1 && !D.TrayOpen, "closed by the drive, read back closed");
    Expect(LoggedSince(mark, "1B 00 00 00 03 00"), "1B LoEj + Start sent");
    printf("  then A again\n");
    Expect(Dvd_IsTrayOpen() == 0, "reports closed: reboots");
    Expect(!LastErrorSet(), "no drive error left");

    printf("0079 after the check, tray that won't close\n");
    k = Knobs(); k.TrayStuck = true;
    Reset(79, "orig79-4b00.bin", true, true, k);
    c = RunCheck(v);
    D.TrayOpen = true;
    Expect(Dvd_CloseTray() == 0 && D.TrayOpen, "read back open: not closed, no reboot");

    printf("0079 without the CD (no Mode B), tray open: can't be asked\n");
    Reset(79, "orig79-4b00.bin", true, false);
    c = RunCheck(v);
    D.TrayOpen = true;
    mark = D.Log.size();
    Odd_ClearLastError();
    Expect(Dvd_IsTrayOpen() == 0, "MECHANISM STATUS refused: reboots without a close");
    Expect(!LoggedSince(mark, "1B"), "no 1B sent");
    Expect(!LastErrorSet(), "the refusal isn't left as a drive error");

    printf("0059 stock (RAM-read path, regression)\n");
    Reset(59, "orig59.bin", true, false);
    c = RunCheck(v);
    Expect(c.Result == HITACHI_FW_STOCK && c.UnlockBit == 1 && c.ExecuteMode == 0 && c.PairAllowed,
           "STOCK, flag read back, execute off, pairs");
    {
        bool stop = false;
        for (size_t i = 0; i < D.Log.size(); ++i)
            if (D.Log[i].compare(0, 2, "1B") == 0) stop = true;
        Expect(!stop, "no STOP: the sequence tested on 0047 drives");
    }
    Expect(TryPair() == 2, "key written");

    // ---- 0032-0059 custom firmware: JungleFlasher's sector write ----
    const std::vector<unsigned> kTestKey = { 0x3F000, 0x3F000, 0x4000 };
    HITACHI_KEY_WRITE w;
    std::vector<unsigned char> before;
    int st;

    printf("0047 stock: BB/30 as before\n");
    Reset(47, "orig47.bin", true, false);
    c = RunCheck(v);
    Expect(c.Result == HITACHI_FW_STOCK && c.Fingerprint == 1 && !c.FlashKeyWrite && c.PairAllowed,
           "STOCK, fingerprint matches, BB/30 path");
    Expect(TryPair() == 2 && D.SectorWrites.empty() && !D.Hung, "BB/30 unlock + set, no sector write");

    printf("model check: BB/30 on LT+ 2.0 0047 bricks the fake drive\n");
    Reset(47, "LTPlus-47-2.0.bin", false, false);
    c = RunCheck(v);
    s_hitFlashKey = 0;                                   // force the old path
    TryPair();
    Expect(D.KeyWrites >= 1 && D.Hung, "stealth code erased: stops answering");

    printf("0047 LT+ 2.0 (stealth): key written the JungleFlasher way, never BB/30\n");
    Reset(47, "LTPlus-47-2.0.bin", false, false);
    before = D.Flash;
    c = RunCheck(v);
    Expect(c.Result == HITACHI_FW_CUSTOM && c.Fingerprint == 1 && c.FlashKeyWrite && c.PairAllowed,
           "CUSTOM, fingerprint matches, pairs by sector write");
    mark = D.Log.size();
    st = PairCfw(&w);
    Expect(st == 0 && w.Used && !w.FailedStep && w.SectorsWritten == 3 && !w.AlreadySet,
           "written and read back: 3 sector writes");
    Expect(D.KeyWrites == 0 && !D.Hung, "no BB/30, drive still answering");
    Expect(WritesWere(kTestKey), "test sector, its restore, then the key's sector");
    Expect(FlashIs(before, true), "flash = before + the key at 0x4F00 (0x5000 code, record, vendor block kept)");
    {
        int stop = IndexSince(mark, "1B 00 00 00 00 00"), poke = IndexSince(mark, "E7 48 49 54 CC");
        Expect(stop >= 0 && poke > stop, "JungleFlasher's STOP, then its unlock");
    }
    Expect(SentLast("E7 48 49 54 01"), "ends with disable execute + the flags read, as the check");
    Expect(StepNames() == "flash read, flash test, flash write, flash verify", "progress: read, test, write, verify");
    Expect(!D.Exec, "execute mode off at the end");

    printf("0059 LT+ 2.0 (stealth)\n");
    Reset(59, "LTPlus-59-2.0.bin", false, false);
    before = D.Flash;
    c = RunCheck(v);
    Expect(c.Result == HITACHI_FW_CUSTOM && c.FlashKeyWrite && c.PairAllowed, "CUSTOM, pairs by sector write");
    st = PairCfw(&w);
    Expect(st == 0 && D.KeyWrites == 0 && WritesWere(kTestKey) && FlashIs(before, true) && !D.Hung,
           "written, read back, no BB/30");

    printf("0047 LT+ 2.0, the flash already holds the console's key\n");
    Reset(47, "LTPlus-47-2.0.bin", false, false);
    memset(&D.Flash[0x4F00], 0x5A, 16);
    before = D.Flash;
    c = RunCheck(v);
    st = PairCfw(&w);
    Expect(st == 0 && w.AlreadySet && w.SectorsWritten == 0 && D.SectorWrites.empty() &&
           FlashIs(before, false), "nothing written, no stability test");

    printf("0047 LT+ 2.0, sector writes don't take, then a retry that works\n");
    k = Knobs(); k.WriteIgnored = true;
    Reset(47, "LTPlus-47-2.0.bin", false, false, k);
    before = D.Flash;
    c = RunCheck(v);
    st = PairCfw(&w);
    Expect((unsigned)st == (unsigned)DVDP_STATUS_HITACHI_VERIFY_FAILED && w.FailedStep &&
           !strcmp(w.FailedStep, "stability test read-back (sector 3F000)") && w.SectorsWritten == 1 &&
           WritesWere({ 0x3F000 }) && FlashIs(before, false), "stopped at the stability test, key sector untouched");
    D.K.WriteIgnored = false;
    st = PairCfw(&w);
    Expect(st == 0 && WritesWere(kTestKey) && FlashIs(before, true), "retry: written and read back");

    printf("0047 LT+ 2.0, the key sector's write flips a vendor-block byte, then a retry\n");
    k = Knobs(); k.CorruptAt = 0x4F90;
    Reset(47, "LTPlus-47-2.0.bin", false, false, k);
    before = D.Flash;
    c = RunCheck(v);
    st = PairCfw(&w);
    Expect((unsigned)st == (unsigned)DVDP_STATUS_HITACHI_VERIFY_FAILED && w.FailedStep &&
           !strcmp(w.FailedStep, "read-back compare (whole flash)") && WritesWere(kTestKey),
           "the final read-back catches it");
    Expect(D.Flash[0x4F90] != before[0x4F90], "(the byte is wrong in the flash)");
    st = PairCfw(&w);
    Expect(st == 0 && WritesWere(kTestKey) && FlashIs(before, true),
           "retry rebuilds from the first read: vendor block restored");

    printf("0047 LT+ 2.0, a code byte changes between the check and pairing\n");
    Reset(47, "LTPlus-47-2.0.bin", false, false);
    c = RunCheck(v);
    D.Flash[0x20000] ^= 0x01;
    before = D.Flash;
    st = PairCfw(&w);
    Expect((unsigned)st == (unsigned)DVDP_STATUS_HITACHI_DUMP_MISMATCH && w.FailedStep &&
           !strcmp(w.FailedStep, "compare with the firmware check's read") && w.SectorsWritten == 0 &&
           D.SectorWrites.empty() && FlashIs(before, false), "refused, nothing written");

    printf("0047 custom firmware JungleFlasher's fingerprint doesn't know\n");
    Reset(47, "LTPlus-47-2.0.bin", false, false);
    D.Flash[0x10000] ^= 0x01;
    before = D.Flash;
    c = RunCheck(v);
    Expect(c.Result == HITACHI_FW_CUSTOM && c.Fingerprint == 0 && !c.FlashKeyWrite && !c.PairAllowed,
           "CUSTOM, fingerprint differs: not offered");
    st = PairCfw(&w);
    Expect((unsigned)st == (unsigned)DVDP_STATUS_HITACHI_UNVERIFIED && D.SectorWrites.empty() &&
           D.KeyWrites == 0 && FlashIs(before, false), "refused, nothing written");

    printf("0047 LT+ 2.0, the drive stops answering during a sector write\n");
    k = Knobs(); k.WriteHang = true;
    Reset(47, "LTPlus-47-2.0.bin", false, false, k);
    before = D.Flash;
    c = RunCheck(v);
    st = PairCfw(&w);
    Expect((unsigned)st == 0xC000016Bu && w.FailedStep && !strcmp(w.FailedStep, "run sector write (E7 3B 07)") &&
           WritesWere({ 0x3F000 }) && SentLast(kRun), "timeout, nothing sent after it");
    {
        bool rest = true;
        for (size_t o = 0; o < 0x40000; ++o)
            if ((o < 0x3F000 || o >= 0x40000) && D.Flash[o] != before[o]) rest = false;
        Expect(rest, "only the test sector was touched (0x5000 code and key sector intact)");
    }

    printf("\n%s (%d failure%s)\n", g_fail ? "FAILED" : "all passed", g_fail, g_fail == 1 ? "" : "s");
    return g_fail ? 1 : 0;
}
