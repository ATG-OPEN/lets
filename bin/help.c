/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/*
 * help: every command's help, for a person and for an agent (docs/help-cards.md).
 *
 *   help            one line per command (each card's first line), then how to read more
 *   help NAME       the whole card, from /user/help.txt (VFS_HELP_FILE) when the board has it,
 *                   else the short part compiled in
 *   NAME -h         the short part (system(), vfs/posix.c: any command, one argument "-h")
 *
 * The short parts are a table in flash (no RAM), vfs_help_table(), made from the cards by
 * tools/helpgen.py in the board's build. A board without one (the weak one below: none) takes
 * everything from /user/help.txt: `help` lists its cards' first lines, `NAME -h` prints a card's
 * short part from it (the DiRo6: its flash is nearly full, its /user large).
 */

#include "../kernel/task.h"
#include "../vfs/vfs.h"
#include "lines.h"

#include <stdbool.h>
#include <stdint.h>

#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#ifndef VFS_NODES_FILE
#define VFS_NODES_FILE "/cfg/nodes" /* the nodes' descriptions: a line "NAME what it is" each */
#endif

#ifndef VFS_HELP_FILE
#define VFS_HELP_FILE "/user/help.txt" /* the whole cards, one file: each after a line "\fNAME" */
#endif

/* the board's table (tools/helpgen.py writes a strong one); a function, not weak data: XC16 folds a
   weak const's own initializer (a count of 0) into this file and never reads the board's table */
__attribute__((weak)) const vfs_help_t *vfs_help_table(unsigned int *count)
{
	*count = 0;
	return NULL;
}

static const char *help_base(const char *name)
{
	const char *slash = strrchr(name, '/');

	return (slash != NULL) ? slash + 1 : name; /* /opt/nn: nn */
}

static const vfs_help_t *help_find(const char *name)
{
	unsigned int count;
	const vfs_help_t *help = vfs_help_table(&count);

	name = help_base(name);

	for (unsigned int i = 0; i < count; i++) {
		if (strcmp(help[i].name, name) == 0) {
			return &help[i];
		}
	}

	return NULL;
}

/*
 * The output goes through lines_t (bin/lines.c): a piece at a time, never lost on a stream that
 * takes only a few packets at once (netsh over DRN), the other tasks running in between.
 *
 * The cards' file VFS_HELP_FILE (tools/helpgen.py --cards; one file, as a flat file system like
 * the DiRo6's /user has no directories): each card is the lines after a line "\fNAME".
 */
enum { H_TEXT, H_LIST, H_WHOLE, H_SHORT, H_FILE_LIST, H_FOOT, H_END };

#define HELP_SCAN 1024u /* bytes of the file looked at in one piece's turn at most */

static const char help_foot[] = "help NAME: NAME's whole card; NAME -h: its usage. A name in /dev "
				"(a pin, a val) is a command too: help pin-node, help val-node\n";

typedef struct {
	lines_t lines; /* first */
	const char *text; /* H_TEXT */
	uint32_t at;      /* H_TEXT, H_FOOT: of the text; the file modes: of the file */
	uint16_t i;       /* H_LIST: the table's entry */
	uint8_t mode;
	uint8_t state; /* the file: 0 a line's start, 1 in a line, 2 in a "\f" line */
	uint8_t printing;
} help_t;

static unsigned int help_text(const char *t, uint32_t *at, char *piece, unsigned int max)
{
	unsigned int n = 0;

	while (t[*at] != '\0' && n < max) {
		char c = t[(*at)++];

		piece[n++] = c;

		if (c == '\n') {
			break;
		}
	}

	return n;
}

static unsigned int help_file(help_t *h, char *piece, unsigned int max)
{
	char in[32];
	unsigned int n = 0, scanned = 0;
	int fd = open(VFS_HELP_FILE, O_RDONLY, 0);
	int got = 1; /* no read yet (max 0): not the end */

	if (fd < 0 || lseek(fd, (off_t)h->at, SEEK_SET) != (off_t)h->at) {
		if (fd >= 0) {
			close(fd);
		}

		h->mode = (h->mode == H_FILE_LIST) ? H_FOOT : H_END;
		h->at = 0;
		return 0;
	}

	while (n < max && (got = read(fd, in, sizeof(in))) > 0) {
		int i;

		for (i = 0; i < got && n < max; i++) {
			char c = in[i];
			bool start = (h->state == 0);

			if (h->mode == H_FILE_LIST) {
				if (start && c == '\f') {
					h->state = 2;
				} else if (h->state == 2) {
					h->state = (c == '\n') ? 0 : 2;
					h->printing = (c == '\n');
				} else {
					h->state = (c == '\n') ? 0 : 1;

					if (h->printing) {
						piece[n++] = c;
						h->printing = (c != '\n');

						if (c == '\n') {
							i++;
							break;
						}
					}
				}

				continue;
			}

			/* the card: up to the next card, or (H_SHORT) its first empty line */
			if ((start && c == '\f') || (h->mode == H_SHORT && start && c == '\n')) {
				h->mode = H_END;
				break;
			}

			piece[n++] = c;
			h->state = (c == '\n') ? 0 : 1;

			if (c == '\n') {
				i++;
				break;
			}
		}

		h->at += (uint32_t)i;
		scanned += (unsigned int)i;

		if (h->mode == H_END || (n > 0 && piece[n - 1] == '\n') || (n == 0 && scanned >= HELP_SCAN)) {
			break;
		}
	}

	if (got <= 0 && n == 0 && h->mode != H_END && scanned < HELP_SCAN) {
		h->mode = (h->mode == H_FILE_LIST) ? H_FOOT : H_END; /* the file's end */
		h->at = 0;
	}

	close(fd);

	return (n == 0 && h->mode != H_END && h->mode != H_FOOT) ? LINES_LATER : n;
}

