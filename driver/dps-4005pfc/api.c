/*
 * This file is part of the libsigrok project.
 *
 * Copyright (C) 2026 Till Uhde <till@uhde.com>
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#include <config.h>
#include <math.h>
#include "protocol.h"

/* DTR powers the optocoupler of the supply's interface. */
#define SERIALCOMM "1200/8n1/dtr=1"

static const uint32_t scanopts[] = {
	SR_CONF_CONN,
	SR_CONF_SERIALCOMM,
};

static const uint32_t drvopts[] = {
	SR_CONF_POWER_SUPPLY,
};

static const uint32_t devopts[] = {
	SR_CONF_CONTINUOUS,
	SR_CONF_LIMIT_SAMPLES | SR_CONF_GET | SR_CONF_SET,
	SR_CONF_LIMIT_MSEC | SR_CONF_GET | SR_CONF_SET,
	SR_CONF_VOLTAGE | SR_CONF_GET,
	SR_CONF_VOLTAGE_TARGET | SR_CONF_GET | SR_CONF_SET | SR_CONF_LIST,
	SR_CONF_CURRENT | SR_CONF_GET,
	SR_CONF_CURRENT_LIMIT | SR_CONF_GET | SR_CONF_SET | SR_CONF_LIST,
	SR_CONF_POWER | SR_CONF_GET,
	SR_CONF_POWER_TARGET | SR_CONF_GET | SR_CONF_SET | SR_CONF_LIST,
	SR_CONF_ENABLED | SR_CONF_GET | SR_CONF_SET,
	SR_CONF_OVER_TEMPERATURE_PROTECTION_ACTIVE | SR_CONF_GET,
};

static GSList *scan(struct sr_dev_driver *di, GSList *options)
{
	struct sr_dev_inst *sdi;
	struct dev_context *devc;
	struct sr_serial_dev_inst *serial;
	struct sr_config *src;
	GSList *l;
	const char *conn, *serialcomm;
	int ret;

	conn = NULL;
	serialcomm = SERIALCOMM;
	for (l = options; l; l = l->next) {
		src = l->data;
		switch (src->key) {
		case SR_CONF_CONN:
			conn = g_variant_get_string(src->data, NULL);
			break;
		case SR_CONF_SERIALCOMM:
			serialcomm = g_variant_get_string(src->data, NULL);
			break;
		}
	}
	if (!conn)
		return NULL;

	serial = sr_serial_dev_inst_new(conn, serialcomm);
	if (serial_open(serial, SERIAL_RDWR) != SR_OK) {
		sr_serial_dev_inst_free(serial);
		return NULL;
	}

	sdi = g_malloc0(sizeof(struct sr_dev_inst));
	sdi->status = SR_ST_INACTIVE;
	sdi->vendor = g_strdup("Voltcraft");
	sdi->model = g_strdup("DPS-4005PFC");
	sdi->inst_type = SR_INST_SERIAL;
	sdi->conn = serial;

	devc = g_malloc0(sizeof(struct dev_context));
	g_mutex_init(&devc->lock);
	sr_sw_limits_init(&devc->limits);
	dps4005pfc_reset(devc);
	sdi->priv = devc;

	/* The supply sends by itself, just listen. Require two frames. */
	serial_flush(serial);
	ret = dps4005pfc_read_frame(sdi, 2000);
	if (ret == SR_OK)
		ret = dps4005pfc_read_frame(sdi, 1000);
	serial_close(serial);
	if (ret != SR_OK) {
		g_mutex_clear(&devc->lock);
		sr_serial_dev_inst_free(serial);
		sdi->conn = NULL;
		sr_dev_inst_free(sdi);
		g_free(devc);
		return NULL;
	}

	/* SmuView derives the quantity from these names. */
	sr_channel_new(sdi, 0, SR_CHANNEL_ANALOG, TRUE, "V");
	sr_channel_new(sdi, 1, SR_CHANNEL_ANALOG, TRUE, "I");
	sr_channel_new(sdi, 2, SR_CHANNEL_ANALOG, TRUE, "P");

	return std_scan_complete(di, g_slist_append(NULL, sdi));
}

static int dev_open(struct sr_dev_inst *sdi)
{
	struct dev_context *devc;
	int ret;

	devc = sdi->priv;

	if ((ret = std_serial_dev_open(sdi)) != SR_OK)
		return ret;

	dps4005pfc_reset(devc);
	serial_flush(sdi->conn);
	if ((ret = dps4005pfc_read_frame(sdi, 2000)) != SR_OK) {
		sr_err("No data from the supply.");
		std_serial_dev_close(sdi);
		return ret;
	}

	return SR_OK;
}

static int config_get(uint32_t key, GVariant **data,
	const struct sr_dev_inst *sdi, const struct sr_channel_group *cg)
{
	struct dev_context *devc;
	int ret;

	(void)cg;

	if (!sdi)
		return SR_ERR_ARG;
	devc = sdi->priv;

	ret = SR_OK;
	g_mutex_lock(&devc->lock);
	switch (key) {
	case SR_CONF_LIMIT_SAMPLES:
	case SR_CONF_LIMIT_MSEC:
		ret = sr_sw_limits_config_get(&devc->limits, key, data);
		break;
	case SR_CONF_VOLTAGE:
		*data = g_variant_new_double(devc->status.voltage / 100.0);
		break;
	case SR_CONF_VOLTAGE_TARGET:
		*data = g_variant_new_double(
			dps4005pfc_voltage_target(devc) / 100.0);
		break;
	case SR_CONF_CURRENT:
		*data = g_variant_new_double(devc->status.current / 1000.0);
		break;
	case SR_CONF_CURRENT_LIMIT:
		*data = g_variant_new_double(
			dps4005pfc_current_limit(devc) / 1000.0);
		break;
	case SR_CONF_POWER:
		*data = g_variant_new_double(devc->status.power / 10.0);
		break;
	case SR_CONF_POWER_TARGET:
		*data = g_variant_new_double(devc->status.power_limit / 10.0);
		break;
	case SR_CONF_ENABLED:
		*data = g_variant_new_boolean(dps4005pfc_output_enabled(devc));
		break;
	case SR_CONF_OVER_TEMPERATURE_PROTECTION_ACTIVE:
		*data = g_variant_new_boolean(
			(devc->status.flags & FLAG_OVERTEMP) != 0);
		break;
	default:
		ret = SR_ERR_NA;
	}
	g_mutex_unlock(&devc->lock);

	return ret;
}

