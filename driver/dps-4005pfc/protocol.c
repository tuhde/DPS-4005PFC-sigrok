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

/*
 * The supply only knows front panel keys and encoder steps. Setting a value
 * therefore means operating the panel and watching the status frames.
 *
 * Observed behaviour of the hardware which this code relies on:
 * - U/I/P keys enter a setting mode; the encoder then changes that limit,
 *   and the limit in the status frame follows immediately.
 * - ENT leaves the mode keeping the new limit, "u" restores the old one.
 * - Leaving the U mode (either way) sets the output voltage to the limit.
 * - Outside of a setting mode the encoder changes the output voltage, in
 *   1 V steps, or in 10 mV steps in "fine" mode, up to the voltage limit.
 * - Current limit steps are 100 mA, or 10 mA in "fine" mode.
 * - The power limit is always voltage limit times current limit.
 * - Commands sent back to back get lost.
 */

#include <config.h>
#include <string.h>
#include "protocol.h"

#define CMD_KEY  0xaa
#define CMD_UP   0x55
#define CMD_DOWN 0xcc

#define KEY_U      0x00
#define KEY_EXIT   0x01
#define KEY_NORM   0x02
#define KEY_I      0x04
#define KEY_ENTER  0x05
#define KEY_FINE   0x06
#define KEY_OUTPUT 0x0c

#define MAX_STEPS 15

/* Time for a command to show up in the status frames. */
#define SETTLE_US    (600 * 1000)
/* Minimum time between encoder commands which are not read back. */
#define TRIM_US      (400 * 1000)
#define PHASE_US     (4 * 1000 * 1000)
#define OUTPUT_US    (3 * 1000 * 1000)
#define STALE_US     (2 * 1000 * 1000)
#define RUN_US       (60 * 1000 * 1000)

static int bcd(uint8_t hi, uint8_t lo)
{
	const int digit[] = { hi >> 4, hi & 0x0f, lo >> 4, lo & 0x0f };
	int i, value;

	value = 0;
	for (i = 0; i < 4; i++) {
		if (digit[i] > 9)
			return -1;
		value = value * 10 + digit[i];
	}

	return value;
}

static gboolean decode(const uint8_t *f, struct dps_status *s)
{
	s->voltage = RB16(f + 2);
	s->current = RB16(f + 4);
	s->power = bcd(f[6], f[7]);
	s->voltage_limit = RB16(f + 8);
	s->current_limit = RB16(f + 10);
	s->power_limit = bcd(f[12], f[13]);
	s->flags = f[14];

	return s->power >= 0 && s->power_limit >= 0 && !(s->flags & 0x01)
		&& s->voltage <= 4500 && s->current <= 6000
		&& s->voltage_limit <= 4500 && s->current_limit <= 6000;
}

/* Returns TRUE (1) if this byte completed a valid status frame. */
SR_PRIV int dps4005pfc_parse_byte(struct dev_context *devc, uint8_t byte)
{
	static const uint8_t header[] = { 0xeb, 0x90 };
	struct dps_status status;
	int i;

	devc->rx[devc->rx_len++] = byte;

	if (devc->rx_len <= 2) {
		if (byte != header[devc->rx_len - 1]) {
			devc->rx_len = (byte == header[0]) ? 1 : 0;
			devc->rx[0] = byte;
		}
		return 0;
	}

	if (devc->rx_len < FRAME_SIZE)
		return 0;

	if (!decode(devc->rx, &status)) {
		/* Resynchronize on the next header within the buffer. */
		for (i = 1; i < FRAME_SIZE - 1; i++) {
			if (devc->rx[i] == header[0] && devc->rx[i + 1] == header[1])
				break;
		}
		if (i == FRAME_SIZE - 1 && devc->rx[i] != header[0])
			i++;
		devc->rx_len = FRAME_SIZE - i;
		memmove(devc->rx, devc->rx + i, devc->rx_len);
		return 0;
	}
	devc->rx_len = 0;
	sr_spew("Frame: U %02x%02x I %02x%02x flags %02x.", devc->rx[2],
		devc->rx[3], devc->rx[4], devc->rx[5], devc->rx[14]);

	devc->previous = devc->status;
	devc->status = status;
	if (devc->frames
			&& status.voltage_limit == devc->previous.voltage_limit
			&& status.current_limit == devc->previous.current_limit
			&& status.power_limit == devc->previous.power_limit
			&& status.flags == devc->previous.flags)
		devc->stable_frames++;
	else
		devc->stable_frames = 0;
	devc->frames++;
	devc->last_frame_us = g_get_monotonic_time();

	return 1;
}

