/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/**
 * @file pin.h
 * @brief Pins: an I/O point (a GPIO pin, an ADC, a PWM output, ...) as a node, made in C or by a
 * line of the startup script.
 *
 * **The node** (opt/pin.c; was opt/gpa.c, whose names opt/gpa.h keeps). A pin_t ties a channel
 * number to the board's read and write functions and to a linear scale, so the point is read and
 * written in physical units (volts, degrees, 0/1, ...) as one float:
 *
 *     value = (raw - read_offset) x read_k            (read)
 *     raw   = (value - write_offset) x write_k        (write)
 *
 * Registered as a node, the point is used from C with read() and write() of one float, from
 * ArgScript with `get` / `put`, and from the shell:
 *
 *     pot -i -s                     prints the value once
 *     pot -i -l <delay> <delta>     a task that prints the value when it changes by delta, or
 *                                   every delay s
 *     led1 -o <n> <delay> <value> [<delay> <value> ...]
 *                                   a task that writes the sequence n times (n < 0: forever),
 *                                   waiting delay s before each value
 *     pot -c -i <offset> <k>        sets the read scale
 *     led1 -c -o <offset> <k>       sets the write scale
 *     pot -help
 *
 * The tasks are named after the node, so `kill <node>` stops them.
 *
 * @code
 * static pin_t pot = {
 *         .channel = 0,
 *         .read = analog_read,          // int analog_read(int channel)
 *         .read_k = 3.3f / 4096,        // counts to volts
 * };
 * pin_register_node("pot", &pot);
 * @endcode
 *
 * **The `pin` command** (opt/pinio.c): one firmware image on several boards creates its points at
 * run time, from the lines of its startup script, instead of compiling them in:
 *
 *     pin NAME PIN in [pu|pd]              digital input (0/1)
 *     pin NAME PIN out [0|1] [od]          digital output, its first value (0 when left out)
 *     pin NAME PIN adc [K [OFFSET]]        analog input: (volts - OFFSET) x K
 *     pin NAME PIN rms [MS [K]]            AC: RMS volts about the mean over MS ms (default
 *                                          200, 20-2000), x K
 *     pin NAME PIN pwm HZ                  PWM output (125-100000 Hz): duty 0..1
 *     pin NAME PIN bus N [VALUE] [od]      N pins from PIN up (one port) as one output
 *                                          0..2^N-1, written in one latch write
 *     pin NAME PIN bus N in [pu|pd]        the same N pins as one input 0..2^N-1, read from
 *                                          the PORT register in one read; no write (refused,
 *                                          as for an in point); pu/pd on every pin
 *     pin                                  the points and their values
 *
 * PIN is a port pin, e.g. RE0 or rb10. Each point becomes the pin node /dev/NAME (above). What
 * decides is plain C (no MCU: host-tested): the pin must be one the board lets scripts use
 * (pin_caps_t, a board file), analog for adc/rms, remappable for pwm, and not taken by another
 * point. The registers are the MCU port's (pin_port_t: port/pic24/pin.c for the PIC24FJ GA6xx).
 *
 * @code
 * pin_initialize(&board_caps, pin_pic24_port(FCY));     // registers the `pin` command
 * @endcode
 */

#ifndef LETS_PIN_H
#define LETS_PIN_H

#include <stdint.h>

/* ------------------------------- the node -------------------------------- */

/** One I/O point. Leave read or write NULL for an output or input only. */
typedef struct {
	int channel;			      /**< Passed to read and write. */
	int (*write)(int channel, int value); /**< Sets the raw value, < 0 on error. */
	int (*read)(int channel);	      /**< Returns the raw value. */
	float write_k;			      /**< Raw units per physical unit (write). */
	float write_offset;		      /**< Physical value written as raw 0. */
	float read_k;			      /**< Physical units per raw unit (read). */
	float read_offset;		      /**< Raw value read as 0. */
} pin_t;

/**
 * @brief Creates the node @p name for the point @p pin (kept: static memory).
 * @return 0, or -1 on a NULL argument or when the node can't be created.
 */
int pin_register_node(const char *name, pin_t *pin);

/**
 * @brief The node's write: one float from @p buffer, scaled, to the point.
 * @return @p length (0 for 0 bytes), or -1 on an error, a point without write, or fewer
 * bytes than a float.
 */
int pin_node_write(void *args, void *buffer, unsigned int length);

/**
 * @brief The node's read: the point, scaled, into one float at @p buffer.
 * @return @p length, or -1 on an error or a point without read.
 */
int pin_node_read(void *args, void *buffer, unsigned int length);

/** @brief The node's shell command (see the file comment). */
int pin_node_execute(void *args, int argc, char *argv[]);

/* ------------------------- points made at run time ------------------------- */

#ifndef PIN_PORTS
#define PIN_PORTS    7	 /**< Ports A..G (a board with more ports, e.g. A..J of a GB412: -DPIN_PORTS=10). */
#endif
#define PIN_NAME_MAX 11u /**< A point's name, without the 0. */
#define PIN_NONE     0xFFu

#ifndef PIN_MAX
#define PIN_MAX 16 /**< Points the `pin` command can make (static, ~60 B each). */
#endif

/** A point's mode. */
enum { PIN_MODE_IN = 1, PIN_MODE_OUT, PIN_MODE_ADC, PIN_MODE_RMS, PIN_MODE_PWM, PIN_MODE_BUS };

#define PIN_F_PU   0x01u /**< Weak pull-up. */
#define PIN_F_PD   0x02u /**< Weak pull-down. */
#define PIN_F_OD   0x04u /**< Open drain. */
#define PIN_F_HIGH 0x08u /**< An output's first value is 1. */
#define PIN_F_IN   0x10u /**< bus: an input (`bus N in`): PORT read, never written; PU/PD apply. */

