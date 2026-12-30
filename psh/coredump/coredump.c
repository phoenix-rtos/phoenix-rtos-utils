/*
 * Phoenix-RTOS
 *
 * coredump - coredump configuration applet
 *
 * Copyright 2026 Phoenix Systems
 * Author: Jakub Klimek
 *
 * This file is part of Phoenix-RTOS.
 *
 * %LICENSE%
 */

#include <coredumpsrv/ctrl.h>
#include <ctype.h>
#include <errno.h>
#include <getopt.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/msg.h>

#include "../psh.h"


/* Separates output name from setting name: "<OUTPUT>.<SETTING>" */
#define SETTING_SEP '.'

/* Separates setting name from its value: "<NAME>=<VALUE>" */
#define SETTING_ASSIGN '='

#define MEM_SCOPE_CNT (sizeof(coredump_memScopeNames) / sizeof(coredump_memScopeNames[0]))

/* '+' stops at the first non-option argument instead of permuting argv - required for the 2nd -r argument */
#define COREDUMP_OPTSTR "+hgs:r:"


static const struct option coredump_longOpts[] = {
	{ "help", no_argument, NULL, 'h' },
	{ "get", no_argument, NULL, 'g' },
	{ "set", required_argument, NULL, 's' },
	{ "resend-elf", required_argument, NULL, 'r' },
	{ NULL, 0, NULL, 0 }
};


/* Parses "[<OUTPUT>.]<SETTING>=<VALUE>" */
static int coredump_settingParse(const char *arg, char output[COREDUMP_OUTPUT_NAME_SIZE], int *setting, size_t *val)
{
	const char *assign = strchr(arg, SETTING_ASSIGN);
	if (assign == NULL) {
		return -EBADMSG;
	}

	const char *value = assign + 1;
	const char *sep = memchr(arg, SETTING_SEP, assign - arg);
	const char *settingName = arg;
	size_t outputLen = 0;

	if (sep != NULL) {
		outputLen = sep - arg;
		if ((outputLen == 0) || (outputLen >= COREDUMP_OUTPUT_NAME_SIZE)) {
			return -ENODEV;
		}
		settingName = sep + 1;
	}
	memcpy(output, arg, outputLen);
	output[outputLen] = '\0';

	size_t nameLen = assign - settingName;
	for (*setting = 0; *setting < coredumpSettingCount; (*setting)++) {
		const char *known = coredump_settingNames[*setting];
		if ((strncmp(settingName, known, nameLen) == 0) && (known[nameLen] == '\0')) {
			break;
		}
	}
	if (*setting == coredumpSettingCount) {
		return -ENOSYS;
	}

	if (*setting == coredumpSettingMemScope) {
		for (*val = 0; *val < MEM_SCOPE_CNT; (*val)++) {
			if (strcmp(value, coredump_memScopeNames[*val]) == 0) {
				return 0;
			}
		}
		return -EINVAL;
	}

	char *end;
	errno = 0;
	*val = strtoul(value, &end, 0);
	if ((isdigit((unsigned char)*value) == 0) || (errno != 0) || (*end != '\0')) {
		return -EINVAL;
	}
	return 0;
}


static void coredump_settingPrint(const char *output, int setting, size_t value)
{
	const char *name = ((setting >= 0) && (setting < coredumpSettingCount)) ? coredump_settingNames[setting] : "?";

	if ((setting == coredumpSettingMemScope) && (value < MEM_SCOPE_CNT)) {
		printf("%s%c%s = %s\n", output, SETTING_SEP, name, coredump_memScopeNames[value]);
	}
	else {
		printf("%s%c%s = %zu\n", output, SETTING_SEP, name, value);
	}
}


static int coredump_lookupDev(oid_t *oid)
{
	if (lookup(COREDUMP_SETTINGS_DEV, NULL, oid) < 0) {
		printf("Failed to lookup settings device '%s'\n", COREDUMP_SETTINGS_DEV);
		return -ENOENT;
	}
	return 0;
}


static int coredump_send(oid_t oid, msg_t *msg)
{
	msg->oid = oid;
	int ret = msgSend(oid.port, msg);
	return (ret == 0) ? msg->o.err : ret;
}


static int coredump_get(oid_t oid)
{
	msg_t msg = { 0 };
	msg.type = mtGetAttrAll;
	int ret = coredump_send(oid, &msg);
	if (ret != 0) {
		printf("Failed to read settings: %s\n", strerror(-ret));
		return ret;
	}

	size_t cnt = msg.o.attr.val;
	char(*names)[COREDUMP_OUTPUT_NAME_SIZE] = calloc(cnt, sizeof(*names));
	if ((cnt > 0) && (names == NULL)) {
		printf("Failed to read settings: out of memory\n");
		return -ENOMEM;
	}
	msg.o.data = names;
	msg.o.size = cnt * sizeof(*names);
	ret = coredump_send(oid, &msg);

	printf("Current settings:\n");
	for (size_t i = 0; (ret == 0) && (i < cnt) && (names[i][0] != '\0'); i++) {
		for (int setting = 0; (ret == 0) && (setting < coredumpSettingCount); setting++) {
			msg_t get = { 0 };
			get.type = mtGetAttr;
			get.i.attr.type = setting;
			get.i.data = names[i];
			get.i.size = strlen(names[i]) + 1;
			ret = coredump_send(oid, &get);
			if (ret == 0) {
				coredump_settingPrint(names[i], setting, (size_t)get.o.attr.val);
			}
		}
	}
	if (ret != 0) {
		printf("Failed to read settings: %s\n", strerror(-ret));
	}
	printf("\n");

	free(names);
	return ret;
}


