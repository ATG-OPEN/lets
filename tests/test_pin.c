/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/*
 * Pins on a PC (opt/pin.h): the library's rules and math (from drn-boards common/pinio's test),
 * the `pin` command on the kernel with a fake MCU port, the nodes it makes, the old gpa names
 * (opt/gpa.h); and the SPI node (vfs/dev/spidev.h) with a pin node as its chip select, driven
 * from C and from ArgScript (send / recv / take), and ArgScript's recv on a stream node that
 * gets its bytes later (poll() wakes the script).
 */
#include "../kernel/task.h"
#include "../kernel/alloc.h"
#include "../bin/shell.h"
#include "../vfs/vfs.h"
#include "../vfs/dev/spidev.h"
#include "../opt/gpa.h"
#include "../argscript/argscript.h"

#include <math.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

LETS_STORAGE(0, 40, 0, 0, 0, 8192);

extern const pin_caps_t test_caps;

static int fails, checks;

#define CHECK(c)                                                                     \
	do {                                                                         \
		checks++;                                                            \
		if (!(c)) {                                                          \
			fails++;                                                     \
			fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
		}                                                                    \
	} while (0)

static uint64_t fake_us = 1000000u;

static uint64_t fake_clock(void)
{
	return fake_us += 50u;
}

/* ------------------------------ the library ------------------------------ */

static pin_set_t p;
static pin_point_t pts[40];

static int add(const char *line, const char **why)
{
	char buf[128], *argv[16];
	int argc = 0;

	strncpy(buf, line, sizeof(buf) - 1);
	buf[sizeof(buf) - 1] = 0;
	for (char *t = strtok(buf, " \t"); t && argc < 16; t = strtok(NULL, " \t"))
		argv[argc++] = t;
	return pin_add(&p, argc, argv, why);
}

static void parse(void)
{
	uint8_t port, bit;

	CHECK(pin_parse("RE0", &port, &bit) == 0 && port == 4 && bit == 0);
	CHECK(pin_parse("rb10", &port, &bit) == 0 && port == 1 && bit == 10);
	CHECK(pin_parse("RG15", &port, &bit) == 0 && port == 6 && bit == 15);
	CHECK(pin_parse("RB16", &port, &bit) < 0);
	CHECK(pin_parse("RH1", &port, &bit) < 0);
	CHECK(pin_parse("RE", &port, &bit) < 0);
	CHECK(pin_parse("E0", &port, &bit) < 0);
	CHECK(pin_parse("RE0x", &port, &bit) < 0);
	CHECK(pin_parse(NULL, &port, &bit) < 0);
}

