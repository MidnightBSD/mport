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
 * Ed25519 signatures over whole files, in the signify(1) file format.
 *
 * A public key file and a signature file are each two lines:
 *
 *	untrusted comment: <free text>
 *	<base64 of "Ed" || key id (8 bytes) || payload>
 *
 * The payload is the 32-byte public key or the 64-byte signature.  signify
 * signs the whole message with pure Ed25519, as done here, so signify can
 * check a signature made by mport.sign and the other way round.
 *
 * The secret key is kept as an OpenSSL PKCS#8 PEM file instead of signify's
 * passphrase-protected format.  Its key id is the first 8 bytes of the
 * SHA-256 of the public key, so the PEM file is all that signing needs.
 *
 * Nothing in a public key or signature file is trusted until the signature
 * checks out: both are parsed with exact length checks, and the comment line
 * is never interpreted.
 */

#include <sys/types.h>
#include <sys/stat.h>

#include <netinet/in.h>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <resolv.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/sha.h>

#include "mport.h"
#include "mport_private.h"

#define SIG_PKALG "Ed"
#define SIG_PKALG_LEN 2
#define SIG_KEYNUM_LEN 8
#define SIG_PUBKEY_LEN 32
#define SIG_SIG_LEN 64
#define SIG_PUBFILE_LEN (SIG_PKALG_LEN + SIG_KEYNUM_LEN + SIG_PUBKEY_LEN)
#define SIG_SIGFILE_LEN (SIG_PKALG_LEN + SIG_KEYNUM_LEN + SIG_SIG_LEN)
#define SIG_COMMENT_HDR "untrusted comment: "
/* a key or signature file is two short lines; anything bigger is not one */
#define SIG_FILE_MAX 2048
/* the index is a few megabytes; refuse to pull something absurd into memory */
#define SIG_MESSAGE_MAX ((off_t)1024 * 1024 * 1024)

struct sig_pubkey {
	unsigned char keynum[SIG_KEYNUM_LEN];
	unsigned char key[SIG_PUBKEY_LEN];
};

struct sig_sig {
	unsigned char keynum[SIG_KEYNUM_LEN];
	unsigned char sig[SIG_SIG_LEN];
};

static int read_small_file(
    /*@notnull@*/ const char *, /*@out@*/ /*@notnull@*/ char *, size_t);
static int decode_sigfile_blob(/*@notnull@*/ const char *, /*@notnull@*/ const char *,
    /*@out@*/ /*@notnull@*/ unsigned char *, size_t);
static int read_pubkey(/*@notnull@*/ const char *, /*@out@*/ /*@notnull@*/ struct sig_pubkey *);
static int read_sig(/*@notnull@*/ const char *, /*@out@*/ /*@notnull@*/ struct sig_sig *);
static int read_message(/*@notnull@*/ const char *, /*@out@*/ /*@only@*/ unsigned char **,
    /*@out@*/ size_t *);
static bool verify_with_key(/*@notnull@*/ const struct sig_pubkey *,
    /*@notnull@*/ const struct sig_sig *, /*@notnull@*/ const unsigned char *, size_t);
static bool is_pub_name(/*@notnull@*/ const char *);
static bool key_is_revoked(/*@null@*/ const char *, /*@notnull@*/ const struct sig_pubkey *);
static int write_blob_file(/*@notnull@*/ const char *, /*@notnull@*/ const char *,
    /*@notnull@*/ const unsigned char *, size_t, mode_t, bool);
static void keynum_from_pubkey(/*@notnull@*/ const unsigned char *,
    /*@out@*/ /*@notnull@*/ unsigned char *);
static void keynum_hex(/*@notnull@*/ const unsigned char *, /*@out@*/ /*@notnull@*/ char *);

/*
 * Read a file of at most size - 1 bytes into buf, NUL terminated.  Not a
 * symbolic link, not a device; fails on anything bigger.
 */
