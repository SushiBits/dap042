/**
 * @file ringbuf.h
 *
 * The Ring Buffer.
 *
 * @par Why this reads like a class with methods
 * C has no classes, but it has everything a class is built from, and this
 * header uses all of it deliberately:
 *
 * - **The class.** `struct ringbuf_s` is the object state - storage, and the
 *   two indices that define occupancy. The `_s` tag with a `_t` typedef is the
 *   idiomatic stand-in for `class ringbuf { ... }`, and the trailing `_t`
 *   marks it as a type name users are meant to handle by pointer.
 * - **The methods.** Every function takes the instance as its first
 *   parameter. That parameter is `this`: it is why the operations can be
 *   stated once in terms of *a* ring buffer rather than in terms of some
 *   particular global one. `ringbuf_length(&rb)` in C is `rb.length()` in
 *   C++, with the receiver spelled out because the language will not supply it.
 * - **The namespace.** The `ringbuf_` prefix is manual name mangling. It is
 *   what keeps `ringbuf_read` and a future `uart_read` from colliding at link
 *   time, a job the compiler does automatically for a class member.
 * - **Encapsulation, by convention.** Callers are expected to call methods
 *   and never touch `head`, `tail` or `buffer`. The fields are public only
 *   because C cannot make them private - so the header documents them as
 *   implementation detail instead. `ringbuf_length()` and
 *   `ringbuf_available()` exist precisely because the caller has no business
 *   reading the indices: they are accessors, and the pair of them is the
 *   object's observable state.
 * - **A constructor.** `ringbuf_init()` takes a pointer to caller-owned
 *   storage and returns the same pointer, so an instance can be created
 *   without an allocator - the object is placed, not allocated - and the
 *   result can be used in the same expression.
 *
 * What is *not* here is inheritance and dynamic dispatch: no vtable, no base
 * type, no function pointer per instance. That is the honest limit of the
 * comparison. It is a class, single-dispatched and statically bound, which for
 * an MCU with 6 KiB of RAM is the only kind worth having.
 *
 * @par The same header in C++
 * Written out as a class, the mapping is visible at a glance - and so is how
 * little the C version is actually missing:
 *
 * @code{.cpp}
 * class ringbuf {
 * public:
 *     ringbuf() : head_(0), tail_(0) {}  // ringbuf_init(): no allocator, and
 *                                        // the storage is part of the object
 *
 *     size_t length() const;             // ringbuf_length()
 *     size_t available() const;          // ringbuf_available()
 *
 *     int read(void *buf, size_t len);           // ringbuf_read()
 *     int write(const void *buf, size_t len);    // ringbuf_write()
 *     int peek(void *buf, size_t len);           // ringbuf_peek()
 *     int skip(size_t len);                      // ringbuf_skip()
 *
 *     int getchar();                     // ringbuf_getchar(), EOF when empty
 *     int putchar(int ch);               // ringbuf_putchar(), EOF when full
 *
 * private:
 *     uint8_t buffer_[RINGBUF_SIZE];     // the same compile-time capacity
 *     off_t   head_, tail_;              // still one writer each
 * };
 * @endcode
 *
 * Every difference is mechanical. `this` disappears because the language
 * supplies it, so the instance stops being a parameter and each call site
 * loses one argument without changing meaning. The `ringbuf_` prefix
 * disappears because `ringbuf::read` is already distinct from `uart::read`.
 * `ringbuf_init()` stops returning a pointer because a constructor does not
 * have to, and cannot.
 *
 * @par This is not an unusual idiom
 * The shape predates this header by decades and is what most C interfaces look
 * like. `FILE *` is a class: `fopen` and `fclose` are its factory and its
 * destructor, and `fread`, `fwrite`, `fseek` and `ferror` are methods taking
 * that pointer as the receiver. POSIX is the same throughout - `opendir` with
 * `closedir`, `regcomp` with `regfree`, `pthread_attr_init` with
 * `pthread_attr_destroy` - and `init`/`destroy` pairs exist because naming an
 * object's lifetime in the function name is the only place C offers to put it.
 * A file descriptor is the handle variant: an index into a per-process table of
 * reference-counted open file descriptions, with `read` and `write`
 * dispatching through a table of function pointers the kernel keeps per
 * object. That is a vtable. It sits behind the syscall boundary instead of
 * being emitted at the call site, which changes where the dispatch happens and
 * nothing about the design.
 *
 * What C does not give you is enforcement. These interfaces are object-shaped
 * by convention, and the convention is the whole mechanism - nothing stops a
 * caller reaching into `FILE`, or closing a descriptor twice. The gap that
 * matters is not abstraction but lifetime: with no destructors, releasing an
 * object is a manual step that can be forgotten, repeated, or reordered, which
 * is why `goto cleanup` is an idiom rather than a hack.
 *
 * Two things stay out of reach in C, and both are worth knowing about rather
 * than working around. C++ could lift the capacity into the type -
 * `template <size_t N> class ringbuf`, so that `ringbuf<128>` and
 * `ringbuf<1024>` are distinct types with `N` fixed at compile time - which is
 * the clean answer to the sizing cost described next. And it could make the
 * fields private in fact rather than by convention, which is the only reason
 * they carry comments explaining that they are not for public use.
 *
 * Neither is worth the runtime cost of a workaround here. An indirect call or
 * a per-instance function table, added to save a naming convention, would
 * spend RAM this part does not have spare.
 *
 * @par What the design costs
 * The capacity is part of the type: `buffer[RINGBUF_SIZE]` rather than a
 * pointer and a capacity field. That buys no allocator and a `sizeof` known at
 * compile time, and it costs the ability to have two instances of different
 * sizes - every instance in the build is the same size.
 *
 * `RINGBUF_SIZE` defaults to `BUFSIZ`, which is 1024 with newlib, so an
 * untuned instance is 1032 bytes and two of them are a third of this part's
 * RAM. Nothing else depends on that default - defining `RINGBUF_SIZE` sizes
 * every instance to the job - and `<stdio.h>` stays included either way, for
 * `EOF` as much as for `BUFSIZ`, so overriding it is a sizing decision and not
 * a way to shed a header.
 *
 * Because the value sizes a struct that callers declare by value, it has to be
 * identical in every translation unit that includes this header. Defining it
 * once for the whole build - `-DRINGBUF_SIZE=256`, as this Makefile does - is
 * safe. Redefining it in a single source file before the include is not: that
 * unit would disagree with the others about `sizeof(ringbuf_t)`, and about
 * where `head` and `tail` begin.
 *
 * @par Return conventions
 * The bulk transfers report how many bytes they moved, and 0 there means
 * "nothing available" rather than an error: a short transfer is the normal
 * case, and a caller that needs all of @p len asks again. The single-byte
 * forms follow `<stdio.h>` instead and return #EOF when there is no room or no
 * data, so that `ringbuf_getchar()` and `ringbuf_putchar()` can take the place
 * of `getchar()` and `putchar()` without the call sites changing shape. #EOF
 * is negative by definition, which is exactly what keeps it distinguishable
 * from any value a byte can hold. ringbuf_peek() and ringbuf_skip() follow the
 * count convention: 0 means nothing was available, never #EOF.
 *
 * @par Null instances
 * Every function tolerates a NULL instance and does nothing, in the manner of
 * messaging nil in Objective-C: a query returns 0, a transfer returns 0, and
 * the single-byte forms return #EOF. `ringbuf_init()` is the one exception -
 * it returns NULL, so the result can be tested where the instance is created.
 *
 * The neutral values are chosen in the conservative direction. A NULL instance
 * reports itself as empty and as having no free space at the same time, so a
 * caller asking either question simply never moves data. No NULL case makes a
 * caller do something worse than nothing.
 *
 * That is the whole extent of the failsafe, and it is worth being clear about
 * what it trades. It turns a fault that would stop the debugger into a silent
 * no-op, which suits a library called from an interrupt handler on a part with
 * no watchdog - a trap inside an ISR wedges the probe until it is replugged.
 * The cost is that a missing instance no longer announces itself: a transfer
 * quietly does nothing, and a polling loop such as `while (!ringbuf_length(rb))`
 * spins forever instead of faulting. The guards are for robustness, not a
 * substitute for constructing the object.
 *
 * @par Concurrency
 * The two indices move independently and never step on each other: `head` is
 * advanced only by the consumer and `tail` only by the producer, each reading
 * the other to decide whether there is data or room. That is a
 * single-producer/single-consumer queue, and it is what makes the operations
 * safe between one interrupt handler and one foreground loop without a lock.
 * It is also the constraint: give one instance to two producers, or call it
 * from both a handler and the code that handler interrupts, and the guarantee
 * is gone.
 *
 * @par Invariants
 * These hold for a valid instance; a NULL one reports 0 for both, by design.
 *
 * - `ringbuf_length(rb) + ringbuf_available(rb) == RINGBUF_SIZE - 1`
 * - Neither index is free-running: each is reduced modulo `RINGBUF_SIZE` after
 *   every update, so both always address the storage array directly.
 */

