/**
 * @file usbcdc.c
 * 
 * Implementation of USB CDC with hardware UART
 */

#include "usbcdc.h"

#include "stm32f0xx.h"
#include "usb.h"
#include "usb_cdc.h"
#include "usbdefs.h"
#include "usbmain.h"
#include "ringbuf.h"
#include "semaphore.h"
#include "systick.h"
#include "dap_config.h"

#include <stdbool.h>
#include <string.h>

// Hardware flow control on PA0 is opt-in, because nCTS is active low: if the
// target holds its RTS deasserted (high) the transmitter stalls completely,
// which is indistinguishable from a dead UART. The pull-down means a board
// with nothing wired to PA0 still transmits, so this is only about targets
// that drive the line. Enable after checking PA0 with a scope.
#ifndef CDC_USE_CTS
#define CDC_USE_CTS 0
#endif

// PA1, packed the way dap_config.h packs pin numbers (port nibble, then pin).
// Mirrors the host's RTS onto the wire; see cdc_init().
#define CDC_PIN_RTS 0x01
// How long the 1200-baud touch holds nRESET low.
#define CDC_RESET_PULSE_MS 100

ringbuf_t cdc_rx_buf;
ringbuf_t cdc_tx_buf;

/**
 * @brief SERIAL_STATE notification: the 8-byte CDC header plus its 2-byte
 * payload.
 *
 * Spelled out rather than built on struct usb_cdc_notification, which ends in
 * a flexible array member and so cannot be nested in another struct to make
 * room for the payload.
 */
struct cdc_serial_state_ntf {
    uint8_t  bmRequestType;
    uint8_t  bNotificationType;
    uint16_t wValue;
    uint16_t wIndex;
    uint16_t wLength;
    uint16_t state;
} __attribute__((packed));

_Static_assert(sizeof(struct cdc_serial_state_ntf) == 10,
               "a SERIAL_STATE notification is 10 bytes");

// UART error flags, latched by the receive interrupt and taken by cdc_poll().
// The bits are sticky until reported, which is what allows one notification to
// carry a parity error and the next to carry its clearing.
static volatile uint16_t cdc_err_bits;
// DCD and DSR. There is no modem to raise carrier, so these follow DTR: some
// hosts leave the port closed while carrier reads low.
static volatile uint16_t cdc_carrier;
static uint16_t cdc_state_sent;
// Signalled while a notification is in flight, cleared by cdc_ctrl_xfer() once
// the host has collected it: that is the "endpoint busy" flag, not a work
// item, so it is inspected rather than consumed.
static semaphore_t cdc_ntf_busy;

// Signalled while a break is being driven onto the line. A break is a level,
// not a character: the USART emits one frame per request, so while this is set
// the transmit interrupt keeps re-requesting and the line stays low. Send_Break
// 0 clears it, which lets the sender fall back to the queue. This works whether
// or not the hardware accepts SBKRQ while a break is already in flight: if it
// does, the frames run back to back; if it does not, the current break is still
// on the wire until the next request lands.
static semaphore_t cdc_breaking;
#define CDC_BREAK_FOREVER 0xFFFFFFFFu
// millis() deadline for a timed break, or CDC_BREAK_FOREVER for one the host
// holds open. SysTick gives the break a real duration, so a finite wValue no
// longer has to be approximated by a single frame.
static volatile uint32_t cdc_break_until;
// Signalled while nRESET is being held low by a CDC-triggered reset, with the
// time it should be released. Timed by cdc_poll() for the same reason the
// break is: 1ms resolution is far more than a reset pulse needs.
static semaphore_t cdc_reset_active;
static uint32_t cdc_reset_release_at;

static void cdc_update_line_coding(void);

/**
 * @brief Drive TX low by taking the pin away from the USART.
 *
 * A break character is start bit, all-zero data, parity and a STOP BIT, so
 * repeating SBKRQ produces a low line with a one-bit-time high gap between
 * frames - close, but not the continuous low a break is supposed to be.
 * Driving the pin as a GPIO is both exact and silent: no transmit interrupt
 * runs at all while the break is held.
 */