static int
read_small_file(const char *path, char *buf, size_t size)
{
	struct stat st;
	ssize_t n;
	size_t got = 0;
	int fd;

	buf[0] = '\0';

	fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	if (fd == -1)
		RETURN_ERRORX(MPORT_ERR_FATAL, "Unable to open %s: %s", path, strerror(errno));

	if (fstat(fd, &st) == -1 || !S_ISREG(st.st_mode) || st.st_size < 0 ||
	    (size_t)st.st_size >= size) {
		(void)close(fd);
		RETURN_ERRORX(MPORT_ERR_FATAL, "%s is not a key or signature file", path);
	}

	while (got < size - 1) {
		n = read(fd, buf + got, size - 1 - got);
		if (n == -1) {
			if (errno == EINTR)
				continue;
			(void)close(fd);
			RETURN_ERRORX(
			    MPORT_ERR_FATAL, "Unable to read %s: %s", path, strerror(errno));
		}
		if (n == 0)
			break;
		got += (size_t)n;
	}
	(void)close(fd);

	if (got == size - 1)
		RETURN_ERRORX(MPORT_ERR_FATAL, "%s is not a key or signature file", path);
	buf[got] = '\0';

	return (MPORT_OK);
}

/*
 * Decode the second line of a signify-style file into exactly len bytes that
 * start with the Ed25519 algorithm tag.
 */
static int
decode_sigfile_blob(const char *path, const char *text, unsigned char *out, size_t len)
{
	const char *line, *end;
	char b64[SIG_FILE_MAX];
	size_t b64len;
	int decoded;

	if (strncmp(text, SIG_COMMENT_HDR, strlen(SIG_COMMENT_HDR)) != 0)
		RETURN_ERRORX(MPORT_ERR_FATAL, "%s: missing untrusted comment line", path);

	line = strchr(text, '\n');
	if (line == NULL)
		RETURN_ERRORX(MPORT_ERR_FATAL, "%s: truncated file", path);
	line++;

	end = strchr(line, '\n');
	if (end == NULL)
		end = line + strlen(line);
	/* nothing may follow the key or signature line */
	if (*end == '\n' && end[1] != '\0')
		RETURN_ERRORX(MPORT_ERR_FATAL, "%s: unexpected data after the signature", path);

	b64len = (size_t)(end - line);
	if (b64len == 0 || b64len >= sizeof(b64))
		RETURN_ERRORX(MPORT_ERR_FATAL, "%s: malformed file", path);
	memcpy(b64, line, b64len);
	b64[b64len] = '\0';

	/* one spare byte, so that a longer blob is caught rather than cut */
	{
		unsigned char raw[SIG_SIGFILE_LEN + 1];

		if (len > SIG_SIGFILE_LEN)
			RETURN_ERRORX(MPORT_ERR_FATAL, "%s: malformed file", path);
		decoded = b64_pton(b64, raw, sizeof(raw));
		if (decoded < 0 || (size_t)decoded != len)
			RETURN_ERRORX(MPORT_ERR_FATAL, "%s: malformed file", path);
		if (memcmp(raw, SIG_PKALG, SIG_PKALG_LEN) != 0)
			RETURN_ERRORX(MPORT_ERR_FATAL, "%s: unsupported signature algorithm", path);
		memcpy(out, raw, len);
	}

	return (MPORT_OK);
}

static int
read_pubkey(const char *path, struct sig_pubkey *key)
{
	char text[SIG_FILE_MAX];
	unsigned char raw[SIG_PUBFILE_LEN];

	memset(key, 0, sizeof(*key));
	if (read_small_file(path, text, sizeof(text)) != MPORT_OK ||
	    decode_sigfile_blob(path, text, raw, sizeof(raw)) != MPORT_OK)
		RETURN_CURRENT_ERROR;

	memcpy(key->keynum, raw + SIG_PKALG_LEN, SIG_KEYNUM_LEN);
	memcpy(key->key, raw + SIG_PKALG_LEN + SIG_KEYNUM_LEN, SIG_PUBKEY_LEN);

	return (MPORT_OK);
}

