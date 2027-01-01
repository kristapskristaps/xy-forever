#include "ble_update.hpp"

namespace xyf_core { namespace ble {
namespace {
Byte step(Byte c, Byte b) {
    c ^= b ^ 0xa5;
    for (U32 bit = 0; bit < 8; ++bit) c = Byte((c >> 1) ^ ((c & 1) ? 0xb2 : 0));
    return c;
}
}
// COBS with a terminal zero. The longest raw frame is 254 bytes including the CRC.
bool encode(const Frame& f, Wire& wire) {
    if (f.size > sizeof(f.data)) return false;
    const Byte head[] = {f.route, f.sequence, f.type, f.size};
    Byte check = 0;
    U32 code = 0, end = 1;
    for (U32 i = 0; i < 5u + f.size; ++i) {
        const Byte b = i < 4 ? head[i] : i == 4u + f.size ? check : f.data[i - 4];
        check = step(check, b);
        if (b) wire.data[end++] = b;
        else {
            wire.data[code] = Byte(end - code);
            code = end++;
        }
    }
    wire.data[code] = Byte(end - code);
    wire.data[end++] = 0;
    wire.size = end;
    return true;
}

bool decode(const Wire& wire, Frame& f) {
    if (wire.size < 7 || wire.size > sizeof(wire.data) || wire.data[wire.size - 1]) return false;
    const U32 end = wire.size - 1;
    Byte raw[254];
    U32 n = 0;
    for (U32 at = 0; at < end;) {
        U32 block = wire.data[at++];
        if (!block || block - 1 > end - at) return false;
        for (U32 i = 1; i < block; ++i) {
            if (!wire.data[at]) return false;
            raw[n++] = wire.data[at++];
        }
        if (block < 255 && at < end) raw[n++] = 0;
    }
    if (n < 5 || raw[3] + 5u != n) return false;
    Byte check = 0;
    for (U32 i = 0; i < n - 1; ++i) check = step(check, raw[i]);
    if (check != raw[n - 1]) return false;
    f.route = raw[0];
    f.sequence = raw[1];
    f.type = raw[2];
    f.size = raw[3];
    for (U32 i = 0; i < f.size; ++i) f.data[i] = raw[4 + i];
    return true;
}
U32 crc16(const Byte* data, U32 size) {
    U32 crc = 0;
    for (U32 i = 0; i < size; ++i) {
        crc ^= U32(data[i]) << 8;
        for (U32 bit = 0; bit < 8; ++bit) crc = ((crc << 1) ^ ((crc & 0x8000) ? 0x1021 : 0)) & 0xffff;
    }
    return crc;
}
}}
