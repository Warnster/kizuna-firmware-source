#pragma once
struct nvic_hw_t { volatile unsigned iser, icer, ispr, icpr; };
extern nvic_hw_t* const nvic_hw;
