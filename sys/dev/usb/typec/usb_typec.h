/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Fang, Wei-Xiang (Yuri) <am910021@gmail.com>
 */

#ifndef _DEV_USB_TYPEC_USB_TYPEC_H_
#define _DEV_USB_TYPEC_USB_TYPEC_H_

enum typec_orientation {
	TYPEC_ORIENTATION_NONE,
	TYPEC_ORIENTATION_NORMAL,
	TYPEC_ORIENTATION_REVERSE,
};

enum usb_role {
	USB_ROLE_NONE,
	USB_ROLE_HOST,
	USB_ROLE_DEVICE,
};

enum typec_mux_mode {
	TYPEC_MUX_USB,
	TYPEC_MUX_DP_C,
	TYPEC_MUX_DP_D,
};

#endif /* _DEV_USB_TYPEC_USB_TYPEC_H_ */