#ifndef _RINGBUF_H_
#define _RINGBUF_H_

#include <sys/cdefs.h>
#include <sys/types.h> // off_t
#include <stdint.h>    // uint8_t
#include <inttypes.h>
#include <stdio.h>     // EOF, BUFSIZ

#ifndef RINGBUF_SIZE
#define RINGBUF_SIZE BUFSIZ
#endif // !defined(RINGBUF_SIZE)

/**
 * @brief A ring buffer instance.
 *
 * Treat the fields as private: go through the functions below. They are only
 * visible here because C has no way to hide them, and because instances are
 * declared by value - the storage lives inside the object, so its size has to
 * be known wherever one is declared.
 *
 * The size is `RINGBUF_SIZE` plus two `off_t`: 264 bytes at the 256 this
 * build selects, or 1032 if the header's own fallback of `BUFSIZ` is left to
 * apply. The usable capacity is one less than the array, `RINGBUF_SIZE - 1`:
 * with only two indices and no count, a full buffer would otherwise look
 * exactly like an empty one.
 */
typedef struct ringbuf_s {
    uint8_t buffer[RINGBUF_SIZE]; /**< Storage. Not to be touched by callers. */
    off_t head;                   /**< Read index, advanced only by the consumer. */
    off_t tail;                   /**< Write index, advanced only by the producer. */
} ringbuf_t;

