#include "ble_update.hpp"

namespace xyf_core { namespace ble {
// SHA-256 of the Bluetooth application in the official OP-XY 1.2.5 and 1.2.6 packages.
const hash::Digest official_102 = {{0x5a, 0x71, 0x3c, 0x93, 0xa5, 0xe5, 0xcc, 0xd1, 0xaf, 0x4c, 0xeb,
                                    0x5e, 0x21, 0xd8, 0xcf, 0xd2, 0xa1, 0xf3, 0x7c, 0xf6, 0xd9, 0xb1,
                                    0x97, 0xda, 0x96, 0xf7, 0x0f, 0x62, 0x23, 0x40, 0x52, 0xfe}};
bool approved(const Byte* image, const hash::Digest& pin) {
    hash::Sha256 sha;
    hash::Digest got;
    return image && sha.update(image, image_bytes) && sha.finish(got) && hash::equal(got, pin);
}
const char* message(Result r) {
    switch (r) {
    case Result::idle: return "No Bluetooth update";
    case Result::probed: return "Bluetooth mode check passed";
    case Result::verified: return "Bluetooth 1.0.2 is running";
    case Result::media: return "Bluetooth recovery storage failed";
    case Result::corrupt: return "Check Bluetooth recovery data";
    case Result::exhausted: return "Bluetooth recovery stopped after three tries";
    case Result::battery: return "Charge before Bluetooth recovery";
    case Result::peer: return "Bluetooth chip did not identify itself";
    case Result::transfer: return "Bluetooth write interrupted";
    case Result::unconfirmed: return "Bluetooth application not confirmed";
    case Result::conflict: return "Bluetooth update already pending";
    case Result::power_cycle: return "Bluetooth: turn the OP-XY off and on";
    }
    return "Bluetooth error";
}
namespace {
void be32(Byte* p, U32 v) {
    for (U32 i = 0; i < 4; ++i) p[i] = Byte(v >> (24 - i * 8));
}
void target_version(Byte* p) {
    be32(p, 0x00010000);
    be32(p + 4, 0x00020000); // four big-endian u16s: 1.0.2+0
}
bool same(const Byte* a, const Byte* b, U32 n) {
    for (U32 i = 0; i < n; ++i)
        if (a[i] != b[i]) return false;
    return true;
}

enum Phase : Byte { writing = 1, installed = 2, complete = 3 };
struct Job {
    Phase phase;
    U32 spent, product;
};
// Bytes 0..31 are canonical. Bind the checksum to the externally pinned SHA-256 too.
// Reconstructing the record excludes other versions, future fields and inconsistent flags.
bool record(const Job& job, const hash::Digest& pin, Record& r) {
    if (job.spent < 1 || job.spent > attempts ||
        (job.phase != writing && job.phase != installed && job.phase != complete))
        return false;
    Byte* p = r.bytes;
    p[0] = 'X';
    p[1] = 'B';
    p[2] = 'L';
    p[3] = 'E';
    p[4] = 1;
    p[5] = job.phase;
    p[6] = Byte(job.spent);
    p[7] = 0xb0;
    be32(p + 8, job.product);
    be32(p + 12, image_bytes);
    target_version(p + 16);
    p[24] = hash::equal(pin, official_102) ? 1 : 0;
    for (U32 i = 25; i < 32; ++i) p[i] = 0;
    hash::Sha256 sha;
    hash::Digest digest;
    if (!sha.update(p, 32) || !sha.update(pin.bytes, 32) || !sha.finish(digest)) return false;
    for (U32 i = 0; i < 32; ++i) p[32 + i] = digest.bytes[i];
    return true;
}
bool save(Platform& io, const Job& job, const hash::Digest& pin, Byte* image) {
    Record r, check;
    U32 got = 0;
    const U32 size = job.phase == complete ? 0 : image_bytes;
    return record(job, pin, r) && io.replace(r, image, size) && io.load(check, image, got) == Load::present &&
           got == size && same(r.bytes, check.bytes, sizeof(r.bytes)) && (!size || approved(image, pin));
}

enum class Version { unknown, original, target, empty, torn };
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
    if (equals(p, n, "0.0.0+0")) return Version::empty;
    if (equals(p, n, "65535.65535.65535+65535") || equals(p, n, "1.0.65535+65535")) return Version::torn;
    return Version::unknown;
}
// Reject ambiguous identity, even on retries. An erased/torn record is meaningful only
// in the loader and only during recovery of an already authorized write.
bool metadata(const Frame& f, Identity& out) {
    U32 seen = 0, n = f.size;
    if (n && !f.data[n - 1]) --n;
    for (U32 i = 0; i < n; ++i)
        if (f.data[i] < 32 || f.data[i] > 126) return false;
    for (U32 at = 0; at < n;) {
        const U32 key = at;
        while (at < n && f.data[at] != ':' && f.data[at] != ';') ++at;
        if (at == n || key == at || f.data[at] != ':') return false;
        const U32 k = at - key, begin = ++at;
        while (at < n && f.data[at] != ';') ++at;
        const Byte *name = f.data + key, *v = f.data + begin;
        const U32 len = at - begin;
        U32 bit = 0;
        if (equals(name, k, "mode")) {
            bit = 1;
            out.loader = equals(v, len, "bootloader");
            if (!out.loader && !equals(v, len, "normal")) return false;
        } else if (equals(name, k, "product")) {
            bit = 2;
            if (!equals(v, len, "OP-XY")) return false;
        } else if (equals(name, k, "sw_version")) {
            bit = 4;
            out.version = version(v, len);
        } else if (equals(name, k, "bl_version")) {
            bit = 8;
            if (!equals(v, len, "1000.0.10+0")) return false;
        }
        if (seen & bit) return false;
        seen |= bit;
        ++at;
    }
    return (seen & 7) == 7 && (!out.loader || (seen & 8)) && out.version != Version::unknown &&
           (out.loader || out.version == Version::original || out.version == Version::target);
}

struct Session {
    Platform& io;
    Byte seq;
    bool heard; // the last query had an answer, whatever it said
    bool send(Frame& f, bool reply) {
        Wire wire;
        f.route = reply ? Byte(0x83 + ((seq & 3) << 4)) : 0x13;
        f.sequence = seq++;
        return encode(f, wire) && io.send(wire);
    }
    bool greet(Byte flag, U32 timeout) {
        Wire wire;
        Frame f;
        const U32 start = io.now_ms();
        for (U32 i = 0; i < 32; ++i) {
            const U32 elapsed = io.now_ms() - start;
            if (elapsed >= timeout || !io.receive(wire, timeout - elapsed) || io.now_ms() - start >= timeout ||
                !decode(wire, f))
                return false;
            if (f.route == 0x32 && f.type == 3) continue; // startup log
            return f.route == 0x31 && f.type == 5 && f.size && f.data[0] == flag;
        }
        return false;
    }
    bool exchange(Frame& f, Frame& reply, U32 timeout, bool allow_busy = false) {
        if (!send(f, true)) return false;
        const U32 start = io.now_ms();
        for (U32 i = 0; i < 32; ++i) {
            Wire wire;
            const U32 elapsed = io.now_ms() - start;
            if (elapsed >= timeout || !io.receive(wire, timeout - elapsed) || io.now_ms() - start >= timeout ||
                !decode(wire, reply))
                return false;
            // The loader logs at startup and greets even while we are asking for metadata.
            // Never answer that traffic. A reboot during a write aborts the exchange.
            if (reply.type == 3 && reply.route == 0x32) continue;
            if (f.type == 9 && reply.route == 0x31 && reply.type == 5) continue;
            if (reply.route != Byte(0x30 + (f.route >> 4)) || reply.type != f.type + 1 || !reply.size) return false;
            if (!allow_busy || reply.data[0] != 0x92) return true;
        }
        return false;
    }
    bool info(Identity& peer) {
        Frame f, r;
        f.type = 9;
        f.size = 0;
        heard = exchange(f, r, 100);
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
    bool enter(const Identity& peer) {
        if (!peer.loader) {
            Frame f;
            f.type = 13;
            f.size = 1;
            f.data[0] = 0xee;
            if (!ack(f, 100)) return false;
        }
        if (!greet(0xbb, 2500)) return false;
        Identity current = {};
        if (!info(current) || !current.loader || current.version != peer.version) return false;
        // The chip answers this one only after the command above: a greeting sent before the session opened is read here,
        // not by prepare, which erases.
        return command(0xee) && info(current) && current.loader && current.version == peer.version;
    }
    bool program(U32 product, const Byte* image) {
        Frame f = {};
        f.type = 13;
        f.data[0] = 2;
        f.size = 14;
        target_version(f.data + 1);
        f.data[9] = 0xb0; // application, never a bootloader slot
        be32(f.data + 10, product);
        if (io.marker() != pending || !io.powered() || !ack(f, 5000, true)) return false;
        const U32 check = crc16(image, image_bytes);
        f.data[0] = 3;
        f.size = 65;
        be32(f.data + 1, 0xbeefcafe);
        f.data[5] = 3;
        be32(f.data + 6, image_bytes);
        f.data[10] = Byte(check >> 8);
        f.data[11] = Byte(check);
        target_version(f.data + 12);
        be32(f.data + 20, 0x1f000);
        be32(f.data + 24, product);
        if (!ack(f, 1000)) return false;
        for (U32 at = 0; at < image_bytes; at += chunk_bytes) {
            const U32 n = image_bytes - at < chunk_bytes ? image_bytes - at : chunk_bytes;
            for (U32 j = 0; j < n; ++j) f.data[j + 1] = image[at + j];
            f.size = Byte(n + 1);
            if (io.marker() != pending || !ack(f, 1000)) return false;
            io.progress(at + n);
        }
        f.size = 1;
        f.data[0] = 5;
        return io.marker() == pending && ack(f, 5000, true);
    }
    // Within a session exit resets to the loader. Outside it, exit jumps into the app
    // unconditionally. Neither path may run after an ambiguous prepare or finish.
    bool launch(Version expected, bool in_session) {
        if (in_session && !command(0x18)) return false;
        if (!greet(0xbb, 2500)) return false;
        Identity peer = {};
        if (!info(peer) || !peer.loader || peer.version != expected) return false;
        if (!command(0x18) || !greet(0xaa, 2500)) return false;
        return info(peer) && !peer.loader && peer.version == expected;
    }
};
}

Result run(Platform& io, Task task, Byte* image, U32 size, const hash::Digest& pin, U32 revision) {
    if (!image || revision > 999 || io.marker() != 0) return Result::conflict;
    const U32 product = 0x84000u | revision;
    Job job = {writing, 0, product};
    Record stored, canonical;
    U32 bytes = 0;
    const Load load = io.load(stored, image, bytes);
    if (load == Load::failed) return Result::media;
    if (load == Load::present) {
        job.phase = Phase(stored.bytes[5]);
        job.spent = stored.bytes[6];
        if (!record(job, pin, canonical) || !same(canonical.bytes, stored.bytes, sizeof(stored.bytes)) ||
            bytes != (job.phase == complete ? 0 : image_bytes))
            return Result::corrupt;
    }
    const bool resume = load == Load::present && job.phase != complete;
    if (!resume && task == Task::startup) return Result::idle;
    if (resume && task != Task::startup) return Result::conflict;
    if (task == Task::update || resume) {
        if ((!resume && size != image_bytes) || !approved(image, pin)) return Result::corrupt;
    }
    if (resume) {
        io.mark(pending);
        if (io.marker() != pending) return Result::conflict;
        io.show("Finishing Bluetooth update...");
    }
    if (!io.powered()) return Result::battery;
    Session link = {io, 0, false};
    Identity peer = {};
    // Queries change nothing, so nothing is spent yet. A chip left in an update session by a Blackfin restart sends no
    // greetings, and only a power cycle ends the session.
    const bool known = link.info(peer);
    const bool running = known && !peer.loader && peer.version == Version::target;
    const bool spent = job.phase == writing && job.spent == attempts;
    // Prepare erases the version record before any page and only finish writes it: a loader that answers 1.0.2 holds the
    // whole application, and only its start is left.
    const bool holds = known && peer.loader && peer.version == Version::target;
    // The limit counts tries that erase. Past it only an answer that needs no erase goes on.
    if (spent && !running && !holds) return Result::exhausted;
    if (!known) return link.heard ? Result::peer : Result::power_cycle;
    if (peer.loader && !link.greet(0xbb, 2500)) return Result::power_cycle;
    if (task == Task::probe) {
        if (peer.version != Version::original && peer.version != Version::target) return Result::peer;
        if (!link.enter(peer)) return Result::peer;
        return link.launch(peer.version, true) ? Result::probed : Result::unconfirmed;
    }
    if (!resume) {
        if (peer.version != Version::original || load == Load::present) return Result::conflict;
    }
    if (spent && holds) {
        job.phase = installed;
        if (!save(io, job, pin, image)) return Result::media;
    }
    if (job.phase == writing && !running) {
        // Reserve the whole attempt before the first command that changes the chip: a reset from here on costs a try.
        ++job.spent;
        if (!save(io, job, pin, image)) return Result::media;
    }
    if (!resume) {
        io.mark(pending);
        if (io.marker() != pending) return Result::conflict;
        io.show("Updating Bluetooth...");
    }
    bool session = false;
    if (job.phase == writing && !running) {
        if (!link.enter(peer)) return Result::peer;
        if (!link.program(product, image)) return Result::transfer;
        Identity check = {};
        if (!link.info(check) || !check.loader || check.version != Version::target) return Result::unconfirmed;
        job.phase = installed;
        if (!save(io, job, pin, image)) return Result::media;
        session = true;
    }
    if (!running && !link.launch(Version::target, session)) return Result::unconfirmed;
    job.phase = complete;
    if (!save(io, job, pin, image)) return Result::media;
    io.mark(0);
    return io.marker() == 0 ? Result::verified : Result::conflict;
}
}}