static void cdc_break_assert(void) {
    // GPIOA->MODER is read-modify-written from the main loop too, by the SWD
    // pin helpers, so the update is guarded. BRR is atomic on its own.
    uint32_t pm = __get_PRIMASK();
    __disable_irq();
    USART2->CR1 &= ~USART_CR1_TE;   // stop the transmitter, mid-character if need be
    GPIOA->BRR = GPIO_BRR_BR_2;     // park it low before it becomes an output
    MODIFY_REG(GPIOA->MODER, GPIO_MODER_MODER2_Msk, GPIO_MODER_MODER2_0); // output
    __set_PRIMASK(pm);
}

/**
 * @brief Hand TX back to the USART and resume whatever queued up meanwhile.
 */
static void cdc_break_release(void) {
    uint32_t pm = __get_PRIMASK();
    __disable_irq();
    MODIFY_REG(GPIOA->MODER, GPIO_MODER_MODER2_Msk, GPIO_MODER_MODER2_1); // alternate function
    USART2->CR1 |= USART_CR1_TE;
    __set_PRIMASK(pm);

    // Data written by the host during the break is still in the ring, so
    // restart the sender if there is anything to send.
    if (ringbuf_length(&cdc_tx_buf)) {
        USART2->CR1 |= USART_CR1_TXEIE;
    }
}

void cdc_init(void) {
    // PA2: USART2_TX AF1 OUTPUT
    MODIFY_REG(GPIOA->AFR[0], GPIO_AFRL_AFSEL2_Msk, (1 << GPIO_AFRL_AFSEL2_Pos));
    MODIFY_REG(GPIOA->PUPDR, GPIO_PUPDR_PUPDR2_Msk, (1 << GPIO_PUPDR_PUPDR2_Pos));
    MODIFY_REG(GPIOA->OSPEEDR, GPIO_OSPEEDR_OSPEEDR2_Msk, (3 << GPIO_OSPEEDR_OSPEEDR2_Pos));
    MODIFY_REG(GPIOA->MODER, GPIO_MODER_MODER2_Msk, (2 << GPIO_MODER_MODER2_Pos));
    // PA3: USART2_RX AF1 INPUT
    MODIFY_REG(GPIOA->AFR[0], GPIO_AFRL_AFSEL3_Msk, (1 << GPIO_AFRL_AFSEL3_Pos));
    MODIFY_REG(GPIOA->PUPDR, GPIO_PUPDR_PUPDR3_Msk, (1 << GPIO_PUPDR_PUPDR3_Pos));
    MODIFY_REG(GPIOA->OSPEEDR, GPIO_OSPEEDR_OSPEEDR3_Msk, (3 << GPIO_OSPEEDR_OSPEEDR3_Pos));
    MODIFY_REG(GPIOA->MODER, GPIO_MODER_MODER3_Msk, (2 << GPIO_MODER_MODER3_Pos));

    // PA0: USART2_CTS, AF1 INPUT. Hardware flow control is enabled, so the
    // transmitter stops while the target is not clear to send. The pull-down
    // matters: nCTS is active low, so a floating pin would read high and block
    // every transmission on a board with nothing wired to it.
    MODIFY_REG(GPIOA->AFR[0], GPIO_AFRL_AFSEL0_Msk, (1 << GPIO_AFRL_AFSEL0_Pos));
    MODIFY_REG(GPIOA->PUPDR, GPIO_PUPDR_PUPDR0_Msk, (2 << GPIO_PUPDR_PUPDR0_Pos));
    MODIFY_REG(GPIOA->MODER, GPIO_MODER_MODER0_Msk, (2 << GPIO_MODER_MODER0_Pos));

    // PA1: the host's RTS, mirrored onto the pin as a plain GPIO rather than
    // the USART's own RTS - that one reports the receiver's readiness, and what
    // a host expects here is its own line state appearing on the wire. Level
    // first, then the mode, so the pin never glitches on the switch.
    digitalWrite(CDC_PIN_RTS, 1); // nRTS idle, i.e. deasserted
    pinMode(CDC_PIN_RTS, OUTPUT);

    RCC->APB1ENR |= RCC_APB1ENR_USART2EN; __DSB(); // Enable USART2 clock
    RCC->APB1RSTR |= RCC_APB1RSTR_USART2RST; __DSB();
    RCC->APB1RSTR &= ~RCC_APB1RSTR_USART2RST; __DSB(); // Clear USART2 reset
    ringbuf_init(&cdc_rx_buf);
    ringbuf_init(&cdc_tx_buf);
    cdc_err_bits = 0;
    cdc_carrier = 0;
    cdc_state_sent = 0;
    semaphore_init(&cdc_ntf_busy, false);
    semaphore_init(&cdc_breaking, false);
    semaphore_init(&cdc_reset_active, false);
    cdc_break_until = 0;
    cdc_update_line_coding();

    NVIC_EnableIRQ(USART2_IRQn);
    USART2->CR1 |= USART_CR1_RXNEIE | USART_CR1_TE | USART_CR1_RE;
#if CDC_USE_CTS
    USART2->CR3 |= USART_CR3_CTSE; // honour nCTS; RTS stays ours to mirror
#endif
}

