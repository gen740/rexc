// Independent check of Rebar's version-dependent Unicode counts. Build with
// ICU 76.
#include <unicode/uchar.h>
#include <unicode/uregex.h>

#include <fstream>
#include <iostream>
#include <rexc/dynamic.hh>
#include <string>

std::string load(const char* path) {
  std::ifstream file(path, std::ios::binary);
  file.exceptions(std::ios::badbit | std::ios::failbit);
  return {std::istreambuf_iterator<char>(file), {}};
}

int main(int argc, char** argv) {
  if (argc != 4 && argc != 5) return 1;
  UVersionInfo version;
  u_getUnicodeVersion(version);
  if (version[0] != 16 || version[1]) return 2;
  auto pattern = load(argv[1]), text = load(argv[2]);
  auto re = rexc::compile(pattern);
  if (!re) return 3;
  UErrorCode status = U_ZERO_ERROR;
  UParseError error{};
  // An equivalent union avoids ICU backtracking through overlapping
  // alternatives on a short final run of letters.
  auto ref =
      uregex_openC(argc == 5 ? argv[4] : pattern.c_str(), 0, &error, &status);
  auto input = utext_openUTF8(nullptr, text.data(), text.size(), &status);
  uregex_setUText(ref, input, &status);
  if (U_FAILURE(status)) {
    std::cerr << u_errorName(status) << " at " << error.line << " "
              << error.offset << "\n";
    return 4;
  }
  size_t count = 0;
  for (auto& m : re->find_all(text)) {
    if (!uregex_findNext(ref, &status)) return 5;
    auto v = m.view();
    auto start = v.data() - text.data();
    if (uregex_start64(ref, 0, &status) != start ||
        uregex_end64(ref, 0, &status) != start + int64_t(v.size()) ||
        U_FAILURE(status)) {
      std::cerr << "span mismatch at " << start << "\n";
      return 6;
    }
    ++count;
  }
  bool extra = uregex_findNext(ref, &status);
  uregex_close(ref);
  utext_close(input);
  std::cout << count << " matching spans\n";
  return extra || U_FAILURE(status) || count != std::stoull(argv[3]);
}
