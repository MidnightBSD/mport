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
 * Index signing (libmport/signature.c): key generation, signing, checking
 * against one key or a trusted/revoked key directory, the parser's handling
 * of malformed files, and the index signature policy.  Each case works in the
 * scratch directory kyua gives it.
 */

#include <sys/stat.h>

#include <atf-c.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "mport.h"
#include "mport_private.h"

/*@-retvalint -retvalother -type -unrecog@*/

#define TEST_ROOT_TEMPLATE "/tmp/mport-signature-test-root.XXXXXX"

static char test_root[PATH_MAX];
static char shown_messages[4096];

static void
capture_message(const char *msg)
{
	(void)strlcat(shown_messages, msg, sizeof(shown_messages));
	(void)strlcat(shown_messages, "\n", sizeof(shown_messages));
}

static void
write_file(const char *path, const char *contents)
{
	FILE *fp;

	fp = fopen(path, "w");
	ATF_REQUIRE(fp != NULL);
	ATF_REQUIRE(fputs(contents, fp) >= 0);
	ATF_REQUIRE_EQ(0, fclose(fp));
}

/* Make a key pair named <name>.sec / <name>.pub in the working directory. */
static void
make_key(const char *name)
{
	char sec[PATH_MAX], pub[PATH_MAX];

	(void)snprintf(sec, sizeof(sec), "%s.sec", name);
	(void)snprintf(pub, sizeof(pub), "%s.pub", name);
	ATF_REQUIRE_MSG(mport_sign_keygen(sec, pub, name) == MPORT_OK, "%s", mport_err_string());
}

/* A key "good", a message "msg" and its signature "msg.sig". */
static void
make_signed_message(void)
{
	make_key("good");
	write_file("msg", "the index\n");
	ATF_REQUIRE_MSG(
	    mport_sign_file("good.sec", "msg", "msg.sig") == MPORT_OK, "%s", mport_err_string());
}

static void
copy_file(const char *from, const char *to)
{
	char buf[4096];
	FILE *in, *out;
	size_t n;

	/* keys, signatures and messages here are all far smaller than buf */
	in = fopen(from, "r");
	ATF_REQUIRE(in != NULL);
	n = fread(buf, 1, sizeof(buf), in);
	ATF_REQUIRE(n < sizeof(buf));
	(void)fclose(in);
	out = fopen(to, "w");
	ATF_REQUIRE(out != NULL);
	ATF_REQUIRE_EQ(n, fwrite(buf, 1, n, out));
	ATF_REQUIRE_EQ(0, fclose(out));
}

static void
require_error(int ret, const char *needle)
{
	ATF_REQUIRE(ret != MPORT_OK);
	ATF_REQUIRE_MSG(strstr(mport_err_string(), needle) != NULL, "expected \"%s\" in \"%s\"",
	    needle, mport_err_string());
	mport_set_err(MPORT_OK, NULL);
}

static mportInstance *
create_test_instance(void)
{
	mportInstance *mport;
	char path[PATH_MAX];

	(void)strlcpy(test_root, TEST_ROOT_TEMPLATE, sizeof(test_root));
	ATF_REQUIRE(mkdtemp(test_root) != NULL);
	(void)snprintf(path, sizeof(path), "%s/var", test_root);
	ATF_REQUIRE_EQ(0, mkdir(path, 0755));
	(void)snprintf(path, sizeof(path), "%s/var/db", test_root);
	ATF_REQUIRE_EQ(0, mkdir(path, 0755));

	mport = mport_instance_new();
	ATF_REQUIRE(mport != NULL);
	ATF_REQUIRE_EQ(
	    MPORT_OK, mport_instance_init(mport, test_root, "root", false, MPORT_VQUIET));
	mport->msg_cb = capture_message;
	shown_messages[0] = '\0';

	return mport;
}

static void
cleanup_test_root(void)
{
	if (test_root[0] != '\0' && access(test_root, F_OK) == 0)
		(void)mport_rmtree(test_root);
	test_root[0] = '\0';
}