/* Blocks until a status frame arrives. For use outside of acquisition. */
SR_PRIV int dps4005pfc_read_frame(const struct sr_dev_inst *sdi, int timeout_ms)
{
	struct dev_context *devc;
	int64_t deadline;
	uint8_t byte;
	int ret;

	devc = sdi->priv;
	deadline = g_get_monotonic_time() + (int64_t)timeout_ms * 1000;

	while (g_get_monotonic_time() < deadline) {
		ret = serial_read_blocking(sdi->conn, &byte, 1, 20);
		if (ret < 0)
			return SR_ERR_IO;
		if (ret == 1 && dps4005pfc_parse_byte(devc, byte))
			return SR_OK;
	}

	return SR_ERR_TIMEOUT;
}

SR_PRIV void dps4005pfc_reset(struct dev_context *devc)
{
	devc->rx_len = 0;
	devc->frames = 0;
	devc->stable_frames = 0;
	devc->want_voltage = devc->want_current = -1;
	devc->want_power = devc->want_output = -1;
	devc->setpoint = -1;
	devc->job = JOB_NONE;
	devc->next_tx_us = 0;
	devc->output_pending = FALSE;
	devc->failed = FALSE;
}

SR_PRIV gboolean dps4005pfc_busy(const struct dev_context *devc)
{
	return devc->job != JOB_NONE || devc->output_pending
		|| devc->want_voltage >= 0 || devc->want_current >= 0
		|| devc->want_power >= 0 || devc->want_output >= 0;
}

/* The values the frontend gets: a pending request wins over the readback. */
SR_PRIV int dps4005pfc_voltage_target(const struct dev_context *devc)
{
	if (devc->want_voltage >= 0)
		return devc->want_voltage;
	if (devc->setpoint >= 0)
		return devc->setpoint;

	return devc->status.voltage_limit;
}

SR_PRIV int dps4005pfc_current_limit(const struct dev_context *devc)
{
	if (devc->want_current >= 0)
		return devc->want_current;

	return devc->status.current_limit;
}

SR_PRIV gboolean dps4005pfc_output_enabled(const struct dev_context *devc)
{
	if (devc->want_output >= 0)
		return devc->want_output;

	return (devc->status.flags & FLAG_OUTPUT) != 0;
}

static int send_command(const struct sr_dev_inst *sdi, uint8_t cmd,
	uint8_t arg, int64_t wait_us)
{
	struct dev_context *devc;
	const uint8_t packet[] = { 0xeb, 0x90, cmd, arg };

	devc = sdi->priv;
	sr_spew("Sending %02x %02x.", cmd, arg);
	devc->next_tx_us = g_get_monotonic_time() + wait_us;
	devc->stable_frames = 0;

	if (serial_write_blocking(sdi->conn, packet, sizeof(packet), 500)
			!= (int)sizeof(packet)) {
		sr_err("Failed to send command.");
		return SR_ERR_IO;
	}

	return SR_OK;
}

static void send_key(const struct sr_dev_inst *sdi, uint8_t key)
{
	send_command(sdi, CMD_KEY, key, SETTLE_US);
}

static void send_steps(const struct sr_dev_inst *sdi, int steps, int64_t wait_us)
{
	send_command(sdi, steps > 0 ? CMD_UP : CMD_DOWN,
		MIN(ABS(steps), MAX_STEPS), wait_us);
}

static void set_phase(struct dev_context *devc, enum dps_phase phase)
{
	devc->phase = phase;
	devc->deadline_us = g_get_monotonic_time() + PHASE_US;
}

/*
 * Leave a setting mode in the middle of an adjustment. Of the old and the
 * new limit, aim for the lower one: keep what has been stepped so far when
 * lowering, restore the old limit when raising.
 */
