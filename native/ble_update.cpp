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
    case Result::media: return "Bluetooth storage failed. Press button 4 to repair.";
    case Result::corrupt: return "Bluetooth data is damaged. Press button 4 to repair.";
    case Result::exhausted: return "Bluetooth repair failed. Press button 4 to try again.";
    case Result::battery: return "Charge it, then press button 4 to repair Bluetooth.";
    case Result::peer: return "Bluetooth chip did not identify itself";
    case Result::transfer: return "Bluetooth write interrupted";
    case Result::unconfirmed: return "Bluetooth application not confirmed";
    case Result::conflict: return "Bluetooth update not possible";
    case Result::power_cycle: return "Bluetooth: turn the OP-XY off and on";
    case Result::broken: return "Bluetooth doesn't work. Press button 4 to repair.";
    }
    return "Bluetooth error";
}
bool repairable(Result r) {
    return r == Result::media || r == Result::corrupt || r == Result::exhausted || r == Result::battery ||
           r == Result::broken;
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

// What was being done. failed: the loader held the whole application, and it did not start.
enum Phase : Byte { writing = 1, failed = 2, complete = 3 };
struct Job {
    Phase phase;
    U32 spent, product;
};
// Bytes 0..31 are canonical. Bind the checksum to the externally pinned SHA-256 too.
// Reconstructing the record excludes other versions, future fields and inconsistent flags.
bool record(const Job& job, const hash::Digest& pin, Record& r) {
    if (job.spent < 1 || job.spent > attempts || (job.phase != writing && job.phase != failed && job.phase != complete))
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

// The job as it is stored. Its record alone makes it unfinished: what follows may be damaged. damaged: the record is,
// and something follows it. A receipt never has anything after it, so that was an unfinished update. alone: a damaged
// record with nothing after it, which could have been either.
enum class Stored { none, unreadable, alone, damaged, unfinished, done };
Stored recall(Platform& io, const hash::Digest& pin, Byte* image, Job& job) {
    Record r, canonical;
    U32 size = 0;
    const Load load = io.load(r, image, size);
    if (load != Load::present) return load == Load::missing ? Stored::none : Stored::unreadable;
    job.phase = Phase(r.bytes[5]);
    job.spent = r.bytes[6];
    if (!record(job, pin, canonical) || !same(canonical.bytes, r.bytes, sizeof(r.bytes)))
        return size ? Stored::damaged : Stored::alone;
    if (job.phase != complete) return Stored::unfinished;
    return size ? Stored::damaged : Stored::done;
}

// none: the loader says that it holds no application. ones: its record is there, with the versions erased, which is no
// application either. unknown: a newer one, or a record that a power cut tore.
enum class Version { unknown, original, target, none, ones };
bool absent(Version v) { return v == Version::none || v == Version::ones; }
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

// A start's end. waiting: the exit that starts the application wasn't sent.
enum class Start { waiting, failed, running };

constexpr U32 answer_ms = 1000; // a full queue of old frames comes before the answer
constexpr U32 greeting_ms = 2500;

struct Session {
    Platform& io;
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
    // A session that a Blackfin restart left open: one more session command restarts the loader, whatever the flash
    // holds. It never turns the chip off, as exit can.
    bool leave() { return inside() && command(0xee) && greet(0xbb); }
    // From either mode to the loader outside a session: only there it greets. Only it knows what the flash holds.
    bool loader(Identity& peer) {
        const bool application = !peer.loader;
        if (application) {
            Frame f;
            f.type = 13;
            f.size = 1;
            f.data[0] = 0xee;
            if (!ack(f, answer_ms)) return false;
        }
        return (greet(0xbb) || leave()) && (!application || (info(peer) && peer.loader));
    }
    bool holds(Version expected) {
        Identity peer = {};
        return info(peer) && peer.loader && peer.version == expected;
    }
    // A greeting sent before the session opened is read here, not by prepare, which erases.
    bool open() { return command(0xee) && inside(); }
    bool program(U32 product, const Byte* image) {
        Frame f = {};
        f.type = 13;
        f.data[0] = 2;
        f.size = 14;
        target_version(f.data + 1);
        f.data[9] = 0xb0; // application, never a bootloader slot
        be32(f.data + 10, product);
        if (io.marker() != pending || !io.powered()) return false;
        transfer = true;
        if (!ack(f, 5000, true)) return false;
        // A type that arrived as 0xb1 erases the spare loader's record instead, and the application's stays.
        if (!holds(Version::none)) return false;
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
    // unconditionally. Each follows the loader's own answer that it holds that version.
    Start launch(Version expected, bool in_session) {
        if (in_session && (!inside() || !holds(expected) || !command(0x18))) return Start::waiting;
        transfer = false;
        if (in_session && !greet(0xbb)) return Start::waiting;
        if (!holds(expected) || !command(0x18)) return Start::waiting;
        Identity peer = {};
        const bool runs = greet(0xaa) && info(peer) && !peer.loader && peer.version == expected;
        return runs ? Start::running : Start::failed;
    }
};
// Every completion, and every start of the new application, goes through here.
Result finish(Platform& io, Session& link, Job& job, const hash::Digest& pin, Byte* image, bool in_session) {
    const Start start = link.launch(Version::target, in_session);
    if (start == Start::waiting) return Result::unconfirmed;
    job.phase = start == Start::running ? complete : failed; // failed: the next start writes again
    if (!save(io, job, pin, image)) return Result::media;
    if (start == Start::failed) return Result::unconfirmed;
    io.mark(0);
    return io.marker() == 0 ? Result::verified : Result::conflict;
}
}

Result run(Platform& io, Task task, Byte* image, U32 size, const hash::Digest& pin, U32 revision) {
    if (!image || revision > 999 || io.marker() != 0) return Result::conflict;
    if (task == Task::update && (size != image_bytes || !approved(image, pin))) return Result::corrupt;
    const U32 product = 0x84000u | revision;
    Job job = {writing, 0, product};
    const Stored stored = recall(io, pin, task == Task::startup ? image : nullptr, job);
    const bool unfinished = stored == Stored::unfinished;
    if (task == Task::probe && stored != Stored::none && stored != Stored::done) return Result::conflict;
    if (unfinished) {
        io.mark(pending);
        if (io.marker() != pending) return Result::conflict;
        io.show("Finishing Bluetooth update: keep the OP-XY on");
    }
    const bool asks = task == Task::startup && !unfinished; // a query changes nothing and needs no power
    if (!asks && !io.powered()) return Result::battery;

    Session link = {io, 0, false, false};
    Identity peer = {};
    const bool known = link.info(peer);
    if (asks) {
        if (known && peer.loader && absent(peer.version)) return Result::broken;
        if (stored == Stored::unreadable) return Result::media;
        return stored == Stored::damaged || stored == Stored::alone ? Result::corrupt : Result::idle;
    }
    if (!known) return link.heard ? Result::peer : Result::power_cycle;
    // Only an unfinished update explains a version nobody knows. Without one it may be a newer application.
    const bool explained = unfinished || stored == Stored::damaged;
    if (!explained && peer.version == Version::unknown) return Result::conflict;
    if (!link.loader(peer)) return Result::power_cycle;
    if (!explained && peer.version == Version::unknown) return Result::conflict;
    if (task == Task::probe) {
        if (absent(peer.version)) return Result::peer;
        if (!link.open()) return Result::peer;
        return link.launch(peer.version, true) == Start::running ? Result::probed : Result::unconfirmed;
    }
    if (task == Task::update) job.spent = 0;
    else {
        // Prepare erases the version record before any page and only finish writes it: a loader that answers 1.0.2 holds
        // the whole application, and only its start is left. Once that has failed, it is written again.
        if (peer.version == Version::target && job.phase != failed) return finish(io, link, job, pin, image, false);
        if (job.spent == attempts) return Result::exhausted;
        if (!approved(image, pin)) return Result::corrupt;
    }
    // Reserve the whole try before the first command that changes the chip's flash: a reset from here on costs one.
    job.phase = writing;
    ++job.spent;
    if (!save(io, job, pin, image)) return Result::media;
    io.mark(pending);
    if (io.marker() != pending) return Result::conflict;
    if (!unfinished) io.show("Updating Bluetooth: keep the OP-XY on");
    if (!link.open()) return Result::peer;
    if (!link.program(product, image)) return Result::transfer;
    return finish(io, link, job, pin, image, true);
}
}}
