/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/**
 * @file gpa.h
 * @brief The old name of the pin node (opt/pin.h): gpa_t is pin_t, gpa_register_node() is
 * pin_register_node(). Kept so board code that declares its points in C builds unchanged; new
 * code includes opt/pin.h. opt/gpa.c builds opt/pin.c: a project links one of the two.
 */

#ifndef GPA_H
#define GPA_H

#include "pin.h"

typedef pin_t gpa_t;

#define gpa_register_node(name, args) pin_register_node((name), (args))
#define gpa_write                     pin_node_write
#define gpa_read                      pin_node_read
#define gpa_execute                   pin_node_execute

#endif /* GPA_H */
