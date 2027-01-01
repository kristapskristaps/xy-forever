#ifndef XYF_BLE_MODEL_HPP
#define XYF_BLE_MODEL_HPP
#include "../../native/ble_update.hpp"
#include <string>
#include <vector>

namespace xyf_sim { namespace bluetooth {
using namespace xyf_core;
using namespace xyf_core::ble;
using Bytes = std::vector<Byte>;
extern const hash::Digest fixture;
Bytes sample();

// These survive cutting both processors. The Nordic keeps only a validity record and
// programmed bytes, not the RAM page buffer, its current session, or the host offset.
struct Media {
    Bytes journal;
    Bytes flash;
    Media();
};
enum class Fault {
    none,
    silence,
    bad_crc,
    stale_route,
    foreign,
    wrong_loader,
    late_greeting,
    lost_prepare,
    lost_chunk,
    lost_finish,
    refuse,
    busy,
    forever_busy,
    stuck,
    wrong_runtime,
    no_runtime,
    bad_readback,
    marker_failed,
    low_at_prepare
};

class Model : public Platform {
public:
    explicit Model(Media& storage) : media(storage) {}
    Media& media;
    Fault fault = Fault::none;
    U32 millis = 0, flag = 0, prepares = 0, chunks = 0, finishes = 0, exits = 0, writes = 0, commands = 0;
    bool application = false, power = true;
    std::string screen;
    // Simulate a reset by discarding this object and giving the same Media to a new Model.
    virtual void point(const char*, U32 = 0) {}
    bool powered() override { return power && !(fault == Fault::low_at_prepare && session); }
    U32 marker() override { return flag; }
    void mark(U32 value) override;
    void show(const char* line) override { screen = line; }
    U32 now_ms() override { return millis; }
    Load load(Record& record, Byte* image, U32& size) override;
    bool replace(const Record& record, const Byte* image, U32 size) override;
    void progress(U32 acknowledged_bytes) override;
    bool send(const Wire& wire) override;
    bool receive(Wire& wire, U32 timeout_ms) override;
    bool valid() const;
    bool updated() const;
    bool unsafe = false;

protected:
    virtual bool persist_flash() { return true; }

private:
    Byte sequence = 0;
    bool session = false, prepared = false, header = false, reply_ready = false, lost = false;
    Frame reply = {};
    U32 received = 0, expected_crc = 0, product = 0, busy = 0;
    Byte page[4096] = {};
    bool program_page(U32 number);
    bool request(const Frame& f);
    void info();
};
}}
#endif