static int coredump_set(oid_t oid, const char *arg)
{
	char output[COREDUMP_OUTPUT_NAME_SIZE];
	int setting;
	size_t val;

	int ret = coredump_settingParse(arg, output, &setting, &val);
	if (ret == 0) {
		msg_t msg = { 0 };
		msg.type = mtSetAttr;
		msg.i.attr.type = setting;
		msg.i.attr.val = (long long)val;
		msg.i.data = output;
		msg.i.size = strlen(output) + 1;
		ret = coredump_send(oid, &msg);
	}

	const char *assign = strchr(arg, SETTING_ASSIGN);
	int nameLen = (assign != NULL) ? (int)(assign - arg) : (int)strlen(arg);

	if ((ret == -EBADMSG) || (assign == NULL)) {
		printf("Invalid setting '%s', expected <name>%c<value>\n", arg, SETTING_ASSIGN);
	}
	else if (ret == -ENODEV) {
		printf("Unknown output in '%.*s'\n", nameLen, arg);
	}
	else if (ret == -ENOSYS) {
		printf("Unknown setting '%.*s'\n", nameLen, arg);
	}
	else if (ret == -EINVAL) {
		printf("Invalid value '%s' for setting '%.*s'\n", assign + 1, nameLen, arg);
	}
	else if (ret != 0) {
		printf("Failed to set '%s': %s\n", arg, strerror(-ret));
	}
	else {
		printf("Changed '%.*s' to '%s'\n", nameLen, arg, assign + 1);
	}
	return ret;
}


static int coredump_resend(oid_t oid, const char *output, const char *path)
{
	/* Server has different working directory */
	char *absPath = realpath(path, NULL);
	if (absPath == NULL) {
		int err = -errno;
		printf("Can't access '%s': %s\n", path, strerror(-err));
		return err;
	}

	/* Request data: "<output>\0<path>\0" */
	size_t outputSize = strlen(output) + 1;
	size_t size = outputSize + strlen(absPath) + 1;
	char *data = malloc(size);
	int ret;
	if (data == NULL) {
		ret = -ENOMEM;
	}
	else {
		memcpy(data, output, outputSize);
		memcpy(data + outputSize, absPath, size - outputSize);

		msg_t msg = { 0 };
		msg.type = mtDevCtl;
		msg.i.data = data;
		msg.i.size = size;
		ret = coredump_send(oid, &msg);
		free(data);
	}

	if (ret == -ENODEV) {
		printf("Unknown output '%s'\n", output);
	}
	else if (ret != 0) {
		printf("Failed to resend '%s' through %s: %s\n", absPath, output, strerror(-ret));
	}
	free(absPath);
	return ret;
}


static void coredump_help(const char *cmd)
{
	printf("Usage: %s [-h] [-g] [-s <name>=<value>] [-r <output> <path>]...\n", cmd);
	printf("  -g  list settings, -s  set setting, -r  resend saved coredump through output\n");
	printf("Example: %s -s FILE.MAX_THREADS=4\n", cmd);
	printf("         %s -r CONSOLE /coredumps/app!11@1700000000.core\n", cmd);
	printf("Content settings without <OUTPUT>. prefix apply to all outputs\n\n");
}


void psh_coredumpinfo(void)
{
	printf("configure coredump server settings");
}


int psh_coredump(int argc, char **argv)
{
	if (argc < 2) {
		coredump_help(argv[0]);
		return EXIT_SUCCESS;
	}

	oid_t oid;
	bool haveOid = false;
	int c;

	/* Commands are executed in the order given */
	optind = 0;
	while ((c = getopt_long(argc, argv, COREDUMP_OPTSTR, coredump_longOpts, NULL)) != -1) {
		int ret;

		if (c == 'h') {
			coredump_help(argv[0]);
			return EXIT_SUCCESS;
		}
		if ((c != 'g') && (c != 's') && (c != 'r')) {
			return EXIT_FAILURE;
		}

		if (!haveOid) {
			if (coredump_lookupDev(&oid) != 0) {
				return EXIT_FAILURE;
			}
			haveOid = true;
		}

		if (c == 'g') {
			ret = coredump_get(oid);
		}
		else if (c == 's') {
			ret = coredump_set(oid, optarg);
		}
		else {
			/* getopt handles one argument - <path> is taken from the next argv */
			if (optind >= argc) {
				printf("Error: Missing output or path for -r/--resend-elf\n");
				return EXIT_FAILURE;
			}
			ret = coredump_resend(oid, optarg, argv[optind++]);
		}

		if (ret != 0) {
			return EXIT_FAILURE;
		}
	}
	if (optind < argc) {
		printf("Error: Unexpected argument '%s'\n", argv[optind]);
		return EXIT_FAILURE;
	}
	return EXIT_SUCCESS;
}


void __attribute__((constructor)) coredump_registerapp(void)
{
	static psh_appentry_t app = { .name = "coredump", .run = psh_coredump, .info = psh_coredumpinfo };
	psh_registerapp(&app);
}
