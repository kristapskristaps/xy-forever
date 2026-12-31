#include "ui/companions.hpp"
#include "platform/clock.hpp"
#include "spans/span_check.hpp"

// Only an explicit companions.get request reaches the serial calls. The host cannot supply bytes or addresses.
namespace xyf { namespace companions {
namespace {
XYF_STOCK_WRAPPER
constexpr U32 psoc = 0x88a522c8u, ble = 0x88a3e014u, uart = 0x80f8u;
constexpr U32 max_payload = 249, wait_ms = 120;
Report report XYF_DATA = {};
U32 asked XYF_DATA = 0;
U32 sequence XYF_DATA = 0;
U32 word(U32 address) { return *XYF_PTR(const volatile U32*, address); }
U32 byte(U32 address) { return *XYF_PTR(const volatile uint8_t*, address); }

// DDR code reached by UART open and the DMA interrupt, cache flush and the UART virtual table.
// L1 instruction entries are address-only. The build checks the spans against the 1.2.1 image.
const U32 uart_spans[][3] = {
    {0x88a30798u, 0x99cu, 0x9d6a2bc5u}, {0x88a31140u, 0xb0u, 0x5db58982u},  {0x88a318fcu, 0x1c4u, 0xc2de52e7u},
    {0x88a33becu, 0x320u, 0x1ebad950u}, {0x88a33f10u, 0x302u, 0xc722f0cau}, {0x8803d000u, 0x2au, 0x481c7547u},
    {0x11b0122cu, 0x30u, 0xc81c6cc4u},
};
bool ram(U32 address, U32 length) { return address >= 0x88000000u && address <= 0x8ab00000u - length; }
bool idle(U32 u) { return !byte(u + 4) && word(u + 0x10) == word(u + 0x14); }
U32 ready(U32 h) {
    const U32 u = h + uart;
    if (word(h) != (h == psoc ? 0x88a24b48u : 0x88a24220u) || word(u) != 0x11b0122cu || word(h + 0x80f0) != u ||
        word(u + 0x18) != 0x2000 || word(u + 0x20) != 0x1000 || !ram(word(u + 0x1c), 0x2000) ||
        !ram(word(u + 0x24), 0x1000))
        return identity;
    const bool open = h == psoc;
    if (!idle(u) || byte(u + 12) != U32(open) || byte(h + 0x7f61) != U32(open) || (open && word(u + 0x30)) ||
        (!open && (word(h + 0x80d4) || byte(h + 0x80ec))))
        return occupied;
    return waiting;
}

using Bytes = const volatile uint8_t*;
bool equal(Bytes p, U32 len, const char* s) {
    for (U32 i = 0; i < len; ++i)
        if (!s[i] || p[i] != uint8_t(s[i])) return false;
    return !s[len];
}
bool version(Bytes p, U32 len, U32* v) {
    U32 at = 0;
    for (U32 i = 0; i < 4; ++i) {
        if (i == 3 && at == len) {
            v[i] = 0;
            return true;
        }
        if (i && (at == len || p[at++] != (i == 3 ? '+' : '.'))) return false;
        U32 start = at, n = 0;
        while (at < len && p[at] >= '0' && p[at] <= '9') {
            n = n * 10 + p[at++] - '0';
            if (n > 65535 || at - start > 5) return false;
        }
        if (start == at) return false;
        v[i] = n;
    }
    return at == len;
}
bool metadata(Reading& out, Bytes p, U32 len) {
    if (!len || len > max_payload) return false;
    if (!p[len - 1]) --len;
    for (U32 i = 0; i < len; ++i)
        if (p[i] < 32 || p[i] > 126) return false;
    Bytes sw = nullptr, app = nullptr;
    U32 sw_len = 0, app_len = 0, mode = unspecified;
    bool seen_mode = false;
    for (U32 at = 0; at < len;) {
        U32 key = at;
        while (at < len && p[at] != ':' && p[at] != ';') ++at;
        if (at == len || p[at] != ':' || at == key) return false;
        const U32 n = at - key, value = ++at;
        while (at < len && p[at] != ';') ++at;
        const U32 size = at - value;
        if (equal(p + key, n, "sw_version")) {
            if (sw) return false;
            sw = p + value;
            sw_len = size;
        } else if (equal(p + key, n, "app_sw_version")) {
            if (app) return false;
            app = p + value;
            app_len = size;
        } else if (equal(p + key, n, "mode")) {
            if (seen_mode) return false;
            seen_mode = true;
            if (equal(p + value, size, "normal") || equal(p + value, size, "application")) mode = application;
            if (equal(p + value, size, "bootloader")) mode = bootloader;
        }
        ++at;
    }
    if (mode) out.mode = mode;
    U32 v[4];
    if ((!sw && !app) || !version(sw ? sw : app, sw ? sw_len : app_len, v)) return false;
    for (U32 i = 0; i < 4; ++i) out.version[i] = v[i];
    return true;
}

// TE serial CRC-8, reflected. Only encode an empty type 9. UART0 uses the ordinary route so the
// reply reaches the existing key queue. UART1 is ours for this query, reply slot 8.
uint8_t crc(uint8_t c, uint8_t value) {
    c ^= value ^ 0xa5;
    for (U32 i = 0; i < 8; ++i) c = uint8_t((c >> 1) ^ ((c & 1) ? 0xb2 : 0));
    return c;
}
void request(U32 h) {
    const uint8_t route = h == ble ? 0x83 : 0x14;
    if (!uint8_t(++sequence)) ++sequence;
    const uint8_t seq = uint8_t(sequence);
    const uint8_t check = crc(crc(crc(crc(0, route), seq), 9), 0);
    // COBS. Only length and possibly the check byte are zero.
    const uint8_t packet[] = {4, route, seq, 9, uint8_t(check ? 2 : 1), uint8_t(check ? check : 1), 0};
    stock<0x11a04b42u, void>(h + uart, packet, 7u, 0u);
}
struct Decoder {
    uint8_t wire[255];
    U32 used;
    void feed(uint8_t b, Reading& out) {
        if (b) {
            if (used < sizeof(wire)) wire[used] = b;
            if (used <= sizeof(wire)) ++used;
            return;
        }
        const U32 end = used;
        used = 0;
        if (!end || end > sizeof(wire)) return;
        U32 n = 0;
        for (U32 pos = 0; pos < end;) {
            U32 block = wire[pos++];
            if (block - 1 > end - pos) return;
            for (U32 j = 1; j < block; ++j) wire[n++] = wire[pos++];
            if (block != 255 && pos < end) wire[n++] = 0;
        }
        if (n < 5 || n != U32(wire[3]) + 5) return;
        uint8_t check = 0;
        for (U32 i = 0; i < n - 1; ++i) check = crc(check, wire[i]);
        if (check != wire[n - 1]) return;
        if (wire[0] == 0x31 && wire[2] == 5 && wire[3]) {
            if (wire[4] == 0xbb) out.mode = bootloader;
            if (wire[4] == 0xaa) out.mode = application;
        }
        if (wire[0] == 0x38 && wire[2] == 10) out.status = metadata(out, wire + 4, wire[3]) ? received : malformed;
    }
};
void nordic(Reading& out) {
    constexpr U32 u = ble + uart;
    if (!stock<0x11a049aau, U32>(u, 1u, 1000000u, 1u, "BLE")) {
        out.status = port_error;
        return;
    }
    Decoder d;
    d.used = 0;
    const U32 start = clock::ms();
    for (U32 pass = 0; pass < 100000 && clock::ms() - start < wait_ms; ++pass) {
        const uint8_t* data = nullptr;
        U32 count = 0;
        stock<0x11a04b88u, void>(u, &data, &count);
        const U32 base = word(u + 0x24), a = XYF_ADDR(U32, data);
        if (count > 0x1000 || (count && (a < base || a - base > 0x1000 - count))) {
            out.status = port_error;
            break;
        }
        if (!pass) {
            request(ble);
            continue;
        } // discard stale DMA bytes
        for (U32 i = 0; i < count && out.status == waiting; ++i) d.feed(data[i], out);
        if (out.status != waiting) break;
    }
    if (out.status == waiting) out.status = timeout;
    // Close spins while a TX is active. No other code transmits on this port.
    const U32 end = clock::ms();
    for (U32 i = 0; i < 100000 && !idle(u) && clock::ms() - end < 50; ++i) {}
    if (idle(u)) stock<0x11a04c80u, void>(u);
    if (byte(u + 12) || !idle(u)) out.status = close_error;
}
}
void observe(U32 type, Bytes payload, U32 length) {
    Reading& r = report.psoc;
    if (r.status != waiting || clock::ms() - asked >= wait_ms) return;
    if (type == 5) r.mode = application;
    if (type == 10) r.status = metadata(r, payload, length) ? received : malformed;
}
const Report& inventory(bool start) {
    if (report.psoc.status == waiting && clock::ms() - asked >= wait_ms) report.psoc.status = timeout;
    if (!start || report.psoc.status == waiting) return report;
    report = Report{};
    report.pending = word(0x11b0128cu) == 0xab0d;
    if (spans::mismatch(uart_spans) || byte(0x8807cac4u) != 1) {
        report.ble.status = report.psoc.status = identity;
        return report;
    }
    report.ble.status = ready(ble);
    if (report.ble.status == waiting) nordic(report.ble);
    report.psoc.status = ready(psoc);
    if (report.psoc.status == waiting) {
        asked = clock::ms();
        request(psoc);
    }
    return report;
}
}}