static void leave_mode(const struct sr_dev_inst *sdi)
{
	struct dev_context *devc;
	gboolean lowering;
	int64_t wait;
	int target;

	devc = sdi->priv;
	/* The status frames may lag behind, so go by what we have sent. */
	if (devc->job == JOB_NONE || (devc->phase != PHASE_WAIT_MODE
			&& devc->phase != PHASE_STEP))
		return;

	target = devc->job == JOB_VOLTAGE
		? devc->want_voltage : devc->want_current;
	lowering = target < devc->original_limit;

	/* A command sent too early would get lost. */
	wait = devc->next_tx_us - g_get_monotonic_time();
	if (wait > 0)
		g_usleep(wait);

	send_key(sdi, lowering ? KEY_ENTER : KEY_EXIT);
	if (devc->job == JOB_VOLTAGE)
		devc->setpoint = -1;
}

SR_PRIV void dps4005pfc_cancel(const struct sr_dev_inst *sdi)
{
	struct dev_context *devc;

	devc = sdi->priv;
	leave_mode(sdi);
	devc->job = JOB_NONE;
	devc->want_voltage = devc->want_current = -1;
	devc->want_power = devc->want_output = -1;
	devc->output_pending = FALSE;
}

static void fail_job(const struct sr_dev_inst *sdi, const char *reason)
{
	struct dev_context *devc;

	devc = sdi->priv;
	sr_err("Could not set the %s: %s.",
		devc->job == JOB_VOLTAGE ? "voltage" : "current limit", reason);
	leave_mode(sdi);
	if (devc->job == JOB_VOLTAGE) {
		devc->want_voltage = -1;
		devc->setpoint = -1;
	} else {
		devc->want_current = -1;
	}
	devc->job = JOB_NONE;
	devc->failed = TRUE;
}

/* Output switching has priority and also works within a setting mode. */
static gboolean process_output(const struct sr_dev_inst *sdi, int64_t now)
{
	struct dev_context *devc;
	int actual;

	devc = sdi->priv;
	actual = (devc->status.flags & FLAG_OUTPUT) != 0;

	if (devc->output_pending) {
		if (actual == devc->output_expected) {
			devc->output_pending = FALSE;
		} else if (now >= devc->output_deadline_us) {
			/* I/O is a toggle key, so never just send it again. */
			sr_err("The output did not switch %s.",
				devc->output_expected ? "on" : "off");
			devc->output_pending = FALSE;
			devc->want_output = -1;
			devc->failed = TRUE;
			return FALSE;
		} else {
			return TRUE;
		}
	}

	if (devc->want_output < 0)
		return FALSE;
	if (devc->want_output == actual) {
		devc->want_output = -1;
		return FALSE;
	}

	/* Respect the spacing to a previous command. */
	if (now >= devc->next_tx_us) {
		devc->output_expected = devc->want_output;
		devc->output_pending = TRUE;
		devc->output_deadline_us = now + OUTPUT_US;
		send_key(sdi, KEY_OUTPUT);
	}

	return TRUE;
}

/* Highest current limit in mA which keeps within a power limit. */
static int power_to_current(int power, int voltage_limit)
{
	int current;

	current = power * 100000 / voltage_limit;

	return MIN(current - current % 10, MAX_CURRENT);
}