ATF_TC_WITHOUT_HEAD(sign_and_verify);
ATF_TC_BODY(sign_and_verify, tc)
{
	struct stat st;

	(void)tc;

	make_signed_message();

	ATF_REQUIRE_EQ(0, stat("good.sec", &st));
	ATF_REQUIRE_EQ(0600, st.st_mode & 0777);
	ATF_REQUIRE_EQ(0, stat("msg.sig", &st));
	ATF_REQUIRE_EQ(0644, st.st_mode & 0777);

	ATF_REQUIRE_MSG(
	    mport_sign_verify("good.pub", "msg", "msg.sig") == MPORT_OK, "%s", mport_err_string());
}

ATF_TC_WITHOUT_HEAD(tampered_message_fails);
ATF_TC_BODY(tampered_message_fails, tc)
{
	(void)tc;

	make_signed_message();
	write_file("msg", "the index, changed\n");

	require_error(mport_sign_verify("good.pub", "msg", "msg.sig"), "verification failed");
}

ATF_TC_WITHOUT_HEAD(other_key_fails);
ATF_TC_BODY(other_key_fails, tc)
{
	(void)tc;

	make_signed_message();
	make_key("other");

	require_error(mport_sign_verify("other.pub", "msg", "msg.sig"), "was not made with");
}

ATF_TC_WITHOUT_HEAD(keygen_keeps_existing_key);
ATF_TC_BODY(keygen_keeps_existing_key, tc)
{
	(void)tc;

	make_key("good");
	require_error(mport_sign_keygen("good.sec", "new.pub", NULL), "File exists");
	ATF_REQUIRE(access("new.pub", F_OK) != 0);
	require_error(mport_sign_keygen("new.sec", "good.pub", NULL), "File exists");
	/* a failed keygen leaves no secret key without its public half */
	ATF_REQUIRE(access("new.sec", F_OK) != 0);
}

ATF_TC_WITHOUT_HEAD(sign_needs_ed25519_pem_key);
ATF_TC_BODY(sign_needs_ed25519_pem_key, tc)
{
	(void)tc;

	make_key("good");
	write_file("msg", "the index\n");
	require_error(mport_sign_file("good.pub", "msg", "msg.sig"), "not a PEM private key");
	ATF_REQUIRE(access("msg.sig", F_OK) != 0);
}

ATF_TC_WITHOUT_HEAD(trusted_dir_verifies);
ATF_TC_BODY(trusted_dir_verifies, tc)
{
	(void)tc;

	make_signed_message();
	make_key("other");
	ATF_REQUIRE_EQ(0, mkdir("trusted", 0755));
	ATF_REQUIRE_EQ(0, mkdir("revoked", 0755));
	copy_file("other.pub", "trusted/other.pub");
	copy_file("good.pub", "trusted/good.pub");
	write_file("trusted/README", "not a key\n");

	ATF_REQUIRE(mport_sign_have_trusted_keys("trusted"));
	ATF_REQUIRE_MSG(
	    mport_sign_verify_trusted("trusted", "revoked", "msg", "msg.sig") == MPORT_OK, "%s",
	    mport_err_string());
	/* no revoked directory at all is the same as an empty one */
	ATF_REQUIRE_MSG(
	    mport_sign_verify_trusted("trusted", "missing", "msg", "msg.sig") == MPORT_OK, "%s",
	    mport_err_string());
}

ATF_TC_WITHOUT_HEAD(trusted_dir_without_signing_key_fails);
ATF_TC_BODY(trusted_dir_without_signing_key_fails, tc)
{
	(void)tc;

	make_signed_message();
	make_key("other");
	ATF_REQUIRE_EQ(0, mkdir("trusted", 0755));
	copy_file("other.pub", "trusted/other.pub");

	require_error(
	    mport_sign_verify_trusted("trusted", NULL, "msg", "msg.sig"), "No trusted key");
}

ATF_TC_WITHOUT_HEAD(revoked_key_fails);
ATF_TC_BODY(revoked_key_fails, tc)
{
	(void)tc;

	make_signed_message();
	ATF_REQUIRE_EQ(0, mkdir("trusted", 0755));
	ATF_REQUIRE_EQ(0, mkdir("revoked", 0755));
	copy_file("good.pub", "trusted/good.pub");
	/* revoked by key, whatever the file is called */
	copy_file("good.pub", "revoked/old-2026.pub");

	require_error(
	    mport_sign_verify_trusted("trusted", "revoked", "msg", "msg.sig"), "has been revoked");
}

