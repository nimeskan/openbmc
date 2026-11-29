// SPDX-License-Identifier: GPL-2.0                     // same license as the driver
/*
 * fuartctl: use a fuart device from the command line.
 *
 *   fuartctl DEVICE info                     show the settings (FUART_IOC_GET_CONFIG)
 *   fuartctl DEVICE set BAUD [FORMAT] [loop|noloop]
 *                                            change settings (FUART_IOC_SET_CONFIG);
 *                                            FORMAT is data bits, parity, stop bits, e.g. 8N1, 7E2
 *   fuartctl DEVICE send TEXT                write TEXT (write)
 *   fuartctl DEVICE recv [TIMEOUT_MS]        print what arrives (poll + read); default 1000 ms
 *   fuartctl DEVICE stats                    show the counters (FUART_IOC_GET_STATS)
 *   fuartctl DEVICE flush                    empty both FIFOs (FUART_IOC_FLUSH)
 *   fuartctl DEVICE test                     run every check and print PASS or FAIL
 *
 * DEVICE is a path such as /dev/fuart3: the path is the only thing that
 * chooses the instance. Settings and buffered data live in the driver, so
 * they stay between separate fuartctl runs.
 */
#include <errno.h>                                      /* errno, EINVAL, ENOTTY, EAGAIN */
#include <fcntl.h>                                      /* open(), O_RDWR, O_NONBLOCK */
#include <poll.h>                                       /* poll(), struct pollfd */
#include <stdio.h>                                      /* printf(), perror() */
#include <stdlib.h>                                     /* strtoul(), atoi() */
#include <string.h>                                     /* strcmp(), strlen(), memcmp() */
#include <sys/ioctl.h>                                  /* ioctl() */
#include <time.h>                                       /* clock_gettime(), nanosleep() */
#include <unistd.h>                                     /* read(), write(), close() */
#include "fuart.h"                                      /* the same structs and ioctl numbers the driver uses */

static const char parity_letter[] = "NOE";              /* FUART_PARITY_NONE/ODD/EVEN as N, O, E */

static long now_ms(void)                                /* milliseconds from a clock that never jumps */
{
	struct timespec ts;                             /* seconds + nanoseconds */
	clock_gettime(CLOCK_MONOTONIC, &ts);            /* read the monotonic clock */
	return ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;  /* convert to milliseconds */
}

static void sleep_ms(long ms)                           /* pause for ms milliseconds */
{
	struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };  /* split into seconds and nanoseconds */
	nanosleep(&ts, NULL);                           /* sleep */
}

static int get_config(int fd, struct fuart_config *cfg) /* FUART_IOC_GET_CONFIG with error message */
{
	if (ioctl(fd, FUART_IOC_GET_CONFIG, cfg) < 0) { /* ask the driver for this instance's settings */
		perror("FUART_IOC_GET_CONFIG");         /* say why it failed */
		return -1;                              /* report failure */
	}
	return 0;                                       /* cfg is filled in */
}

static void print_config(const char *dev, const struct fuart_config *c)  /* one line, e.g. "9600 baud, 8N1, loopback on" */
{
	printf("%s: %u baud, %u%c%u, loopback %s\n", dev, c->baud, c->data_bits,  /* device, baud, data bits ... */
	       c->parity <= FUART_PARITY_EVEN ? parity_letter[c->parity] : '?',  /* ... parity letter ... */
	       c->stop_bits, (c->flags & FUART_F_LOOPBACK) ? "on" : "off");  /* ... stop bits, loopback */
}

