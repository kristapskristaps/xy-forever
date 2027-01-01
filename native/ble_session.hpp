#ifndef XYF_BLE_SESSION_HPP
#define XYF_BLE_SESSION_HPP
#include "ble_update.hpp"

// Shared with the isolated mode check. This header contains no image transfer or application-start sequence.
// Internal linkage keeps Blackfin calls direct.
namespace xyf_core { namespace ble { namespace {
// none: the loader says that it holds no application. ones: its record is there, with the versions erased, which is no
// application either. unknown: a newer one, or a record that a power cut tore.
enum class Version { unknown, original, target, none, ones };
static inline bool absent(Version v) { return v == Version::none || v == Version::ones; }
struct Identity {
    bool loader;
    Version version;
};
bool equals(const Byte* p, U32 n, const char* text) {
    for (U32 i = 0; i < n; ++i)
        if (!text[i] || p[i] != Byte(text[i])) return false;
    return !text[n];
}
Version version(const Byte* p, U32 n) {
    if (equals(p, n, "1.0.1+0")) return Version::original;
    if (equals(p, n, "1.0.2+0")) return Version::target;
    if (equals(p, n, "0.0.0+0")) return Version::none;
    if (equals(p, n, "65535.65535.65535+65535") || equals(p, n, "1.0.65535+65535")) return Version::ones;
    return Version::unknown;
}
// The value behind this key, which must come next: up to the next ';' or the end.
bool field(const Frame& f, U32& at, const char* key, const Byte*& value, U32& size) {
    for (; *key; ++key, ++at)
        if (at >= f.size || f.data[at] != Byte(*key)) return false;
    value = f.data + at;
    for (size = 0; at < f.size && f.data[at] != ';'; ++at) ++size;
    ++at;
    return true;
}
// Every official application and loader starts its answer with these keys, in this order. What the owner can set (the
// name) and what may be erased (the serial) comes after them, unescaped. So only the start counts: nothing behind it
// can add to these keys, change or hide them, and an answer that starts otherwise is refused.
bool metadata(const Frame& f, Identity& out) {
    const Byte* v;
    U32 n, at = 0;
    if (!field(f, at, "mode:", v, n)) return false;
    out.loader = equals(v, n, "bootloader");
    if (!out.loader && !equals(v, n, "normal")) return false;
    if (!field(f, at, "product:", v, n) || !equals(v, n, "OP-XY")) return false;
    if (!field(f, at, "sw_version:", v, n) || !n) return false;
    for (U32 i = 0; i < n; ++i)
        if ((v[i] < '0' || v[i] > '9') && v[i] != '.' && v[i] != '+') return false;
    out.version = version(v, n);
    return !out.loader || (field(f, at, "bl_version:", v, n) && equals(v, n, "1000.0.10+0"));
}

constexpr U32 answer_ms = 1000; // a full queue of old frames comes before the answer
constexpr U32 greeting_ms = 2500;

template<class Port> struct Serial {
    Port& io;
    Byte seq;
    bool heard; // the last query had an answer, whatever it said
    bool transfer; // from prepare on: a greeting means that the chip restarted
    bool send(Frame& f, bool reply) {
        Wire wire;
        f.route = reply ? Byte(0x83 + ((seq & 3) << 4)) : 0x13;
        f.sequence = seq++;
        return encode(f, wire) && io.send(wire);
    }
    // The next frame that decodes. Limited by time, never by count: up to 128 frames can be queued, the first damaged
    // when the chip's buffer wrapped.
    bool next(Frame& f, U32 start, U32 timeout) {
        for (;;) {
            Wire wire;
            const U32 elapsed = io.now_ms() - start;
            if (elapsed >= timeout || !io.receive(wire, timeout - elapsed)) return false;
            if (decode(wire, f)) return true;
        }
    }
    bool greet(Byte flag) {
        Frame f;
        const U32 start = io.now_ms();
        while (next(f, start, greeting_ms))
            if (f.route == 0x31 && f.type == 5 && f.size && f.data[0] == flag) return true;
        return false;
    }
    // Skips logs, greetings and answers to other requests. Never answers them.
    bool exchange(Frame& f, Frame& reply, U32 timeout, bool allow_busy = false) {
        if (!send(f, true)) return false;
        const U32 start = io.now_ms();
        while (next(reply, start, timeout)) {
            if (transfer && reply.route == 0x31 && reply.type == 5) return false;
            if (reply.route != Byte(0x30 + (f.route >> 4)) || reply.type != f.type + 1 || !reply.size) continue;
            if (!allow_busy || reply.data[0] != 0x92) return true;
        }
        return false;
    }
    bool info(Identity& peer) {
        Frame f, r;
        f.type = 9;
        f.size = 0;
        heard = exchange(f, r, answer_ms);
        return heard && metadata(r, peer);
    }
    bool ack(Frame& f, U32 timeout, bool busy = false) {
        Frame r;
        return exchange(f, r, timeout, busy) && r.size == 1 && r.data[0] == 0x54;
    }
    bool command(Byte op) {
        Frame f;
        f.type = 13;
        f.size = 1;
        f.data[0] = op;
        return send(f, false);
    }
    // The same answer to the version comes in and out of a session. This one comes only from an open one: outside it the
    // loader is silent, and while it leaves one it says 54 00.
    bool inside() {
        Frame f, r;
        f.type = 13;
        f.size = 1;
        f.data[0] = 0x10;
        return exchange(f, r, answer_ms) && r.size == 2 && r.data[0] == 0x54 && r.data[1] == 1;
    }
    bool holds(Version expected) {
        Identity peer = {};
        return info(peer) && peer.loader && peer.version == expected;
    }
    // A greeting sent before the session opened is read here, not by prepare, which erases.
    bool open() { return command(0xee) && inside(); }

    // The first hardware test is narrower than launching the application. Require the known loader on this
    // very start. One exit, inside the session only, then prove we are back in the same loader.
    Result probe() {
        if (io.marker()) return Result::conflict;
        if (!io.powered()) return Result::battery;
        if (!holds(Version::original) || !greet(0xbb)) return Result::peer;
        if (io.marker()) return Result::conflict;
        if (!io.powered()) return Result::battery;
        if (!open() || !holds(Version::original)) return Result::peer;
        if (!command(0x18) || !greet(0xbb) || !holds(Version::original)) return Result::unconfirmed;
        return Result::probed;
    }
};
}}}
#endif
