#include <rexc/bytes.hh>
using S = std::string_view;

S mailbox(S text) {
  return rexc::bytes::regex<R"([a-z0-9._%+\-]+@[a-z0-9\-]+\.[a-z]+)">.search(text).view();
}

S link_span(S text) {
  return rexc::bytes::regex<R"(https?://[a-z0-9.\-]+/[a-z0-9/_\-]+)">.search(text).view();
}

S person(S text) {
  return rexc::bytes::regex<R"(Sherlock\s+Holmes)">.search(text).view();
}

auto access_fields(S text) {
  return rexc::bytes::regex<R"log(([0-9.]+) - - \[[^\]]+\] "([A-Z]+) ([^ ]+) HTTP/1\.1" [0-9]{3} [0-9]+)log">.match(text);
}

S dynamic_search(const rexc::bytes::Regex& re, S text) {
  return re.search(text).view();
}

S multi_prefix(S text) {
  return rexc::bytes::regex<"Sher[a-z]+|Hol[a-z]+">.search(text).view();
}

S greedy_suffix(S text) {
  return rexc::bytes::regex<"[a-zA-Z]+ing">.search(text).view();
}

S one_class(S text) { return rexc::bytes::regex<"[abcdw]">.search(text).view(); }

S ambiguous(S text) {
  return rexc::bytes::regex<"[abc]{2,8}bc|a+b">.search(text).view();
}

S pair_filter(S text) { return rexc::bytes::regex<"aqj">.search(text).view(); }

S bounded_quotes(S text) {
  return rexc::bytes::regex<R"(["'][^"']{0,30}[?!.]["'])">.search(text).view();
}

S captured_tail(S text) {
  return rexc::bytes::regex<".bc(d|e)*$">.search(text).group<1>();
}

S folded(S text) { return rexc::bytes::regex<"(?i)Sherlock">.search(text).view(); }

S tagged_window(S text) {
  return rexc::bytes::regex<"((?:ASIA|AKIA|AROA|AIDA)([A-Z0-7]{16}))">.search(text).group<2>();
}

S digit_start(S text) {
  return rexc::bytes::regex<"(?:[0-4]a|[5-9]b)">.search(text).view();
}

S delimited(S text) { return rexc::bytes::regex<".*.*=.*">.search(text).view(); }

S literal_choices(S text) {
  return rexc::bytes::regex<"Sherlock|Holmes|Watson|Irene|Adler|John|Baker">.search(text).view();
}

size_t count_class(S s) {
  size_t total = 0;
  for (const auto& m : rexc::bytes::regex<"[abcdw]">.find_all(s)) total += m.view().size();
  return total;
}

size_t count_dynamic(const rexc::bytes::Regex& re, S s) {
  size_t total = 0;
  for (const auto& m : re.find_all(s)) total += m.view().size();
  return total;
}

S noisy_window(S text) {
  return rexc::bytes::regex<"ERROR-[0-9]{4}">.search(text).view();
}

S class_literal(S text) {
  return rexc::bytes::regex<"[a-z]shing">.search(text).view();
}

S short_literal(S text) {
  return rexc::bytes::regex<"the">.search(text).view();
}
