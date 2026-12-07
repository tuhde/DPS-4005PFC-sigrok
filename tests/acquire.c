/*
 * Change settings from a second thread while an acquisition is running,
 * the way a GUI frontend such as SmuView does.
 *
 *   acquire CONN SECONDS [DELAY_MS KEY VALUE]...
 *
 * Prints the metadata updates and a line for each change of the readings.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <glib.h>
#include <libsigrok/libsigrok.h>

static struct sr_dev_inst *sdi;
static struct sr_session *session;
static int seconds, num_args;
static char **args;

static void check(int ret, const char *what)
{
	if (ret == SR_OK)
		return;
	fprintf(stderr, "%s: %s\n", what, sr_strerror(ret));
	exit(1);
}

static void datafeed(const struct sr_dev_inst *dev,
	const struct sr_datafeed_packet *packet, void *cb_data)
{
	static float last[3] = { -1, -1, -1 };
	const struct sr_datafeed_analog *analog;
	const struct sr_datafeed_meta *meta;
	const struct sr_channel *ch;
	const struct sr_config *src;
	gchar *text;
	GSList *l;
	float value;

	(void)dev;
	(void)cb_data;

	if (packet->type == SR_DF_META) {
		meta = packet->payload;
		for (l = meta->config; l; l = l->next) {
			src = l->data;
			text = g_variant_print(src->data, FALSE);
			printf("meta %s %s\n",
				sr_key_info_get(SR_KEY_CONFIG, src->key)->id, text);
			g_free(text);
		}
	} else if (packet->type == SR_DF_ANALOG) {
		analog = packet->payload;
		ch = analog->meaning->channels->data;
		value = *(const float *)analog->data;
		if (value != last[ch->index])
			printf("%s %.3f\n", ch->name, value);
		last[ch->index] = value;
	}
	fflush(stdout);
}

static gpointer control(gpointer unused)
{
	const struct sr_key_info *info;
	GVariant *value;
	int i, ret;

	(void)unused;

	for (i = 0; i + 2 < num_args; i += 3) {
		g_usleep(atoi(args[i]) * 1000);
		info = sr_key_info_name_get(SR_KEY_CONFIG, args[i + 1]);
		if (!info) {
			fprintf(stderr, "unknown key %s\n", args[i + 1]);
			continue;
		}
		if (info->datatype == SR_T_BOOL)
			value = g_variant_new_boolean(!strcmp(args[i + 2], "true"));
		else
			value = g_variant_new_double(g_ascii_strtod(args[i + 2], NULL));
		printf("set %s %s\n", args[i + 1], args[i + 2]);
		ret = sr_config_set(sdi, NULL, info->key, value);
		if (ret != SR_OK)
			printf("error %s\n", sr_strerror(ret));
		fflush(stdout);
	}

	return NULL;
}

static gboolean stop(gpointer unused)
{
	(void)unused;
	sr_session_stop(session);

	return G_SOURCE_REMOVE;
}

int main(int argc, char **argv)
{
	struct sr_context *ctx;
	struct sr_dev_driver **drivers, *driver;
	struct sr_config conn;
	GSList *options, *devices;
	GThread *thread;
	int i;

	if (argc < 3)
		return 2;
	seconds = atoi(argv[2]);
	args = argv + 3;
	num_args = argc - 3;

	check(sr_init(&ctx), "init");
	drivers = sr_driver_list(ctx);
	driver = NULL;
	for (i = 0; drivers[i]; i++) {
		if (!strcmp(drivers[i]->name, "dps-4005pfc"))
			driver = drivers[i];
	}
	if (!driver) {
		fprintf(stderr, "driver not found\n");
		return 1;
	}
	check(sr_driver_init(ctx, driver), "driver init");

	conn.key = SR_CONF_CONN;
	conn.data = g_variant_ref_sink(g_variant_new_string(argv[1]));
	options = g_slist_append(NULL, &conn);
	devices = sr_driver_scan(driver, options);
	if (!devices) {
		fprintf(stderr, "no device found\n");
		return 1;
	}
	sdi = devices->data;

	check(sr_dev_open(sdi), "open");
	check(sr_session_new(ctx, &session), "session");
	check(sr_session_dev_add(session, sdi), "add");
	check(sr_session_datafeed_callback_add(session, datafeed, NULL), "feed");
	check(sr_session_start(session), "start");
	g_timeout_add_seconds(seconds, stop, NULL);
	thread = g_thread_new("control", control, NULL);
	check(sr_session_run(session), "run");
	g_thread_join(thread);

	sr_session_destroy(session);
	sr_dev_close(sdi);
	sr_exit(ctx);

	return 0;
}
