#ifndef XYF_BLE_UART_HPP
#define XYF_BLE_UART_HPP
#include "../../native/ble_update.hpp"
namespace xyf { namespace ble_uart {
// One port per operation, zero-initialized. Keep the 4 KiB receive copy off the Blackfin stack.
struct Port {
    xyf_core::Byte batch[4096];
    xyf_core::U32 at, count, sent;
#if defined(XYF_SIM)
    bool writing;
#endif
    xyf_core::U32 now_ms();
    xyf_core::U32 marker();
    bool begin();
    bool end();
    bool powered();
    bool send(const xyf_core::ble::Wire& wire);
    bool receive(xyf_core::ble::Wire& wire, xyf_core::U32 timeout_ms);
};
void arm();
const char* pass();
}}
#endif
