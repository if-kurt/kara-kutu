// SPDX-License-Identifier: GPL-2.0
/* Masa sinamasi: bir FIFO'ya MT-B dokunma olaylari yazar.
 *   olay FIFO dokun X Y [ms] | kaydir X1 Y1 X2 Y2 [ms]
 */
#include <fcntl.h>
#include <linux/input.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static int fd;

static void ev(int t, int c, int v)
{
	struct input_event e;

	memset(&e, 0, sizeof(e));
	e.type = t; e.code = c; e.value = v;
	if (write(fd, &e, sizeof(e)) < 0) exit(1);
}

static void bekle(int ms)
{
	struct timespec t = { ms / 1000, (long)(ms % 1000) * 1000000L };

	nanosleep(&t, NULL);
}

static void nokta(int x, int y)
{
	ev(EV_ABS, ABS_MT_POSITION_X, x);
	ev(EV_ABS, ABS_MT_POSITION_Y, y);
	ev(EV_SYN, SYN_REPORT, 0);
}

int main(int argc, char **argv)
{
	int x1, y1, x2, y2, ms, i, n = 20;

	if (argc < 5) return 2;
	fd = open(argv[1], O_RDWR);
	if (fd < 0) return 1;
	x1 = atoi(argv[3]); y1 = atoi(argv[4]);
	if (!strcmp(argv[2], "dokun")) {
		ms = argc > 5 ? atoi(argv[5]) : 80;
		ev(EV_ABS, ABS_MT_SLOT, 0);
		ev(EV_ABS, ABS_MT_TRACKING_ID, 7);
		nokta(x1, y1);
		bekle(ms);
		ev(EV_ABS, ABS_MT_TRACKING_ID, -1);
		ev(EV_SYN, SYN_REPORT, 0);
	} else if (!strcmp(argv[2], "kaydir") && argc > 6) {
		x2 = atoi(argv[5]); y2 = atoi(argv[6]);
		ms = argc > 7 ? atoi(argv[7]) : 400;
		ev(EV_ABS, ABS_MT_SLOT, 0);
		ev(EV_ABS, ABS_MT_TRACKING_ID, 8);
		nokta(x1, y1);
		bekle(60);
		for (i = 1; i <= n; i++) {
			nokta(x1 + (x2 - x1) * i / n, y1 + (y2 - y1) * i / n);
			bekle(ms / n);
		}
		bekle(60);
		ev(EV_ABS, ABS_MT_TRACKING_ID, -1);
		ev(EV_SYN, SYN_REPORT, 0);
	} else return 2;
	close(fd);
	return 0;
}