static int cmd_set(int fd, const char *dev, int argc, char **argv)  /* "set BAUD [FORMAT] [loop|noloop]" */
{
	struct fuart_config cfg;                        /* settings to send */
	int i;                                          /* argument index */

	if (argc < 1) {                                 /* BAUD is required */
		fprintf(stderr, "usage: fuartctl DEVICE set BAUD [8N1] [loop|noloop]\n");  /* say how to call it */
		return 2;                               /* exit code 2 = usage error */
	}
	if (get_config(fd, &cfg))                       /* start from the current settings, so omitted ones stay */
		return 1;                               /* couldn't read them */
	cfg.baud = strtoul(argv[0], NULL, 10);          /* new baud rate */
	for (i = 1; i < argc; i++) {                    /* the optional arguments */
		if (!strcmp(argv[i], "loop"))           /* "loop" */
			cfg.flags |= FUART_F_LOOPBACK;  /* turn loopback on */
		else if (!strcmp(argv[i], "noloop"))    /* "noloop" */
			cfg.flags &= ~FUART_F_LOOPBACK; /* turn loopback off */
		else if (strlen(argv[i]) == 3) {        /* a format such as 8N1 */
			const char *p = strchr(parity_letter, argv[i][1]);  /* find the parity letter in "NOE" */
			cfg.data_bits = argv[i][0] - '0';  /* first character: data bits */
			cfg.parity = p ? (unsigned char)(p - parity_letter) : 99;  /* 0, 1 or 2; 99 = invalid, the driver will reject it */
			cfg.stop_bits = argv[i][2] - '0';  /* third character: stop bits */
		} else {                                /* anything else */
			fprintf(stderr, "unknown argument: %s\n", argv[i]);  /* complain */
			return 2;                       /* usage error */
		}
	}
	if (ioctl(fd, FUART_IOC_SET_CONFIG, &cfg) < 0) {  /* send the settings to the driver */
		perror("FUART_IOC_SET_CONFIG");         /* EINVAL means a value was out of range */
		return 1;                               /* failure */
	}
	print_config(dev, &cfg);                        /* show what is now in effect */
	return 0;                                       /* success */
}

static int cmd_send(int fd, const char *text)           /* "send TEXT" */
{
	size_t len = strlen(text), done = 0;            /* bytes to send, bytes sent so far */

	while (done < len) {                            /* write() may take only part, so loop */
		ssize_t n = write(fd, text + done, len - done);  /* blocks while the TX FIFO is full */
		if (n < 0) { perror("write"); return 1; }  /* real error */
		done += n;                              /* count what the driver took */
	}
	printf("sent %zu bytes\n", done);               /* report */
	return 0;                                       /* success */
}

static int cmd_recv(int fd, int timeout_ms)             /* "recv [TIMEOUT_MS]" */
{
	struct pollfd p = { .fd = fd, .events = POLLIN };  /* wait for "data to read" on this file */
	char buf[4096];                                 /* everything received */
	size_t got = 0;                                 /* bytes received so far */
	int wait = timeout_ms;                          /* first wait: the full timeout */

	while (got < sizeof(buf) - 1 && poll(&p, 1, wait) > 0) {  /* until the buffer is full or nothing arrives in time */
		ssize_t n = read(fd, buf + got, sizeof(buf) - 1 - got);  /* take whatever has arrived */
		if (n <= 0) break;                      /* error or nothing: stop */
		got += n;                               /* add to the total */
		wait = 100;                             /* after data, stop once the line has been quiet for 100 ms */
	}
	buf[got] = '\0';                                /* end the string */
	printf("received %zu bytes: %s\n", got, buf);   /* show it */
	return 0;                                       /* success, even if nothing came */
}

static int cmd_stats(int fd)                            /* "stats" */
{
	struct fuart_stats st;                          /* filled by the driver */

	if (ioctl(fd, FUART_IOC_GET_STATS, &st) < 0) { perror("FUART_IOC_GET_STATS"); return 1; }  /* ask for this instance's counters */
	printf("tx_bytes %llu\nrx_bytes %llu\noverruns %llu\n",  /* print them ... */
	       (unsigned long long)st.tx_bytes, (unsigned long long)st.rx_bytes,  /* ... cast so %llu fits on every CPU */
	       (unsigned long long)st.overruns);       /* ... and the overruns */
	return 0;                                       /* success */
}

static int check(int ok, const char *what)              /* print one test result; returns 1 on failure */
{
	printf("%s  %s\n", ok ? "PASS" : "FAIL", what); /* e.g. "PASS  FLUSH empties both FIFOs" */
	return !ok;                                     /* 0 = passed, 1 = failed */
}

