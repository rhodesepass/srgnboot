/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

int falcon_nand_init(void);
const char *falcon_nand_model(void);
int falcon_nand_read(unsigned base, unsigned span, unsigned logical,
                     void *dst, unsigned size);
