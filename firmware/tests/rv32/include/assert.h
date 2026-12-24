/* SPDX-License-Identifier: GPL-3.0-only */
void assert_failed(const char *what, const char *file, unsigned line);
#define assert(x) ((x) ? (void)0 : assert_failed(#x, __FILE__, __LINE__))
