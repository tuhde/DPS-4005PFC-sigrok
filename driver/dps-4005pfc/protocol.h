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

#ifndef LIBSIGROK_HARDWARE_DPS_4005PFC_PROTOCOL_H
#define LIBSIGROK_HARDWARE_DPS_4005PFC_PROTOCOL_H

#include <stdint.h>
#include <glib.h>
#include <libsigrok/libsigrok.h>
#include "libsigrok-internal.h"

#define LOG_PREFIX "dps-4005pfc"

/*
 * Bytes of a status frame that carry data. The supply sends one more byte
 * (0x00) after them, which is skipped while searching for the next header.
 */
#define FRAME_SIZE 15

/* Status flags. The setting mode bits are 0 while that value is being set. */
#define FLAG_REMOTE   0x02
#define FLAG_OUTPUT   0x04
#define FLAG_OVERTEMP 0x08
#define FLAG_NOT_SET_P 0x10
#define FLAG_NOT_SET_I 0x20
#define FLAG_NOT_SET_U 0x40
#define FLAG_NOT_SET  (FLAG_NOT_SET_P | FLAG_NOT_SET_I | FLAG_NOT_SET_U)
#define FLAG_FINE     0x80

/* Limits, in the units used on the wire. */
#define MAX_VOLTAGE 4000 /* 10 mV */
#define MAX_CURRENT 5100 /* mA */
#define MAX_POWER   204  /* W */

struct dps_status {
	int voltage;       /* 10 mV */
	int current;       /* mA */
	int power;         /* 100 mW */
	int voltage_limit; /* 10 mV */
	int current_limit; /* mA */
	int power_limit;   /* 100 mW */
	uint8_t flags;
};

enum dps_job {
	JOB_NONE,
	JOB_VOLTAGE,
	JOB_CURRENT,
};

enum dps_phase {
	PHASE_START,
	PHASE_WAIT_MODE,
	PHASE_STEP,
	PHASE_WAIT_EXIT,
	PHASE_TRIM,
	PHASE_RESTORE,
};

struct dev_context {
	struct sr_sw_limits limits;

	/* Protects everything below; config_*() may run in another thread. */
	GMutex lock;
	gboolean acquiring;

	uint8_t rx[FRAME_SIZE];
	int rx_len;
	struct dps_status status;
	struct dps_status previous;
	uint64_t frames;
	int64_t last_frame_us;
	int stable_frames;

	/* Requested values, -1 if there is no request. */
	int want_voltage; /* 10 mV */
	int want_current; /* mA */
	int want_power;   /* W */
	int want_output;  /* 0 or 1 */

	/* Output voltage as set by us, -1 if unknown. The supply never
	 * reports it, only the measured voltage. */
	int setpoint;     /* 10 mV */

	enum dps_job job;
	enum dps_phase phase;
	int job_target;
	int original_limit;
	int last_limit;
	int no_progress;
	gboolean original_fine;
	int64_t next_tx_us;
	int64_t deadline_us;

	gboolean output_pending;
	int output_expected;
	int64_t output_deadline_us;

	gboolean failed;

	/* Last values announced to the frontend. */
	int sent_voltage_target;
	int sent_current_limit;
	int sent_output;
	int sent_overtemp;
};

SR_PRIV int dps4005pfc_parse_byte(struct dev_context *devc, uint8_t byte);
SR_PRIV int dps4005pfc_read_frame(const struct sr_dev_inst *sdi, int timeout_ms);
SR_PRIV void dps4005pfc_reset(struct dev_context *devc);
SR_PRIV gboolean dps4005pfc_busy(const struct dev_context *devc);
SR_PRIV void dps4005pfc_process(const struct sr_dev_inst *sdi);
SR_PRIV void dps4005pfc_cancel(const struct sr_dev_inst *sdi);
SR_PRIV int dps4005pfc_run(const struct sr_dev_inst *sdi);
SR_PRIV int dps4005pfc_voltage_target(const struct dev_context *devc);
SR_PRIV int dps4005pfc_current_limit(const struct dev_context *devc);
SR_PRIV gboolean dps4005pfc_output_enabled(const struct dev_context *devc);
SR_PRIV int dps4005pfc_receive_data(int fd, int revents, void *cb_data);

#endif