ATF_TC_WITHOUT_HEAD(only_pub_files_are_keys);
ATF_TC_BODY(only_pub_files_are_keys, tc)
{
	(void)tc;

	make_key("good");
	ATF_REQUIRE_EQ(0, mkdir("trusted", 0755));
	ATF_REQUIRE(!mport_sign_have_trusted_keys("trusted"));
	ATF_REQUIRE(!mport_sign_have_trusted_keys("missing"));
	copy_file("good.pub", "trusted/good.key");
	copy_file("good.pub", "trusted/.hidden.pub");
	write_file("trusted/broken.pub", "untrusted comment: x\nnot base64\n");
	ATF_REQUIRE(!mport_sign_have_trusted_keys("trusted"));
	copy_file("good.pub", "trusted/good.pub");
	ATF_REQUIRE(mport_sign_have_trusted_keys("trusted"));
}

/*
 * The signature file comes from the network: anything that is not exactly an
 * Ed25519 signature line must be refused, not partly used.
 */
ATF_TC_WITHOUT_HEAD(malformed_signature_fails);
ATF_TC_BODY(malformed_signature_fails, tc)
{
	static const char *const bad[] = {
		"",
		"untrusted comment: x\n",
		/* no comment line */
		"RWQAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA=\n",
		"untrusted comment: x\n!!!! not base64 !!!!\n",
		/* 73 bytes: one short */
		"untrusted comment: x\nRWQAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA==\n",
		/* 75 bytes: one long */
		"untrusted comment: x\nRWQAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA\n",
		/* 74 bytes but algorithm "XX" */
		"untrusted comment: x\nWFgAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA=\n",
		NULL,
	};
	char line[256];
	FILE *fp;

	(void)tc;

	make_signed_message();

	for (size_t i = 0; bad[i] != NULL; i++) {
		write_file("bad.sig", bad[i]);
		ATF_REQUIRE_MSG(mport_sign_verify("good.pub", "msg", "bad.sig") != MPORT_OK,
		    "accepted case %zu", i);
		mport_set_err(MPORT_OK, NULL);
	}

	/* a good signature with anything after it */
	fp = fopen("msg.sig", "r");
	ATF_REQUIRE(fp != NULL);
	ATF_REQUIRE(fgets(line, sizeof(line), fp) != NULL);
	(void)fclose(fp);
	copy_file("msg.sig", "bad.sig");
	fp = fopen("bad.sig", "a");
	ATF_REQUIRE(fp != NULL);
	(void)fputs("extra\n", fp);
	ATF_REQUIRE_EQ(0, fclose(fp));
	require_error(mport_sign_verify("good.pub", "msg", "bad.sig"), "unexpected data");

	/* far too big to be a signature */
	fp = fopen("bad.sig", "w");
	ATF_REQUIRE(fp != NULL);
	for (int i = 0; i < 4096; i++)
		(void)fputc('A', fp);
	ATF_REQUIRE_EQ(0, fclose(fp));
	require_error(mport_sign_verify("good.pub", "msg", "bad.sig"), "not a key or signature");
}

/* The signature file written by mport.sign has no trailing newline problems. */
ATF_TC_WITHOUT_HEAD(signature_without_final_newline_verifies);
ATF_TC_BODY(signature_without_final_newline_verifies, tc)
{
	char buf[512];
	size_t len;
	FILE *fp;

	(void)tc;

	make_signed_message();
	fp = fopen("msg.sig", "r");
	ATF_REQUIRE(fp != NULL);
	len = fread(buf, 1, sizeof(buf) - 1, fp);
	(void)fclose(fp);
	ATF_REQUIRE(len > 0 && buf[len - 1] == '\n');
	buf[len - 1] = '\0';
	write_file("msg.sig", buf);

	ATF_REQUIRE_MSG(
	    mport_sign_verify("good.pub", "msg", "msg.sig") == MPORT_OK, "%s", mport_err_string());
}

/*
 * The index policy: a bad signature always fails; a missing signature or
 * missing keys fail only when index_signature_required is set.
 */
