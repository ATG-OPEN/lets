/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/*
 * A pin node: one I/O point (pin_t) read and written as one float, with its shell commands
 * (-i, -o, -c). Was opt/gpa.c (opt/gpa.h maps the old names). The run-time `pin` command that
 * creates these nodes from text is opt/pinio.c.
 */

#include "pin.h"

#include "../kernel/task.h"
#include "../vfs/vfs.h"

#include <unistd.h>
#include <string.h>
#include <stdio.h>
#include "../lib/args.h"

#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <math.h>

static const vfs_handler_t pin_node = {
	.open_handler = NULL,
	.read_handler = pin_node_read,
	.write_handler = pin_node_write,
	.lseek_handler = NULL,
	.execute_handler = pin_node_execute,
	.close_handler = NULL,
};

int pin_register_node(const char *name, pin_t *pin)
{
	if (name == NULL || pin == NULL)
		return -1;

	if (vfs_node_create(name, false, pin, &pin_node) < 0)
		return -1;

	return 0;
}

int pin_node_write(void *args, void *buffer, unsigned int length)
{
	if (args == NULL || buffer == NULL)
		return -1;

	if (length == 0)
		return 0;

	pin_t *m = args;

	if (m->channel < 0 || m->write == NULL)
		return -1;

	/* fewer bytes than a float (`echo 1 > led1`: text) are refused; memcpy: the buffer may be
	 * at an odd address, which traps on a PIC24 */
	float data;

	if (length < sizeof(data))
		return -1;

	memcpy(&data, buffer, sizeof(data));

	int value = (int)((data - m->write_offset) * m->write_k);

	if (m->write(m->channel, value) < 0)
		return -1;

	return length;
}

int pin_node_read(void *args, void *buffer, unsigned int length)
{
	if (args == NULL || buffer == NULL)
		return -1;

	if (length < sizeof(float))
		return 0;

	pin_t *m = args;

	if (m->channel < 0 || m->read == NULL)
		return -1;

	int value = m->read(m->channel);
	float data = ((float)value - m->read_offset) * m->read_k;

	memcpy(buffer, &data, sizeof(data)); /* the buffer may be at an odd address */

	return sizeof(float);
}

/* ------------------------------------------------------------------------ */
/* `-i -l`: a task that prints the value when it changes                    */

typedef struct {
	char name[16];		   /* the node, also the task name */
	void *args;		   /* its pin_t */
	float delta;		   /* print when the value moved this much */
	float delay;		   /* ... or after this many seconds (< 0.1 = never) */
	float value;		   /* the last value printed */
	uint64_t last_update_time; /* when it was printed, us */
} pin_input_t;

static int pin_input_loop(void *args, uint64_t system_time)
{
	if (args == NULL)
		return -1;

	pin_input_t *g = args;
	float value;

	if (pin_node_read(g->args, &value, sizeof value) < 0)
		return -1;

	double elapsed_time = (double)(system_time - g->last_update_time) / 1000000;

	if (fabs(g->value - value) < g->delta) {
		if (elapsed_time < g->delay || g->delay < 0.1)
			return 10; /* unchanged: look again in 10 ms */
	}

	g->last_update_time = system_time;
	g->value = value;

	printf("%s %.2f\n", g->name, (double)value);

	return 10;
}

/* ------------------------------------------------------------------------ */
/* `-o`: a task that writes a sequence of values                            */

typedef struct {
	char name[16];	   /* the node, also the task name */
	void *args;	   /* its pin_t */
	int count;	   /* repeats left (< 0 = forever) */
	int element_count; /* (delay, value) pairs */
	int element;	   /* the next pair */
	int state;	   /* 1 = waiting the delay of the next pair */
	uint32_t left_ms;  /* of that delay, still to sleep */
	float *delay;	   /* seconds before each value */
	float *value;	   /* the values */
} pin_output_t;

static int pin_output_loop(void *args, uint64_t system_time)
{
	if (args == NULL) {
		printf("-argument in null\n");
		return -1;
	}

	pin_output_t *g = args;

	if (g->state > 0 && g->left_ms == 0) {
		float value = g->value[g->element];

		if (pin_node_write(g->args, &value, sizeof value) < 0) {
			printf("-write error\n");
			return -1;
		}

		g->state = 0;
		g->element++;

		if (g->element >= g->element_count) {
			g->element = 0;

			if (g->count > 0)
				g->count--;
		}
	}

	if (g->count == 0)
		return -1; /* done: the task ends */

	if (g->state == 0) {
		float ms = g->delay[g->element] * 1000.0f;

		/* up to ~46 days; a float past uint32_t would not convert */
		g->left_ms = (ms > 4.0e9f) ? 4000000000u : (ms > 0) ? (uint32_t)ms : 0u;
		g->state = 1;
	}

	/* the sleep is an int, 16 bits on a PIC24 (a negative one ends the task): a longer delay is
	   slept 30 s at a time */
	uint32_t d = (g->left_ms > 30000u) ? 30000u : g->left_ms;

	g->left_ms -= d;

	return (int)d; /* run again when the next value is due, ms */
}

