/*
 * Phoenix-RTOS
 *
 * coredump server executable
 *
 * Copyright 2026 Phoenix Systems
 * Author: Jakub Klimek
 *
 * This file is part of Phoenix-RTOS.
 *
 * %LICENSE%
 */

#include <coredumpsrv/coredump.h>
#include <coredumpsrv/ctrl.h>
#include <coredumpsrv/outputs/console.h>
#include <coredumpsrv/outputs/file.h>
#include <coredumpsrv/settings.h>

#include <ctype.h>
#include <errno.h>
#include <getopt.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/threads.h>


#ifndef COREDUMPSRV_PRIO
#define COREDUMPSRV_PRIO 30
#endif


#ifndef COREDUMPSRV_CTRL_STACKSZ
#ifdef __arm__
#define COREDUMPSRV_CTRL_STACKSZ 1280
#else
#define COREDUMPSRV_CTRL_STACKSZ 4096
#endif
#endif

/* Separates output name from setting name: "<OUTPUT>.<SETTING>" */
#define SETTING_SEP '.'

/* Separates setting name from its value: "<NAME>=<VALUE>" */
#define SETTING_ASSIGN '='

#define MEM_SCOPE_CNT (sizeof(coredump_memScopeNames) / sizeof(coredump_memScopeNames[0]))

/* '+' stops at the first non-option argument instead of permuting argv */
#define SRV_OPTSTR "+hc:p:m:d:s:"


static uint8_t srv_ctrlStack[COREDUMPSRV_CTRL_STACKSZ] __attribute__((aligned(16)));


static const struct option srv_longOpts[] = {
	{ "help", no_argument, NULL, 'h' },
	{ "mem-chunk", required_argument, NULL, 'c' },
	{ "file-path", required_argument, NULL, 'p' },
	{ "file-max", required_argument, NULL, 'm' },
	{ "print-sleep", required_argument, NULL, 'd' },
	{ "set", required_argument, NULL, 's' },
	{ NULL, 0, NULL, 0 }
};


/* Parses "[<OUTPUT>.]<SETTING>=<VALUE>" */
static int srv_settingParse(const char *arg, char output[COREDUMP_OUTPUT_NAME_SIZE], int *setting, size_t *val)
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


static void srv_settingError(const char *arg, int err)
{
	const char *assign = strchr(arg, SETTING_ASSIGN);
	int nameLen = (assign != NULL) ? (int)(assign - arg) : (int)strlen(arg);

	if ((err == -EBADMSG) || (assign == NULL)) {
		printf("Invalid setting '%s', expected <name>%c<value>\n", arg, SETTING_ASSIGN);
	}
	else if (err == -ENODEV) {
		printf("Unknown output in '%.*s'\n", nameLen, arg);
	}
	else if (err == -ENOSYS) {
		printf("Unknown setting '%.*s'\n", nameLen, arg);
	}
	else if (err == -EINVAL) {
		printf("Invalid value '%s' for setting '%.*s'\n", assign + 1, nameLen, arg);
	}
	else {
		printf("Failed to set '%s': %s\n", arg, strerror(-err));
	}
}


static void srv_settingPrint(const char *output, int setting, size_t value)
{
	const char *name = ((setting >= 0) && (setting < coredumpSettingCount)) ? coredump_settingNames[setting] : "?";

	if ((setting == coredumpSettingMemScope) && (value < MEM_SCOPE_CNT)) {
		printf("%s%c%s = %s\n", output, SETTING_SEP, name, coredump_memScopeNames[value]);
	}
	else {
		printf("%s%c%s = %zu\n", output, SETTING_SEP, name, value);
	}
}


static void srv_printHelp(const char *cmd)
{
	printf("Usage: %s [-h] [-c <bytes>] [-p <dir>] [-m <count>] [-d <us>] [-s <name>=<value>]...\n", cmd);
	printf("  -c, --mem-chunk <bytes>     crashed process memory mapped at once, 0 for unlimited (default: %zu)\n",
			coredump_defaultOpts.maxMemChunk);
	printf("  -p, --file-path <dir>       FILE output directory (default: %s)\n", coredump_defaultFileOpts.path);
	printf("  -m, --file-max <count>      FILE output maximum number of dumps, 0 for unlimited (default: %zu)\n",
			coredump_defaultFileOpts.maxFiles);
	printf("  -d, --print-sleep <us>      CONSOLE output delay after each line (default: %lu)\n",
			coredump_defaultConsoleOpts.printSleepUs);
	printf("  -s, --set <name>=<value>    change content setting, also at runtime with psh applet 'coredump -s'\n");
	printf("Example: %s -p /coredumps -s FILE.MAX_THREADS=4\n", cmd);
	printf("Settings without <OUTPUT>. prefix apply to all outputs\n");

	size_t cnt = coredump_getOutputNames(NULL, 0);
	char(*names)[COREDUMP_OUTPUT_NAME_SIZE] = malloc(cnt * sizeof(*names));
	if (names != NULL) {
		cnt = coredump_getOutputNames(names, cnt);
		printf("Settings (default values):\n");
		for (size_t i = 0; i < cnt; i++) {
			for (int setting = 0; setting < coredumpSettingCount; setting++) {
				size_t val;
				if (coredump_getSetting(names[i], setting, &val) == 0) {
					srv_settingPrint(names[i], setting, val);
				}
			}
		}
		free(names);
	}
	printf("\n");
}


