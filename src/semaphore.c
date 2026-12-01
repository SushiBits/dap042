/**
 * @file semaphore.c
 * 
 * Semaphore implementation for synchronization between threads or interrupt context.
 */

#include "semaphore.h"

#include <stddef.h>
#include "stm32f0xx.h"

semaphore_t *semaphore_init(semaphore_t *sem, bool value) {
    if (!sem) return NULL;
    *sem = value;
    return sem;
}

bool semaphore_wait(semaphore_t *sem) {
    uint32_t pm;
    bool taken;

    if (!sem) return false;

    // Test and clear have to be one indivisible step. Cortex-M0 is ARMv6-M: no
    // LDREX/STREX, so masking interrupts is the only way to make the pair
    // atomic. volatile alone is not enough - it stops the compiler re-reading
    // the value, it does not stop an interrupt landing between the two
    // accesses and signalling a semaphore that is about to be cleared.
    pm = __get_PRIMASK();
    __disable_irq();
    taken = *sem;
    *sem = false;
    __set_PRIMASK(pm);

    return taken;
}

void semaphore_signal(semaphore_t *sem) {
    if (!sem) return;

    // One store needs no critical section: it cannot be interrupted into a
    // wrong value, and signalling a semaphore that is already set is
    // idempotent. That keeps it cheap enough to call from an interrupt.
    *sem = true;
}

bool semaphore_signalled(semaphore_t *sem) {
    if (!sem) return false;
    return *sem;
}

void semaphore_clear(semaphore_t *sem) {
    if (!sem) return;

    // A single store, for the same reason as semaphore_signal().
    *sem = false;
}
