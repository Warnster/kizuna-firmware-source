// Kizuna capture mode (KZ_CAPTURE build): see kzcap.c.
#pragma once
#include "common.h"
#include "ntrCardRom.h"
#ifdef __cplusplus
extern "C" {
#endif
void kzcap_onUnscrambledMode(void);
void kzcap_onCardResetFalling(void);
bool kzcap_core1_step(void);
void kzcap_core0_poll(void);
void kzcap_bootInfo(void);
bool kzcap_bootHadFault(void);
bool kzcap_core0_hasWork(void);
void kzcap_crumb(u32 step);
const u32* kzcap_infoPage(void);
void kzcap_rowCmd0(ntr_rom_emu_t* romEmu, u32 word, pio_hw_t* pio);
void kzcap_rowCmd1(ntr_rom_emu_t* romEmu, u32 word, pio_hw_t* pio);
void kzcap_statusCmd0(ntr_rom_emu_t* romEmu, u32 word, pio_hw_t* pio);
void kzcap_statusCmd1(ntr_rom_emu_t* romEmu, u32 word, pio_hw_t* pio);
void kzcap_subCmd0(ntr_rom_emu_t* romEmu, u32 word, pio_hw_t* pio);
void kzcap_subCmd1(ntr_rom_emu_t* romEmu, u32 word, pio_hw_t* pio);
void kzcap_ksCmd0(ntr_rom_emu_t* romEmu, u32 word, pio_hw_t* pio);
void kzcap_ksCmd1(ntr_rom_emu_t* romEmu, u32 word, pio_hw_t* pio);
#ifdef __cplusplus
}
#endif