static void rules(void)
{
	const char *why;
	int i;

	pin_set_init(&p, &test_caps, pts, 40);
	/* the module's own pins are not a script's */
	CHECK(add("u1tx RD9 out", &why) < 0 && strstr(why, "not free"));
	CHECK(add("swap1 RF3 out", &why) < 0);
	CHECK(add("pgd RB0 in", &why) < 0);
	CHECK(add("sosc RC13 in", &why) < 0);
	CHECK(add("x RE0", &why) < 0 && strstr(why, "usage"));
	CHECK(add("x RE0 led", &why) < 0 && strstr(why, "usage"));
	/* a pin once */
	CHECK((i = add("ch1 RE0 out", &why)) == 0);
	CHECK(pts[i].mode == PIN_MODE_OUT && !(pts[i].flags & PIN_F_HIGH));
	CHECK(add("ch1b RE0 in", &why) < 0 && strstr(why, "taken"));
	CHECK(add("ch1 RE1 out", &why) < 0 && strstr(why, "name"));
	/* outputs start at 0 unless told */
	CHECK((i = add("ch2 RE1 out 1 od", &why)) >= 0 && (pts[i].flags & PIN_F_HIGH) && (pts[i].flags & PIN_F_OD));
	CHECK(add("x RE2 out 2", &why) < 0);
	CHECK((i = add("in1 RB5 in pd", &why)) >= 0 && (pts[i].flags & PIN_F_PD));
	CHECK(add("in2 RB4 in pu pd", &why) < 0);
	CHECK(add("in2 RB4 in up", &why) < 0);
	/* analog only where there is an ADC input; the channel is ANn of RBn */
	CHECK(add("a RE3 adc", &why) < 0 && strstr(why, "analog"));
	CHECK((i = add("vbus RB4 adc 11 0", &why)) >= 0 && pts[i].an == 4 && pts[i].k == 11.0f);
	CHECK((i = add("cur RB10 rms 20 30", &why)) >= 0 && pts[i].an == 10 && pts[i].arg == 20 && pts[i].k == 30.0f);
	CHECK(add("r2 RB9 rms 5", &why) < 0);
	CHECK(add("r2 RB9 rms 3000", &why) < 0);
	CHECK(add("r3 RB9 adc 0", &why) < 0);
	CHECK(add("r4 RB9 adc x", &why) < 0);
	/* pwm on RP pins, two OC units */
	CHECK(add("p0 RE4 pwm 1000", &why) < 0 && strstr(why, "RPn"));
	CHECK((i = add("p1 RB6 pwm 1000", &why)) >= 0 && pts[i].rp == 6 && pts[i].unit == 0);
	CHECK((i = add("p2 RB7 pwm 20000", &why)) >= 0 && pts[i].rp == 7 && pts[i].unit == 1);
	CHECK(add("p3 RB8 pwm 1000", &why) < 0 && strstr(why, "OC"));
	CHECK(add("p4 RB8 pwm 50", &why) < 0);
	/* a failed setup gives its pin and unit back */
	pin_drop_last(&p);
	CHECK((i = add("p3 RB8 pwm 1000", &why)) >= 0 && pts[i].unit == 1);
	/* names */
	CHECK(add("name_too_long RE5 in", &why) < 0);
	CHECK(add("eleven_char RE5 in", &why) >= 0);
	pin_drop_last(&p);
	CHECK(add("-x RE5 in", &why) < 0);
	CHECK(pin_find(&p, "vbus") >= 0 && pin_find(&p, "nope") < 0);
	/* bus: N pins of one port as one output, all free, its first value */
	CHECK(add("pe RE2 bus 8", &why) < 0 && strstr(why, "free"));	 /* RE2..RE9: RE8 not free */
	CHECK(add("pe RB11 bus 8", &why) < 0 && strstr(why, "N"));	 /* past bit 15 */
	CHECK(add("pe RE2 bus 3 9", &why) < 0);				 /* 9 > 2^3 - 1 */
	CHECK(add("pe RE2 bus 2.5", &why) < 0);
	CHECK(add("pe RE1 bus 2", &why) < 0 && strstr(why, "taken")); /* RE1 is ch2's */
	CHECK(add("wide RB0 bus 16", &why) < 0 && add("wide RB0 bus 16 in", &why) < 0);   /* 15 at most */
	CHECK((i = add("pe RE2 bus 2 3", &why)) >= 0 && pts[i].mode == PIN_MODE_BUS && pts[i].width == 2 &&
	      pts[i].arg == 3 && pin_point_mask(&pts[i]) == 0x000Cu && (p.taken[4] & 0x000Cu) == 0x000Cu);
	pin_drop_last(&p);
	CHECK((p.taken[4] & 0x000Cu) == 0);
	/* bus in: N pins read as one value; pu/pd only with in, od and VALUE not with it */
	CHECK((i = add("pi RE2 bus 4 in pu", &why)) >= 0 && pts[i].mode == PIN_MODE_BUS && pts[i].width == 4 &&
	      (pts[i].flags & (PIN_F_IN | PIN_F_PU)) == (PIN_F_IN | PIN_F_PU) && !(pts[i].flags & PIN_F_PD) &&
	      pts[i].arg == 0 && (p.taken[4] & 0x003Cu) == 0x003Cu);
	pin_drop_last(&p);
	CHECK((i = add("pi RE2 bus 4 in", &why)) >= 0 && (pts[i].flags & PIN_F_IN) && !(pts[i].flags & (PIN_F_PU | PIN_F_PD)));
	pin_drop_last(&p);
	CHECK(add("pi RE2 bus 4 in od", &why) < 0 && strstr(why, "in [pu|pd]"));
	CHECK(add("pi RE2 bus 4 in 3", &why) < 0);
	CHECK(add("pi RE2 bus 4 3 in", &why) < 0);
	CHECK(add("pi RE2 bus 4 pu", &why) < 0);
	CHECK(add("pi RE2 bus 4 od pd", &why) < 0);
	CHECK(add("pi RE2 bus 4 in pu pd", &why) < 0 && strstr(why, "not both"));
	CHECK(add("pi RE1 bus 4 in", &why) < 0 && strstr(why, "taken")); /* RE1 is ch2's */
	CHECK((p.taken[4] & 0x003Cu) == 0);
	/* number words: decimal, sign, exponent; not hex or trailing text */
	CHECK((i = add("ve RB9 adc 2e1 -0.5", &why)) >= 0 && pts[i].k == 20.0f && pts[i].offset == -0.5f);
	pin_drop_last(&p);
	CHECK(add("ve RB9 adc 0x10", &why) < 0 && add("ve RB9 adc 2v", &why) < 0 && add("ve RB9 adc -", &why) < 0);
	/* full */
	pin_set_init(&p, &test_caps, pts, 1);
	CHECK(add("a RE0 out", &why) == 0 && add("b RE1 out", &why) < 0 && strstr(why, "room"));
}

