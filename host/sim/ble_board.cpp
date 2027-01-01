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

const char* blocked = nullptr;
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
    explicit Board(Media& storage, const std::string& path)
        : Model(storage, reinterpret_cast<Chip*>(shared->ble_chip)), job(path + ".ble-job"), chip(path + ".ble-chip") {}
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
                                  blocked ? "OS start stopped." : "Keep power connected.", nullptr, nullptr, nullptr);
            const uint32_t stamp[2] = {uint32_t(shared->clock_ns.load() / 1000000), 0};
            if (FILE* file = std::fopen(path, "ab")) {
                std::fwrite(stamp, sizeof(stamp), 1, file);
                std::fwrite(fb, sizeof(fb), 1, file);
                std::fclose(file);
            }
        }
    }
    Load load(Record& r, Byte* image, U32& size) override {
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
        } extra[] = {{"temporary", 1}, {"synced", 1},  {"renamed", 1}, {"marker", 0},      {"invalid", 0},
                     {"header", 0},    {"erased", 29}, {"half", 29},   {"finish", 0},      {"record", 4},
                     {"record", 8},    {"record", 16}, {"renamed", 2}, {"exit", 0},        {"jump", 0},
                     {"temporary", 3}, {"renamed", 3}, {"clear", 0},   {"temporary", 2},   {"synced", 2},
                     {"synced", 3},    {"session", 0}, {"prepare", 0}, {"app_greeting", 0}};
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

Result start(Board& board, int action) {
    Media& media = board.media;
    const Load journal = read_file(board.job, media.journal, sizeof(Record) + image_bytes);
    const Load chip = read_file(board.chip, media.flash, media.flash.size());
    if (journal == Load::failed || chip == Load::failed || media.flash.size() != 16 + 60 * 4096 ||
        (journal == Load::present && chip == Load::missing))
        return Result::media;
    if (journal == Load::missing && (!board.valid() || board.updated())) return Result::corrupt;
    const bool official = journal == Load::present ? media.journal.size() > 24 && media.journal[24] == 1 : action == 3;
    const auto& pin = official ? official_102 : fixture;
    // Independent simulation oracle: the loader's version alone cannot detect a damaged
    // application. Do not use this as a substitute for a hardware verification mechanism.
    if (journal == Load::present && media.journal.size() >= sizeof(Record) && media.journal[5] >= 2 &&
        (!board.updated() || !approved(media.flash.data() + 16, pin)))
        return Result::corrupt;
    Bytes scratch(image_bytes);
    Task task = Task::startup;
    if (action == 1) task = Task::probe;
    if (action >= 2) {
        task = Task::update;
        if (action == 3) {
            if (read_file(std::string(shared->bootpart) + ".ble-input", scratch, image_bytes) != Load::present ||
                scratch.size() != image_bytes)
                return Result::corrupt;
        } else scratch = sample();
        if (chip == Load::missing && !board.persist_flash()) return Result::media;
    }
    board.fault = Fault(shared->ble_fault.load());
    return run(board, task, scratch.data(), U32(scratch.size()), pin, 0);
}
}
const char* ble_blocked() { return blocked; }

void ble_startup() {
    const int action = shared->ble_task.exchange(0);
    const std::string path = shared->bootpart;
    // Ordinary simulator boots without Bluetooth fixtures have no serial or storage side effects.
    struct stat st;
    if (!action && lstat((path + ".ble-job").c_str(), &st) < 0 && errno == ENOENT &&
        lstat((path + ".ble-chip").c_str(), &st) < 0 && errno == ENOENT)
        return;
    Media media;
    Board board(media, path);
    const Result result = start(board, action);
    if (board.unsafe) crash("unsafe simulated Bluetooth command");
    // The pages written stay on the chip whatever restarts next (a cut stores them itself).
    if (board.chunks && !board.persist_flash()) crash("could not preserve Nordic flash");
    shared->ble_prepares = board.prepares;
    shared->ble_chunks = board.chunks;
    shared->ble_exits = board.exits;
    shared->ble_marker = board.marker();
    shared->ble_result = int(result);
    log("Bluetooth: %s, %u prepares, %u chunks, %u exits", message(result), board.prepares, board.chunks, board.exits);
    if (result != Result::idle && result != Result::probed && result != Result::verified) {
        blocked = message(result);
        board.show(blocked);
    }
}
}
