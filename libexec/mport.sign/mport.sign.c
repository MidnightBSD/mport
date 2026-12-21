/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Lucas Holt
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE AUTHOR AND CONTRIBUTORS ``AS IS'' AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED.  IN NO EVENT SHALL THE AUTHOR OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
 * OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 * HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 * LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 * SUCH DAMAGE.
 */

/*
 * Make index signing keys and sign or check files with them.  The flags
 * follow signify(1):
 *
 *	mport.sign -G -p pubkey -s seckey [-c comment]
 *	mport.sign -S -s seckey -m message [-x sigfile]
 *	mport.sign -V -p pubkey -m message [-x sigfile]
 *
 * The signature file defaults to the message path with ".sig" appended.
 */

#include <err.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include <mport.h>
#include <mport_private.h>

static void usage(void) __dead2;

int
main(int argc, char *argv[])
{
	const char *pubkey = NULL, *seckey = NULL, *message = NULL, *sigfile = NULL;
	const char *comment = NULL;
	char defsig[PATH_MAX];
	int ch, mode = 0, ret;

	while ((ch = getopt(argc, argv, "GSVc:m:p:s:x:")) != -1) {
		switch (ch) {
		case 'G':
		case 'S':
		case 'V':
			if (mode != 0)
				usage();
			mode = ch;
			break;
		case 'c':
			comment = optarg;
			break;
		case 'm':
			message = optarg;
			break;
		case 'p':
			pubkey = optarg;
			break;
		case 's':
			seckey = optarg;
			break;
		case 'x':
			sigfile = optarg;
			break;
		default:
			usage();
		}
	}
	if (optind != argc)
		usage();

	if ((mode == 'S' || mode == 'V') && message != NULL && sigfile == NULL) {
		if (snprintf(defsig, sizeof(defsig), "%s.sig", message) >= (int)sizeof(defsig))
			errx(1, "%s: path is too long", message);
		sigfile = defsig;
	}

	switch (mode) {
	case 'G':
		if (pubkey == NULL || seckey == NULL || message != NULL || sigfile != NULL)
			usage();
		ret = mport_sign_keygen(seckey, pubkey, comment);
		break;
	case 'S':
		if (seckey == NULL || message == NULL || pubkey != NULL || comment != NULL)
			usage();
		ret = mport_sign_file(seckey, message, sigfile);
		break;
	case 'V':
		if (pubkey == NULL || message == NULL || seckey != NULL || comment != NULL)
			usage();
		ret = mport_sign_verify(pubkey, message, sigfile);
		if (ret == MPORT_OK)
			(void)printf("Signature Verified\n");
		break;
	default:
		usage();
	}

	if (ret != MPORT_OK) {
		warnx("%s", mport_err_string());
		return (1);
	}

	return (0);
}

static void
usage(void)
{
	(void)fprintf(stderr,
	    "usage: mport.sign -G -p pubkey -s seckey [-c comment]\n"
	    "       mport.sign -S -s seckey -m message [-x sigfile]\n"
	    "       mport.sign -V -p pubkey -m message [-x sigfile]\n");
	exit(1);
}