static void math(void)
{
	uint16_t s[200];
	float k, off;
	char line[96];
	const char *why;
	int i;

	/* a sine of amplitude 1000 counts about 2048: RMS 707.1 x 16 = 11314 */
	for (i = 0; i < 200; i++)
		s[i] = (uint16_t)lround(2048.0 + 1000.0 * sin(2.0 * M_PI * i / 200.0));
	CHECK(abs((int)pin_rms16(s, 200) - 11314) <= 4);
	for (i = 0; i < 200; i++)
		s[i] = 1234;
	CHECK(pin_rms16(s, 200) == 0);
	CHECK(pin_rms16(s, 1) == 0);
	/* full scale square wave 0/4095: RMS 2047.5 */
	for (i = 0; i < 200; i++)
		s[i] = (i & 1) ? 4095 : 0;
	CHECK(abs((int)pin_rms16(s, 200) - 32760) <= 1);

	CHECK(pin_duty(0.5f, 999) == 500);
	CHECK(pin_duty(0.0f, 999) == 0);
	CHECK(pin_duty(-1.0f, 999) == 0);
	CHECK(pin_duty(NAN, 999) == 0);
	CHECK(pin_duty(1.0f, 999) == 1000);

	pin_set_init(&p, &test_caps, pts, 40);
	i = add("v RB5 adc 11", &why);
	pin_scale(&p, &pts[i], &k, &off);
	/* 2048 counts = 1.6504 V, x 11 = 18.15 */
	CHECK(fabsf((2048.0f - off) * k - 18.155f) < 0.01f);
	i = add("v2 RB4 adc 2 1.65", &why);
	pin_scale(&p, &pts[i], &k, &off);
	CHECK(fabsf((2048.0f - off) * k - 0.0008f) < 0.01f);
	i = add("r RB3 rms 20 100", &why);
	pin_scale(&p, &pts[i], &k, &off);
	CHECK(fabsf(11314.0f * k - 57.0f) < 0.1f); /* 707.1 counts = 0.5698 V x 100 */
	pin_describe(&pts[i], line, sizeof(line));
	CHECK(strstr(line, "rms") && strstr(line, "AN3") && strstr(line, "RB3"));
	i = add("o RE7 out 1 od", &why);
	pin_describe(&pts[i], line, sizeof(line));
	CHECK(strstr(line, "out 1 od") != NULL);
	i = add("bi RD4 bus 4 in pu", &why);
	pin_describe(&pts[i], line, sizeof(line));
	CHECK(strstr(line, "bus 4 pins in pu") != NULL);
	i = add("bo RE2 bus 2 od", &why);
	pin_describe(&pts[i], line, sizeof(line));
	CHECK(strstr(line, "bus 2 pins od") != NULL && strstr(line, " in") == NULL);
}

/* ----------------------------- a fake MCU port ----------------------------- */

static uint16_t lat[PIN_PORTS], tris[PIN_PORTS] = {0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF};
static uint16_t portv[PIN_PORTS], pulls[PIN_PORTS]; /* the pins' levels (PORT), pulled-up pins */
static int duty[2], setups, releases, refuse_setup;
static int cs_writes; /* writes of the chip select pin (RB14) */