static void process_voltage(const struct sr_dev_inst *sdi)
{
	struct dev_context *devc;
	const struct dps_status *s;
	int target, limit, diff;
	gboolean fine, in_mode;

	devc = sdi->priv;
	s = &devc->status;
	target = devc->want_voltage;
	/* The limit has 1 V resolution; round up, then trim downwards. */
	limit = (target + 99) / 100 * 100;
	fine = (s->flags & FLAG_FINE) != 0;
	in_mode = !(s->flags & FLAG_NOT_SET_U);

	switch (devc->phase) {
	case PHASE_START:
		if (devc->setpoint >= 0 && s->voltage_limit == limit) {
			set_phase(devc, PHASE_TRIM);
			break;
		}
		devc->original_limit = s->voltage_limit;
		devc->last_limit = -1;
		devc->no_progress = 0;
		send_key(sdi, KEY_U);
		set_phase(devc, PHASE_WAIT_MODE);
		break;
	case PHASE_WAIT_MODE:
		if (in_mode)
			set_phase(devc, PHASE_STEP);
		break;
	case PHASE_STEP:
		if (!in_mode) {
			fail_job(sdi, "setting mode was left unexpectedly");
			break;
		}
		diff = limit - s->voltage_limit;
		if (ABS(diff) < 100) {
			send_key(sdi, KEY_ENTER);
			set_phase(devc, PHASE_WAIT_EXIT);
			break;
		}
		if (s->voltage_limit == devc->last_limit) {
			if (++devc->no_progress >= 3) {
				fail_job(sdi, "voltage limit does not change");
				break;
			}
		} else {
			devc->no_progress = 0;
		}
		devc->last_limit = s->voltage_limit;
		send_steps(sdi, diff / 100, SETTLE_US);
		set_phase(devc, PHASE_STEP);
		break;
	case PHASE_WAIT_EXIT:
		if (in_mode)
			break;
		/* Leaving the mode has set the output voltage to the limit. */
		devc->setpoint = s->voltage_limit;
		set_phase(devc, PHASE_TRIM);
		break;
	case PHASE_TRIM:
		if (s->voltage_limit != limit) {
			/* A newer request needs another voltage limit. */
			set_phase(devc, PHASE_START);
			break;
		}
		diff = target - devc->setpoint;
		if (diff == 0) {
			devc->job_target = target;
			set_phase(devc, PHASE_RESTORE);
			break;
		}
		if (!fine) {
			send_key(sdi, KEY_FINE);
			set_phase(devc, PHASE_TRIM);
			break;
		}
		diff = CLAMP(diff, -MAX_STEPS, MAX_STEPS);
		send_steps(sdi, diff, TRIM_US);
		devc->setpoint += diff;
		set_phase(devc, PHASE_TRIM);
		break;
	case PHASE_RESTORE:
		if (fine != devc->original_fine) {
			send_key(sdi, devc->original_fine ? KEY_FINE : KEY_NORM);
			break;
		}
		if (devc->want_voltage == devc->job_target)
			devc->want_voltage = -1;
		devc->job = JOB_NONE;
		break;
	}
}

static void process_current(const struct sr_dev_inst *sdi)
{
	struct dev_context *devc;
	const struct dps_status *s;
	int diff, step;
	gboolean fine, in_mode, want_fine;

	devc = sdi->priv;
	s = &devc->status;
	fine = (s->flags & FLAG_FINE) != 0;
	in_mode = !(s->flags & FLAG_NOT_SET_I);

	switch (devc->phase) {
	case PHASE_START:
		if (ABS(devc->want_current - s->current_limit) < 10) {
			set_phase(devc, PHASE_RESTORE);
			devc->job_target = devc->want_current;
			break;
		}
		devc->original_limit = s->current_limit;
		devc->last_limit = -1;
		devc->no_progress = 0;
		send_key(sdi, KEY_I);
		set_phase(devc, PHASE_WAIT_MODE);
		break;
	case PHASE_WAIT_MODE:
		if (in_mode)
			set_phase(devc, PHASE_STEP);
		break;
	case PHASE_STEP:
		if (!in_mode) {
			fail_job(sdi, "setting mode was left unexpectedly");
			break;
		}
		diff = devc->want_current - s->current_limit;
		if (ABS(diff) < 10) {
			devc->job_target = devc->want_current;
			send_key(sdi, KEY_ENTER);
			set_phase(devc, PHASE_WAIT_EXIT);
			break;
		}
		want_fine = ABS(diff) < 100;
		if (fine != want_fine) {
			send_key(sdi, want_fine ? KEY_FINE : KEY_NORM);
			set_phase(devc, PHASE_STEP);
			break;
		}
		if (s->current_limit == devc->last_limit) {
			if (++devc->no_progress >= 3) {
				fail_job(sdi, "current limit does not change");
				break;
			}
		} else {
			devc->no_progress = 0;
		}
		devc->last_limit = s->current_limit;
		step = want_fine ? 10 : 100;
		send_steps(sdi, diff / step, SETTLE_US);
		set_phase(devc, PHASE_STEP);
		break;
	case PHASE_WAIT_EXIT:
		if (!in_mode)
			set_phase(devc, PHASE_RESTORE);
		break;
	case PHASE_TRIM:
		break;
	case PHASE_RESTORE:
		if (fine != devc->original_fine) {
			send_key(sdi, devc->original_fine ? KEY_FINE : KEY_NORM);
			break;
		}
		if (devc->want_current == devc->job_target)
			devc->want_current = -1;
		devc->job = JOB_NONE;
		break;
	}
}