/* ------------------------------------------------------------------------ */

int pin_node_execute(void *args, int argc, char *argv[])
{
	if (args == NULL)
		return -1;

	if (argc == 2 && strcmp(argv[1], "-h") == 0) {
		if (!vfs_node_help(argv[0], "pin-node"))
			printf("usage: NAME [VALUE]\n");
		return 0;
	}

	float value;

	/* NAME: its value; NAME VALUE: writes it (as a val node; -i -s and -o 1 0 VALUE still work) */
	if (argc == 1 || (argc == 2 && argv[1][0] != '-') || (argc == 2 && argv[1][1] >= '0' && argv[1][1] <= '9')) {
		char *end = NULL;

		if (argc == 2) {
			value = args_float(argv[1], &end);

			if (end == argv[1] || *end != '\0') {
				goto bad;
			}

			if (pin_node_write(args, &value, sizeof value) < 0) {
				printf("write error\n");
				return -1;
			}
		}

show:
		/* pin_node_read() gives 0 only for a buffer smaller than a float: never here */
		if (pin_node_read(args, &value, sizeof value) <= 0) {
			if (argc == 2) {
				return 0; /* an output that cannot be read back */
			}
			printf("read error\n");
			return -1;
		}

		printf("%s %.2f\n", argv[0], (double)value);

		return 0;
	}

	pin_t *g = args;

	if (strcmp(argv[1], "-i") == 0) {
		if (argc < 3) {
			goto bad;
		}

		if (strcmp(argv[2], "-s") == 0) {
			if (argc != 3) {
				goto bad;
			}

			argc = 1; /* -i -s: the same as NAME */
			goto show;
		} else if (strcmp(argv[2], "-l") == 0) {
			if (argc < 5) {
				goto bad;
			}

			pin_input_t *input = malloc(sizeof(pin_input_t));

			if (input == NULL) {
				printf("out of memory\n");
				return -1;
			}

			input->args = args;
			input->delay = args_float(argv[3], NULL);
			input->delta = args_float(argv[4], NULL);
			input->value = 0;
			input->last_update_time = 0;

			strncpy(input->name, argv[0], sizeof(input->name) - 1);
			input->name[sizeof(input->name) - 1] = '\0';

			if (task_create(argv[0], pin_input_loop, (void *)input) == NULL) {
				free(input);
				return -1;
			}

			return 0;
		}

		goto bad;
	} else if (strcmp(argv[1], "-o") == 0) {
		if (argc < 5) {
			goto bad;
		}

		int repeat_count = atoi(argv[2]);

		if (repeat_count == 0) {
			goto bad;
		}

		int element_count = (argc - 3) / 2;

		/* one block: the struct, then the delays, then the values */
		pin_output_t *output =
			malloc(sizeof(pin_output_t) + 2 * sizeof(float) * element_count);

		if (output == NULL) {
			printf("out of memory\n");
			return -1;
		}

		uint8_t *buf = (uint8_t *)output;

		output->args = args;
		output->count = repeat_count;
		output->element_count = element_count;
		output->element = 0;
		output->state = 0;
		output->left_ms = 0;
		output->delay = (float *)(buf + sizeof(pin_output_t));
		output->value =
			(float *)(buf + sizeof(pin_output_t) + sizeof(float) * element_count);

		for (int i = 0; i < element_count; i++) {
			output->delay[i] = args_float(argv[3 + i * 2], NULL);
			output->value[i] = args_float(argv[4 + i * 2], NULL);
		}

		strncpy(output->name, argv[0], sizeof(output->name) - 1);
		output->name[sizeof(output->name) - 1] = '\0';

		if (task_create(argv[0], pin_output_loop, (void *)output) == NULL) {
			free(output);
			return -1;
		}

		return 0;
	} else if (strcmp(argv[1], "-c") == 0) {
		if (argc < 5) {
			goto bad;
		}

		if (strcmp(argv[2], "-i") == 0) {
			g->read_offset = args_float(argv[3], NULL);
			g->read_k = args_float(argv[4], NULL);
			return 0;
		} else if (strcmp(argv[2], "-o") == 0) {
			g->write_offset = args_float(argv[3], NULL);
			g->write_k = args_float(argv[4], NULL);
			return 0;
		}

		goto bad;
	} else if (strcmp(argv[1], "-help") == 0) {
		printf("\t-o c [delay value]\n\t-i -s\n\t-i -l delay delta\n"
		       "\t-c -o offset k\n\t-c -i offset k\n");
		return 0;
	}

	return -1;

bad:
	printf("bad argument\n");
	return -1;
}
