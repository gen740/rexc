#include <rexc/rexc.hh>
using S = std::string_view;

bool error_code(S s) { return bool(rexc::regex<"ERROR-[0-9]{4}">.search(s)); }

bool alerts(S s) {
  return bool(rexc::regex<"WARN:|ERROR:|FATAL:|PANIC:|DENY:|RETRY:|TIMEOUT:|DROP:">.search(s));
}

bool date(S s) { return rexc::regex<"[0-9]{4}-[0-9]{2}-[0-9]{2}">.test(s); }

bool identifier(S s) { return rexc::regex<"[A-Za-z_][A-Za-z0-9_]*">.test(s); }
