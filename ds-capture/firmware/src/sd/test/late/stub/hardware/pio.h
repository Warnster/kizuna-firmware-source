// Host stub: PIO0's registers, backed by the simulated state machine in late_host_test.cpp.
#pragma once
#include "common.h"
extern "C++" {
struct TxReg { TxReg& operator=(u32 v); };
struct RxReg { operator u32() const; };
struct AddrReg { operator u32() const; };
struct InstrReg { InstrReg& operator=(u32 v); };
struct FdebugReg { FdebugReg& operator=(u32 v); operator u32() const; };
struct FstatReg { operator u32() const; };
struct ShiftCtrlReg { u32 v; };
struct CtrlReg { u32 v; };
struct pio_sm_hw_t { u32 clkdiv, execctrl; ShiftCtrlReg shiftctrl; AddrReg addr; InstrReg instr; u32 pinctrl; };
struct pio_hw_t { CtrlReg ctrl; FstatReg fstat; FdebugReg fdebug; u32 flevel; TxReg txf[4]; RxReg rxf[4]; pio_sm_hw_t sm[4];
                  volatile u32 inte0; };
void hw_xor_bits(ShiftCtrlReg* r, u32 mask);
void hw_set_bits(CtrlReg* r, u32 mask);
void pio_sm_put_blocking(pio_hw_t* pio, int sm, u32 v);
void irq_set_enabled(int irq, bool on);
void hw_set_bits(volatile u32* r, u32 mask);
void hw_clear_bits(volatile u32* r, u32 mask);
}
#define PIO_SM0_SHIFTCTRL_FJOIN_RX_BITS 0x80000000u
#define PIO_CTRL_SM_RESTART_LSB 4
#define PIO_FDEBUG_TXSTALL_LSB 24
#define PIO_FSTAT_RXEMPTY_LSB 8
#define PIO0_IRQ_0 7
#define PIO_INTR_SM0_RXNEMPTY_BITS 0x1u
#define PIO_FDEBUG_RXSTALL_LSB 0
#define DREQ_PIO0_RX0 4
extern pio_hw_t* const pio0_hw;
