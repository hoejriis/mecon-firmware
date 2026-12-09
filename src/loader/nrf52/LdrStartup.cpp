// The loader's start-up, without a framework: the vector table, the reset handler (the .data copy, the .bss clear,
// the constructors, then main()), and the few C++ runtime pieces a freestanding link needs. Every fault resets: the
// loader enables no interrupt, and a reset runs it again from the record.
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <nrf.h>

extern "C" {
extern uint32_t __data_load__, __data_start__, __data_end__, __bss_start__, __bss_end__, __stack_top__;
extern void (*__init_array_start__[])(void);
extern void (*__init_array_end__[])(void);
int main();

void Ldr_Reset(void) {
  memcpy(&__data_start__, &__data_load__, (size_t)((uint8_t*)&__data_end__ - (uint8_t*)&__data_start__));
  memset(&__bss_start__, 0, (size_t)((uint8_t*)&__bss_end__ - (uint8_t*)&__bss_start__));
  for (void (**f)(void) = __init_array_start__; f < __init_array_end__; f++) (*f)();
  main();
  NVIC_SystemReset();
}

void Ldr_Fault(void) { NVIC_SystemReset(); }

// The core vectors only: 16 words. The SoftDevice starts the loader from words 0 and 1.
__attribute__((section(".isr_vector"), used)) void* const ldr_vectors[16] = {
    &__stack_top__, (void*)Ldr_Reset, (void*)Ldr_Fault, (void*)Ldr_Fault, (void*)Ldr_Fault, (void*)Ldr_Fault,
    (void*)Ldr_Fault, nullptr, nullptr, nullptr, nullptr, (void*)Ldr_Fault, (void*)Ldr_Fault, nullptr,
    (void*)Ldr_Fault, (void*)Ldr_Fault,
};

void __cxa_pure_virtual() { NVIC_SystemReset(); }
}

// The regions' virtual destructors name a deleting destructor; nothing here is ever allocated.
void operator delete(void*) noexcept {}
void operator delete(void*, size_t) noexcept {}
