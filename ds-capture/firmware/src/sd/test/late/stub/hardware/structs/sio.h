#pragma once
// Host stub: SIO's GPIO input register, backed by the simulated DS bus (late_host_test.cpp): CEB as it is now, and
// WREB low on every other read while the DS is clocking bytes (high in a gap and between commands).
extern "C++" {
struct GpioInReg { operator unsigned() const; };
struct sio_hw_t { GpioInReg gpio_in; };
extern sio_hw_t* const sio_hw;
}