/* Convert a requested value into wire units, checking the range. */
static int to_units(GVariant *data, double scale, int resolution, int max)
{
	double value;
	long units;

	value = g_variant_get_double(data) * scale / resolution;
	if (!(value > -0.5 && value < max / resolution + 0.5))
		return -1;
	units = lround(value) * resolution;

	return units;
}

static int config_set(uint32_t key, GVariant *data,
	const struct sr_dev_inst *sdi, const struct sr_channel_group *cg)
{
	struct dev_context *devc;
	int ret, value, *want;

	(void)cg;

	devc = sdi->priv;

	switch (key) {
	case SR_CONF_LIMIT_SAMPLES:
	case SR_CONF_LIMIT_MSEC:
		return sr_sw_limits_config_set(&devc->limits, key, data);
	case SR_CONF_VOLTAGE_TARGET:
		value = to_units(data, 100, 1, MAX_VOLTAGE);
		want = &devc->want_voltage;
		break;
	case SR_CONF_CURRENT_LIMIT:
		value = to_units(data, 1000, 10, MAX_CURRENT);
		want = &devc->want_current;
		break;
	case SR_CONF_POWER_TARGET:
		value = to_units(data, 1, 1, MAX_POWER);
		want = &devc->want_power;
		break;
	case SR_CONF_ENABLED:
		value = g_variant_get_boolean(data) ? 1 : 0;
		want = &devc->want_output;
		break;
	default:
		return SR_ERR_NA;
	}
	if (value < 0)
		return SR_ERR_ARG;

	g_mutex_lock(&devc->lock);
	ret = SR_OK;
	if (devc->acquiring) {
		/* The acquisition thread does all of the serial I/O. */
		if (!(devc->status.flags & FLAG_REMOTE)) {
			sr_err("The supply is not in remote mode, press REM.");
			ret = SR_ERR;
		} else {
			*want = value;
		}
	} else {
		*want = value;
		ret = dps4005pfc_run(sdi);
	}
	g_mutex_unlock(&devc->lock);

	return ret;
}

static int config_list(uint32_t key, GVariant **data,
	const struct sr_dev_inst *sdi, const struct sr_channel_group *cg)
{
	switch (key) {
	case SR_CONF_SCAN_OPTIONS:
	case SR_CONF_DEVICE_OPTIONS:
		return STD_CONFIG_LIST(key, data, sdi, cg, scanopts, drvopts, devopts);
	case SR_CONF_VOLTAGE_TARGET:
		*data = std_gvar_min_max_step(0, MAX_VOLTAGE / 100.0, 0.01);
		break;
	case SR_CONF_CURRENT_LIMIT:
		*data = std_gvar_min_max_step(0, MAX_CURRENT / 1000.0, 0.01);
		break;
	case SR_CONF_POWER_TARGET:
		*data = std_gvar_min_max_step(0, MAX_POWER, 1);
		break;
	default:
		return SR_ERR_NA;
	}

	return SR_OK;
}

static int dev_acquisition_start(const struct sr_dev_inst *sdi)
{
	struct dev_context *devc;
	struct sr_serial_dev_inst *serial;

	devc = sdi->priv;
	serial = sdi->conn;

	g_mutex_lock(&devc->lock);
	devc->acquiring = TRUE;
	devc->rx_len = 0;
	devc->sent_voltage_target = devc->sent_current_limit = -1;
	devc->sent_output = devc->sent_overtemp = -1;
	devc->last_frame_us = g_get_monotonic_time();
	g_mutex_unlock(&devc->lock);

	serial_flush(serial);
	sr_sw_limits_acquisition_start(&devc->limits);
	std_session_send_df_header(sdi);

	return serial_source_add(sdi->session, serial, G_IO_IN, 100,
			dps4005pfc_receive_data, (void *)sdi);
}

static int dev_acquisition_stop(struct sr_dev_inst *sdi)
{
	struct dev_context *devc;

	devc = sdi->priv;

	g_mutex_lock(&devc->lock);
	/* Do not leave the supply in the middle of an adjustment. */
	dps4005pfc_cancel(sdi);
	devc->acquiring = FALSE;
	g_mutex_unlock(&devc->lock);

	return std_serial_dev_acquisition_stop(sdi);
}

static struct sr_dev_driver dps_4005pfc_driver_info = {
	.name = "dps-4005pfc",
	.longname = "DPS-4005PFC",
	.api_version = 1,
	.init = std_init,
	.cleanup = std_cleanup,
	.scan = scan,
	.dev_list = std_dev_list,
	.dev_clear = std_dev_clear,
	.config_get = config_get,
	.config_set = config_set,
	.config_list = config_list,
	.dev_open = dev_open,
	.dev_close = std_serial_dev_close,
	.dev_acquisition_start = dev_acquisition_start,
	.dev_acquisition_stop = dev_acquisition_stop,
	.context = NULL,
};
SR_REGISTER_DEV_DRIVER(dps_4005pfc_driver_info);