static int fp_setup(const pin_point_t *pt)
{
	uint16_t m = pin_point_mask(pt);

	setups++;
	if (refuse_setup)
		return -1;
	if (pt->mode == PIN_MODE_BUS && (pt->flags & PIN_F_IN)) {
		/* as port/pic24/pin.c: inputs, the latch untouched, the pull asked for */
		tris[pt->port] |= m;
		pulls[pt->port] = (pt->flags & PIN_F_PU) ? (uint16_t)(pulls[pt->port] | m) : (uint16_t)(pulls[pt->port] & ~m);
		return 0;
	}
	if (pt->mode == PIN_MODE_OUT || pt->mode == PIN_MODE_BUS) {
		uint16_t v = (pt->mode == PIN_MODE_BUS) ? (uint16_t)(pt->arg << pt->bit) : (pt->flags & PIN_F_HIGH) ? m : 0;

		lat[pt->port] = (uint16_t)((lat[pt->port] & ~m) | (v & m));
		tris[pt->port] &= (uint16_t)~m;
	}
	return 0;
}

static int fp_read(const pin_point_t *pt)
{
	switch (pt->mode) {
	case PIN_MODE_OUT:
		return (lat[pt->port] >> pt->bit) & 1;
	case PIN_MODE_BUS:
		return (((pt->flags & PIN_F_IN) ? portv[pt->port] : lat[pt->port]) & pin_point_mask(pt)) >> pt->bit;
	case PIN_MODE_ADC:
		return 2048;
	case PIN_MODE_RMS:
		return 11314;
	case PIN_MODE_PWM:
		return duty[pt->unit];
	}
	return 1; /* in */
}

static int fp_write(const pin_point_t *pt, int raw)
{
	uint16_t m = pin_point_mask(pt);

	if (pt->mode == PIN_MODE_PWM) {
		duty[pt->unit] = raw;
		return 0;
	}
	if (pt->mode == PIN_MODE_BUS && !(pt->flags & PIN_F_IN)) {
		lat[pt->port] = (uint16_t)((lat[pt->port] & ~m) | (((uint16_t)raw << pt->bit) & m));
		return 0;
	}
	if (pt->mode != PIN_MODE_OUT)
		return -1;
	if (pt->port == 1 && pt->bit == 14)
		cs_writes++;
	lat[pt->port] = (uint16_t)(raw > 0 ? (lat[pt->port] | m) : (lat[pt->port] & ~m));
	return 0;
}

static void fp_release(const pin_point_t *pt)
{
	releases++;
	tris[pt->port] |= pin_point_mask(pt);
}

static const pin_port_t fake_port = {fp_setup, fp_read, fp_write, fp_release, 1};
/* a port from before bus_in (its initializer leaves it out: 0) */
static const pin_port_t old_port = {.setup = fp_setup, .read = fp_read, .write = fp_write, .release = fp_release};

static float get(const char *node)
{
	float v = -99.0f;
	int fd = open(node, O_RDONLY, 0);

	if (fd >= 0) {
		if (read(fd, &v, sizeof(v)) != sizeof(v))
			v = -98.0f;
		close(fd);
	}
	return v;
}

static int put(const char *node, float v)
{
	int fd = open(node, O_WRONLY, 0), r;

	if (fd < 0)
		return -1;
	r = (int)write(fd, &v, sizeof(v));
	close(fd);
	return r;
}

/* the board's C points, under the old names */
static int old_read(int ch)
{
	return ch * 10;
}

static gpa_t old_point = {.channel = 7, .read = old_read, .read_k = 0.5f};

