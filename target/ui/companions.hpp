#ifndef XYF_COMPANIONS_HPP
#define XYF_COMPANIONS_HPP
#include <stdint.h>

namespace xyf { namespace companions {
using U32 = uint32_t;
enum Status : U32 { unknown, waiting, received, timeout, malformed, identity, occupied, port_error, close_error };
enum Mode : U32 { unspecified, application, bootloader };
struct Reading {
    U32 status, mode, version[4];
};
struct Report {
    U32 pending;
    Reading psoc, ble;
};
const Report& inventory(bool start);
void observe(U32 type, const volatile uint8_t* payload, U32 length);
}}
#endif