/** What a board lets its scripts use (a board file, e.g. the module's caps.c). */
typedef struct {
	uint16_t usable[PIN_PORTS];		  /**< Pins a script may take, a bit per pin (A..). */
	uint16_t analog[PIN_PORTS];		  /**< Of those, with an ADC input. */
	uint8_t (*an)(uint8_t port, uint8_t bit); /**< ADC channel of an analog pin. */
	uint8_t (*rp)(uint8_t port, uint8_t bit); /**< PPS RPn of a pin, PIN_NONE: none. */
	uint8_t pwm_units;			  /**< Output compare units for pwm points (OC1..). */
	float vref;				  /**< ADC full scale, V. */
	uint16_t adc_max;			  /**< ADC counts at vref (4095: 12 bit). */
} pin_caps_t;

/** A point made by a line. */
typedef struct {
	char name[PIN_NAME_MAX + 1];
	uint8_t mode;	/**< PIN_MODE_*. */
	uint8_t port;	/**< 0 = A. */
	uint8_t bit;
	uint8_t flags;	/**< PIN_F_*. */
	uint8_t an;	/**< adc, rms: ADC channel. */
	uint8_t rp;	/**< pwm: RPn. */
	uint8_t unit;	/**< pwm: output compare unit 0... */
	uint8_t width;	/**< bus: pins (1 for the others). */
	uint16_t arg;	/**< rms: window ms; bus: its first value (0 for an input bus). */
	float k;	/**< adc, rms: (volts - offset) x k; pwm: Hz. */
	float offset;
} pin_point_t;

/** The points of a board (the caller's memory). */
typedef struct {
	const pin_caps_t *caps;
	pin_point_t *pt;
	uint8_t max;
	uint8_t n;
	uint16_t taken[PIN_PORTS];
	uint8_t pwm_used; /**< OC units taken, a bit each. */
} pin_set_t;

/** What the `pin` command needs from an MCU port (port/pic24/pin.c). */
typedef struct {
	int (*setup)(const pin_point_t *pt);	      /**< 0, -1 the port can't. */
	int (*read)(const pin_point_t *pt);	      /**< Raw: 0/1, ADC counts, RMS x 16, duty 1/1000. */
	int (*write)(const pin_point_t *pt, int raw); /**< Outputs: 0, -1 refused. */
	void (*release)(const pin_point_t *pt);	      /**< A plain input again. */
	/** 1: setup() and read() know a bus with PIN_F_IN (inputs, PORT). 0 (a port written before
	    it, left out of its initializer): `bus N in` is refused, as such a port would set the
	    pins up as outputs. */
	uint8_t bus_in;
} pin_port_t;

/**
 * @brief The `pin` command for the board's pins (@p caps) on the MCU @p port: PIN_MAX points at
 * most, in static memory, each a pin node.
 * @return 0, -1 the command can't be registered.
 */
int pin_initialize(const pin_caps_t *caps, const pin_port_t *port);

/**
 * @brief The pin @p pin ("RF5") is a driver's (e.g. SPI1's SCK, SDO, SDI): no point can take it.
 * Call after pin_initialize(). @return 0, -1 not a pin name or a point has it.
 */
int pin_claim(const char *pin);

/** @brief The `pin` command's points (for a board that looks at them, and for tests). */
pin_set_t *pin_points(void);

/* the library under the command: plain C, no MCU, no kernel */

/** @brief Empties @p p: points at @p pt (@p max of them) for the board @p caps. */
void pin_set_init(pin_set_t *p, const pin_caps_t *caps, pin_point_t *pt, uint8_t max);

/** @brief "RE0", "rb10" -> port 4, bit 0. @return 0, -1 not a pin name. */
int pin_parse(const char *s, uint8_t *port, uint8_t *bit);

/**
 * @brief A point from the words NAME PIN MODE [ARGS] (the command's words after `pin`).
 * @return its index, -1 refused with *why set.
 */
int pin_add(pin_set_t *p, int argc, char *const argv[], const char **why);

/** @brief The point named @p name, -1 none. */
int pin_find(const pin_set_t *p, const char *name);

/** @brief The last point added goes again (its setup failed). */
void pin_drop_last(pin_set_t *p);

/**
 * @brief An adc/rms/pwm point's scale as pin_t takes it: physical units per raw unit and the raw
 * zero (value = (raw - offset) x k). rms raw is RMS counts x 16, pwm raw the duty in 1/1000.
 */
void pin_scale(const pin_set_t *p, const pin_point_t *pt, float *k, float *raw_offset);

/** @brief The pins of a point on its port, a bit each (a bus: width pins from bit). */
uint16_t pin_point_mask(const pin_point_t *pt);

/** @brief "NAME RE0 out 0" style text of a point (the command without arguments). */
int pin_describe(const pin_point_t *pt, char *buf, unsigned int size);

/** RMS about the mean of ADC samples taken one by one. */
typedef struct {
	uint16_t n; /**< At most 65535 samples. */
	uint32_t sum;
	uint64_t sq;
} pin_acc_t;

static inline void pin_acc_add(pin_acc_t *a, uint16_t v)
{
	a->n++;
	a->sum += v;
	a->sq += (uint64_t)v * v;
}

/** @brief The RMS about the mean x 16 (0 with fewer than 2 samples). */
uint16_t pin_acc_rms16(const pin_acc_t *a);

/** @brief The same over @p n samples in memory. */
uint16_t pin_rms16(const uint16_t *s, unsigned int n);

/** @brief A pwm duty 0..1 as compare counts for a period register of @p period. */
uint16_t pin_duty(float duty, uint16_t period);

#endif /* LETS_PIN_H */