static unsigned int help_next(lines_t *l, char *piece, unsigned int max)
{
	help_t *h = (help_t *)l;
	unsigned int n;

	for (;;) {
		switch (h->mode) {
		case H_TEXT:
			n = help_text(h->text, &h->at, piece, max);

			if (n == 0) {
				h->mode = H_END;
			}

			return n;

		case H_LIST: {
			unsigned int count;
			const vfs_help_t *help = vfs_help_table(&count);

			if (h->i < count) {
				const char *t = help[h->i++].text;
				const char *end = strchr(t, '\n');

				n = end ? (unsigned int)(end - t) : (unsigned int)strlen(t);
				n = (n < max) ? n : max - 1u;
				memcpy(piece, t, n);
				piece[n++] = '\n';
				return n;
			}

			h->mode = H_FOOT;
			h->at = 0;
			break;
		}

		case H_WHOLE:
		case H_SHORT:
		case H_FILE_LIST:
			n = help_file(h, piece, max);

			if (n > 0 || h->mode != H_FOOT) {
				return (h->mode == H_END && n == 0) ? 0 : n;
			}

			break; /* H_FOOT */

		case H_FOOT:
			n = help_text(help_foot, &h->at, piece, max);

			if (n == 0) {
				h->mode = H_END;
			}

			return n;

		default:
			return 0;
		}
	}
}

static int help_start(uint8_t mode, const char *text, uint32_t at)
{
	help_t *h = lines_alloc(sizeof(help_t), help_next);

	if (h == NULL) {
		return -1;
	}

	h->mode = mode;
	h->text = text;
	h->at = at;

	return lines_run("help", &h->lines);
}

/* where NAME's card starts in the file (after its "\fNAME" line), or -1 */
static long help_card_at(const char *name)
{
	char in[128]; /* 2026-12-11: 32 took ~3,800 reads of a DiRo6's 121 KB of cards on SST25 */
	char head[VFS_NODE_NAME_MAX + 2];
	unsigned int hn = 0;
	int state = 0;
	long at = 0;
	int fd = open(VFS_HELP_FILE, O_RDONLY, 0);
	int got;

	if (fd < 0) {
		return -1;
	}

	while ((got = read(fd, in, sizeof(in))) > 0) {
		/* the whole file may be read in this one call (a card near its end): busy, not hung
		   (the DiRo6's watchdog reset the board after `pp3 -h`: late usb, by shell) */
		task_busy();

		for (int i = 0; i < got; i++) {
			char c = in[i];

			at++;

			if (state == 2) {
				if (c != '\n') {
					/* a longer header stops at hn == sizeof(head): no match */
					if (hn < sizeof(head)) {
						head[hn++] = c;
					}
					continue;
				}

				if (hn < sizeof(head)) {
					head[hn] = '\0';

					if (strcmp(head, name) == 0) {
						close(fd);
						return at;
					}
				}

				state = 0;
				continue;
			}

			if (state == 0 && c == '\f') {
				state = 2;
				hn = 0;
			} else {
				state = (c == '\n') ? 0 : 1;
			}
		}
	}

	close(fd);

	return -1;
}

/* NAME -h (vfs/posix.c): 1 printed (the table's short part, else the file's), 0 no help for NAME
   (the command runs as it did) */
int vfs_help_short(const char *name)
{
	const vfs_help_t *h = help_find(name);
	long at;

	if (h != NULL) {
		help_start(H_TEXT, h->text, 0);
		return 1;
	}

	at = help_card_at(help_base(name));

	if (at < 0) {
		return 0;
	}

	help_start(H_SHORT, NULL, (uint32_t)at);

	return 1;
}

int bin_help(void *args, int argc, char *argv[])
{
	(void)args;

	if (argc == 1) {
		unsigned int count;
		int fd;

		vfs_help_table(&count);

		if (count > 0) {
			return help_start(H_LIST, NULL, 0) < 0 ? -1 : 0;
		}

		fd = open(VFS_HELP_FILE, O_RDONLY, 0);

		if (fd < 0) {
			printf("help: no " VFS_HELP_FILE " on this board (dcp it: make help-file)\n");
			return help_start(H_FOOT, NULL, 0) < 0 ? -1 : 0;
		}

		close(fd);

		return help_start(H_FILE_LIST, NULL, 0) < 0 ? -1 : 0;
	}

	long at = help_card_at(help_base(argv[1]));

	if (at >= 0) {
		return help_start(H_WHOLE, NULL, (uint32_t)at) < 0 ? -1 : 0;
	}

	if (vfs_help_short(argv[1])) {
		return 0;
	}

	/* a node with no card of its own: its description (/cfg/nodes), as `desc NAME` */
	{
		char d[64];

		if (vfs_node_desc(help_base(argv[1]), d, sizeof(d)) > 0) {
			printf("%s - %s (NAME -h: its kind's help)\n", help_base(argv[1]), d);
			return 0;
		}
	}

	printf("help: no help for %s (help: the list)\n", argv[1]);

	return -1;
}

