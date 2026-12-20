#pragma once
#include <random>
#include <string>
#include <string_view>
#include <vector>

namespace edges {

// Keep sparse, dense, near-miss and binary inputs separate. A rare
// byte in an English paragraph can be the most common one in a log.
enum class ByteOperation { contains, count, search };

struct ByteCase {
  std::string_view name;
  std::string_view pattern;
  std::string text;
  ByteOperation op;
};

// A second corpus exercises common log and source-code tasks. It
// includes escaped text, overlapping alternatives and frequent false
// hits. The patterns operate on bytes, not complete JSON or CSV grammars.
inline void append_records(std::vector<ByteCase>& cases, unsigned n,
                           bool alternate = false) {
  using enum ByteOperation;
  auto add = [&](std::string_view name, std::string_view p, const auto& text,
                 ByteOperation op = count) {
    cases.push_back({name, p, text, op});
  };
  std::string json, csv, log, code, hosts, news, noise, mail;
  std::mt19937 gen(alternate ? 5827 : 707);
  auto token = [&](unsigned n) {
    std::string s;
    while (n--) s += char('a' + gen() % 26);
    return s;
  };
  for (unsigned i = 0; i < n; ++i) {
    auto num = std::to_string(gen() % (alternate ? 10000000 : 1000000));
    auto tag = std::to_string(gen() % (alternate ? 256 : 100));
    if (alternate) {
      // Keep the regular expressions fixed but vary literal positions,
      // match density, field widths and indentation. Sequence all draws
      // explicitly so compilers produce identical subjects.
      constexpr const char* methods[] = {"GET", "POST", "DELETE",
                                         "PUT", "HEAD", "PATCH"};
      constexpr const char* types[] = {"int",  "float",  "double", "bool",
                                       "auto", "static", "char"};
      constexpr const char* sites[] = {"api",   "github", "internal",
                                       "relay", "canary", "backup"};
      auto name = token(gen() % 10 + 2);
      auto spaces = std::string(gen() % 5, ' ');
      auto site = std::string(sites[gen() % 6]);
      auto message = token(gen() % 11 + 8);
      json += "{\"id\":" + num + ", \"name\":" + spaces + "\"" + name +
              "\",\"node\":\"" + site + "-" + tag +
              "\",\"ok\":true,\"message\":" + spaces + "\"" + message + "\\\"" +
              num + "\\\"\"}\n";
      csv += num + ",\"" + name + "s " + tag + "\",server-" + site +
             ",\"not \"\"bad\"\"\"," + tag + ",3.7,yes\n";
      auto second = std::to_string(gen() % 256);
      auto fourth = std::to_string(gen() % 256);
      auto method = methods[gen() % 6];
      auto status = char('0' + gen() % 6);
      log += (i % 3 ? "[INFO] 2026-12-15T00:12:35.493Z "
                    : "[DEBUG] 2026-12-15T00:12:15.420Z ") +
             site + "-" + tag + " 10." + second + "." + tag + "." + fourth +
             " \"" + method + " /" + name + "/" + num + " HTTP/1.1\" 20" +
             status + "\n";
      auto type = types[gen() % 7];
      auto comment = token(gen() % 20);
      code += spaces + type + " " + name + tag + "=" + num + "; if (" + name +
              tag + " > 0) { " + site + "(" + name + ", size, 0); } // " +
              comment + "\n";
      auto scheme = gen() % 2 ? "https://" : "http://";
      auto path = token(gen() % 20);
      auto key = token(7);
      hosts += scheme + site + "." + name + ".example.net/" + num + "/" + path +
               "?sort=" + name + "&key=" + key + " http://cdn." + name +
               ".org/\n";
      auto verb = token(gen() % 11 + 1);
      auto noun = token(gen() % 8 + 1);
      news += "The birds " + verb + " while the " + noun +
              " slowly walked across the road into " + name + ". ";
      noise +=
          "  ! @ @a " + name + "@" + site + " abc@def @example.net @x aaaa@x. ";
      mail += name + "." + num + "@" + site + ".org sent mail to " +
              token(gen() % 16 + 1) + "-" + tag + "@team." + name +
              ".com on Tuesday\n";
      continue;
    }
    json += "{\"id\":" + num + ",\"name\":\"worker " + tag +
            "\",\"node\":\"data-012\",\"ok\":true,\"message\":\"sent \\\"" +
            num + "\\\"\"}\n";
    csv +=
        num + ",\"maria " + tag + "\",server-a,\"not \"\"bad\"\"\",42,3.7,yes\n";
    log += "[INFO] 2026-12-15T00:12:35.493Z api-" + tag + " 10.42." + tag +
           ".255 \"GET /user/" + num + " HTTP/1.1\" 200\n";
    code += "    int _var" + tag + " = " + num + "; if (_var" + tag +
            " > 0) { send(buf, size, 0); } // trigger\n";
    hosts += "https://app" + tag + ".example.com/" + num +
             "/photo?sort=date&key=files http://cdn.example.net/\n";
    news +=
        "The birds sang while the bison slowly walked across the road then into "
        "town. ";
    noise += "  ! @ @a x@y abc@def @example.net @x aaaa@x. ";
    mail += "msg." + num + "@example.org sent mail to john-" + tag +
            "@team.example.com on Tuesday\n";
  }
  add("json-key", R"rx("([a-z_]+)":)rx", json);
  add("json-string", R"rx("([^"\\]*(?:\\.[^"\\]*)*)")rx", json);
  add("json-field", R"rx("message":\s*"([^"\\]*(?:\\.[^"\\]*)*)")rx", json);
  add("json-empty", R"rx("([a-z_]+)":\s*(?:false|null|"(?:error|fail)"))rx",
      json, contains);
  add("json-no-null", R"rx("(?:key|node|id)":(?:null|false))rx", json, contains);
  add("json-ip", R"(\b(?:[0-9]{1,3}\.){3}[0-9]{1,3}\b)", json, contains);
  add("json-number", R"(-?(?:0|[1-9][0-9]*)(?:\.\d+)?(?:[eE][+-]?\d+)?)", json);
  add("csv-quotes", R"rx("((?:[^"]|"")*)")rx", csv);
  add("csv-number", R"((?:^|,)(-?\d+(?:\.\d+)?)(?:,|$))", csv);
  add("csv-token", R"rx((?m)(?:^|,)(?:"(?:[^"]|"")*"|[^,"\n]+))rx", csv);
  add("log-ip", R"(\b(?:[0-9]{1,3}\.){3}[0-9]{1,3}\b)", log);
  add("log-ip-no-boundary", R"((?:[0-9]{1,3}\.){3}[0-9]{1,3})", log);
  add("log-get", R"((?:GET|PUT|PATCH|POST|DELETE)\s+(/\S+)\s+HTTP/\d+\.\d+)",
      log);
  add("log-date",
      R"((\d{4})-(\d{2})-(\d{2})T(\d{2}):(\d{2}):(\d{2})(?:\.\d+)?Z)", log);
  add("log-level", R"((?i)\[(?:debug|trace|warn|error|fatal)\])", log, contains);
  add("log-end", R"((?m)^(?:\[(?:INFO|DEBUG)\]) .+ 5[0-9]{2}$)", log, contains);
  add("log-late", R"((?m)^\[(?:INFO|DEBUG)\].+ 5[0-9]{2}$)",
      log + "[DEBUG] x 503\n", search);
  add("log-bad-date", R"([0-9]{4}[-/][0-9]{2}[-/][0-9]{2} \d\d:\d\d:\d\d)", log,
      contains);
  add("log-numeric", R"(\b[0-9]+\b)", log);
  add("log-request-id",
      R"((?i)[a-f0-9]{8}-[a-f0-9]{4}-[a-f0-9]{4}-[a-f0-9]{4}-[a-f0-9]{12})", log,
      contains);
  add("log-unknown",
      R"((?i)\b(exception|error|failed|warning|traceback|crash|fatal)\b)", log,
      contains);
  add("code-keywords",
      R"(\b(?:class|int|char|size_t|if|while|else|double|float|long|short|void)\b)",
      code);
  add("code-keyword-miss",
      R"(\b(?:class|char|size_t|while|else|double|float|long|short|void)\b)",
      code, contains);
  add("code-casei",
      R"((?i)\b(?:class|char|size_t|while|else|double|float|long|short|void)\b)",
      code, contains);
  add("code-space", R"(\s+)", code);
  add("code-pairs", R"(\b([a-z_]\w*)\s*=\s*([0-9]+)\s*;)", code);
  add("code-anchor", R"((?m)^\s*(?:int|float|double|bool)\s+(\w+))", code);
  add("code-title", R"([A-Z][a-z]+(?:[A-Z][a-z]+)+)", code, contains);
  add("code-func", R"(\b[_a-zA-Z]\w*\s*\()", code);
  add("code-punct", R"(==|!=|\+=|-=|->|=>|<=|>=|&&|\|\|)", code, contains);
  add("code-strings", R"rx((?:"(?:[^"\\]|\\.)*"|'(?:[^'\\]|\\.)*'))rx", code,
      contains);
  add("host-greedy", R"(https?://[^\s/?#]+(?:/[^\s]*)?)", hosts);
  add("host-safe", R"(https?://[A-Za-z0-9.-]+(?:/[\w./-]*)?)", hosts);
  add("host-path", R"(/([a-z0-9_-]+)(?:/([a-z0-9_-]+))?)", hosts);
  add("host-end", R"((?m)\.(?:ru|biz|test)(?:\s|$))", hosts, contains);
  add("host-name", R"(\b(?:[a-z]+\.){1,3}(?:org|net|com)\b)", hosts);
  add("host-missing",
      R"((?i)\b(?:github|gitlab|bitbucket|sourceforge)\.(?:com|org|io|net)\b)",
      hosts, contains);
  add("news-words", R"(\b[A-Za-z]+\b)", news);
  add("news-short", R"(\b[a-z]{1,4}\b)", news);
  add("news-stop", R"(\b(?:the|of|a|in|is|while|on|so|what)\b)", news);
  add("news-casei", R"((?i)\b(?:the|of|a|in|is|while|on|so|what)\b)", news);
  add("news-run", R"(\w+\s+\w+\s+\w+)", news);
  add("news-suffix", R"(\b[a-z]+(?:ed|ing|ly)\b)", news);
  add("news-noun", R"(\b[A-Z][a-z]+(?:\s+[A-Z][a-z]+){1,3}\b)", news, contains);
  add("news-distance", R"(\bbirds\b.{0,20}\b(?:road|town)\b)", news, contains);
  add("news-shared",
      R"(books|blues|blessed|beautiful|blackbird|beast|biking|theme)", news,
      contains);
  add("noise-simple", R"(\w+@\w+\.\w+)", noise, contains);
  add("noise-mail", R"([\w.+-]+@[\w.-]+\.[A-Za-z]{2,6})", noise, contains);
  add("noise-mail-late", R"([\w.+-]+@[\w.-]+\.[A-Za-z]{2,6})",
      noise + "a.b@example.org", search);
  add("noise-inner", R"((?:[a-z]+|[0-9]+)@(?:[a-z]+|[0-9]+)\.\w+)", noise,
      contains);
  add("noise-overlap", R"([._a-z]+\.[._a-z]+\.[._a-z]+)", noise, contains);
  add("mail-extract", R"([\w.+-]+@[\w.-]+\.[A-Za-z]{2,6})", mail);
  add("mail-strict", R"(\b[a-zA-Z0-9._%+-]+@[a-zA-Z0-9.-]+\.[a-zA-Z]{2,}\b)",
      mail);
  add("mail-host", R"(@([a-z0-9][a-z0-9.-]+\.[a-z]+))", mail);
  add("mail-failure", R"((?:fail|timeout|bounce|not delivered))", mail,
      contains);
}

// The same 55 record patterns on a separate seed. A name identifies
// the original pattern, so a nominal miss may now have an early hit.
inline std::vector<ByteCase> alternate_byte_cases(unsigned lines = 1024) {
  std::vector<ByteCase> cases;
  append_records(cases, lines, true);
  return cases;
}

inline std::vector<ByteCase> byte_cases(unsigned lines = 1024) {
  using namespace std::literals;
  std::mt19937 rng(1523);
  std::vector<ByteCase> cases;
  using enum ByteOperation;
  auto add = [&](std::string_view name, std::string_view pattern,
                 const std::string& text, ByteOperation op = contains) {
    cases.push_back({name, pattern, text, op});
  };
  std::string log, ids, keys, failed, binary, letter, alphabet, clauses;
  for (unsigned i = 0; i < lines; ++i) {
    std::string user = std::to_string(rng() % 1000000);
    log += "2026-10-12T15:08:" + std::to_string(rng() % 50 + 10) + "Z [INFO] ";
    log += (rng() % 3 ? "GET /inbox/" : "POST /api/") + user;
    log += " HTTP/1.1 20" + std::to_string(rng() % 4) +
           " size=" + std::to_string(rng() % 50000) + " host=node-";
    log += std::to_string(rng() % 100) + "\n";
    ids +=
        "user-" + user + " created task #" + user + " as owner " + user + "; ";
    keys += "id=" + user + "; x=" + std::to_string(rng() % 1024) +
            "; count=20; trace=ab23cd6; ";
    failed += "Content-Name: /user/" + user + " Content-None: default\n";
    letter += "the ether there the other theory, this is their ether.\n";
    clauses += "prefixx foobar point 12345 ABCD1234 token@ nowhere.local ";
    for (int j = 0; j < 64; j++) {
      binary += char(rng());
      alphabet += "ATGC"[rng() % 4];
    }
  }
  auto run = std::string(lines * 64, 'a');
  auto periodic = [&](std::string_view word) {
    std::string s;
    while (s.size() < run.size()) s += word;
    return s;
  };
  add("uniform-tail", "aaaaaaaaaaaab", run);
  add("uniform-middle", "aaaaqaaaa", run);
  add("periodic-shared", "abababbbab", periodic("abab"));
  add("periodic-rare", "abcdefXhijkl", periodic("abcdefghijkl"));
  add("triple-vowels", "aea", periodic("aouaaaai"));
  add("triple-freq", "the", periodic("twe"));
  add("header-near", "Content-Type", failed);
  add("header-casei", "(?i)Content-Type", failed);
  add("many-left-anchors", "user-Agent", ids);
  add("delimiter-late", "trace=deadbeef;", keys + "trace=deadbeef;");
  add("binary-literal", R"(\x01\x03\x00\xff)", binary);
  add("binary-null", R"(\x00\x00\x01\x00\x00)", std::string(run.size(), 0));
  add("binary-alphabet", R"([\x00-\x04]\x00[\x00-\x04]\xff)", binary);
  add("small-alphabet", "ATGCCAGATGTTAGCCGATTC", alphabet);
  add("fixed-class-near", R"(POST /rpc/\d{6})", log);
  add("fixed-range-near", R"(trace=[a-f0-9]{8};)", keys);
  add("http-fail", R"(HTTP/1\.[01] 5[0-9]{2})", log);
  add("flags-near", R"((?i)POST /admin/)", log);
  add("bracketed", R"(\[(?:WARN|ERROR|FATAL|CRIT)\])", log);
  add("suffix-set", R"(\w+(?:ing|ed|ly)\b)", letter);
  add("shared-prefix", R"(Content-(Type|Range|Length|Language|Encoding))",
      failed);
  add("any-key", R"(\b(user|size|host|time|req|count|port|body)=)", ids);
  add("code-class", R"([A-Z]{2,6}-[0-9]{4,10})", log);
  add("date-zone", R"(\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}[-+]\d{4})", log);
  add("class-sparse", R"(\w{2,12}::[A-Z]+\d+)", ids);
  add("mixed-no-atom", R"(\w+\s+[#][A-Z]{2}\d+)", ids);
  add("weak-prefix", R"([A-Za-z0-9_]+:(?:error|failed|status)=\d+)", keys);
  add("mail-near", R"([\w.+-]+@[\w.-]+\.[a-zA-Z]{2,})", clauses);
  add("field-search", R"(\b[a-z_-]+=[0-9]{7,9}\b)", keys);
  add("word-suffix", R"(\w+\.env\b)", ids);
  add("suffix-number", R"([a-z]+-[0-9]{7}!)", ids);
  add("alternation-pair", R"(GET /settings/|POST /user/)", log);
  add("alternation-class", R"(GET /admin/\w+|POST /log/\d+)", log);
  add("line-greedy", R"(.*Exception: \S+)", ids);
  add("line-lazy", R"(.*?Exception: \S+)", ids);
  add("line-contains", R"((?m)^[^\n]*timeout[^\n]*$)", log);
  add("punct-spans", R"(<[A-Za-z]+[^>]*>)", log);
  // A negative prefilter can appear fast while still handing the
  // entire subject to the verifier on one late positive.
  add("class-late", R"(\w{2,12}::[A-Z]+\d+)", ids + "account::AB17");
  add("weak-late", R"([A-Za-z0-9_]+:(?:error|failed|status)=\d+)",
      keys + "db:error=23");
  add("mail-late", R"([\w.+-]+@[\w.-]+\.[a-zA-Z]{2,})",
      clauses + "name@example.org");
  add("word-late", R"(\w+\.env\b)", ids + "config.env");
  add("line-late", R"(.*Exception: \S+)", ids + "Exception: failure");
  add("line-anchor-late", R"((?m)^[^\n]*timeout[^\n]*$)", log + "db timeout\n");
  add("punct-late", R"(<[A-Za-z]+[^>]*>)", log + "<user id=2>");
  add("suffix-late", R"(\w+(?:ing|ed|ly)\b)", letter + "sailing");
  add("bracket-late", R"(\[(?:WARN|ERROR|FATAL|CRIT)\])", log + "[ERROR]");
  add("mixed-late", R"(\w+\s+[#][A-Z]{2}\d+)", ids + "issue #AB99");
  add("token-dense", R"(ab)", periodic("ab"), count);
  add("dist-zero", R"(aa)", run, count);
  add("self-overlap", R"(aaa)", run, count);
  add("periodic-count", R"(aba)", periodic("aba"), count);
  add("periodic-word", R"(token)", periodic("token"), count);
  add("dense-dots", R"(\.\.)", periodic("./../"), count);
  add("dense-commas", R"([,;])", keys, count);
  add("binary-byte", R"(\x00)", binary, count);
  add("binary-punct", R"([\x00-\x1f\x80-\xff])", binary, count);
  add("dense-the", "the", letter, count);
  add("dense-fold", "(?i)the", letter, count);
  add("dense-word", "user", ids, count);
  add("dense-punct", "=20;", keys, count);
  add("dense-case", "GET /", log, count);
  add("sparse-literal", "query=", log, count);
  add("class-run", R"([a-zA-Z]+)", ids, count);
  add("mixed-id", R"([a-zA-Z_][a-zA-Z0-9_]*)", log, count);
  add("whole-words", R"(\b\w+\b)", ids, count);
  add("decimals", R"(\d+)", log, count);
  add("whitespace", R"(\s+)", log, count);
  add("colon-spans", R"([^:]+)", log, count);
  add("mixed-key", R"([a-z]+=\w+)", keys, count);
  add("number-token", R"(\b\d{4,8}\b)", ids, count);
  add("positive-status", R"(HTTP/1\.[01] 2[0-9]{2})", log, count);
  add("common-date", R"(\d{4}-\d{2}-\d{2})", log, count);
  add("quoted-id", R"(\[\w+\])", log, count);
  add("ordered-tokens", R"(GET|POST|PUT|DELETE)", log, count);
  add("alternatives-dense", R"(user|task|owner|created)", ids, count);
  add("url-fragments", R"(/[a-z]+/\d+)", log, count);
  add("header-value", R"([A-Z][a-z]+-[A-Z][a-z]+: [^\n]+)", failed, count);
  add("bounded-header", R"(Content-[A-Za-z]{3,6}:)", failed, count);
  // A Boolean match need not recover the beginning of a long prefix.
  // Compare the exact first span too, especially after many near misses.
  add("span-first", R"(user-\d+)", ids, search);
  add("span-class", R"(\w{2,12}::[A-Z]+\d+)", ids + "account::AB17", search);
  add("span-punct", R"(<[A-Za-z]+[^>]*>)", log + "<user id=2>", search);
  add("span-mail", R"([\w.+-]+@[\w.-]+\.[a-zA-Z]{2,})",
      clauses + "name@example.org", search);
  add("span-weak", R"([A-Za-z0-9_]+:(?:error|failed|status)=\d+)",
      keys + "db:error=23", search);
  add("span-word", R"(\w+\.env\b)", ids + "config.env", search);
  add("span-suffix", R"(\w+(?:ing|ed|ly)\b)", letter + "sailing", search);
  add("span-bracket", R"(\[(?:WARN|ERROR|FATAL|CRIT)\])", log + "[ERROR]",
      search);
  add("span-shared", R"(Content-(Type|Range|Length|Language|Encoding))",
      failed + "Content-Type", search);
  add("span-verb", R"((?:GET|POST) /api/\d+/task)", log + "POST /api/23/task",
      search);
  add("span-version", R"((api|admin|legacy)/v(\d+)/([^/]+))",
      log + "api/v23/records/", search);
  auto events = ids + "Exception: failure Exception: retry";
  add("span-greedy", R"(.*Exception: \S+)", events, search);
  add("span-lazy", R"(.*?Exception: \S+)", events, search);
  add("span-anchored", R"((?m)^[^\n]*timeout[^\n]*$)", log + "db timeout\n",
      search);
  add("span-context", R"([^\n]*warning[^\n]*)", ids + "warning in journal",
      search);
  add("span-multiline", R"([^\n]*warning[^\n]*)", log + "warning in journal",
      search);
  add("span-optional", R"(\w*?::[A-Z]\d+)", run + "::A7", search);
  add("span-overlap", R"((foo|foobar)(.*)(baz|qux))", "foobar" + periodic("ax"),
      search);
  add("span-repeat", R"((?:[a-z]+_)+OK)", periodic("status_") + "OK", search);
  add("span-slash", R"(/([a-z]+)/(\d+)/(items|comments))", log + "/api/42/items",
      search);
  append_records(cases, lines);
  return cases;
}

}  // namespace edges
