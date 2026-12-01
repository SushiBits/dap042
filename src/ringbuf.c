/**
 * @file ringbuf.c
 * @brief Implementation of a ring buffer (circular buffer)
 */

#include "ringbuf.h"

#include <stddef.h>
#include <string.h>
#include "stm32f0xx.h"

ringbuf_t *ringbuf_init(ringbuf_t *ringbuf) {
    if (!ringbuf) return NULL;
    // The two indices are the whole of the state: nothing reads buffer while
    // the length is zero, so clearing RINGBUF_SIZE bytes would say nothing.
    ringbuf->head = 0;
    ringbuf->tail = 0;
    return ringbuf;
}

size_t ringbuf_length(ringbuf_t *ringbuf) {
    if (!ringbuf) return 0;
    if (ringbuf->tail >= ringbuf->head) {
        return ringbuf->tail - ringbuf->head;
    } else {
        return RINGBUF_SIZE - ringbuf->head + ringbuf->tail;
    }
}

size_t ringbuf_available(ringbuf_t *ringbuf) {
    if (!ringbuf) return 0;
    // One slot stays free: head == tail has to mean empty, so a full buffer
    // stops one short of RINGBUF_SIZE.
    return RINGBUF_SIZE - ringbuf_length(ringbuf) - 1;
}

int ringbuf_peek(ringbuf_t *ringbuf, void *buf, size_t len) {
    size_t count;
    size_t first;

    if (!ringbuf || !buf) return 0;
    count = ringbuf_length(ringbuf);

    if (count > len) {
        count = len;
    }
    if (count == 0) {
        return 0;
    }

    // One run from the read end to the end of the array, then whatever wrapped
    // past it. Two copies at most, no per-byte loop.
    first = RINGBUF_SIZE - (size_t)ringbuf->head;
    if (first > count) {
        first = count;
    }
    memcpy(buf, ringbuf->buffer + ringbuf->head, first);
    if (count > first) {
        memcpy((uint8_t *)buf + first, ringbuf->buffer, count - first);
    }

    return (int)count;
}

int ringbuf_skip(ringbuf_t *ringbuf, size_t len) {
    size_t count;

    if (!ringbuf) return 0;
    count = ringbuf_length(ringbuf);

    if (count > len) {
        count = len;
    }
    if (count == 0) {
        return 0;
    }

    // count < RINGBUF_SIZE, so one subtraction suffices.
    ringbuf->head += (off_t)count;
    if (ringbuf->head >= RINGBUF_SIZE) {
        ringbuf->head -= RINGBUF_SIZE;
    }

    return (int)count;
}

int ringbuf_read(ringbuf_t *ringbuf, void *buf, size_t len) {
    int count = ringbuf_peek(ringbuf, buf, len);

    // Nothing between the two calls can consume this data, because the
    // consumer is the only writer of head: skip() is certain to take exactly
    // what peek() reported.
    if (count > 0) {
        ringbuf_skip(ringbuf, (size_t)count);
    }

    return count;
}

int ringbuf_write(ringbuf_t *ringbuf, const void *buf, size_t len) {
    size_t count;
    size_t first;

    if (!ringbuf || !buf) return 0;
    count = ringbuf_available(ringbuf);

    if (count > len) {
        count = len;
    }
    if (count == 0) {
        return 0;
    }

    first = RINGBUF_SIZE - (size_t)ringbuf->tail;
    if (first > count) {
        first = count;
    }
    memcpy(ringbuf->buffer + ringbuf->tail, buf, first);
    if (count > first) {
        memcpy(ringbuf->buffer, (const uint8_t *)buf + first, count - first);
    }

    ringbuf->tail += (off_t)count;
    if (ringbuf->tail >= RINGBUF_SIZE) {
        ringbuf->tail -= RINGBUF_SIZE;
    }

    return (int)count;
}

int ringbuf_getchar(ringbuf_t *ringbuf) {
    uint8_t ch;

    if (ringbuf_read(ringbuf, &ch, 1) != 1) {
        return EOF;
    }

    return ch;
}

int ringbuf_putchar(ringbuf_t *ringbuf, int ch) {
    uint8_t byte = (uint8_t)ch;

    if (ringbuf_write(ringbuf, &byte, 1) != 1) {
        return EOF;
    }

    // The byte as written, per putchar(), not the argument: a caller testing
    // the result compares against EOF, not against ch.
    return byte;
}