/* Advance pending requests. Call with the lock held, after each frame. */
SR_PRIV void dps4005pfc_process(const struct sr_dev_inst *sdi)
{
	struct dev_context *devc;
	const struct dps_status *s;
	int64_t now;

	devc = sdi->priv;
	s = &devc->status;
	now = g_get_monotonic_time();

	if (!devc->frames)
		return;

	/* Changes made at the front panel invalidate what we know. */
	if (!(s->flags & FLAG_REMOTE) || (devc->job != JOB_VOLTAGE
			&& s->voltage_limit != devc->previous.voltage_limit
			&& devc->frames > 1))
		devc->setpoint = -1;

	if (!dps4005pfc_busy(devc))
		return;

	if (now - devc->last_frame_us > STALE_US) {
		sr_err("No data from the supply, dropping pending settings.");
		dps4005pfc_cancel(sdi);
		devc->setpoint = -1;
		devc->failed = TRUE;
		return;
	}
	if (!(s->flags & FLAG_REMOTE)) {
		sr_err("The supply is not in remote mode, press REM.");
		devc->job = JOB_NONE;
		devc->want_voltage = devc->want_current = -1;
		devc->want_power = devc->want_output = -1;
		devc->output_pending = FALSE;
		devc->failed = TRUE;
		return;
	}

	if (process_output(sdi, now))
		return;

	if (s->flags & FLAG_OVERTEMP) {
		if (devc->job != JOB_NONE)
			fail_job(sdi, "overtemperature");
		if (devc->want_voltage >= 0 || devc->want_current >= 0
				|| devc->want_power >= 0) {
			sr_err("Overtemperature, dropping pending settings.");
			devc->want_voltage = devc->want_current = -1;
			devc->want_power = -1;
			devc->failed = TRUE;
		}
		return;
	}

	if (devc->job != JOB_NONE && now >= devc->deadline_us) {
		fail_job(sdi, "timeout");
		return;
	}

	/* Wait until the last command had its effect. */
	if (now < devc->next_tx_us || devc->stable_frames < 1)
		return;

	if (devc->job == JOB_NONE) {
		/* Somebody else may have left a setting mode active. */
		if ((s->flags & FLAG_NOT_SET) != FLAG_NOT_SET) {
			send_key(sdi, KEY_EXIT);
			return;
		}
		if (devc->want_voltage >= 0) {
			devc->job = JOB_VOLTAGE;
		} else if (devc->want_power >= 0) {
			/* There is no separate power limit in the supply. */
			if (s->voltage_limit < 100) {
				sr_err("Cannot set a power limit at 0 V.");
				devc->want_power = -1;
				devc->failed = TRUE;
				return;
			}
			devc->want_current = power_to_current(devc->want_power,
				s->voltage_limit);
			devc->want_power = -1;
			devc->job = JOB_CURRENT;
		} else if (devc->want_current >= 0) {
			devc->job = JOB_CURRENT;
		} else {
			return;
		}
		devc->original_fine = (s->flags & FLAG_FINE) != 0;
		set_phase(devc, PHASE_START);
	}

	if (devc->job == JOB_VOLTAGE)
		process_voltage(sdi);
	else
		process_current(sdi);
}

/* Carry out pending requests synchronously, without a running acquisition. */
SR_PRIV int dps4005pfc_run(const struct sr_dev_inst *sdi)
{
	struct dev_context *devc;
	int64_t deadline;

	devc = sdi->priv;
	devc->failed = FALSE;
	devc->rx_len = 0;
	devc->stable_frames = 0;
	deadline = g_get_monotonic_time() + RUN_US;

	/* Frames which queued up since the last call are outdated. */
	serial_flush(sdi->conn);

	while (dps4005pfc_busy(devc)) {
		if (dps4005pfc_read_frame(sdi, 2000) != SR_OK) {
			sr_err("No data from the supply.");
			dps4005pfc_cancel(sdi);
			return SR_ERR_TIMEOUT;
		}
		dps4005pfc_process(sdi);
		if (g_get_monotonic_time() > deadline) {
			dps4005pfc_cancel(sdi);
			return SR_ERR_TIMEOUT;
		}
	}

	/* The last command may still be on its way. */
	while (g_get_monotonic_time() < devc->next_tx_us) {
		if (dps4005pfc_read_frame(sdi, 500) != SR_OK)
			break;
	}

	return devc->failed ? SR_ERR : SR_OK;
}

