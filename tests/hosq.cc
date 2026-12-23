#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <hosq/document.hh>
#include <hosq/format/json/reader.hh>
#include <rexc/static.hh>
#include <string>

using namespace hosq;
using Code =
    Elem<scan::scalar | decode::string_source | construct<std::string> |
             decode::detail::json_unescape |
             validate::predicate<rexc::regex<"[A-Z]{2}">> | store::assign,
         encode::value>;

int main() {
  Document<Code> code;
  code.assign(R"("JP")");
  assert(!parse<json::Reader<>>(code));
  code.assign(R"("jP")");
  assert(parse<json::Reader<>>(code));
}