static void command(void)
{
	CHECK(pin_initialize(&test_caps, &fake_port) == 0);
	CHECK(system("pin led1 RE0 out 1") == 0 && (lat[4] & 1) && !(tris[4] & 1));
	CHECK(get("/dev/led1") == 1.0f && put("/dev/led1", 0.0f) == 4 && !(lat[4] & 1));
	CHECK(system("pin vin RB5 adc 11") == 0 && fabsf(get("/dev/vin") - 18.155f) < 0.01f);
	CHECK(put("/dev/vin", 1.0f) < 0); /* an input */
	CHECK(system("pin cur RB10 rms 100 30") == 0 && fabsf(get("/dev/cur") - 17.1f) < 0.1f);
	CHECK(system("pin fan RB6 pwm 1000") == 0 && put("/dev/fan", 0.25f) == 4 && duty[0] == 250 &&
	      fabsf(get("/dev/fan") - 0.25f) < 0.001f);
	CHECK(system("pin pe RE2 bus 3 5") == 0 && ((lat[4] >> 2) & 7) == 5 && put("/dev/pe", 2.0f) == 4 &&
	      ((lat[4] >> 2) & 7) == 2 && get("/dev/pe") == 2.0f);
	CHECK(system("pin in1 RB2 in pu") == 0 && get("/dev/in1") == 1.0f);
	/* an input bus: RD4..RD7 read together from PORT, pulled up, never written */
	portv[3] = 0x00A5u;
	CHECK(system("pin bi RD4 bus 4 in pu") == 0 && (tris[3] & 0x00F0u) == 0x00F0u && (pulls[3] & 0x00F0u) == 0x00F0u);
	CHECK(get("/dev/bi") == 10.0f && put("/dev/bi", 3.0f) < 0 && system("bi 3") == -1 && get("/dev/bi") == 10.0f);
	CHECK(system("bi") == 0 && (lat[3] & 0x00F0u) == 0);
	CHECK(system("pin bx RE5 bus 2 in od") == -1 && open("/dev/bx", O_RDONLY, 0) < 0);
	/* refused: nothing made */
	CHECK(system("pin led1 RE1 out") == -1 && system("pin x RE0 in") == -1 && system("pin x RD9 out") == -1);
	CHECK(open("/dev/x", O_RDONLY, 0) < 0);
	/* the port can't: the pin is free again */
	refuse_setup = 1;
	releases = 0;
	CHECK(system("pin bad RE7 out") == -1 && releases == 1);
	refuse_setup = 0;
	CHECK(system("pin good RE7 out") == 0);
	/* the node's own commands */
	CHECK(system("led1 -c -o 0 1") == 0 && system("vin -i -s") == 0);
	/* NAME and NAME VALUE (as a val node): read, write; an input refuses; not a number refused */
	CHECK(system("led1 1") == 0 && (lat[4] & 1) && system("led1") == 0 && system("led1 0") == 0 && !(lat[4] & 1));
	CHECK(system("fan 0.5") == 0 && duty[0] == 500 && system("vin") == 0 && system("vin 3") == -1);
	CHECK(system("led1 on") == -1 && system("led1 1x") == -1 && !(lat[4] & 1));
	CHECK(system("led1 1") == 0 && system("led1 -h") == 0 && (lat[4] & 1) && system("led1 0") == 0);
	/* a driver's pins (SPI1's) */
	CHECK(pin_claim("RF5") == 0 && pin_claim("rf5") == -1 && pin_claim("RE0") == -1 && pin_claim("X1") == -1);
	CHECK(system("pin sck RF5 out") == -1);
	/* the list, help */
	CHECK(system("pin") == 0 && system("pin -h") == 0 && system("pin -x") == -1);
	CHECK(pin_points()->n == 8);
	/* PIN_MAX (10 in this test); the last one the SPI chip's select */
	CHECK(system("pin p8 RE6 out") == 0 && system("pin cs3 RB14 out 1") == 0 && system("pin p9 RE5 out") == -1);
	/* a point declared in C under the old names */
	CHECK(gpa_register_node("old", &old_point) == 0 && get("/dev/old") == 35.0f);
	CHECK(gpa_register_node(NULL, &old_point) == -1);
}

/* --------------------------------- SPI ---------------------------------- */

static uint8_t seen[64], seen_n;
static int seen_cs_low, sel_calls;
static unsigned long set_hz;
static int set_mode = -1;

/* a chip that answers each byte with its complement; RB14 is its select (low: selected) */
static uint8_t fake_exchange(uint8_t b)
{
	if (seen_n < sizeof(seen))
		seen[seen_n++] = b;
	seen_cs_low += !(lat[1] & (1u << 14));
	return (uint8_t)~b;
}

static void fake_select(bool on)
{
	sel_calls++;
}

static int fake_setup(unsigned long hz, int mode)
{
	if (hz > 8000000ul)
		return -1;
	set_hz = hz;
	set_mode = mode;
	return 0;
}

static spidev_t spi1 = {.spi = {fake_select, fake_exchange}, .setup = fake_setup};

