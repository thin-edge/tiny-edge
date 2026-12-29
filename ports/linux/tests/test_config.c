/* SPDX-License-Identifier: Apache-2.0
 *
 * The configuration file, the flags over it, and the restart command line.
 */

#include "check.h"
#include "config.h"

#include <stdlib.h>
#include <string.h>

static struct agent_config cfg;
static char err[320];

static int parse(const char *text)
{
	config_free(&cfg);
	config_defaults(&cfg);
	err[0] = '\0';
	return config_parse_text(&cfg, text, "test.conf", err, sizeof(err));
}

static void file_format(void)
{
	CHECK(parse("# a comment\n"
		    "\n"
		    "   # an indented comment\n"
		    "c8y.url = a.example.com\n"
		    "  device.id=dev-1  \n"
		    "restart.command = echo a # b\n"
		    "device.type = first\n"
		    "device.type = second\r\n") == 0);
	CHECK(strcmp(cfg.c8y_url, "a.example.com") == 0);
	CHECK(strcmp(cfg.device_id, "dev-1") == 0);
	/* A '#' after the start is part of the value. */
	CHECK(strcmp(cfg.restart_command, "echo a # b") == 0);
	/* The last of a repeated key wins; CR is trimmed. */
	CHECK(strcmp(cfg.device_type, "second") == 0);
	CHECK(cfg.warnings == 0);

	/* An unknown key is a warning, not an error. */
	CHECK(parse("future.key = 1\nc8y.url = b\n") == 0);
	CHECK(cfg.warnings == 1);
	CHECK(strcmp(cfg.c8y_url, "b") == 0);

	/* Errors name the line. */
	CHECK(parse("c8y.url = a\n\n\n\n\n\nno equals sign\n") == -1);
	CHECK(strstr(err, "test.conf:7") != NULL);
	CHECK(parse(" = value\n") == -1);
	CHECK(parse("vitals.interval = soon\n") == -1);
	CHECK(strstr(err, "test.conf:1") != NULL);
	CHECK(parse("vitals.interval = 5\n") == -1); /* too often */
	CHECK(parse("vitals.interval = 0\n") == 0 && cfg.vitals_interval == 0);
	CHECK(parse("vitals.interval = 60\n") == 0 && cfg.vitals_interval == 60);
	CHECK(parse("agent.log_level = loud\n") == -1);
	CHECK(parse("agent.log_level = debug\n") == 0 && cfg.log_level == 4);
	CHECK(parse("agent.log = syslog\n") == 0 && cfg.syslog);
	CHECK(parse("agent.log = file\n") == -1);
	CHECK(parse("restart.timeout = 0\n") == -1);
	CHECK(parse("firmware.trial_boots = 3\n") == 0 &&
	      cfg.fw_trial_boots == 3);
	CHECK(parse("firmware.install_timeout = -1\n") == -1);

	/* A line over the limit. */
	{
		char text[AGENT_LINE_MAX + 32];

		memset(text, 'a', sizeof(text));
		memcpy(text, "device.id = ", 12);
		text[sizeof(text) - 2] = '\n';
		text[sizeof(text) - 1] = '\0';
		CHECK(parse(text) == -1);
		CHECK(strstr(err, "longer") != NULL);
	}

	/* Empty values: off for the socket, a closed list for the shell,
	 * unset for anything else. */
	CHECK(parse("local.socket =\nshell.allow =\ndevice.id =\n") == 0);
	CHECK(cfg.local_socket != NULL && cfg.local_socket[0] == '\0');
	CHECK(cfg.shell_allow != NULL && cfg.shell_allow[0] == '\0');
	CHECK(cfg.device_id == NULL);

	/* Secrets are noticed, for the permission warning. */
	CHECK(parse("c8y.url = a\n") == 0 && !cfg.file_has_secret);
	CHECK(parse("c8y.one_time_password = abc\n") == 0 &&
	      cfg.file_has_secret);
}

static void log_types(void)
{
	CHECK(parse("log.messages = /var/log/messages\n"
		    "log.journal = !journalctl -n 1000 --no-pager\n") == 0);
	CHECK(cfg.nlogs == 2);
	CHECK(strcmp(cfg.logs[0].type, "messages") == 0);
	CHECK(!cfg.logs[0].command);
	CHECK(strcmp(cfg.logs[0].source, "/var/log/messages") == 0);
	CHECK(cfg.logs[1].command);
	CHECK(strcmp(cfg.logs[1].source, "journalctl -n 1000 --no-pager") == 0);

	/* The same type again replaces it. */
	CHECK(parse("log.a = /x\nlog.a = /y\n") == 0);
	CHECK(cfg.nlogs == 1 && strcmp(cfg.logs[0].source, "/y") == 0);

	CHECK(parse("log.bad name = /x\n") == -1);
	CHECK(parse("log. = /x\n") == -1);
	CHECK(parse("log.tedge-log = /x\n") == -1); /* the client's own */
	CHECK(parse("log.a = relative/path\n") == -1);
	CHECK(parse("log.a = !\n") == -1);
	CHECK(parse("log.a =\n") == -1);
}

