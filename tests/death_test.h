#pragma once

/* Death tests that work on every platform: the test binary runs itself as a
 * child with "--death=<name>", the child runs that case (which must abort),
 * and the parent checks that the child failed and that its output contains an
 * expected message.
 *
 *   static void case_write() { ... must abort ... }
 *   int main(int argc, char **argv) {
 *     LT_DEATH_CASES(argc, argv, {"write", case_write}, {"add", case_add});
 *     test_assert(litestl::test::dies(argv[0], "write", "locked by"));
 *     ...
 *   }
 *
 * LT_DEATH_CASES returns from main in the child (with 0 if the case did not
 * abort, which the parent reports as a failure). The child turns off the
 * Windows abort dialog and crash reporting so it exits at once. */

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#ifdef _WIN32
#include <crtdbg.h>
#include <stdlib.h>
#define LT_POPEN _popen
#define LT_PCLOSE _pclose
#else
#define LT_POPEN popen
#define LT_PCLOSE pclose
#endif

namespace litestl::test {

struct DeathCase {
  const char *name;
  void (*fn)();
};

/** In the child, runs the named case and returns true (main then returns). */
inline bool run_death_case(int argc, char **argv, const DeathCase *cases, int n)
{
  const char *prefix = "--death=";
  for (int a = 1; a < argc; a++) {
    if (strncmp(argv[a], prefix, strlen(prefix)) != 0) {
      continue;
    }
    const char *name = argv[a] + strlen(prefix);
#ifdef _WIN32
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
    _CrtSetReportMode(_CRT_ERROR, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ERROR, _CRTDBG_FILE_STDERR);
#endif
    for (int i = 0; i < n; i++) {
      if (strcmp(cases[i].name, name) == 0) {
        cases[i].fn();
        fprintf(stderr, "death case '%s' returned without aborting\n", name);
        return true;
      }
    }
    fprintf(stderr, "unknown death case '%s'\n", name);
    return true;
  }
  return false;
}

/** Runs case @p name in a child; true if the child failed and its output
 * contains @p expect. Prints the child's output on a mismatch. */
inline bool dies(const char *exe, const char *name, const char *expect)
{
  std::string cmd = "\"";
  cmd += exe;
  cmd += "\" --death=";
  cmd += name;
  cmd += " 2>&1";
#ifdef _WIN32
  /* cmd.exe /c strips the outer pair of quotes when there are more than two */
  cmd = "\"" + cmd + "\"";
#endif
  fflush(stdout);
  fflush(stderr);
  FILE *f = LT_POPEN(cmd.c_str(), "r");
  if (!f) {
    fprintf(stderr, "death test '%s': could not start the child\n", name);
    return false;
  }
  std::string out;
  char buf[512];
  while (fgets(buf, sizeof(buf), f)) {
    out += buf;
  }
  const int status = LT_PCLOSE(f);
  const bool failed = status != 0;
  const bool matched = out.find(expect) != std::string::npos;
  if (!failed || !matched) {
    fprintf(stderr,
            "death test '%s': %s; expected \"%s\" in its output:\n%s\n",
            name,
            failed ? "the message didn't match" : "the child did not fail",
            expect,
            out.c_str());
  }
  return failed && matched;
}

} // namespace litestl::test

#define LT_DEATH_CASES(argc, argv, ...)                                                       \
  do {                                                                                         \
    static const litestl::test::DeathCase lt_death_cases_[] = {__VA_ARGS__};                  \
    if (litestl::test::run_death_case(                                                         \
            argc, argv, lt_death_cases_, int(sizeof(lt_death_cases_) / sizeof(lt_death_cases_[0])))) \
    {                                                                                          \
      return 0;                                                                                \
    }                                                                                          \
  } while (0)