/* ---- node descriptions: /cfg/nodes (owner 2026-12-11; vfs.h vfs_node_desc) ---- */

/* the next line of FD into LINE (at most SIZE - 1 characters kept, the rest of a longer one
   dropped): 1, or 0 at the end */
static int desc_line(int fd, char *line, unsigned int size)
{
	unsigned int n = 0;
	int any = 0;
	char c;

	while (read(fd, &c, 1) == 1) {
		any = 1;
		if (c == '\n') {
			break;
		}
		if (c != '\r' && n + 1u < size) {
			line[n++] = c;
		}
	}
	line[n] = '\0';
	return any;
}

/* LINE is NAME's ("NAME text"): the text, else NULL */
static const char *desc_of(const char *line, const char *name)
{
	size_t n = strlen(name);

	if (line[0] == '#' || strncmp(line, name, n) != 0 || (line[n] != ' ' && line[n] != '\t')) {
		return NULL;
	}
	line += n;
	while (*line == ' ' || *line == '\t') {
		line++;
	}
	return line;
}

int vfs_node_desc(const char *name, char *buf, unsigned int size)
{
	char line[80];
	int fd = open(VFS_NODES_FILE, O_RDONLY, 0);
	int r = -1;

	if (fd < 0 || size == 0) {
		if (fd >= 0) {
			close(fd);
		}
		return -1;
	}
	while (r < 0 && desc_line(fd, line, sizeof(line))) {
		const char *d = desc_of(line, name);

		if (d != NULL && *d) {
			strncpy(buf, d, size - 1u);
			buf[size - 1u] = '\0';
			r = (int)strlen(buf);
		}
	}
	close(fd);
	return r;
}

int vfs_node_help(const char *node, const char *kind)
{
	char d[64];
	int any = 0;

	if (vfs_node_desc(node, d, sizeof(d)) > 0) {
		printf("%s - %s\n", node, d);
		any = 1;
	}
	return vfs_help_short(kind) | any;
}

/*
 * desc: the nodes' descriptions (/cfg/nodes).
 *   desc NAME             its description
 *   desc NAME TEXT...     sets it (the file is written anew: the other lines kept, NAME's last)
 *   desc NAME -           removes it
 *   desc                  usage (cat /cfg/nodes lists them all)
 */
int bin_desc(void *args, int argc, char *argv[])
{
	char line[80];
	int in, out, keep = 0;

	(void)args;
	if (argc < 2 || argv[1][0] == '-') {
		printf("usage: desc NAME [TEXT... | -] (cat " VFS_NODES_FILE ": all)\n");
		return (argc >= 2 && argv[1][1] == 'h') ? 0 : -1;
	}
	if (argc == 2) {
		if (vfs_node_desc(argv[1], line, sizeof(line)) < 0) {
			printf("desc: none for %s\n", argv[1]);
			return -1;
		}
		printf("%s - %s\n", argv[1], line);
		return 0;
	}
	/* the new file beside the old one, then renamed over it: a cut write leaves the old file */
	in = open(VFS_NODES_FILE, O_RDONLY, 0);
	out = open(VFS_NODES_FILE ".new", O_WRONLY | O_CREAT | O_TRUNC, 0);
	if (out < 0) {
		if (in >= 0) {
			close(in);
		}
		printf("desc: cannot write " VFS_NODES_FILE ".new\n");
		return -1;
	}
	while (in >= 0 && desc_line(in, line, sizeof(line))) {
		if (desc_of(line, argv[1]) == NULL && line[0]) {
			size_t n = strlen(line);

			line[n] = '\n';
			keep |= write(out, line, n + 1u) != (int)(n + 1u);
		}
	}
	if (in >= 0) {
		close(in);
	}
	if (!(argc == 3 && strcmp(argv[2], "-") == 0)) {
		keep |= write(out, argv[1], strlen(argv[1])) < 0;
		for (int i = 2; i < argc; i++) {
			keep |= write(out, " ", 1) != 1 || write(out, argv[i], strlen(argv[i])) < 0;
		}
		keep |= write(out, "\n", 1) != 1;
	}
	if (keep || close(out) < 0) {
		printf("desc: writing failed (full?)\n");
		remove(VFS_NODES_FILE ".new");
		return -1;
	}
	remove(VFS_NODES_FILE);
	if (rename(VFS_NODES_FILE ".new", VFS_NODES_FILE) < 0) {
		printf("desc: cannot rename " VFS_NODES_FILE ".new\n");
		return -1;
	}
	return 0;
}