static void send_value(const struct sr_dev_inst *sdi, float value, int digits,
	enum sr_mq mq, enum sr_unit unit, enum sr_mqflag mqflags, int channel)
{
	struct sr_datafeed_packet packet;
	struct sr_datafeed_analog analog;
	struct sr_analog_encoding encoding;
	struct sr_analog_meaning meaning;
	struct sr_analog_spec spec;

	sr_analog_init(&analog, &encoding, &meaning, &spec, digits);
	analog.meaning->channels = g_slist_append(NULL,
		g_slist_nth_data(sdi->channels, channel));
	analog.meaning->mq = mq;
	analog.meaning->unit = unit;
	analog.meaning->mqflags = mqflags;
	analog.num_samples = 1;
	analog.data = &value;
	packet.type = SR_DF_ANALOG;
	packet.payload = &analog;
	sr_session_send(sdi, &packet);
	g_slist_free(analog.meaning->channels);
}

/* Tell the frontend about settings which have changed. */
static void send_changes(const struct sr_dev_inst *sdi)
{
	struct dev_context *devc;
	int voltage, current, output, overtemp;
	gboolean new_voltage, new_current, new_output, new_overtemp;

	devc = sdi->priv;

	g_mutex_lock(&devc->lock);
	voltage = dps4005pfc_voltage_target(devc);
	current = dps4005pfc_current_limit(devc);
	output = dps4005pfc_output_enabled(devc);
	overtemp = (devc->status.flags & FLAG_OVERTEMP) != 0;
	new_voltage = voltage != devc->sent_voltage_target;
	new_current = current != devc->sent_current_limit;
	new_output = output != devc->sent_output;
	new_overtemp = overtemp != devc->sent_overtemp;
	devc->sent_voltage_target = voltage;
	devc->sent_current_limit = current;
	devc->sent_output = output;
	devc->sent_overtemp = overtemp;
	g_mutex_unlock(&devc->lock);

	if (new_voltage)
		sr_session_send_meta(sdi, SR_CONF_VOLTAGE_TARGET,
			g_variant_new_double(voltage / 100.0));
	if (new_current)
		sr_session_send_meta(sdi, SR_CONF_CURRENT_LIMIT,
			g_variant_new_double(current / 1000.0));
	if (new_output)
		sr_session_send_meta(sdi, SR_CONF_ENABLED,
			g_variant_new_boolean(output));
	if (new_overtemp)
		sr_session_send_meta(sdi, SR_CONF_OVER_TEMPERATURE_PROTECTION_ACTIVE,
			g_variant_new_boolean(overtemp));
}

SR_PRIV int dps4005pfc_receive_data(int fd, int revents, void *cb_data)
{
	struct sr_dev_inst *sdi;
	struct dev_context *devc;
	struct dps_status status;
	uint8_t buf[64];
	int len, i;
	gboolean frame;

	(void)fd;
	(void)revents;

	if (!(sdi = cb_data) || !(devc = sdi->priv))
		return TRUE;

	len = serial_read_nonblocking(sdi->conn, buf, sizeof(buf));

	for (i = 0; i < len; i++) {
		g_mutex_lock(&devc->lock);
		frame = dps4005pfc_parse_byte(devc, buf[i]);
		if (frame) {
			dps4005pfc_process(sdi);
			status = devc->status;
		}
		g_mutex_unlock(&devc->lock);
		if (!frame)
			continue;

		/* Not under the lock, the frontend may call back into us. */
		std_session_send_df_frame_begin(sdi);
		send_value(sdi, status.voltage / 100.0f, 2, SR_MQ_VOLTAGE,
			SR_UNIT_VOLT, SR_MQFLAG_DC, 0);
		send_value(sdi, status.current / 1000.0f, 3, SR_MQ_CURRENT,
			SR_UNIT_AMPERE, SR_MQFLAG_DC, 1);
		send_value(sdi, status.power / 10.0f, 1, SR_MQ_POWER,
			SR_UNIT_WATT, 0, 2);
		std_session_send_df_frame_end(sdi);
		send_changes(sdi);

		sr_sw_limits_update_samples_read(&devc->limits, 1);
		if (sr_sw_limits_check(&devc->limits))
			break;
	}

	/* Timeouts must also work if the supply stops sending. */
	g_mutex_lock(&devc->lock);
	dps4005pfc_process(sdi);
	g_mutex_unlock(&devc->lock);

	if (sr_sw_limits_check(&devc->limits))
		sr_dev_acquisition_stop(sdi);

	return TRUE;
}
