#include <rexc/bytes.hh>
#include <string_view>
using S = std::string_view;

bool error_code(S s) {
  return bool(rexc::bytes::regex<"ERROR-[0-9]{4}">.search(s));
}

bool alerts(S s) {
  return bool(rexc::bytes::regex<"WARN:|ERROR:|FATAL:|PANIC:|DENY:|RETRY:|TIMEOUT:|DROP:">.search(s));
}

bool date(S s) {
  return rexc::bytes::regex<"[0-9]{4}-[0-9]{2}-[0-9]{2}">.test(s);
}

bool identifier(S s) {
  return rexc::bytes::regex<"[A-Za-z_][A-Za-z0-9_]*">.test(s);
}
