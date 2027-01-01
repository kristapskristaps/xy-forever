#ifndef XYF_BLE_UPDATE_HPP
#define XYF_BLE_UPDATE_HPP

#include "hash.hpp"
#if defined(__bfin__) || defined(__ADSPBLACKFIN__)
#error Bluetooth programming is offline only. No device driver has been qualified.
#endif

// OP-XY Bluetooth application only. Nothing in a device build links this module.
// The only implementation of Platform is the offline simulator.
namespace xyf_core { namespace ble {
constexpr U32 image_bytes = 244816, chunk_bytes = 248;
constexpr U32 attempts = 3; // that may erase the application; starting an installed one has no limit
constexpr U32 pending = 0xab0d;
enum class Task { startup, probe, update };
enum class Result {
    idle,
    probed,
    verified,
    media,
    corrupt,
    exhausted,
    battery,
    peer,
    transfer,
    unconfirmed,
    conflict,
    power_cycle
};
const char* message(Result r);

// One atomic file. A live record is followed by exactly image_bytes, a completed receipt has no tail.
// load must check the file's exact size, including on readback. Only genuine absence is missing.
struct Record {
    Byte bytes[64];
};
enum class Load { missing, failed, present };
struct Wire {
    Byte data[256];
    U32 size;
};
struct Frame {
    Byte route, sequence, type, size, data[249];
};
bool encode(const Frame& frame, Wire& wire);
bool decode(const Wire& wire, Frame& frame);
U32 crc16(const Byte* data, U32 size);
bool approved(const Byte* image, const hash::Digest& pin);
extern const hash::Digest official_102;

// One exclusive transport per boot. No independent greeting handler. Receive must respect
// the supplied deadline and never return bytes buffered before this exchange as a reply.
struct Platform {
    virtual Load load(Record& record, Byte* image, U32& size) = 0;
    virtual bool replace(const Record& record, const Byte* image, U32 size) = 0;
    virtual bool powered() = 0;
    virtual U32 marker() = 0;
    virtual void mark(U32 value) = 0;
    virtual void show(const char* line) = 0;
    virtual void progress(U32 acknowledged_bytes) = 0;
    virtual bool send(const Wire& wire) = 0;
    virtual bool receive(Wire& wire, U32 timeout_ms) = 0;
    virtual U32 now_ms() = 0;
};

// The trusted caller selects the pin and board revision, never the input file or journal.
// scratch holds image_bytes for the whole call. update requires the exact candidate there.
// Invoke once at cold entry, before any boot choice. All failures keep the menu open.
Result run(Platform& io, Task task, Byte* scratch, U32 candidate_size, const hash::Digest& pin, U32 revision);
}}
#endif
