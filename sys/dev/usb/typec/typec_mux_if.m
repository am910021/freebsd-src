#-
# SPDX-License-Identifier: BSD-2-Clause
#
# Copyright (c) 2026 Fang, Wei-Xiang (Yuri) <am910021@gmail.com>
#

#include <sys/bus.h>
#include <dev/usb/typec/usb_typec.h>

INTERFACE typec_mux;

CODE {
	static int
	typec_mux_default_set(device_t dev, enum typec_mux_mode mode)
	{
		return (EOPNOTSUPP);
	}

	static int
	typec_mux_default_hpd(device_t dev, int level, int irq)
	{
		return (EOPNOTSUPP);
	}
};

METHOD int set {
	device_t dev;
	enum typec_mux_mode mode;
} DEFAULT typec_mux_default_set;

METHOD int hpd {
	device_t dev;
	int level;
	int irq;
} DEFAULT typec_mux_default_hpd;