ATF_TC_WITH_CLEANUP(index_policy_default);
ATF_TC_HEAD(index_policy_default, tc)
{
	atf_tc_set_md_var(tc, "require.user", "root");
	atf_tc_set_md_var(tc, "descr", "the default index signature policy");
}
ATF_TC_BODY(index_policy_default, tc)
{
	mportInstance *mport;

	(void)tc;

	make_signed_message();
	ATF_REQUIRE_EQ(0, mkdir("trusted", 0755));
	mport = create_test_instance();

	/* nothing to check with and nothing to check: accepted quietly */
	ATF_REQUIRE_EQ(
	    MPORT_OK, mport_sign_check_index(mport, false, "trusted", NULL, "msg", "msg.sig"));
	ATF_REQUIRE_STREQ("", shown_messages);
	/* a signature but no keys yet: accepted */
	ATF_REQUIRE_EQ(
	    MPORT_OK, mport_sign_check_index(mport, true, "trusted", NULL, "msg", "msg.sig"));

	copy_file("good.pub", "trusted/good.pub");
	ATF_REQUIRE_MSG(
	    mport_sign_check_index(mport, true, "trusted", NULL, "msg", "msg.sig") == MPORT_OK,
	    "%s", mport_err_string());

	/* keys installed and no signature: accepted with a warning */
	ATF_REQUIRE_EQ(
	    MPORT_OK, mport_sign_check_index(mport, false, "trusted", NULL, "msg", "msg.sig"));
	ATF_REQUIRE_MSG(
	    strstr(shown_messages, "the index is not signed") != NULL, "%s", shown_messages);

	/* a signature that does not check out is never accepted */
	write_file("msg", "a different index\n");
	require_error(mport_sign_check_index(mport, true, "trusted", NULL, "msg", "msg.sig"),
	    "verification failed");

	mport_instance_free(mport);
}
ATF_TC_CLEANUP(index_policy_default, tc)
{
	(void)tc;

	cleanup_test_root();
}

ATF_TC_WITH_CLEANUP(index_policy_required);
ATF_TC_HEAD(index_policy_required, tc)
{
	atf_tc_set_md_var(tc, "require.user", "root");
	atf_tc_set_md_var(tc, "descr", "index_signature_required refuses unsigned indexes");
}
ATF_TC_BODY(index_policy_required, tc)
{
	mportInstance *mport;

	(void)tc;

	make_signed_message();
	ATF_REQUIRE_EQ(0, mkdir("trusted", 0755));
	mport = create_test_instance();
	ATF_REQUIRE_EQ(
	    MPORT_OK, mport_setting_set(mport, MPORT_SETTING_INDEX_SIGNATURE_REQUIRED, "yes"));

	require_error(
	    mport_sign_check_index(mport, false, "trusted", NULL, "msg", "msg.sig"), "not signed");
	require_error(mport_sign_check_index(mport, true, "trusted", NULL, "msg", "msg.sig"),
	    "No trusted index signing keys");

	copy_file("good.pub", "trusted/good.pub");
	ATF_REQUIRE_MSG(
	    mport_sign_check_index(mport, true, "trusted", NULL, "msg", "msg.sig") == MPORT_OK,
	    "%s", mport_err_string());
	require_error(
	    mport_sign_check_index(mport, false, "trusted", NULL, "msg", "msg.sig"), "not signed");

	mport_instance_free(mport);
}
ATF_TC_CLEANUP(index_policy_required, tc)
{
	(void)tc;

	cleanup_test_root();
}

ATF_TP_ADD_TCS(tp)
{
	ATF_TP_ADD_TC(tp, sign_and_verify);
	ATF_TP_ADD_TC(tp, tampered_message_fails);
	ATF_TP_ADD_TC(tp, other_key_fails);
	ATF_TP_ADD_TC(tp, keygen_keeps_existing_key);
	ATF_TP_ADD_TC(tp, sign_needs_ed25519_pem_key);
	ATF_TP_ADD_TC(tp, trusted_dir_verifies);
	ATF_TP_ADD_TC(tp, trusted_dir_without_signing_key_fails);
	ATF_TP_ADD_TC(tp, revoked_key_fails);
	ATF_TP_ADD_TC(tp, only_pub_files_are_keys);
	ATF_TP_ADD_TC(tp, malformed_signature_fails);
	ATF_TP_ADD_TC(tp, signature_without_final_newline_verifies);
	ATF_TP_ADD_TC(tp, index_policy_default);
	ATF_TP_ADD_TC(tp, index_policy_required);

	return atf_no_error();
}