void cdc_deinit(void) {
    RCC->APB1RSTR |= RCC_APB1RSTR_USART2RST; __DSB();
    RCC->APB1RSTR &= ~RCC_APB1RSTR_USART2RST; __DSB();
    RCC->APB1ENR &= ~RCC_APB1ENR_USART2EN; __DSB();
    
    NVIC_DisableIRQ(USART2_IRQn);
    MODIFY_REG(GPIOA->PUPDR, GPIO_PUPDR_PUPDR2_Msk, (0 << GPIO_PUPDR_PUPDR2_Pos));
    MODIFY_REG(GPIOA->PUPDR, GPIO_PUPDR_PUPDR3_Msk, (0 << GPIO_PUPDR_PUPDR3_Pos));
    MODIFY_REG(GPIOA->MODER, GPIO_MODER_MODER2_Msk, (0 << GPIO_MODER_MODER2_Pos));
    MODIFY_REG(GPIOA->MODER, GPIO_MODER_MODER3_Msk, (0 << GPIO_MODER_MODER3_Pos));
    // Release RTS and CTS too. RTS is a GPIO output, so it must stop driving
    // before the pin is handed back.
    pinMode(CDC_PIN_RTS, INPUT);
    MODIFY_REG(GPIOA->PUPDR, GPIO_PUPDR_PUPDR0_Msk, (0 << GPIO_PUPDR_PUPDR0_Pos));
    MODIFY_REG(GPIOA->MODER, GPIO_MODER_MODER0_Msk, (0 << GPIO_MODER_MODER0_Pos));
}

static struct usb_cdc_line_coding cdc_line = {
    .dwDTERate          = 115200,
    .bCharFormat        = USB_CDC_1_STOP_BITS,
    .bParityType        = USB_CDC_NO_PARITY,
    .bDataBits          = 8,
};

usbd_respond cdc_control(usbd_device *dev, usbd_ctlreq *req, usbd_rqc_callback *callback) {
    switch (req->bRequest) {
        case USB_CDC_SET_CONTROL_LINE_STATE:
            // wValue bit 0 is DTR, bit 1 is RTS. Nothing here can raise a real
            // carrier, so DCD and DSR follow the host's assertion of the line -
            // without it some hosts never bring the port up. This request has no
            // data stage, so wLength is 0 and there is nothing to copy.
            cdc_carrier = (req->wValue & 0x0001)
                        ? (USB_CDC_STATE_RX_CARRIER | USB_CDC_STATE_TX_CARRIER)
                        : 0;

            // nRTS is active low, matching the USART's own nCTS convention, so
            // an asserted host RTS drives the pin low.
            digitalWrite(CDC_PIN_RTS, (req->wValue & 0x0002) ? 0 : 1);

            // 1200-baud touch, the convention Arduino boards use for "the host
            // wants this target in its bootloader": assert DTR while the line
            // coding is 1200 baud and pulse nRESET. Deliberately keyed on 1200
            // so merely opening the port at any normal rate changes nothing.
            if ((req->wValue & 0x0001) && 1200 == cdc_line.dwDTERate &&
                !semaphore_signalled(&cdc_reset_active)) {
                digitalWrite(PIN_NSRST, 0); // level first, then the mode
                pinMode(PIN_NSRST, OUTPUT);
                cdc_reset_release_at = millis() + CDC_RESET_PULSE_MS;
                semaphore_signal(&cdc_reset_active);
            }
            return usbd_ack;
        case USB_CDC_SET_LINE_CODING:
            if (req->wLength != sizeof(cdc_line)) return usbd_fail;
            memcpy(&cdc_line, req->data, sizeof(cdc_line));
            cdc_update_line_coding();
            return usbd_ack;
        case USB_CDC_GET_LINE_CODING:
            dev->status.data_ptr = &cdc_line;
            dev->status.data_count = sizeof(cdc_line);
            return usbd_ack;
        case USB_CDC_SEND_BREAK:
            // wValue is a duration in milliseconds, 0xFFFF meaning "hold until
            // released" - the form Linux's cdc_acm always uses. The pin is
            // held low directly, and cdc_poll() ends it on the 1ms tick, so
            // the UART interrupt stays out of it entirely.
            if (0 == req->wValue) {
                if (semaphore_signalled(&cdc_breaking)) {
                    semaphore_clear(&cdc_breaking);
                    cdc_break_release();
                }
                return usbd_ack;
            }

            cdc_break_until = (0xFFFF == req->wValue)
                            ? CDC_BREAK_FOREVER
                            : millis() + req->wValue;
            if (!semaphore_signalled(&cdc_breaking)) {
                semaphore_signal(&cdc_breaking);
                cdc_break_assert();
            }
            return usbd_ack;
        default:
            return usbd_fail;
    }
    return usbd_fail; // stub
}

