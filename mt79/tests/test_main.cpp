// SPDX-License-Identifier: GPL-2.0-only
/* Test runner: core unit tests + hardware-flow tests against the device model. */
#include "test_util.h"

#include <stdio.h>

namespace mt79 {
namespace test {

int g_checks = 0;
int g_failures = 0;
const char *g_current = "";

void section(const char *name) {
  g_current = name;
  printf("\n== %s\n", name);
}

void check(bool ok, const char *expr, const char *file, int line) {
  g_checks++;
  if (ok) return;
  g_failures++;
  printf("  FAIL %s:%d in \"%s\": %s\n", file, line, g_current, expr);
}

void check_eq(uint64_t got, uint64_t want, const char *expr, const char *file, int line) {
  g_checks++;
  if (got == want) return;
  g_failures++;
  printf("  FAIL %s:%d in \"%s\": %s (got 0x%llx, want 0x%llx)\n", file, line, g_current, expr,
         (unsigned long long)got, (unsigned long long)want);
}

} // namespace test
} // namespace mt79

void run_core_tests(const char *firmware_dir);
void run_flow_tests();

int main(int argc, char **argv) {
  const char *fw_dir = (argc > 1) ? argv[1] : "firmware";

  printf("MT79 core test suite\n");
  run_core_tests(fw_dir);
  run_flow_tests();

  printf("\n----------------------------------------\n");
  printf("%d checks, %d failures\n", mt79::test::g_checks, mt79::test::g_failures);
  return mt79::test::g_failures == 0 ? 0 : 1;
}