static void flags(void)
{
	char a0[] = "tiny-edge", a1[] = "-c", a2[] = "/etc/x.conf",
	     a3[] = "-t", a4[] = "b.example.com", a5[] = "--one-time-password",
	     a6[] = "secret-otp", a7[] = "-l", a8[] = "debug",
	     a9[] = "--syslog";
	char *argv[] = { a0, a1, a2, a3, a4, a5, a6, a7, a8, a9, NULL };
	struct agent_options opt;

	CHECK(parse("c8y.url = a.example.com\nc8y.one_time_password = old\n") ==
	      0);
	CHECK(config_parse_args(&opt, 10, argv) == 0);
	CHECK(opt.config_given && strcmp(opt.config_path, "/etc/x.conf") == 0);
	/* The password is copied, and the argument wiped for ps. */
	CHECK(opt.otp != NULL && strcmp(opt.otp, "secret-otp") == 0);
	CHECK(strstr(a6, "secret") == NULL);
	CHECK(config_apply(&cfg, &opt, err, sizeof(err)) == 0);
	/* Flags win over the file. */
	CHECK(strcmp(cfg.c8y_url, "b.example.com") == 0);
	CHECK(strcmp(cfg.otp, "secret-otp") == 0);
	CHECK(cfg.log_level == 4);
	CHECK(cfg.syslog);
	free(opt.otp);

	/* The environment, under the flags, and removed. */
	{
		char b0[] = "tiny-edge";
		char *argv2[] = { b0, NULL };

		CHECK(parse("c8y.one_time_password = from-file\n") == 0);
		setenv("TINY_EDGE_OTP", "from-env", 1);
		CHECK(config_parse_args(&opt, 1, argv2) == 0);
		CHECK(config_apply(&cfg, &opt, err, sizeof(err)) == 0);
		CHECK(strcmp(cfg.otp, "from-env") == 0);
		CHECK(getenv("TINY_EDGE_OTP") == NULL);
	}

	/* A bad level from the command line. */
	{
		char b0[] = "tiny-edge", b1[] = "--log-level=noisy";
		char *argv2[] = { b0, b1, NULL };

		CHECK(config_parse_args(&opt, 2, argv2) == 0);
		CHECK(config_apply(&cfg, &opt, err, sizeof(err)) == -1);
	}
}

static int count(char **v)
{
	int n = 0;

	while (v[n] != NULL) {
		n++;
	}
	return n;
}

static bool has(char **v, const char *s)
{
	for (int i = 0; v[i] != NULL; i++) {
		if (strstr(v[i], s) != NULL) {
			return true;
		}
	}
	return false;
}

static void restart_argv(void)
{
	char a0[] = "/usr/bin/tiny-edge", a1[] = "-o", a2[] = "pw1",
	     a3[] = "-opw2", a4[] = "--one-time-password", a5[] = "pw3",
	     a6[] = "--one-time-password=pw4", a7[] = "--one=pw5",
	     a8[] = "-c", a9[] = "/etc/t.conf", a10[] = "--one-time", a11[] = "pw6";
	char *argv[] = { a0, a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11, NULL };
	char **out = config_restart_argv(12, argv);

	CHECK(out != NULL);
	CHECK(count(out) == 3);
	CHECK(strcmp(out[0], "/usr/bin/tiny-edge") == 0);
	CHECK(strcmp(out[1], "-c") == 0 && strcmp(out[2], "/etc/t.conf") == 0);
	CHECK(!has(out, "pw"));
	free(out);
}

