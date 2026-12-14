#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <hosq/format/json/simple_reader.hh>
#include <hosq/hosq.hh>
#include <rexc/rexc.hh>

using namespace hosq;
using Code =
    Elem<scan::scalar | decode::string_source | construct<std::string> |
             decode::detail::json_unescape |
             validate::predicate<rexc::regex<"[A-Z]{2}">> | store::assign,
         encode::value>;

int main() {
  Code code;
  auto good = hosq::detail::parse_value<json::SimpleReader>(code, R"("JP")");
  assert(!good);
  auto bad = hosq::detail::parse_value<json::SimpleReader>(code, R"("jP")");
  assert(bad);
}