static int cmd_test(int fd, const char *dev)            /* "test": every feature, with PASS/FAIL */
{
	struct fuart_config orig, cfg, bad;             /* saved settings, test settings, invalid settings */
	struct fuart_stats before, after;               /* counters before and after the overrun test */
	char out[256], in[256];                         /* data sent and data received */
	int failures = 0, nfd, r, i, ok;                /* failure count, second file, results, loop, step result */
	size_t got = 0;                                 /* bytes read back */
	long t0, ms;                                    /* timing */
	char c;                                         /* one byte */

	failures += check(get_config(fd, &orig) == 0, "GET_CONFIG returns the settings");  /* read the starting settings */
	cfg = (struct fuart_config){ .baud = 9600, .data_bits = 8, .parity = FUART_PARITY_NONE,  /* 9600 baud, 8N1 ... */
				     .stop_bits = 1, .flags = FUART_F_LOOPBACK };  /* ... with loopback on */
	failures += check(ioctl(fd, FUART_IOC_SET_CONFIG, &cfg) == 0, "SET_CONFIG 9600 8N1 loopback is accepted");  /* apply them */
	failures += check(ioctl(fd, FUART_IOC_FLUSH) == 0, "FLUSH is accepted");  /* start with empty FIFOs */

	for (i = 0; i < 200; i++)                       /* make 200 bytes of test data */
		out[i] = 'A' + i % 26;                  /* ABC...ZABC... */
	t0 = now_ms();                                  /* start the clock */
	failures += check(write(fd, out, 200) == 200, "write() takes 200 bytes (they fit in the 256-byte TX FIFO)");  /* send them */
	{
		struct pollfd p = { .fd = fd, .events = POLLIN };  /* wait for data on this file */
		while (got < 200 && poll(&p, 1, 3000) > 0) {  /* until all 200 are back, at most 3 s of silence */
			ssize_t n = read(fd, in + got, 200 - got);  /* read what has arrived */
			if (n <= 0) break;              /* error: stop */
			got += n;                       /* add to the total */
		}
	}
	ms = now_ms() - t0;                             /* how long the round trip took */
	failures += check(got == 200 && !memcmp(out, in, 200), "the 200 bytes come back unchanged through the loopback");  /* compare */
	printf("      took %ld ms; 200 characters x 10 bits at 9600 baud is 208 ms of line time\n", ms);  /* show the timing */
	failures += check(ms >= 150 && ms < 3000, "the transfer is paced by the baud rate, not instant");  /* roughly right */

	bad = cfg; bad.baud = 1;                        /* an impossible baud rate */
	errno = 0; r = ioctl(fd, FUART_IOC_SET_CONFIG, &bad);  /* try to set it */
	failures += check(r < 0 && errno == EINVAL, "SET_CONFIG with baud 1 is rejected with EINVAL");  /* must be refused */
	bad = cfg; bad.flags = 0x80;                    /* a flag bit the driver doesn't know */
	errno = 0; r = ioctl(fd, FUART_IOC_SET_CONFIG, &bad);  /* try to set it */
	failures += check(r < 0 && errno == EINVAL, "SET_CONFIG with an unknown flag bit is rejected with EINVAL");  /* must be refused */
	errno = 0; r = ioctl(fd, _IO(FUART_IOC_MAGIC, 99));  /* an ioctl number the driver doesn't have */
	failures += check(r < 0 && errno == ENOTTY, "an unknown ioctl number gives ENOTTY");  /* the convention */

	nfd = open(dev, O_RDWR | O_NONBLOCK);           /* a second, non-blocking file on the same device */
	errno = 0; r = nfd < 0 ? -1 : read(nfd, &c, 1); /* read while the RX FIFO is empty */
	failures += check(r < 0 && errno == EAGAIN, "O_NONBLOCK read on an empty RX FIFO gives EAGAIN");  /* instead of sleeping */

	cfg.flags = 0;                                  /* loopback off */
	ioctl(fd, FUART_IOC_SET_CONFIG, &cfg);          /* apply */
	ok = write(fd, "x", 1) == 1;                    /* send one byte */
	sleep_ms(100);                                  /* give the simulated line time to send it */
	errno = 0; r = nfd < 0 ? -1 : read(nfd, &c, 1); /* look for it in RX */
	failures += check(ok && r < 0 && errno == EAGAIN, "with loopback off, sent bytes do not come back");  /* it went nowhere */

	cfg.baud = 115200; cfg.flags = FUART_F_LOOPBACK;  /* fast, loopback on */
	ioctl(fd, FUART_IOC_SET_CONFIG, &cfg);          /* apply */
	ioctl(fd, FUART_IOC_FLUSH);                     /* empty FIFOs */
	ioctl(fd, FUART_IOC_GET_STATS, &before);        /* counters before */
	memset(out, 'o', sizeof(out));                  /* 256 bytes of 'o' */
	ok = write(fd, out, 256) == 256;                /* fill TX; the timer moves it all into RX */
	sleep_ms(300);                                  /* plenty of time at 115200 baud */
	ok = ok && write(fd, out, 256) == 256;          /* 256 more, but nobody has read RX: it is full */
	sleep_ms(300);                                  /* let the timer try to move them */
	ioctl(fd, FUART_IOC_GET_STATS, &after);         /* counters after */
	printf("      overruns went from %llu to %llu\n",  /* show the change */
	       (unsigned long long)before.overruns, (unsigned long long)after.overruns);  /* before and after */
	failures += check(ok && after.overruns - before.overruns == 256, "256 bytes sent into a full RX FIFO are counted as overruns");  /* exactly the second batch */
	if (nfd >= 0)                                   /* the second file was opened */
		close(nfd);                             /* close it */

	ioctl(fd, FUART_IOC_FLUSH);                     /* leave the FIFOs empty */
	ioctl(fd, FUART_IOC_SET_CONFIG, &orig);         /* put the original settings back */
	printf("%s: %d failure(s)\n", dev, failures);   /* summary */
	return failures ? 1 : 0;                        /* exit code 0 only if everything passed */
}