static int srv_parseUint(int opt, const char *value, unsigned long *res)
{
	char *end;

	errno = 0;
	*res = strtoul(value, &end, 0);
	if ((isdigit((unsigned char)*value) == 0) || (errno != 0) || (*end != '\0')) {
		printf("Error: Invalid value '%s' for -%c\n", value, opt);
		return -EINVAL;
	}
	return 0;
}


/* Parses server and output options - they are set only at initialization. Settings (-s) are applied later. */
static int srv_parseInitArgs(int argc, char *argv[], coredump_opts_t *opts, coredump_console_opts_t *console,
		coredump_file_opts_t *file, bool *help)
{
	unsigned long val;
	int c, ret = 0;

	optind = 0;
	while ((ret == 0) && ((c = getopt_long(argc, argv, SRV_OPTSTR, srv_longOpts, NULL)) != -1)) {
		switch (c) {
			case 'h':
				*help = true;
				return 0;
			case 'c':
				ret = srv_parseUint(c, optarg, &val);
				opts->maxMemChunk = val;
				break;
			case 'p':
				file->path = optarg;
				break;
			case 'm':
				ret = srv_parseUint(c, optarg, &val);
				file->maxFiles = val;
				break;
			case 'd':
				ret = srv_parseUint(c, optarg, &val);
				console->printSleepUs = val;
				break;
			case 's':
				/* Outputs aren't registered yet, applied by srv_applySettings() */
				break;
			default:
				/* getopt printed the error */
				return -EINVAL;
		}
	}
	if ((ret == 0) && (optind < argc)) {
		printf("Error: Unexpected argument '%s'\n", argv[optind]);
		ret = -EINVAL;
	}
	return ret;
}


/* Applies "-s <name>=<value>" arguments, the other options were validated by srv_parseInitArgs() */
static int srv_applySettings(int argc, char *argv[])
{
	int c;

	optind = 0;
	while ((c = getopt_long(argc, argv, SRV_OPTSTR, srv_longOpts, NULL)) != -1) {
		if (c != 's') {
			continue;
		}

		char output[COREDUMP_OUTPUT_NAME_SIZE];
		int setting;
		size_t val;
		int ret = srv_settingParse(optarg, output, &setting, &val);
		if (ret == 0) {
			ret = coredump_setSetting(output, setting, val);
		}
		if (ret != 0) {
			srv_settingError(optarg, ret);
			return ret;
		}
	}
	return 0;
}


int main(int argc, char *argv[])
{
	coredump_opts_t opts = coredump_defaultOpts;
	coredump_console_opts_t consoleOpts = coredump_defaultConsoleOpts;
	coredump_file_opts_t fileOpts = coredump_defaultFileOpts;
	bool help = false;

	int ret = srv_parseInitArgs(argc, argv, &opts, &consoleOpts, &fileOpts, &help);
	if (ret != 0) {
		return EXIT_FAILURE;
	}

	if (help) {
		srv_printHelp(argv[0]);
		return EXIT_SUCCESS;
	}

	char *consolePath = realpath(consoleOpts.path, NULL);
	if (consolePath != NULL) {
		consoleOpts.path = consolePath;
	}

	ret = coredump_init(&opts, &coredump_rleCodec);
	if (ret == 0) {
		ret = coredump_registerConsoleOutput(&consoleOpts, NULL);
	}
	if (ret == 0) {
		ret = coredump_registerFileOutput(&fileOpts, NULL);
	}
	if (ret != 0) {
		fprintf(stderr, "coredump_server: failed to initialize: %s\n", strerror(-ret));
		return EXIT_FAILURE;
	}

	if (srv_applySettings(argc, argv) != 0) {
		return EXIT_FAILURE;
	}

	(void)setPriority(COREDUMPSRV_PRIO);

	/* Fails if another instance is running */
	ret = coredump_ctrlStart(COREDUMPSRV_PRIO, srv_ctrlStack, sizeof(srv_ctrlStack));
	if (ret != 0) {
		coredump_printErr(COREDUMP_SETTINGS_DEV, ret);
		return EXIT_FAILURE;
	}

	/* Returns only on failure */
	coredump_printErr("stopped", coredump_serverthr());
	coredump_ctrlStop();
	return EXIT_FAILURE;
}
