#include "ble_model.hpp"
#include <algorithm>
#include <cstring>

namespace xyf_sim { namespace bluetooth {
// Fixed SHA-256 of sample(), isolated from the official application pin.
const hash::Digest fixture = {{0x7c, 0x20, 0xd6, 0xfb, 0x03, 0x8f, 0xc9, 0x6a, 0xc9, 0xbc, 0x9e,
                               0x4b, 0x08, 0xa7, 0xee, 0x37, 0xe8, 0xd9, 0xdc, 0x5f, 0x98, 0x5e,
                               0xaa, 0x6a, 0x6a, 0xc6, 0x81, 0xda, 0x57, 0x8e, 0x01, 0x8e}};
Bytes sample() {
    Bytes result(image_bytes);
    for (U32 i = 0; i < image_bytes; ++i) result[i] = Byte(i * 37 + (i >> 8));
    return result;
}

namespace {
constexpr U32 record_size = 16, page_size = 4096;
const Byte magic[] = {0x19, 0xb6, 0x82, 0x5a};
U32 big(const Byte* p) { return (U32(p[0]) << 24) | (U32(p[1]) << 16) | (U32(p[2]) << 8) | p[3]; }
bool target(const Byte* p) { return big(p) == 0x10000 && big(p + 4) == 0x20000; }
}
Media::Media() : flash(record_size + 60 * page_size, 0xff) {
    std::copy(magic, magic + 4, flash.begin());
    std::fill(flash.begin() + 4, flash.begin() + 16, 0);
    flash[4] = flash[8] = 1;
}

bool Model::valid() const { return !std::memcmp(media.flash.data(), magic, 4); }
bool Model::updated() const { return valid() && media.flash[8] == 2; }

void Model::mark(U32 value) {
    if (fault != Fault::marker_failed) flag = value;
    point(value ? "marker" : "clear");
}
Load Model::load(Record& record, Byte* image, U32& size) {
    point("read");
    if (media.journal.empty()) return Load::missing;
    if (media.journal.size() != sizeof(record) && media.journal.size() != sizeof(record) + image_bytes)
        return Load::failed;
    size = U32(media.journal.size() - sizeof(record));
    std::memcpy(&record, media.journal.data(), sizeof(record));
    if (size) std::memcpy(image, media.journal.data() + sizeof(record), size);
    if (writes && fault == Fault::bad_readback) record.bytes[8] ^= 1;
    return Load::present;
}
bool Model::replace(const Record& record, const Byte* image, U32 size) {
    ++writes;
    point("save", writes);
    Bytes next(record.bytes, record.bytes + sizeof(record));
    next.insert(next.end(), image, image + size);
    point("sync", writes);
    media.journal.swap(next);
    point("publish", writes);
    return true;
}
void Model::info() {
    const char* v = !valid()              ? "0.0.0+0" :
                    media.flash[4] == 255 ? "65535.65535.65535+65535" :
                    media.flash[8] == 255 ? "1.0.65535+65535" :
                    updated()             ? "1.0.2+0" :
                                            "1.0.1+0";
    if (application && fault == Fault::wrong_runtime) v = "1.0.1+0";
    std::string value = application ? "mode:normal;" : "mode:bootloader;";
    value += fault == Fault::foreign ? "product:other;" : "product:OP-XY;";
    value += "sw_version:";
    value += v;
    if (!application)
        value +=
            fault == Fault::wrong_loader ? ";bl_version:900.0.1+0;boot_slot:0" : ";bl_version:1000.0.10+0;boot_slot:0";
    reply.size = Byte(value.size());
    std::memcpy(reply.data, value.data(), value.size());
}
bool Model::program_page(U32 number) {
    if (number >= 60 || !prepared || valid()) {
        unsafe = true;
        return false;
    }
    Byte* out = media.flash.data() + record_size + number * page_size;
    std::memset(out, 255, page_size);
    point("erased", number);
    std::memcpy(out, page, page_size / 2);
    point("half", number);
    std::memcpy(out + page_size / 2, page + page_size / 2, page_size / 2);
    point("programmed", number);
    std::memset(page, 255, sizeof(page));
    return true;
}
bool Model::request(const Frame& f) {
    const Byte* p = f.data;
    if (f.type == 9 && !f.size) {
        point("info");
        info();
        return true;
    }
    if (f.type != 13 || !f.size) {
        unsafe = true;
        return false;
    }
    reply.data[0] = 0x54;
    reply.size = 1;
    if (p[0] == 0xee && f.size == 1) {
        if (session || application != reply_ready) {
            unsafe = true;
            return false;
        }
        if (application) {
            application = false;
            point("enter");
        } else {
            session = true;
            point("session");
        }
        return true;
    }
    if (p[0] == 0x18 && f.size == 1) {
        if (!valid() || application || reply_ready) {
            unsafe = true;
            return false;
        }
        ++exits;
        application = !session && fault != Fault::stuck;
        session = false;
        point(application ? "jump" : "exit");
        return true;
    }
    if (!session || !reply_ready || marker() != pending || media.journal.empty()) {
        unsafe = true;
        return false;
    }
    if (fault == Fault::refuse) {
        reply.data[0] = 0x46;
        return true;
    }
    if (p[0] == 2 && f.size == 14 && p[9] == 0xb0 && target(p + 1) && (big(p + 10) >> 10) == 0x210) {
        product = big(p + 10);
        ++prepares;
        point("prepare");
        std::fill(media.flash.begin(), media.flash.begin() + record_size, 255);
        if (!persist_flash()) return false;
        prepared = true;
        std::memset(page, 255, sizeof(page));
        point("invalid");
        lost = fault == Fault::lost_prepare;
        busy = fault == Fault::busy || fault == Fault::forever_busy ? 2 : 0;
        return true;
    }
    if (prepared && p[0] == 3 && !header && f.size == 65 && big(p + 1) == 0xbeefcafe && p[5] == 3 &&
        big(p + 6) == image_bytes && target(p + 12) && big(p + 20) == 0x1f000 && big(p + 24) == product &&
        std::all_of(p + 28, p + 65, [](Byte b) { return !b; })) {
        expected_crc = U32(p[10]) << 8 | p[11];
        header = true;
        point("header");
        return true;
    }
    if (header && p[0] == 3 && received < image_bytes && f.size == 1 + std::min(chunk_bytes, image_bytes - received)) {
        ++chunks;
        point("chunk", chunks);
        for (U32 i = 1; i < f.size; ++i) {
            page[received % page_size] = p[i];
            ++received;
            if (received % page_size == 0 && !program_page(received / page_size - 1)) return false;
        }
        point("accepted", chunks);
        lost = fault == Fault::lost_chunk && chunks == 494;
        return true;
    }
    if (header && p[0] == 5 && f.size == 1 && received == image_bytes) {
        ++finishes;
        point("finish");
        if (!program_page(received / page_size)) return false;
        if (crc16(media.flash.data() + record_size, image_bytes) != expected_crc) return false;
        // Real stock writes the validity word first. A torn version is observable.
        const Byte settings[] = {0x19, 0xb6, 0x82, 0x5a, 1, 0, 0, 0, 2, 0, 0, 0, 0, 0, 0, 0};
        for (U32 i = 0; i < 16; i += 4) {
            std::memcpy(media.flash.data() + i, settings + i, 4);
            point("record", i + 4);
        }
        if (!persist_flash()) return false;
        lost = fault == Fault::lost_finish;
        busy = fault == Fault::busy ? 2 : 0;
        return true;
    }
    unsafe = true;
    return false;
}
void Model::progress(U32 bytes) {
    if (bytes != received || reply_ready) unsafe = true;
    point("ack", chunks);
}
bool Model::send(const Wire& wire) {
    Frame f;
    if (!decode(wire, f) || (f.route != 0x13 && (f.route & 0xcf) != 0x83) || reply_ready) {
        unsafe = true;
        return false;
    }
    ++commands;
    reply_ready = f.route != 0x13;
    reply.type = Byte(f.type + 1);
    reply.route = Byte(0x30 + (f.route >> 4));
    lost = false;
    return request(f);
}

bool Model::receive(Wire& wire, U32 timeout_ms) {
    if (!timeout_ms || lost || fault == Fault::silence || (application && fault == Fault::no_runtime)) {
        millis += timeout_ms;
        return false;
    }
    Frame f = {};
    f.sequence = sequence++;
    ++millis;
    if (!reply_ready || (fault == Fault::late_greeting && chunks == 494)) {
        if (session && fault != Fault::late_greeting) return false;
        f.route = 0x31;
        f.type = 5;
        f.size = 1;
        f.data[0] = application ? 0xaa : 0xbb;
        point(application ? "app_greeting" : "loader_greeting");
    } else {
        f.route = reply.route;
        f.type = reply.type;
        if (busy) {
            f.size = 1;
            f.data[0] = 0x92;
            if (fault != Fault::forever_busy) --busy;
        } else {
            f.size = reply.size;
            std::memcpy(f.data, reply.data, f.size);
            reply_ready = false;
            if (!chunks || f.type != 14 || finishes) point("reply");
        }
    }
    if (fault == Fault::stale_route) f.route ^= 1;
    if (!encode(f, wire)) return false;
    if (fault == Fault::bad_crc) wire.data[wire.size - 2] ^= 0x11;
    return true;
}
}}