static void cdc_update_line_coding(void) {
    // Make sure we only activate into a mode we support.
    uint32_t minBaud = (SystemCoreClock >> 16) + 1;
    if (cdc_line.dwDTERate < minBaud) cdc_line.dwDTERate = minBaud;
    if (cdc_line.bDataBits > 8) cdc_line.bDataBits = 8;
    if (cdc_line.bDataBits < 7) cdc_line.bDataBits = 7;
    if (cdc_line.bCharFormat > USB_CDC_2_STOP_BITS) cdc_line.bCharFormat = USB_CDC_1_STOP_BITS;
    if (cdc_line.bParityType > USB_CDC_SPACE_PARITY) cdc_line.bParityType = USB_CDC_NO_PARITY;

    USART2->CR1 &= ~USART_CR1_UE; // Disable USART

    // Data bits configuration based on data bits and parity
    uint32_t effectiveBits = cdc_line.bDataBits + (cdc_line.bParityType != USB_CDC_NO_PARITY ? 1 : 0);
    static const uint32_t effectiveBitsMap[] = { USART_CR1_M1, 0, USART_CR1_M0 };
    MODIFY_REG(USART2->CR1, USART_CR1_M0 | USART_CR1_M1, effectiveBitsMap[effectiveBits - 7]);
    static const uint32_t parityMap[] = { 0, USART_CR1_PCE | USART_CR1_PS, USART_CR1_PCE, 0, 0 }; // MARK and SPACE parity has to be emulated.
    MODIFY_REG(USART2->CR1, USART_CR1_PCE | USART_CR1_PS, parityMap[cdc_line.bParityType]);
    static const uint32_t stopBitsMap[] = { 0b00, 0b11, 0b10 };
    MODIFY_REG(USART2->CR2, USART_CR2_STOP_Msk, stopBitsMap[cdc_line.bCharFormat] << USART_CR2_STOP_Pos);
    USART2->BRR = SystemCoreClock / cdc_line.dwDTERate; // Trick: in 16-sample mode, the "fixed point" 4-bit fractional part and the divide-by-16 clock happen to cancel out.

    USART2->CR1 |= USART_CR1_UE; // Re-enable USART
}

void cdc_poll(void) {
    static struct cdc_serial_state_ntf ntf;
    uint16_t err, state;
    uint32_t pm;

    // End a timed break here rather than in the transmit interrupt: this runs
    // on the 1ms tick, which is all the resolution a break needs, and nothing
    // touches the UART while the line is being held low. The subtraction is
    // wrap-safe for any delay below 2^31ms, covering the whole 16-bit range.
    if (semaphore_signalled(&cdc_breaking) &&
        CDC_BREAK_FOREVER != cdc_break_until &&
        (int32_t)(millis() - cdc_break_until) >= 0) {
        semaphore_clear(&cdc_breaking);
        cdc_break_release();
    }

    // Release a CDC-triggered reset once the pulse has had its time. The pin is
    // open drain, so writing 1 releases it and the target's own pull-up takes
    // over; dropping the output afterwards leaves it exactly as DISCONNECT does.
    if (semaphore_signalled(&cdc_reset_active) &&
        (int32_t)(millis() - cdc_reset_release_at) >= 0) {
        digitalWrite(PIN_NSRST, 1);
        pinMode(PIN_NSRST, INPUT);
        semaphore_clear(&cdc_reset_active);
    }

    if (semaphore_signalled(&cdc_ntf_busy)) return; // the host has not collected the last one yet
    pm = __get_PRIMASK();
    __disable_irq();
    err = cdc_err_bits;
    state = cdc_carrier | err;
    __set_PRIMASK(pm);

    if (state == cdc_state_sent) return;

    ntf.bmRequestType     = USB_REQ_DEVTOHOST | USB_REQ_CLASS | USB_REQ_INTERFACE;
    ntf.bNotificationType = USB_CDC_NTF_SERIAL_STATE;
    ntf.wValue            = 0;
    ntf.wIndex            = USB_CDC_IF;
    ntf.wLength           = sizeof(ntf.state);
    ntf.state             = state;

    // Written from thread context, so it takes the same PRIMASK guard the HID
    // glue uses around its endpoint calls.
    pm = __get_PRIMASK();
    __disable_irq();
    if (usbd_ep_write(&udev, USB_CDC_SB_EP, &ntf, sizeof(ntf)) >= 0) {
        cdc_err_bits &= ~err; // only the bits that actually went out
        cdc_state_sent = state;
        semaphore_signal(&cdc_ntf_busy);
    }
    __set_PRIMASK(pm);
}