static int
read_sig(const char *path, struct sig_sig *sig)
{
	char text[SIG_FILE_MAX];
	unsigned char raw[SIG_SIGFILE_LEN];

	memset(sig, 0, sizeof(*sig));
	if (read_small_file(path, text, sizeof(text)) != MPORT_OK ||
	    decode_sigfile_blob(path, text, raw, sizeof(raw)) != MPORT_OK)
		RETURN_CURRENT_ERROR;

	memcpy(sig->keynum, raw + SIG_PKALG_LEN, SIG_KEYNUM_LEN);
	memcpy(sig->sig, raw + SIG_PKALG_LEN + SIG_KEYNUM_LEN, SIG_SIG_LEN);

	return (MPORT_OK);
}

/* Ed25519 signs the message in one pass, so the whole file is read in. */
static int
read_message(const char *path, unsigned char **msg, size_t *len)
{
	struct stat st;
	unsigned char *buf;
	size_t got = 0;
	ssize_t n;
	int fd;

	*msg = NULL;
	*len = 0;

	fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd == -1)
		RETURN_ERRORX(MPORT_ERR_FATAL, "Unable to open %s: %s", path, strerror(errno));
	if (fstat(fd, &st) == -1 || !S_ISREG(st.st_mode) || st.st_size < 0 ||
	    st.st_size > SIG_MESSAGE_MAX) {
		(void)close(fd);
		RETURN_ERRORX(MPORT_ERR_FATAL, "%s is not a regular file of a usable size", path);
	}

	/* malloc(0) may return NULL; keep one byte so an empty file still works */
	buf = malloc((size_t)st.st_size + 1);
	if (buf == NULL) {
		(void)close(fd);
		RETURN_ERROR(MPORT_ERR_FATAL, "Out of memory.");
	}

	while (got < (size_t)st.st_size) {
		n = read(fd, buf + got, (size_t)st.st_size - got);
		if (n == -1) {
			if (errno == EINTR)
				continue;
			free(buf);
			(void)close(fd);
			RETURN_ERRORX(
			    MPORT_ERR_FATAL, "Unable to read %s: %s", path, strerror(errno));
		}
		if (n == 0)
			break;
		got += (size_t)n;
	}
	(void)close(fd);

	if (got != (size_t)st.st_size) {
		free(buf);
		RETURN_ERRORX(MPORT_ERR_FATAL, "%s changed while it was read", path);
	}

	*msg = buf;
	*len = got;

	return (MPORT_OK);
}

static bool
verify_with_key(
    const struct sig_pubkey *key, const struct sig_sig *sig, const unsigned char *msg, size_t len)
{
	EVP_PKEY *pkey;
	EVP_MD_CTX *ctx;
	bool ok = false;

	if (memcmp(key->keynum, sig->keynum, SIG_KEYNUM_LEN) != 0)
		return false;

	pkey = EVP_PKEY_new_raw_public_key(EVP_PKEY_ED25519, NULL, key->key, SIG_PUBKEY_LEN);
	if (pkey == NULL)
		return false;

	ctx = EVP_MD_CTX_new();
	if (ctx != NULL && EVP_DigestVerifyInit(ctx, NULL, NULL, NULL, pkey) == 1 &&
	    EVP_DigestVerify(ctx, sig->sig, SIG_SIG_LEN, msg, len) == 1)
		ok = true;

	EVP_MD_CTX_free(ctx);
	EVP_PKEY_free(pkey);

	return ok;
}

static bool
is_pub_name(const char *name)
{
	size_t len = strlen(name);

	return (name[0] != '.' && len > 4 && strcmp(name + len - 4, ".pub") == 0);
}

/* A key is revoked when revoked_dir holds a public key file with the same key. */
static bool
key_is_revoked(const char *revoked_dir, const struct sig_pubkey *key)
{
	char path[PATH_MAX];
	struct sig_pubkey revoked;
	struct dirent *de;
	DIR *dir;
	bool found = false;

	if (revoked_dir == NULL || (dir = opendir(revoked_dir)) == NULL)
		return false;

	while (!found && (de = readdir(dir)) != NULL) {
		if (!is_pub_name(de->d_name))
			continue;
		if (snprintf(path, sizeof(path), "%s/%s", revoked_dir, de->d_name) >=
		    (int)sizeof(path))
			continue;
		if (read_pubkey(path, &revoked) != MPORT_OK) {
			mport_set_err(MPORT_OK, NULL);
			continue;
		}
		found = memcmp(revoked.key, key->key, SIG_PUBKEY_LEN) == 0;
	}
	(void)closedir(dir);

	return found;
}

