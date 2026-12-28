#pragma once
// Host stub: DMA channel 1 (payload, #66) backed by the simulation in late_host_test.cpp; channel 0 is ntrc_dmaToBus.
#ifdef __cplusplus
#include <stdint.h>
extern "C++" {
void dma_channel_abort(unsigned ch);
struct DmaTrigReg { unsigned ch; DmaTrigReg& operator=(uint32_t v); };
struct dma_channel_hw_t { uintptr_t read_addr, write_addr; uint32_t transfer_count; DmaTrigReg ctrl_trig; };
struct dma_hw_t { dma_channel_hw_t ch[4]; volatile uint32_t ints0, inte0; };
extern dma_hw_t* const dma_hw;
void dma_channel_claim(unsigned ch);
void irq_set_exclusive_handler(int irq, void (*h)(void));
void irq_set_priority(int irq, int p);
}
#endif
#define DMA_IRQ_0 11
#define DMA_SIZE_32 2
#define DMA_CH0_CTRL_TRIG_EN_BITS 0x1u
#define DMA_CH0_CTRL_TRIG_INCR_WRITE_BITS 0x20u
#define DMA_CH0_CTRL_TRIG_BSWAP_BITS 0x400000u
#define DMA_CH0_CTRL_TRIG_DATA_SIZE_LSB 2
#define DMA_CH0_CTRL_TRIG_CHAIN_TO_LSB 11
#define DMA_CH0_CTRL_TRIG_TREQ_SEL_LSB 15
