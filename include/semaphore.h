/**
 * @file semaphore.h
 * 
 * Semaphore interface for synchronization between threads or interrupt context.
 *
 * @par What this is
 * A binary flag: set means "work is pending", clear means "nothing to do".
 * `semaphore_wait()` tests and clears in one indivisible step; the whole
 * operation is the same thing a POSIX `sem_trywait()` does. It is *not* a
 * counting semaphore - two signals before one wait collapse into one, so it is
 * only correct where the pending work is idempotent ("there is a request",
 * "a buffer is free"), not where you need to count.
 *
 * @par volatile is not atomic
 * `semaphore_t` is volatile so that the compiler re-reads it rather than
 * caching it. That does not make a test-and-set atomic. Cortex-M0 has no
 * exclusive access instructions, so semaphore_wait() masks interrupts around
 * the pair; semaphore_signal() is a single store and needs no such guard.
 *
 * @par Not every semaphore can be one of these
 * Two of the flags this codebase uses cannot be expressed as a semaphore_t,
 * and forcing them into one would be worse than leaving them alone:
 *
 * - `USART2->CR1` `TXEIE` is simultaneously the "transmit buffer has work"
 *   state and the interrupt enable. A semaphore_t would be a second copy that
 *   has to be kept in step with the register, so the register stays the
 *   authority.
 * - "the receive buffer is non-empty" is derived from the ring buffer indices
 *   and has no storage at all.
 *
 * What is left, and what this type is for, is a plain `volatile bool` that
 * already exists: the request/response handoff flags, and a busy flag.
 *
 * @par It does not replace a critical section
 * Taking a semaphore protects the semaphore, not whatever the semaphore is
 * about. If the state being handed over is touched through a shared peripheral
 * - the USB driver's PMA and endpoint registers, say - that access still needs
 * its own critical section. Do not read a take/signal pair as licence to drop
 * the PRIMASK guard around the peripheral access it is protecting.
 */

#ifndef _SEMAPHORE_H_
#define _SEMAPHORE_H_

#include <stdbool.h>
#include <sys/cdefs.h>

typedef volatile bool semaphore_t;

__BEGIN_DECLS

/**
 * @brief Initialise a semaphore to a known state.
 *
 * @param[in,out] sem   Storage for the semaphore; caller owns it.
 * @param[in]     value Initial state - true for signalled, false for free.
 * @return @p sem, so an instance can be initialised and used in one
 *         expression. NULL if @p sem is NULL.
 */
semaphore_t *semaphore_init(semaphore_t *sem, bool value);

/**
 * @brief Test and clear, without blocking.
 *
 * @param[in,out] sem Semaphore to take.
 * @return true if it was signalled, false if it was already free or @p sem is
 *         NULL. This never waits: there is no scheduler to wait on, and a
 *         polling loop here would spin forever - which on a part with no
 *         watchdog is not recoverable.
 */
bool semaphore_wait(semaphore_t *sem);

/**
 * @brief Read the current state without changing it.
 *
 * The "is there work?" test, as opposed to semaphore_wait()'s "take the work".
 * Use it where the flag has to be inspected before deciding whether to consume
 * it - for example a producer that must not overwrite a request that is still
 * pending.
 *
 * @param[in] sem Semaphore to inspect.
 * @return true if signalled, false if free or @p sem is NULL.
 */
bool semaphore_signalled(semaphore_t *sem);

/**
 * @brief Clear without taking.
 *
 * The counterpart to semaphore_signal() for flags whose lifetime is managed by
 * the opposite context - a consumer acknowledging that the work is done, as
 * opposed to semaphore_wait() consuming the signal atomically.
 *
 * @param[in,out] sem Semaphore to clear. NULL is ignored.
 */
void semaphore_clear(semaphore_t *sem);

/**
 * @brief Signal, whether or not it is already signalled.
 *
 * Safe to call from an interrupt handler: it is a single store and takes no
 * critical section.
 *
 * @param[in,out] sem Semaphore to set. NULL is ignored.
 */
void semaphore_signal(semaphore_t *sem);

__END_DECLS

#endif