void cdc_ctrl_xfer(usbd_device *dev, uint8_t event, uint8_t ep) {
    if (usbd_evt_eptx == event) {
        semaphore_clear(&cdc_ntf_busy); // collected, so cdc_poll() may send again
    }
}

void cdc_data_xfer(usbd_device *dev, uint8_t event, uint8_t ep) {
    uint8_t buf[USB_EPD_SIZE];
    ssize_t len = 0;

    switch (event) {
        case usbd_evt_eptx:
            // Peek, then commit only if the endpoint accepted the data: a
            // plain read would discard the bytes even when ep_write refuses
            // them, and they would be gone from both places.
            len = ringbuf_peek(&cdc_rx_buf, buf, sizeof(buf));
            int wlen = usbd_ep_write(dev, ep, buf, (uint16_t)len);
            if (wlen >= 0) {
                ringbuf_skip(&cdc_rx_buf, (size_t)wlen);
            } else {
                usbd_ep_unstall(dev, ep);
            }
            return;

        case usbd_evt_eprx:
            if (ringbuf_available(&cdc_tx_buf) < USB_EPD_SIZE) return; // Backpressure the host
            len = usbd_ep_read(dev, ep, buf, sizeof(buf));
            if (len <= 0) return;
            ringbuf_write(&cdc_tx_buf, buf, len);
            // Not while a break owns the pin: the bytes would shift out into a
            // disconnected TX and be lost. cdc_break_release() restarts the
            // sender once the pin is back on the USART.
            if (!semaphore_signalled(&cdc_breaking)) {
                USART2->CR1 |= USART_CR1_TXEIE;
            }
            return;
    }
}

void USART2_IRQHandler(void) {
    uint32_t isr = USART2->ISR; // Read ISR once to avoid multiple reads

    // PE, FE, NE and ORE are all cleared by reading RDR, so they have to be
    // taken from this snapshot before that happens.
    if (isr & (USART_ISR_RXNE | USART_ISR_ORE | USART_ISR_FE | USART_ISR_PE | USART_ISR_NE)) {
        uint16_t data = USART2->RDR;
        uint16_t state = 0;

        if (isr & (USART_ISR_FE | USART_ISR_NE)) state |= USB_CDC_STATE_FRAMING; // CDC has no noise bit
        if (isr & USART_ISR_PE) state |= USB_CDC_STATE_PARITY;
        if (isr & USART_ISR_ORE) state |= USB_CDC_STATE_OVERRUN;
        cdc_err_bits |= state;

        if (isr & USART_ISR_RXNE) {
            if (cdc_line.bParityType != USB_CDC_NO_PARITY) data &= ~(1 << cdc_line.bDataBits);
            ringbuf_putchar(&cdc_rx_buf, data);
        }
    }

    if (isr & USART_ISR_TXE) {
        int ch = ringbuf_getchar(&cdc_tx_buf);
        if (ch < 0) {
            USART2->CR1 &= ~USART_CR1_TXEIE;
        } else {
            if (cdc_line.bParityType == USB_CDC_MARK_PARITY) ch |= 1 << cdc_line.bDataBits;
            if (cdc_line.bParityType == USB_CDC_SPACE_PARITY) ch &= ~(1 << cdc_line.bDataBits);
            USART2->TDR = ch;
        }
    }
}
