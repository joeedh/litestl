// The main() of a test executable that holds many test files (build_files/test_group.cmake):
//   <group> <test> [arguments]   runs one test, which sees argv without its name
//   <group>                      lists the tests
// A test that starts its own program again (death_test.h) reaches itself: the name goes to the child in GROUP_TEST.
#include <cstdio>
#include <cstdlib>
#include <cstring>

#define LITESTL_TEST_PLAIN(name) int name##_main();
#define LITESTL_TEST_ARGS(name) int name##_main(int argc, char **argv);
#include LITESTL_GROUP_TABLE
#undef LITESTL_TEST_PLAIN
#undef LITESTL_TEST_ARGS

namespace {
struct Test {
  const char *name;
  int (*plain)();
  int (*args)(int, char **);
};

#define LITESTL_TEST_PLAIN(name) {#name, name##_main, nullptr},
#define LITESTL_TEST_ARGS(name) {#name, nullptr, name##_main},
const Test tests[] = {
#include LITESTL_GROUP_TABLE
};
} // namespace

namespace {
constexpr const char *TEST_VARIABLE = "LITESTL_GROUP_TEST";

const Test *find(const char *name)
{
  for (const Test &test : tests) {
    if (name && strcmp(test.name, name) == 0) {
      return &test;
    }
  }
  return nullptr;
}
} // namespace

int main(int argc, char **argv)
{
  const Test *test = argc > 1 ? find(argv[1]) : nullptr;
  if (test) {
#ifdef _WIN32
    _putenv_s(TEST_VARIABLE, test->name);
#else
    setenv(TEST_VARIABLE, test->name, 1);
#endif
    for (int i = 1; i < argc; i++) { // the null at the end too
      argv[i] = argv[i + 1];
    }
    argc--;
  } else if (argc > 1) {
    test = find(getenv(TEST_VARIABLE));
  }
  if (!test) {
    fprintf(stderr, "usage: %s <test> [arguments]\n", argv[0]);
    for (const Test &each : tests) {
      printf("%s\n", each.name);
    }
    return 2;
  }
  return test->plain ? test->plain() : test->args(argc, argv);
}
