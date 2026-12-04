// SPDX-License-Identifier: GPL-2.0-only
/* Minimal test harness: no dependencies, so the suite builds anywhere. */
#ifndef MT79_TEST_UTIL_H
#define MT79_TEST_UTIL_H

#include <stdint.h>
#include <stdio.h>

namespace mt79 {
namespace test {

extern int g_checks;
extern int g_failures;
extern const char *g_current;

void check(bool ok, const char *expr, const char *file, int line);
void check_eq(uint64_t got, uint64_t want, const char *expr, const char *file, int line);

void section(const char *name);

} // namespace test
} // namespace mt79

#define CHECK(x) ::mt79::test::check((x), #x, __FILE__, __LINE__)
#define CHECK_EQ(got, want) ::mt79::test::check_eq((uint64_t)(got), (uint64_t)(want), #got, __FILE__, __LINE__)

#endif /* MT79_TEST_UTIL_H */