static void
keynum_from_pubkey(const unsigned char *pubkey, unsigned char *keynum)
{
	unsigned char digest[SHA256_DIGEST_LENGTH];

	(void)SHA256(pubkey, SIG_PUBKEY_LEN, digest);
	memcpy(keynum, digest, SIG_KEYNUM_LEN);
}

static void
keynum_hex(const unsigned char *keynum, char *out)
{
	for (size_t i = 0; i < SIG_KEYNUM_LEN; i++)
		(void)snprintf(out + i * 2, 3, "%02x", keynum[i]);
}

/*
 * Write "untrusted comment: <comment>\n<base64 blob>\n" to path.  With
 * exclusive set an existing file is an error; otherwise the file is replaced
 * through a temporary file and rename(2), so a reader never sees half of it.
 */
static int
write_blob_file(const char *path, const char *comment, const unsigned char *blob, size_t len,
    mode_t mode, bool exclusive)
{
	char b64[SIG_FILE_MAX];
	char tmp[PATH_MAX];
	const char *target = path;
	FILE *fp;
	int fd;

	if (b64_ntop(blob, len, b64, sizeof(b64)) < 0)
		RETURN_ERROR(MPORT_ERR_FATAL, "Unable to encode key or signature");

	if (exclusive) {
		fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, mode);
	} else {
		if (snprintf(tmp, sizeof(tmp), "%s.XXXXXX", path) >= (int)sizeof(tmp))
			RETURN_ERRORX(MPORT_ERR_FATAL, "%s: path is too long", path);
		fd = mkstemp(tmp);
		target = tmp;
		if (fd != -1 && fchmod(fd, mode) == -1) {
			(void)close(fd);
			(void)unlink(tmp);
			RETURN_ERRORX(
			    MPORT_ERR_FATAL, "Unable to set mode on %s: %s", tmp, strerror(errno));
		}
	}
	if (fd == -1)
		RETURN_ERRORX(MPORT_ERR_FATAL, "Unable to create %s: %s", target, strerror(errno));

	fp = fdopen(fd, "w");
	if (fp == NULL) {
		(void)close(fd);
		(void)unlink(target);
		RETURN_ERRORX(MPORT_ERR_FATAL, "Unable to open %s: %s", target, strerror(errno));
	}

	if (fprintf(fp, "%s%s\n%s\n", SIG_COMMENT_HDR, comment, b64) < 0 || fclose(fp) != 0) {
		(void)unlink(target);
		RETURN_ERRORX(MPORT_ERR_FATAL, "Unable to write %s: %s", target, strerror(errno));
	}

	if (!exclusive && rename(tmp, path) == -1) {
		(void)unlink(tmp);
		RETURN_ERRORX(
		    MPORT_ERR_FATAL, "Unable to rename %s to %s: %s", tmp, path, strerror(errno));
	}

	return (MPORT_OK);
}

/*
 * Make a new key pair: the secret key as a PKCS#8 PEM file, mode 0600, and the
 * public key in signify format.  Neither file may exist already.
 */