static void validate(void)
{
	CHECK(parse("") == 0);
	CHECK(config_validate(&cfg, err, sizeof(err)) == 0);

	/* An installer needs a way to reboot. */
	CHECK(parse("firmware.install_command = rauc install \"$1\"\n") == 0);
	CHECK(config_validate(&cfg, err, sizeof(err)) == -1);
	CHECK(strstr(err, "reboot") != NULL);
	CHECK(parse("firmware.install_command = x\nrestart.command = reboot\n") ==
	      0);
	CHECK(config_validate(&cfg, err, sizeof(err)) == 0);
	CHECK(strcmp(config_fw_reboot_command(&cfg), "reboot") == 0);
	CHECK(parse("firmware.install_command = x\n"
		    "firmware.reboot_command = none\n") == 0);
	CHECK(config_validate(&cfg, err, sizeof(err)) == 0);
	CHECK(config_fw_reboot_command(&cfg) == NULL);
	CHECK(parse("restart.command = reboot\n"
		    "firmware.reboot_command = systemctl reboot\n") == 0);
	CHECK(strcmp(config_fw_reboot_command(&cfg), "systemctl reboot") == 0);

	/* A handler stands in for the commands, and needs a reboot too. */
	CHECK(parse("firmware.handler = /usr/lib/h\n") == 0);
	CHECK(config_validate(&cfg, err, sizeof(err)) == -1);
	CHECK(strstr(err, "firmware.handler needs a reboot") != NULL);
	CHECK(parse("firmware.handler = /usr/lib/h\nrestart.command = reboot\n"
		    "firmware.verify_timeout = 30\n") == 0);
	CHECK(config_validate(&cfg, err, sizeof(err)) == 0);
	CHECK(cfg.fw_verify_timeout == 30);
	CHECK(parse("firmware.handler = h\nrestart.command = reboot\n") == 0);
	CHECK(config_validate(&cfg, err, sizeof(err)) == -1);
	CHECK(parse("firmware.handler = /usr/lib/h\nrestart.command = reboot\n"
		    "firmware.commit_command = x\n") == 0);
	CHECK(config_validate(&cfg, err, sizeof(err)) == -1);
	CHECK(parse("firmware.download = proxy\n") == 0 && cfg.fw_proxy);
	CHECK(parse("firmware.download = file\n") == 0 && !cfg.fw_proxy);
	CHECK(parse("firmware.download = stream\n") == -1);
	CHECK(parse("firmware.verify_timeout = 0\n") == -1);
	CHECK(parse("firmware.verify_timeout = 601\n") == -1);

	CHECK(parse("agent.state_dir = relative\n") == 0);
	CHECK(config_validate(&cfg, err, sizeof(err)) == -1);
	CHECK(parse("local.socket = relative.sock\n") == 0);
	CHECK(config_validate(&cfg, err, sizeof(err)) == -1);
	CHECK(parse("firmware.image_dir = tmp\n") == 0);
	CHECK(config_validate(&cfg, err, sizeof(err)) == -1);
	CHECK(parse("vitals.disk = data\n") == 0);
	CHECK(config_validate(&cfg, err, sizeof(err)) == -1);
	CHECK(strstr(err, "vitals.disk") != NULL);
	CHECK(parse("vitals.disk = /data\n") == 0);
	CHECK(config_validate(&cfg, err, sizeof(err)) == 0);

	/* The socket's directory is opened to local.group: never the
	 * state directory. */
	CHECK(parse("agent.state_dir = /var/lib/tiny-edge\n"
		    "local.socket = /var/lib/tiny-edge/tiny-edge.sock\n") == 0);
	CHECK(config_validate(&cfg, err, sizeof(err)) == -1);
	CHECK(strstr(err, "agent.state_dir") != NULL);
	CHECK(parse("agent.state_dir = /var/lib/tiny-edge/\n"
		    "local.socket = /var/lib/tiny-edge/run/t.sock\n") == 0);
	CHECK(config_validate(&cfg, err, sizeof(err)) == -1);
	CHECK(parse("agent.state_dir = /var/lib/tiny-edge\n"
		    "local.socket = /var/lib/tiny-edge2/t.sock\n") == 0);
	CHECK(config_validate(&cfg, err, sizeof(err)) == 0);

	CHECK(strcmp(config_log_level_name(1), "error") == 0);
	CHECK(strcmp(config_log_level_name(4), "debug") == 0);
	{
		char text[300];

		snprintf(text, sizeof(text), "local.socket = /%0150d\n", 0);
		CHECK(parse(text) == 0);
		CHECK(config_validate(&cfg, err, sizeof(err)) == -1);
	}
}

static void missing_file(void)
{
	config_free(&cfg);
	config_defaults(&cfg);
	CHECK(config_load_file(&cfg, "/nonexistent/tiny-edge.conf", false, err,
			       sizeof(err)) == 0);
	CHECK(config_load_file(&cfg, "/nonexistent/tiny-edge.conf", true, err,
			       sizeof(err)) == -1);
}

static void remote_access(void)
{
	const uint8_t lo[4] = { 127, 0, 0, 1 };
	const uint8_t lan[4] = { 192, 168, 1, 20 };

	/* Unset: the build's policy decides. */
	CHECK(config_remote_access_allowed(NULL, "anything", lan, 1));
	/* none, or empty: nothing. */
	CHECK(!config_remote_access_allowed("none", "localhost", lo, 22));
	CHECK(!config_remote_access_allowed("", "localhost", lo, 22));
	/* By name (case ignored) or by address, and the port exactly. */
	CHECK(config_remote_access_allowed("127.0.0.1:22", "localhost", lo,
					   22));
	CHECK(config_remote_access_allowed("LocalHost:22", "localhost", lan,
					   22));
	CHECK(!config_remote_access_allowed("127.0.0.1:22", "localhost", lo,
					    2222));
	CHECK(!config_remote_access_allowed("127.0.0.1:22", "x", lan, 22));
	CHECK(config_remote_access_allowed(" 127.0.0.1:22 , plc.lan:502 ",
					   "plc.lan", lan, 502));
	CHECK(!config_remote_access_allowed("plc.lan:502x, :22, plc.lan:0",
					    "plc.lan", lan, 502));
	CHECK(!config_remote_access_allowed("plc.lan:502", "plc.lan.evil", lan,
					    502));
}

int main(void)
{
	file_format();
	log_types();
	flags();
	restart_argv();
	validate();
	missing_file();
	remote_access();
	config_free(&cfg);
	CHECK_DONE("config");
}
