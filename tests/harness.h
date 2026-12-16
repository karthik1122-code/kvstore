// A test harness small enough to read in a minute, so the test suite has no
// dependency to fetch before it runs.
#ifndef KVSTORE_TESTS_HARNESS_H
#define KVSTORE_TESTS_HARNESS_H

#include <cstdio>
#include <cstdlib>
#include <functional>
#include <string>
#include <vector>

namespace harness {

struct Case {
  std::string name;
  std::function<void()> body;
};

inline std::vector<Case>& Registry() {
  static std::vector<Case> cases;
  return cases;
}

inline int& Failures() {
  static int failures = 0;
  return failures;
}

struct Register {
  Register(const char* name, std::function<void()> body) {
    Registry().push_back({name, std::move(body)});
  }
};

inline void Fail(const char* file, int line, const std::string& detail) {
  std::printf("    %s:%d  %s\n", file, line, detail.c_str());
  ++Failures();
  throw std::string("assertion failed");
}

inline int RunAll() {
  int failed = 0;
  for (const auto& test : Registry()) {
    const int before = Failures();
    std::printf("  %s\n", test.name.c_str());
    try {
      test.body();
    } catch (const std::string&) {
      // Already reported by Fail.
    } catch (const std::exception& error) {
      std::printf("    threw: %s\n", error.what());
      ++Failures();
    }
    if (Failures() > before) ++failed;
  }
  std::printf("%s: %zu tests, %d failed\n", failed ? "FAIL" : "PASS",
              Registry().size(), failed);
  return failed == 0 ? 0 : 1;
}

}  // namespace harness

#define TEST(name)                                                      \
  static void name();                                                   \
  static harness::Register register_##name(#name, name);                \
  static void name()

#define CHECK(condition)                                                \
  do {                                                                  \
    if (!(condition)) {                                                 \
      harness::Fail(__FILE__, __LINE__, "expected " #condition);        \
    }                                                                   \
  } while (0)

#define CHECK_EQ(actual, expected)                                      \
  do {                                                                  \
    const auto actual_value = (actual);                                 \
    const auto expected_value = (expected);                             \
    if (!(actual_value == expected_value)) {                            \
      harness::Fail(__FILE__, __LINE__,                                 \
                    std::string(#actual " != " #expected));             \
    }                                                                   \
  } while (0)

#define CHECK_OK(status)                                                \
  do {                                                                  \
    const auto result = (status);                                       \
    if (!result.ok()) {                                                 \
      harness::Fail(__FILE__, __LINE__, result.message());              \
    }                                                                   \
  } while (0)

#endif  // KVSTORE_TESTS_HARNESS_H
