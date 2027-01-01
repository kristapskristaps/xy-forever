// Only the simulator provides journal storage and a Nordic transport. Sidecars next to
// the simulated boot partition survive board restarts and aren't reachable through MTP.
#include "ble_model.hpp"
#include "runtime.hpp"
#include "menu/usb_menu.hpp"
#include "ui/frame.hpp"
#include <cstdlib>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace xyf_sim {
namespace {
using namespace bluetooth;

const char* blocked = nullptr; // why no OS starts
bool offered = false;          // button 4 on Home repairs the chip
const U32 address = 0x11b0128c;

Load read_file(const std::string& path, Bytes& out, size_t max) {
    int fd = open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return errno == ENOENT ? Load::missing : Load::failed;
    struct stat st;
    bool ok = fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0 && uint64_t(st.st_size) <= max;
    if (ok) {
        out.resize(size_t(st.st_size));
        Byte last;
        ok = read(fd, out.data(), out.size()) == ssize_t(out.size()) && read(fd, &last, 1) == 0;
    }
    return close(fd) == 0 && ok ? Load::present : Load::failed;
}

// A synced replacement and a directory barrier. The old file remains authoritative until rename.
bool publish(const std::string& path, const Bytes& data, Model* observer = nullptr) {
    std::string tmp = path + ".XXXXXX";
    int fd = mkstemp(&tmp[0]);
    if (fd < 0) return false;
    const size_t half = data.size() / 2;
    bool ok = write(fd, data.data(), half) == ssize_t(half);
    if (ok && observer) observer->point("temporary", observer->writes);
    ok = ok && write(fd, data.data() + half, data.size() - half) == ssize_t(data.size() - half) && fsync(fd) == 0;
    if (ok && observer) observer->point("synced", observer->writes);
    if (close(fd) != 0 || !ok || rename(tmp.c_str(), path.c_str()) != 0) {
        unlink(tmp.c_str());
        return false;
    }
    if (observer) observer->point("renamed", observer->writes);
    const size_t sep = path.rfind('/');
    std::string parent = sep == std::string::npos ? "." : path.substr(0, sep ? sep : 1);
    fd = open(parent.c_str(), O_RDONLY | O_DIRECTORY);
    if (fd < 0) return false;
    ok = fsync(fd) == 0;
    return close(fd) == 0 && ok;
}

static_assert(sizeof(Chip) <= sizeof(Shared::ble_chip) && alignof(Chip) <= 4 && std::is_trivially_copyable<Chip>::value,
              "the chip's RAM in the board's shared memory");
struct Board : Model {
    std::string job, chip;
    const hash::Digest* pin = &fixture;
    explicit Board(Media& storage, const std::string& path)
        : Model(storage, reinterpret_cast<Chip*>(shared->ble_chip)), job(path + ".ble-job"), chip(path + ".ble-chip") {}
    bool whole(const Byte* application) const override { return approved(application, *pin); }
    bool powered() override {
        return Model::powered() && !shared->battery_silent && !shared->battery_supplies &&
               shared->battery_percent >= 30 && shared->battery_limit_ma >= 500 && shared->battery_ma >= 0;
    }
    U32 marker() override { return r32(address); }
    void mark(U32 value) override {
        Model::mark(value);
        w32(address, flag);
        shared->ble_marker = flag;
    }
    void show(const char* line) override {
        log("screen: %s", line);
        xy_forever::usb_menu::progress(line, "");
        // Same framebuffer capture as the simulator's menu, before the OS decision.
        if (const char* path = std::getenv("XYF_SIM_PICTURES")) {
            static uint16_t fb[xyf::gfx::framebuffer_halfwords];
            xyf::ui::draw_message(fb, "Bluetooth", blocked ? xyf::ui::picture_wrong : xyf::ui::picture_wait, line,
                                  blocked ? "OS start stopped." : "", nullptr, nullptr, nullptr);
            const uint32_t stamp[2] = {uint32_t(shared->clock_ns.load() / 1000000), 0};
            if (FILE* file = std::fopen(path, "ab")) {
                std::fwrite(stamp, sizeof(stamp), 1, file);
                std::fwrite(fb, sizeof(fb), 1, file);
                std::fclose(file);
            }
        }
    }
    Load load(Record& r, Byte* image, U32& size) override {
        media.journal.clear();
        auto got = read_file(job, media.journal, sizeof(Record) + image_bytes);
        return got == Load::present ? Model::load(r, image, size) : got;
    }
    bool replace(const Record& r, const Byte* image, U32 size) override {
        return Model::replace(r, image, size) && publish(job, media.journal, this);
    }
    bool persist_flash() override { return publish(chip, media.flash); }
    void point(const char* what, U32 index) override {
        const int cut = shared->ble_cut;
        if (!cut) return;
        // Positive: any data chunk, on the chip before ACK. Negative: one-based
        // selection of a non-chunk boundary, including actual temporary file writes.
        static const struct {
            const char* name;
            U32 number;
        } extra[] = {{"temporary", 1}, {"synced", 1},         {"renamed", 1},     {"marker", 0}, {"invalid", 0},
                     {"header", 0},    {"erased", 29},        {"half", 29},       {"finish", 0}, {"record", 4},
                     {"record", 8},    {"record", 16},        {"exit", 0},        {"jump", 0},   {"app_greeting", 0},
                     {"temporary", 2}, {"synced", 2},         {"renamed", 2},     {"clear", 0},  {"session", 0},
                     {"prepare", 0},   {"record_erasing", 1}, {"record_word", 32}};
        bool match = cut > 0 && U32(cut) == index && !std::strcmp(what, "accepted");
        if (cut < 0 && cut >= -int(sizeof(extra) / sizeof(extra[0]))) {
            const auto& item = extra[-cut - 1];
            match = index == item.number && !std::strcmp(what, item.name);
        }
        if (match) {
            shared->ble_cut = 0;
            if (!persist_flash()) crash("could not preserve Nordic flash");
            log("Bluetooth: cutting power at %s %u", what, index);
            Message m = {message_magic, k_event, 0, 0, e_cut, 0, 0, 0, 0, 0, 0};
            send_message(m, 0);
            for (;;) idle_pause(0, true); // board stops both processors (as for storage_op_done)
        }
    }
};

enum Action { resume = 0, probe = 1, update = 2, official = 3, repair = 4 };
Result start(Board& board, int action) {
    Media& media = board.media;
    const std::string input = std::string(shared->bootpart) + ".ble-input";
    const Load journal = read_file(board.job, media.journal, sizeof(Record) + image_bytes);
    const Load chip = read_file(board.chip, media.flash, media.flash.size());
    if (chip == Load::failed || media.flash.size() != Media().flash.size()) return Result::media;
    bool real = journal == Load::present && media.journal.size() > 24 && media.journal[24] == 1;
    if (action >= update) real = action == official || (action == repair && access(input.c_str(), F_OK) == 0);
    if (real) board.pin = &official_102;
    Bytes scratch(image_bytes);
    Task task = Task::startup;
    if (action == probe) task = Task::probe;
    if (action >= update) {
        task = Task::update;
        if (!real) scratch = sample();
        else if (read_file(input, scratch, image_bytes) != Load::present || scratch.size() != image_bytes)
            return Result::corrupt;
        if (chip == Load::missing && !board.persist_flash()) return Result::media;
    }
    board.fault = Fault(shared->ble_fault.load());
    board.pass(1600); // the chip has greeted since power-on, as in the captures of an OP-XY
    return run(board, task, scratch.data(), U32(scratch.size()), *board.pin, 0);
}
void work(int action) {
    Media media;
    Board board(media, shared->bootpart);
    const Result result = start(board, action);
    if (board.unsafe) crash("unsafe simulated Bluetooth command");
    // What only the simulator can look at: the flash itself.
    if (result == Result::verified && !(board.updated() && board.whole(media.flash.data() + 16)))
        crash("Bluetooth reported done without the whole application");
    // The pages written stay on the chip whatever restarts next (a cut stores them itself).
    if (board.chunks && !board.persist_flash()) crash("could not preserve Nordic flash");
    shared->ble_prepares = board.prepares;
    shared->ble_chunks = board.chunks;
    shared->ble_exits = board.exits;
    shared->ble_marker = board.marker();
    shared->ble_result = int(result);
    log("Bluetooth: %s, %u prepares, %u chunks, %u exits", message(result), board.prepares, board.chunks, board.exits);
    offered = repairable(result);
    blocked =
        result == Result::idle || result == Result::probed || result == Result::verified ? nullptr : message(result);
    if (blocked) board.show(blocked);
}
}
// Exercise the same raw binding as Blackfin. Split every reply, even the greeting.
namespace {
Media uart_media;
Model diagnostic(uart_media);
Model* peer = &diagnostic;
Wire incoming;
U32 offset = 0;
}
uint64_t ble_serial(uint32_t address, const uint64_t* args) {
    constexpr U32 u = 0x88a3e014u + 0x80f8;
    if (role != 1 || args[0] != u) crash("wrong Bluetooth port");
    if (address == 0x11a049aau) {
        if (r8(u + 12) || args[1] != 1 || args[2] != 1000000 || args[3] != 1) crash("bad Bluetooth open");
        w8(u + 12, 1);
        peer->fault = Fault(shared->ble_fault.load());
        peer->pass(5100);
        return 1;
    }
    if (!r8(u + 12)) crash("Bluetooth UART closed");
    if (address == 0x11a04c80u) {
        w8(u + 12, 0);
        return 0;
    }
    if (address == 0x11a04b42u) {
        Wire tx;
        if (args[3] || args[2] > sizeof(tx.data)) crash("invalid Bluetooth enqueue");
        tx.size = U32(args[2]);
        std::memcpy(tx.data, reinterpret_cast<const Byte*>(args[1]), tx.size);
        if (!peer->send(tx) || peer->unsafe) crash("unsafe UART command");
        return 0;
    }
    if (offset == incoming.size) {
        if (!peer->receive(incoming, 1)) {
            idle_pause(device_cycles() + 400000);
            return 0;
        }
        offset = 0;
    }
    const U32 n = incoming.size - offset < 5 ? incoming.size - offset : 5;
    Byte* buffer = static_cast<Byte*>(host(r32(u + 0x24)));
    std::memcpy(buffer, incoming.data + offset, n);
    *reinterpret_cast<const Byte**>(args[1]) = buffer;
    *reinterpret_cast<U32*>(args[2]) = n;
    offset += n;
    return 0;
}
void ble_diagnostic(int result, uint32_t sent) {
    if (diagnostic.prepares || diagnostic.chunks || diagnostic.chip.application || diagnostic.exits > 1 ||
        diagnostic.commands != sent || r8(0x88a3e014u + 0x80f8 + 12))
        crash("Bluetooth mode check left an unsafe state");
    log("Bluetooth UART: %d after %u commands", result, sent);
    shared->ble_result = result;
    shared->ble_prepares = diagnostic.prepares;
    shared->ble_chunks = diagnostic.chunks;
    shared->ble_exits = diagnostic.exits;
    shared->ble_marker = r32(address);
}
const char* ble_blocked() { return blocked; }
const char* ble_repair() {
    if (!offered) return blocked;
    blocked = nullptr;
    w32(address, 0); // set by this boot's own try
    work(repair);
    return blocked ? blocked : message(Result::verified);
}

void ble_startup() {
    const int action = shared->ble_task.exchange(0);
    if (action == 5) return; // the physical chord in devices.cpp requests the diagnostic
    const std::string path = shared->bootpart;
    // Ordinary simulator boots without Bluetooth fixtures have no serial or storage side effects.
    struct stat st;
    if (!action && lstat((path + ".ble-job").c_str(), &st) < 0 && errno == ENOENT &&
        lstat((path + ".ble-chip").c_str(), &st) < 0 && errno == ENOENT)
        return;
    work(action);
}
}