__BEGIN_DECLS

/**
 * @brief Prepare a ring buffer for use, emptying it.
 *
 * Acts as the constructor: the caller owns the storage, this only puts it into
 * a defined initial state.
 *
 * @param[in,out] ringbuf Instance to initialise.
 * @return @p ringbuf, so that an instance can be initialised and used in one
 *         expression. NULL if @p ringbuf is NULL.
 */
ringbuf_t *ringbuf_init(ringbuf_t *ringbuf);

/**
 * @brief Number of bytes currently stored.
 *
 * @param[in] ringbuf Instance to inspect.
 * @return Occupancy in bytes, 0 (empty) through `RINGBUF_SIZE - 1`, or 0 for
 *         a NULL instance. A NULL reads as empty, which is the safe direction
 *         for a consumer.
 */
size_t ringbuf_length(ringbuf_t *ringbuf);

/**
 * @brief Free space remaining.
 *
 * The complement of ringbuf_length(): together they always sum to
 * `RINGBUF_SIZE - 1`.
 *
 * @param[in] ringbuf Instance to inspect.
 * @return Bytes that can still be written, 0 (full) through `RINGBUF_SIZE - 1`
 *         (empty), or 0 for a NULL instance. A NULL reads as full, which is
 *         the safe direction for a producer.
 */
size_t ringbuf_available(ringbuf_t *ringbuf);

/**
 * @brief Remove up to @p len bytes, oldest first.
 *
 * Equivalent to ringbuf_peek() followed by ringbuf_skip(); reach for those
 * instead when the consumer can fail and the bytes must survive.
 *
 * @param[in,out] ringbuf Instance to read from.
 * @param[out]    buf     Destination, at least @p len bytes.
 * @param[in]     len     Maximum number of bytes to remove.
 * @return Bytes actually removed, from 0 when the buffer is empty up to
 *         @p len. A short result is normal, not an error, and 0 here means
 *         "empty" rather than #EOF - only the single-byte forms use #EOF.
 *
 * @note @p buf must not point into @p ringbuf's own storage. The transfer is
 *       done as at most two bulk copies, which is what makes the bulk form
 *       worth calling, and overlapping moves are not defined for it. A NULL
 *       @p buf is treated like a NULL instance and reads as 0.
 */