int
mport_sign_keygen(const char *secpath, const char *pubpath, const char *comment)
{
	EVP_PKEY *pkey = NULL;
	unsigned char blob[SIG_PUBFILE_LEN];
	size_t publen = SIG_PUBKEY_LEN;
	char header[256];
	char hex[SIG_KEYNUM_LEN * 2 + 1];
	FILE *fp;
	int fd;

	if (secpath == NULL || pubpath == NULL)
		RETURN_ERROR(MPORT_ERR_FATAL, "Key paths are required");

	pkey = EVP_PKEY_Q_keygen(NULL, NULL, "ED25519");
	if (pkey == NULL)
		RETURN_ERROR(MPORT_ERR_FATAL, "Unable to generate an Ed25519 key");

	memcpy(blob, SIG_PKALG, SIG_PKALG_LEN);
	if (EVP_PKEY_get_raw_public_key(pkey, blob + SIG_PKALG_LEN + SIG_KEYNUM_LEN, &publen) !=
		1 ||
	    publen != SIG_PUBKEY_LEN) {
		EVP_PKEY_free(pkey);
		RETURN_ERROR(MPORT_ERR_FATAL, "Unable to read the new public key");
	}
	keynum_from_pubkey(blob + SIG_PKALG_LEN + SIG_KEYNUM_LEN, blob + SIG_PKALG_LEN);

	fd = open(secpath, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
	if (fd == -1) {
		EVP_PKEY_free(pkey);
		RETURN_ERRORX(MPORT_ERR_FATAL, "Unable to create %s: %s", secpath, strerror(errno));
	}
	fp = fdopen(fd, "w");
	if (fp == NULL || PEM_write_PrivateKey(fp, pkey, NULL, NULL, 0, NULL, NULL) != 1) {
		if (fp != NULL)
			(void)fclose(fp);
		else
			(void)close(fd);
		(void)unlink(secpath);
		EVP_PKEY_free(pkey);
		RETURN_ERRORX(MPORT_ERR_FATAL, "Unable to write %s", secpath);
	}
	EVP_PKEY_free(pkey);
	if (fclose(fp) != 0) {
		(void)unlink(secpath);
		RETURN_ERRORX(MPORT_ERR_FATAL, "Unable to write %s: %s", secpath, strerror(errno));
	}

	keynum_hex(blob + SIG_PKALG_LEN, hex);
	(void)snprintf(header, sizeof(header), "%s public key %s",
	    comment != NULL && *comment != '\0' ? comment : "mport", hex);
	if (strchr(header, '\n') != NULL) {
		(void)unlink(secpath);
		RETURN_ERROR(MPORT_ERR_FATAL, "Key comment may not contain a newline");
	}

	if (write_blob_file(pubpath, header, blob, sizeof(blob), 0644, true) != MPORT_OK) {
		(void)unlink(secpath);
		RETURN_CURRENT_ERROR;
	}

	return (MPORT_OK);
}

/* Sign msgpath with the PEM secret key at secpath, writing sigpath. */
int
mport_sign_file(const char *secpath, const char *msgpath, const char *sigpath)
{
	EVP_PKEY *pkey;
	EVP_MD_CTX *ctx = NULL;
	unsigned char pub[SIG_PUBKEY_LEN];
	unsigned char blob[SIG_SIGFILE_LEN];
	unsigned char *msg = NULL;
	size_t msglen = 0, publen = sizeof(pub), siglen = SIG_SIG_LEN;
	char header[PATH_MAX + 64];
	char hex[SIG_KEYNUM_LEN * 2 + 1];
	const char *base;
	FILE *fp;
	int fd;

	if (secpath == NULL || msgpath == NULL || sigpath == NULL)
		RETURN_ERROR(MPORT_ERR_FATAL, "Key, message and signature paths are required");

	fd = open(secpath, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	if (fd == -1)
		RETURN_ERRORX(MPORT_ERR_FATAL, "Unable to open %s: %s", secpath, strerror(errno));
	fp = fdopen(fd, "r");
	if (fp == NULL) {
		(void)close(fd);
		RETURN_ERRORX(MPORT_ERR_FATAL, "Unable to open %s: %s", secpath, strerror(errno));
	}
	pkey = PEM_read_PrivateKey(fp, NULL, NULL, NULL);
	(void)fclose(fp);
	if (pkey == NULL)
		RETURN_ERRORX(MPORT_ERR_FATAL, "%s is not a PEM private key", secpath);
	if (EVP_PKEY_get_base_id(pkey) != EVP_PKEY_ED25519 ||
	    EVP_PKEY_get_raw_public_key(pkey, pub, &publen) != 1 || publen != SIG_PUBKEY_LEN) {
		EVP_PKEY_free(pkey);
		RETURN_ERRORX(MPORT_ERR_FATAL, "%s is not an Ed25519 key", secpath);
	}

	if (read_message(msgpath, &msg, &msglen) != MPORT_OK) {
		EVP_PKEY_free(pkey);
		RETURN_CURRENT_ERROR;
	}

	memcpy(blob, SIG_PKALG, SIG_PKALG_LEN);
	keynum_from_pubkey(pub, blob + SIG_PKALG_LEN);

	ctx = EVP_MD_CTX_new();
	if (ctx == NULL || EVP_DigestSignInit(ctx, NULL, NULL, NULL, pkey) != 1 ||
	    EVP_DigestSign(ctx, blob + SIG_PKALG_LEN + SIG_KEYNUM_LEN, &siglen, msg, msglen) != 1 ||
	    siglen != SIG_SIG_LEN) {
		EVP_MD_CTX_free(ctx);
		EVP_PKEY_free(pkey);
		free(msg);
		RETURN_ERRORX(MPORT_ERR_FATAL, "Unable to sign %s", msgpath);
	}
	EVP_MD_CTX_free(ctx);
	EVP_PKEY_free(pkey);
	free(msg);

	keynum_hex(blob + SIG_PKALG_LEN, hex);
	base = strrchr(sigpath, '/');
	(void)snprintf(header, sizeof(header), "verify with key %s, signature %s", hex,
	    base != NULL ? base + 1 : sigpath);

	return (write_blob_file(sigpath, header, blob, sizeof(blob), 0644, false));
}

/* Check sigpath over msgpath against the one public key in pubpath. */
int
mport_sign_verify(const char *pubpath, const char *msgpath, const char *sigpath)
{
	struct sig_pubkey key;
	struct sig_sig sig;
	unsigned char *msg = NULL;
	size_t msglen = 0;
	bool ok;

	if (pubpath == NULL || msgpath == NULL || sigpath == NULL)
		RETURN_ERROR(MPORT_ERR_FATAL, "Key, message and signature paths are required");

	if (read_pubkey(pubpath, &key) != MPORT_OK || read_sig(sigpath, &sig) != MPORT_OK)
		RETURN_CURRENT_ERROR;
	if (memcmp(key.keynum, sig.keynum, SIG_KEYNUM_LEN) != 0)
		RETURN_ERRORX(
		    MPORT_ERR_FATAL, "%s was not made with the key in %s", sigpath, pubpath);

	if (read_message(msgpath, &msg, &msglen) != MPORT_OK)
		RETURN_CURRENT_ERROR;
	ok = verify_with_key(&key, &sig, msg, msglen);
	free(msg);

	if (!ok)
		RETURN_ERRORX(MPORT_ERR_FATAL, "Signature verification failed for %s", msgpath);

	return (MPORT_OK);
}

/* True when trusted_dir holds at least one readable public key file. */
bool
mport_sign_have_trusted_keys(const char *trusted_dir)
{
	char path[PATH_MAX];
	struct sig_pubkey key;
	struct dirent *de;
	DIR *dir;
	bool found = false;

	if (trusted_dir == NULL || (dir = opendir(trusted_dir)) == NULL)
		return false;

	while (!found && (de = readdir(dir)) != NULL) {
		if (!is_pub_name(de->d_name))
			continue;
		if (snprintf(path, sizeof(path), "%s/%s", trusted_dir, de->d_name) >=
		    (int)sizeof(path))
			continue;
		found = read_pubkey(path, &key) == MPORT_OK;
	}
	(void)closedir(dir);
	mport_set_err(MPORT_OK, NULL);

	return found;
}

/*
 * Check sigpath over msgpath against the *.pub keys in trusted_dir.  A key
 * that also appears in revoked_dir is refused even when it is trusted.
 */
int
mport_sign_verify_trusted(
    const char *trusted_dir, const char *revoked_dir, const char *msgpath, const char *sigpath)
{
	char path[PATH_MAX];
	char hex[SIG_KEYNUM_LEN * 2 + 1];
	struct sig_pubkey key;
	struct sig_sig sig;
	struct dirent *de;
	unsigned char *msg = NULL;
	size_t msglen = 0;
	bool matched = false, revoked = false, ok = false;
	DIR *dir;

	if (trusted_dir == NULL || msgpath == NULL || sigpath == NULL)
		RETURN_ERROR(MPORT_ERR_FATAL, "Key directory, message and signature are required");

	if (read_sig(sigpath, &sig) != MPORT_OK)
		RETURN_CURRENT_ERROR;
	keynum_hex(sig.keynum, hex);

	dir = opendir(trusted_dir);
	if (dir == NULL)
		RETURN_ERRORX(MPORT_ERR_FATAL, "Unable to open trusted key directory %s: %s",
		    trusted_dir, strerror(errno));

	if (read_message(msgpath, &msg, &msglen) != MPORT_OK) {
		(void)closedir(dir);
		RETURN_CURRENT_ERROR;
	}

	while (!ok && (de = readdir(dir)) != NULL) {
		if (!is_pub_name(de->d_name))
			continue;
		if (snprintf(path, sizeof(path), "%s/%s", trusted_dir, de->d_name) >=
		    (int)sizeof(path))
			continue;
		if (read_pubkey(path, &key) != MPORT_OK) {
			mport_set_err(MPORT_OK, NULL);
			continue;
		}
		if (memcmp(key.keynum, sig.keynum, SIG_KEYNUM_LEN) != 0)
			continue;
		matched = true;
		if (key_is_revoked(revoked_dir, &key)) {
			revoked = true;
			continue;
		}
		ok = verify_with_key(&key, &sig, msg, msglen);
	}
	(void)closedir(dir);
	free(msg);

	if (ok)
		return (MPORT_OK);
	if (!matched)
		RETURN_ERRORX(MPORT_ERR_FATAL, "No trusted key %s for %s", hex, sigpath);
	if (revoked)
		RETURN_ERRORX(MPORT_ERR_FATAL, "Key %s for %s has been revoked", hex, sigpath);

	RETURN_ERRORX(MPORT_ERR_FATAL, "Signature verification failed for %s", msgpath);
}

/*
 * Apply the index signature policy to a freshly downloaded index.
 *
 * have_sig says whether the signature file could be fetched.  With trusted
 * keys installed, a signature that does not check out is always an error,
 * including one made with a key no installed key matches: a new signing key
 * has to reach clients before the index is signed with it.
 *
 * With the index_signature_required setting off, the default, a missing
 * signature is accepted, with a warning when trusted keys are installed, and
 * so is any signature when no trusted keys are installed at all.  With it on,
 * both are errors.
 */
int
mport_sign_check_index(mportInstance *mport, bool have_sig, const char *trusted_dir,
    const char *revoked_dir, const char *msgpath, const char *sigpath)
{
	char *val;
	bool required, have_keys;

	val = mport_setting_get(mport, MPORT_SETTING_INDEX_SIGNATURE_REQUIRED);
	required = val != NULL && mport_check_answer_bool(val);
	free(val);

	have_keys = mport_sign_have_trusted_keys(trusted_dir);

	if (!have_sig) {
		if (required)
			RETURN_ERROR(MPORT_ERR_FATAL,
			    "The index is not signed and " MPORT_SETTING_INDEX_SIGNATURE_REQUIRED
			    " is set");
		if (have_keys)
			mport_call_msg_cb(mport,
			    "Warning: the index is not signed; only its SHA-256 was checked");
		return (MPORT_OK);
	}

	if (!have_keys) {
		if (required)
			RETURN_ERRORX(MPORT_ERR_FATAL,
			    "No trusted index signing keys in %s and " MPORT_SETTING_INDEX_SIGNATURE_REQUIRED
			    " is set",
			    trusted_dir);
		return (MPORT_OK);
	}

	return (mport_sign_verify_trusted(trusted_dir, revoked_dir, msgpath, sigpath));
}
