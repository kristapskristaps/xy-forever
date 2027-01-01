// A cut discards the whole Session, all RAM flags and the chip's volatile state. Fork from
// each persistent snapshot of one uninterrupted run instead of replaying a quadratic prefix.
#include "ble_model.hpp"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>

using namespace xyf_sim::bluetooth;

namespace {
struct Rig : Model {
    const Bytes& image;
    const hash::Digest& pin;
    Rig(Media& m, const Bytes& bytes, const hash::Digest& digest, Chip* kept = nullptr)
        : Model(m, kept), image(bytes), pin(digest) {}
    Result boot(Task task = Task::startup) {
        Bytes scratch(image_bytes, 0);
        if (task == Task::update) scratch = image;
        Result result = run(*this, task, scratch.data(), U32(scratch.size()), pin, 0);
        assert(!unsafe);
        return result;
    }
    // Only the Blackfin restarted: an open session ends nowhere but at a power cycle, and waiting for that costs nothing.
    void kept_running(Chip kept) {
        const Bytes journal = media.journal, flash = media.flash;
        const bool session = kept.session;
        Rig after(media, image, pin, &kept);
        const Result result = after.boot();
        if (!session) {
            assert(result == Result::verified);
            return after.confirmed();
        }
        assert(result == Result::power_cycle && !after.changes && !after.writes && after.flag == pending);
        assert(media.journal == journal && media.flash == flash);
    }
    void confirmed() {
        assert(chip.application && updated() && flag == 0 && media.journal.size() == sizeof(Record));
        assert(!std::memcmp(media.flash.data() + 16, image.data(), image_bytes));
        Rig next(media, image, pin);
        assert(next.boot() == Result::idle && !next.commands && !next.writes);
    }
};

struct Sweep : Rig {
    bool full;
    unsigned cuts = 0, restarts = 0;
    std::map<std::string, unsigned> coverage;
    Sweep(Media& m, const Bytes& bytes, const hash::Digest& digest, bool all) : Rig(m, bytes, digest), full(all) {}
    void point(const char* name, U32 number) override {
        ++coverage[name];
        if (!full && number > 4 && number != 494 && number != 988 && number != 16) return;
        ++cuts;
        Media saved = media;
        Rig after(saved, image, pin);
        Result result = after.boot();
        if (media.journal.empty()) {
            assert(result == Result::idle && after.valid() && !after.updated() && !after.commands && !prepares);
        } else if (media.journal.size() == sizeof(Record)) {
            assert(result == Result::idle && chip.application && after.updated() && !after.commands);
        } else {
            if (result != Result::verified) std::fprintf(stderr, "cut %s %u: %s\n", name, number, message(result));
            assert(result == Result::verified && after.screen == "Finishing Bluetooth update...");
            // After a confirmed finish, a reset must never erase the application again.
            assert(after.prepares == (media.journal[5] == 1 ? 1u : 0u));
            after.confirmed();
            // The moments the chip waits for the Blackfin, not inside one of its own steps.
            for (const char* rest : {"read", "save", "sync", "publish", "marker", "ack", "reply", "loader_greeting"})
                if (!std::strcmp(name, rest)) {
                    Media same = media;
                    Rig(same, image, pin).kept_running(chip);
                    ++restarts;
                }
        }
    }
};

void sweep(const Bytes& image, const hash::Digest& pin, bool all) {
    Media media;
    Sweep transfer(media, image, pin, all);
    assert(transfer.boot(Task::update) == Result::verified);
    transfer.confirmed();
    for (const char* stage : {"chunk", "accepted", "ack"}) assert(transfer.coverage[stage] == 988);
    for (const char* stage : {"erased", "half", "programmed"}) assert(transfer.coverage[stage] == 60);
    for (const char* stage : {"save", "sync", "publish"}) assert(transfer.coverage[stage] == 3);
    assert(transfer.coverage["record"] == 4);
    for (const char* stage :
         {"marker", "session", "prepare", "invalid", "header", "finish", "exit", "jump", "app_greeting", "clear"})
        assert(transfer.coverage[stage] == 1);
    assert(transfer.restarts > 20);
    std::printf("%u cut and %u restart snapshots checked (%s), source events:\n", transfer.cuts, transfer.restarts,
                all ? "full" : "sample");
    for (auto& pair : transfer.coverage) std::printf("  %s %u\n", pair.first.c_str(), pair.second);
}

void faults(const Bytes& image, const hash::Digest& pin) {
    Media baseline;
    for (bool running : {false, true}) {
        Media media;
        Rig probe(media, image, pin);
        probe.chip.application = running;
        assert(probe.boot(Task::probe) == Result::probed && probe.chip.application && probe.exits == 2);
        assert(!probe.prepares && !probe.writes && media.flash == baseline.flash && media.journal.empty());
        Rig start(media, image, pin);
        start.chip.application = running;
        start.fault = Fault::busy;
        start.millis = 0xfffffffeu;
        assert(start.boot(Task::update) == Result::verified && start.chunks == 988);
        start.confirmed();
    }
    // A greeting still on its way when the session opens comes before the first erase, and stops nothing.
    Media late;
    Rig crossed(late, image, pin);
    crossed.fault = Fault::session_greeting;
    assert(crossed.boot(Task::update) == Result::verified && crossed.prepares == 1);
    crossed.confirmed();
    for (Fault f :
         {Fault::silence, Fault::bad_crc, Fault::stale_route, Fault::foreign, Fault::wrong_loader, Fault::late_greeting,
          Fault::lost_prepare, Fault::lost_chunk, Fault::lost_finish, Fault::refuse, Fault::forever_busy, Fault::stuck,
          Fault::wrong_runtime, Fault::no_runtime, Fault::bad_readback, Fault::marker_failed, Fault::low_at_prepare}) {
        Media media;
        Rig bad(media, image, pin);
        bad.fault = f;
        assert(bad.boot(Task::update) != Result::verified);
        if (f != Fault::no_runtime && f != Fault::wrong_runtime && f != Fault::stuck) assert(!bad.exits);
        if (f == Fault::lost_finish) assert(bad.finishes == 1 && bad.updated());
        if (f == Fault::lost_chunk || f == Fault::late_greeting) assert(bad.chunks == 494 && !bad.valid());
        if (f == Fault::lost_prepare) assert(bad.prepares == 1 && !bad.chunks && !bad.valid());
        if (f == Fault::low_at_prepare || f == Fault::bad_readback || f == Fault::marker_failed) assert(!bad.prepares);
        if (media.journal.empty()) {
            assert(!bad.prepares && media.flash == baseline.flash);
            continue;
        }
        assert(media.journal.size() == sizeof(Record) + image_bytes);
        Media same = media;
        Rig(same, image, pin).kept_running(bad.chip);
        Rig retry(media, image, pin);
        assert(retry.boot() == Result::verified);
        retry.confirmed();
    }
    Media media;
    Rig empty(media, image, pin);
    empty.power = false;
    assert(empty.boot(Task::update) == Result::battery && !empty.commands && !empty.writes);
    empty.flag = pending;
    assert(empty.boot(Task::update) == Result::conflict && !empty.commands);
    Bytes wrong = image;
    wrong.back() ^= 1;
    Rig reject(media, wrong, pin);
    assert(reject.boot(Task::update) == Result::corrupt && !reject.commands && !reject.writes);
    Rig interrupted(media, image, pin);
    interrupted.fault = Fault::lost_chunk;
    assert(interrupted.boot(Task::update) == Result::transfer);
    for (U32 i = 0; i <= sizeof(Record); ++i) {
        Media damaged = media;
        damaged.journal[i] ^= 1;
        Rig fail(damaged, image, pin);
        assert(fail.boot() == Result::corrupt && !fail.commands && !fail.writes);
    }
    Rig refuse(media, image, pin);
    assert(refuse.boot(Task::probe) == Result::conflict && !refuse.commands);
    assert(refuse.boot(Task::update) == Result::conflict && !refuse.commands);
    Rig no_power(media, image, pin);
    no_power.power = false;
    assert(no_power.boot() == Result::battery && !no_power.commands && !no_power.writes);
    // An answer that is none, or another chip's, costs no try either.
    for (Fault f : {Fault::silence, Fault::bad_crc, Fault::foreign, Fault::wrong_loader}) {
        Rig deaf(media, image, pin);
        deaf.fault = f;
        const bool answers = f == Fault::foreign || f == Fault::wrong_loader;
        assert(deaf.boot() == (answers ? Result::peer : Result::power_cycle) && !deaf.changes && !deaf.writes);
    }
    for (U32 n = 2; n <= attempts; ++n) {
        Rig retry(media, image, pin);
        retry.fault = Fault::lost_chunk;
        assert(retry.boot() == Result::transfer && !retry.exits && retry.flag == pending);
        assert(media.journal[6] == n);
    }
    for (int i = 0; i < 5; ++i) {
        Rig stopped(media, image, pin);
        assert(stopped.boot() == Result::exhausted && !stopped.changes && !stopped.writes && stopped.flag == pending);
    }
}

// The journal and chip after this many tries, the last one ended by fault f.
Media tries(const Bytes& image, const hash::Digest& pin, U32 count, Fault f) {
    Media media;
    for (U32 n = 1; n <= count; ++n) {
        Rig turn(media, image, pin);
        turn.fault = n == count ? f : Fault::lost_chunk;
        assert(turn.boot(n == 1 ? Task::update : Task::startup) != Result::verified);
        assert(media.journal[6] == n);
    }
    return media;
}

// The limit counts the tries that erase, never what only asks the chip or starts its application.
void limit(const Bytes& image, const hash::Digest& pin) {
    Media installed = tries(image, pin, attempts, Fault::no_runtime);
    assert(installed.journal[5] == 2);
    const Bytes saved = installed.journal;
    for (int i = 0; i < 5; ++i) {
        Rig quiet(installed, image, pin);
        quiet.fault = Fault::no_runtime;
        assert(quiet.boot() == Result::unconfirmed && quiet.exits == 1 && !quiet.prepares && !quiet.writes);
        assert(installed.journal == saved);
    }
    Rig greets(installed, image, pin);
    assert(greets.boot() == Result::verified && greets.exits == 1 && !greets.prepares);
    greets.confirmed();

    // The chip answers, running 1.0.2: done, whatever the journal had seen of it.
    Media finished = tries(image, pin, attempts, Fault::lost_finish);
    assert(finished.journal[5] == 1);
    Chip runs = {};
    runs.application = true;
    Rig running(finished, image, pin, &runs);
    assert(running.boot() == Result::verified && !running.changes);
    running.confirmed();

    // Its loader holds 1.0.2, so the last try reached its finish: only the start is left. The record is torn until then.
    struct Ends : Rig {
        U32 at;
        bool ended = false;
        Media left;
        Ends(Media& m, const Bytes& bytes, const hash::Digest& digest, U32 n) : Rig(m, bytes, digest), at(n) {}
        void point(const char* name, U32 number) override {
            if (ended || std::strcmp(name, "record") || number != at) return;
            ended = true;
            left = media;
        }
    };
    for (U32 bytes : {4u, 8u, 12u, 16u}) {
        Media media = tries(image, pin, attempts - 1, Fault::lost_chunk);
        Ends last(media, image, pin, bytes);
        assert(last.boot() == Result::verified && last.ended && last.left.journal[5] == 1 && last.left.journal[6] == 3);
        Rig next(last.left, image, pin);
        const Result result = next.boot();
        assert(!next.prepares);
        if (bytes < 12) {
            assert(result == Result::exhausted && !next.changes && !next.writes);
            continue;
        }
        assert(result == Result::verified && next.exits == 1);
        next.confirmed();
    }
    Media held = tries(image, pin, attempts, Fault::lost_finish);
    Chip open = {};
    open.session = true;
    Rig waits(held, image, pin, &open);
    assert(waits.boot() == Result::power_cycle && !waits.changes && !waits.writes);
    Rig starts(held, image, pin);
    starts.fault = Fault::no_runtime;
    assert(starts.boot() == Result::unconfirmed && !starts.prepares && held.journal[5] == 2 && held.journal[6] == 3);
    Rig again(held, image, pin);
    assert(again.boot() == Result::verified && !again.prepares);
    again.confirmed();
    for (Fault f : {Fault::silence, Fault::bad_crc, Fault::foreign, Fault::wrong_loader}) {
        Media unknown = tries(image, pin, attempts, Fault::lost_chunk);
        Rig stopped(unknown, image, pin);
        stopped.fault = f;
        assert(stopped.boot() == Result::exhausted && !stopped.changes && !stopped.writes);
    }
}

void wire() {
    const Byte greeting[] = {2, 49, 5, 5, 1, 187, 103, 0}; // independent frame vector
    Wire w;
    Frame f = {};
    f.type = 5;
    f.route = 0x31;
    f.size = 1;
    f.data[0] = 0xbb;
    assert(encode(f, w) && w.size == sizeof(greeting) && !std::memcmp(w.data, greeting, w.size));
    for (U32 i = 0; i < w.size; ++i) {
        w.data[i] ^= 1;
        Frame r;
        assert(!decode(w, r));
        w.data[i] ^= 1;
    }
    for (U32 len = 0; len <= 249; ++len) {
        f.size = Byte(len);
        for (U32 i = 0; i < len; ++i) f.data[i] = Byte(i % 3 == 0 ? 0 : i);
        Frame r;
        assert(encode(f, w) && decode(w, r) && r.size == len && !std::memcmp(r.data, f.data, len));
    }
    assert(crc16(reinterpret_cast<const Byte*>("123456789"), 9) == 0x31c3);
}
}
int main(int argc, char** argv) {
    bool all = argc > 1 && std::string(argv[1]) == "--all";
    Bytes image = sample();
    bool real = argc > 2;
    if (real) {
        std::ifstream file(argv[2], std::ios::binary);
        file.read(reinterpret_cast<char*>(image.data()), image.size());
        if (!file || file.peek() != EOF || !approved(image.data(), official_102)) return 2;
    }
    const auto& pin = real ? official_102 : fixture;
    assert(approved(image.data(), pin));
    assert(crc16(image.data(), image_bytes) == (real ? 0x3b4c : 0x9017));
    wire();
    faults(image, pin);
    limit(image, pin);
    sweep(image, pin, all);
    std::puts("Bluetooth model passed");
}