int ringbuf_read(ringbuf_t *ringbuf, void *buf, size_t len);

/**
 * @brief Copy up to @p len bytes, oldest first, without removing them.
 *
 * The read half of ringbuf_read(), split out so that a caller can commit to
 * the transfer only if it succeeds: copy with peek, attempt the transfer, and
 * call ringbuf_skip() for the bytes that actually went out. If the transfer
 * fails, the data is still in the buffer and nothing has been lost.
 *
 * peek() and skip() are two calls rather than one atomic operation. That is
 * sound only because this is a single-producer/single-consumer queue - `head`
 * has exactly one writer, so nothing can consume between them. Give one
 * instance two consumers, or run peek() from a context that another consumer
 * interrupts, and the pair no longer describes a single transfer.
 *
 * @param[in]  ringbuf Instance to read from.
 * @param[out] buf     Destination, at least @p len bytes.
 * @param[in]  len     Maximum number of bytes to copy.
 * @return Bytes copied, from 0 when the buffer is empty up to @p len. Nothing
 *         is removed, so repeated calls return the same data.
 *
 * @note @p buf must not point into @p ringbuf's own storage, as for
 *       ringbuf_read().
 */
int ringbuf_peek(ringbuf_t *ringbuf, void *buf, size_t len);

/**
 * @brief Discard up to @p len bytes from the read end, without copying them.
 *
 * The commit half of ringbuf_read(). Call it once the transfer the peek was
 * for has succeeded, with the number of bytes the consumer actually took -
 * normally what ringbuf_peek() returned, but a consumer that can accept fewer
 * than it was shown should pass what it accepted and leave the rest.
 *
 * @param[in,out] ringbuf Instance to consume from.
 * @param[in]     len     Maximum number of bytes to discard.
 * @return Bytes discarded, from 0 when the buffer is empty up to @p len.
 */
int ringbuf_skip(ringbuf_t *ringbuf, size_t len);

/**
 * @brief Append up to @p len bytes.
 *
 * @param[in,out] ringbuf Instance to write to.
 * @param[in]     buf     Source, at least @p len bytes.
 * @param[in]     len     Maximum number of bytes to append.
 * @return Bytes actually appended, from 0 when the buffer is full up to
 *         @p len. A short result is normal, not an error, and 0 here means
 *         "full" rather than #EOF - only the single-byte forms use #EOF.
 *
 * @note @p buf must not point into @p ringbuf's own storage, for the same
 *       reason as ringbuf_read(). A NULL @p buf is treated like a NULL
 *       instance and reads as 0.
 */
int ringbuf_write(ringbuf_t *ringbuf, const void *buf, size_t len);

/**
 * @brief Remove one byte.
 *
 * The single-byte form of ringbuf_read(), following the `<stdio.h>`
 * convention so it can stand in for `getchar()`.
 *
 * @param[in,out] ringbuf Instance to read from.
 * @return The byte as an `unsigned char` widened to `int`, 0 through 255, or
 *         #EOF if the buffer is empty. #EOF is negative by definition, so it
 *         cannot collide with a byte value.
 */
int ringbuf_getchar(ringbuf_t *ringbuf);

/**
 * @brief Append one byte.
 *
 * The single-byte form of ringbuf_write(), following the `<stdio.h>`
 * convention so it can stand in for `putchar()`.
 *
 * @param[in,out] ringbuf Instance to write to.
 * @param[in]     ch      Byte to append. Only the low 8 bits are stored, so a
 *                        value outside 0-255 is truncated rather than rejected.
 * @return The byte written - @p ch reduced to `unsigned char`, as `putchar()`
 *         does - or #EOF if the buffer is full. A caller testing for success
 *         should compare against #EOF, not against @p ch.
 */
int ringbuf_putchar(ringbuf_t *ringbuf, int ch);

__END_DECLS

#endif