int main(int argc, char **argv)                         /* fuartctl DEVICE COMMAND [ARGS...] */
{
	struct fuart_config cfg;                        /* for "info" */
	int fd, ret;                                    /* the open device, exit code */

	if (argc < 3) {                                 /* need at least DEVICE and COMMAND */
		fprintf(stderr, "usage: fuartctl DEVICE info|set|send|recv|stats|flush|test [ARGS]\n");  /* say how */
		return 2;                               /* usage error */
	}
	fd = open(argv[1], O_RDWR);                     /* open the chosen instance; reaches fuart_open() in the driver */
	if (fd < 0) { perror(argv[1]); return 1; }      /* e.g. "No such file or directory" or "Permission denied" */

	if (!strcmp(argv[2], "info"))                   /* which command? */
		ret = get_config(fd, &cfg) ? 1 : (print_config(argv[1], &cfg), 0);  /* read and print the settings */
	else if (!strcmp(argv[2], "set"))
		ret = cmd_set(fd, argv[1], argc - 3, argv + 3);  /* change settings */
	else if (!strcmp(argv[2], "send") && argc > 3)
		ret = cmd_send(fd, argv[3]);            /* write text */
	else if (!strcmp(argv[2], "recv"))
		ret = cmd_recv(fd, argc > 3 ? atoi(argv[3]) : 1000);  /* read with a timeout */
	else if (!strcmp(argv[2], "stats"))
		ret = cmd_stats(fd);                    /* counters */
	else if (!strcmp(argv[2], "flush"))
		ret = ioctl(fd, FUART_IOC_FLUSH) < 0 ? (perror("FUART_IOC_FLUSH"), 1) : 0;  /* empty the FIFOs */
	else if (!strcmp(argv[2], "test"))
		ret = cmd_test(fd, argv[1]);            /* every check */
	else {                                          /* unknown command */
		fprintf(stderr, "unknown command: %s\n", argv[2]);  /* complain */
		ret = 2;                                /* usage error */
	}
	close(fd);                                      /* release the device */
	return ret;                                     /* 0 = success */
}