static void spi(void)
{
	uint8_t tx[40], rx[40];
	int fd;

	CHECK(spidev_register("spi1", &spi1) == 0 && spidev_register(NULL, &spi1) == -1);
	/* the bus's own select */
	fd = open("/dev/spi1", O_RDWR, 0);
	CHECK(fd >= 0 && write(fd, "\x01\x02", 2) == 2 && sel_calls == 2);
	CHECK(read(fd, rx, sizeof(rx)) == 2 && rx[0] == 0xFE && rx[1] == 0xFD && read(fd, rx, sizeof(rx)) == 0);
	/* a pin node as chip select */
	CHECK(system("spi1 -c /dev/cs3 -s 2000000 -m 3") == 0 && set_hz == 2000000ul && set_mode == 3);
	CHECK(system("spi1") == 0);
	CHECK(system("spi1 -m 4") == -1 && system("spi1 -s 9000000") == -1 && set_hz == 2000000ul);
	CHECK(system("spi1 -c /dev/nothing") == -1 && system("spi1 -x 1") == -1 && system("spi1 -c") == -1);
	CHECK(system("spi1 -c cs3") == 0); /* a node by its name */
	seen_n = 0;
	seen_cs_low = 0;
	cs_writes = 0;
	sel_calls = 0;
	CHECK(write(fd, "\x9f\x00\x00", 3) == 3 && seen_n == 3 && seen[0] == 0x9F && seen_cs_low == 3);
	CHECK((lat[1] & (1u << 14)) && cs_writes == 2 && sel_calls == 0); /* low, then high again */
	CHECK(read(fd, rx, 2) == 2 && rx[0] == 0x60 && rx[1] == 0xFF && read(fd, rx, 2) == 0);
	/* longer than SPIDEV_MAX: all sent, the first kept */
	memset(tx, 0x0F, sizeof(tx));
	CHECK(write(fd, tx, sizeof(tx)) == (int)sizeof(tx) && read(fd, rx, sizeof(rx)) == SPIDEV_MAX && rx[0] == 0xF0);
	close(fd);
	CHECK(system("spi1 -c -") == 0);
}

/* ----------------------- ArgScript on the real kernel ----------------------- */

/* what the scripts write: `write /dev/res TEXT` */
static char res[256];

static int res_write(void *args, void *buffer, unsigned int length)
{
	size_t n = strlen(res);

	if (n + length >= sizeof(res))
		return -1;
	memcpy(res + n, buffer, length);
	res[n + length] = '\0';
	return (int)length;
}

static const vfs_handler_t res_node = {.write_handler = res_write};

/* a stream node (as a tty): bytes come at a time (a feeder task), read takes those there; its
   poll handler tells */
static uint8_t line_b[32];
static unsigned int line_n, line_reads;

static int line_read(void *args, void *buffer, unsigned int length)
{
	unsigned int n = (line_n < length) ? line_n : length;

	line_reads++;
	memcpy(buffer, line_b, n);
	memmove(line_b, line_b + n, line_n - n);
	line_n -= n;
	return (int)n;
}

static int line_write(void *args, void *buffer, unsigned int length)
{
	return (int)length;
}

static int line_poll(void *args, int events)
{
	return (line_n > 0) ? (events & POLLIN) : 0;
}

static const vfs_handler_t line_node = {.read_handler = line_read, .write_handler = line_write, .poll_handler = line_poll};

static int feeder(void *arg, uint64_t now)
{
	static int step;

	if (step++ == 0)
		return 30; /* the device answers in 30 ms */
	memcpy(line_b + line_n, "\x06\x07\x08\x09", 4);
	line_n += 4;
	return -1;
}

/* a stream that takes at most 16 bytes a write, and nothing every other write (netsh's full way) */
static char slow[2048];
static unsigned slow_n, slow_calls;

static int slow_write(void *args, void *buf, unsigned int n)
{
	(void)args;
	if (slow_calls++ & 1u)
		return 0;
	n = n < 16u ? n : 16u;
	n = n < sizeof(slow) - 1u - slow_n ? n : (unsigned)(sizeof(slow) - 1u - slow_n);
	memcpy(slow + slow_n, buf, n);
	slow_n += n;
	slow[slow_n] = 0;
	return (int)n;
}

static const vfs_handler_t slow_node = {.write_handler = slow_write};

static int task_named(const char *name)
{
	for (unsigned i = 0; i < task_table_max; i++)
		if (task_table[i].state != TASK_UNUSED && strcmp(task_table[i].info.name, name) == 0)
			return 1;
	return 0;
}

static int stage;
static uint64_t t0;

