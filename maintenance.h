/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

int falcon_ota_boot(void);
int falcon_report_boot_screen(bool lit);
int falcon_fast_uart(void);
void falcon_maintenance_fel(void) __attribute__((noreturn));
