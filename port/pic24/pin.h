/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/**
 * @file pin.h
 * @brief The `pin` command's PIC24 port (opt/pin.h): the PIC24FJ GA6xx / GB6xx 64-pin chips.
 *
 * Owns Timer4 and its interrupt (IPL 1: ADC sampling every 250 us once an adc/rms point
 * exists), the ADC (12 bit, AVDD/AVSS), OC1 and OC2 (pwm points) and their PPS outputs.
 * @code
 * pin_initialize(&board_caps, pin_pic24_port(FCY));
 * system("/boot/rc");             // its `pin` lines; pwm points map their pins (PPS)
 * pin_pic24_lock_pps();           // then lock PPS (IOL1WAY: until reset)
 * @endcode
 */

#ifndef LETS_PIC24_PIN_H
#define LETS_PIC24_PIN_H

#include "../../opt/pin.h"

/** @brief The port for the instruction clock @p fcy (Hz: OC PWM periods, the sampling timer). */
const pin_port_t *pin_pic24_port(unsigned long fcy);

/** @brief Locks PPS (IOLOCK 1) once the startup script made its pwm points. */
void pin_pic24_lock_pps(void);

#endif /* LETS_PIC24_PIN_H */