static int checks_task(void *arg, uint64_t now)
{
	if (stage == 0) {
		parse();
		rules();
		math();
		command();
		spi();
		CHECK(vfs_node_create("res", false, NULL, &res_node) >= 0);
		CHECK(vfs_node_create("line", false, NULL, &line_node) >= 0);
		CHECK(system("spi1 -c cs3") == 0);
		seen_n = 0;
		seen_cs_low = 0;
		CHECK(argscript_start("s1", "send /dev/spi1 0x9F 0 0 sum8\nrecv /dev/spi1 10\nwrite /dev/res $?\n"
					    "take a u8 @1\ntake b u16\nwrite /dev/res ,$a $b.\n") == 0);
		stage = 1;
		return 1;
	}
	if (stage == 1) {
		if (strchr(res, '.') == NULL && fake_us < 30000000u)
			return 1;
		CHECK(strcmp(res, "4,255 65376.") == 0 && seen[3] == 0x9F && seen_cs_low >= 4);
		res[0] = '\0';
		line_reads = 0;
		t0 = fake_us;
		task_create("feeder", feeder, NULL);
		CHECK(argscript_start("s2", "send /dev/line 1 2\nrecv /dev/line 500 4\nwrite /dev/res $?\n"
					    "take a u32\nwrite /dev/res ,$a\nrecv /dev/line 20 1\nwrite /dev/res ,$?.\n") == 0);
		stage = 2;
		return 1;
	}
	if (stage == 2) {
		if (strchr(res, '.') == NULL && fake_us < 30000000u)
			return 1;
		/* woken by the bytes, not reading in a loop: a few reads, ~30 ms + the 20 ms timeout */
		CHECK(strcmp(res, "4,101124105,-1.") == 0);
		CHECK(line_reads < 10);
		CHECK(fake_us - t0 > 45000u && fake_us - t0 < 200000u);
		fprintf(stderr, "pin: reads %u, %llu us\n", line_reads, (unsigned long long)(fake_us - t0));
		/* the list on a stream that takes little at a time: every point's line, none lost */
		CHECK(vfs_node_create("slow", false, NULL, &slow_node) >= 0);
		CHECK(system("pin > /dev/slow") == 0);
		stage = 3;
		return 1;
	}
	if (stage == 3) {
		if (task_named("pin") && fake_us < 60000000u)
			return 1;
		int lines = 0;

		for (char *p = slow; (p = strstr(p, " = ")) != NULL; p++)
			lines++;
		CHECK(lines == pin_points()->n && lines == 10);
		CHECK(strstr(slow, "bi              RD4   bus 4 pins in pu = 10\n") != NULL);
		CHECK(strstr(slow, "led1 ") == slow && strstr(slow, "cs3 ") != NULL && slow[slow_n - 1] == '\n');
		/* -o with a delay longer than an int of ms on a PIC24 (32.767 s): 40 s, then 1 (it
		   ended at once, nothing written, when the sleep was 40000 in 16 bits); slept in 30 s
		   pieces, here a second of fake time a call, so the end is within a second or so */
		CHECK(system("led1 0") == 0 && system("led1 -o 1 40 1") == 0 && task_named("led1"));
		t0 = fake_us;
		stage = 4;
		return 1;
	}
	if (stage == 4) {
		if (task_named("led1") && fake_us - t0 < 120000000u) {
			fake_us += 1000000u; /* a second a call: the kernel sleeps in fake time */
			return 1;
		}
		CHECK((lat[4] & 1) && fake_us - t0 > 38000000u && fake_us - t0 < 45000000u);
		/* a port that does not know an input bus (no bus_in): refused, nothing made */
		pin_initialize(&test_caps, &old_port);
		CHECK(system("pin bj RD4 bus 4 in") == -1 && pin_points()->n == 0 && open("/dev/bj", O_RDONLY, 0) < 0);
		CHECK(system("pin bk RE2 bus 2") == 0);
		fprintf(stderr, "pin: %d checks, %d failed\n", checks, fails);
		exit(fails ? 1 : 0);
	}
	return 1;
}

int main(void)
{
	task_initialize(fake_clock);
	CHECK(vfs_initialize() == 0);
	shell_initialize();
	vfs_bin_initialize();
	vfs_interpreter_set(argscript_execute);
	task_create("checks", checks_task, NULL);
	tasks_start();
	return 1;
}
