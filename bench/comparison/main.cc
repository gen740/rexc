#define PCRE2_CODE_UNIT_WIDTH 8
#include <hs/hs.h>
#include <pcre2.h>
#include <re2/re2.h>
#include <rure.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <ctre.hpp>
#include <functional>
#include <iomanip>
#include <iostream>
#include <random>
#include <regex>
#include <rexc/bytes.hh>
#include <stdexcept>
#include <utility>
#include <vector>

namespace {

using namespace std;
using View = string_view;
using Score = uint64_t;
using Clock = chrono::steady_clock;

enum Task {
  date,
  identifier,
  capture,
  short_log,
  long_log,
  noisy,
  alerts,
  plain,
  access_log,
  email,
  url,
  stress
};

constexpr const char* names[] = {
    "date",   "identifier", "capture", "short_log", "long_log", "noisy",
    "alerts", "plain",      "access",  "email",     "url",      "stress"};
constexpr const char* tags[] = {"WARN:", "ERROR:", "FATAL:",   "PANIC:",
                                "DENY:", "RETRY:", "TIMEOUT:", "DROP:"};

constexpr const char* bare[] = {"WARN", "ERROR", "FATAL",   "PANIC",
                                "DENY", "RETRY", "TIMEOUT", "DROP"};
string selected;
size_t stress_size = 0;

Score span(View s, View match) {
  return ((1 + Score(match.data() - s.data())) << 32) | match.size();
}

Score fields(View a, View b, View c) {
  Score hash = 14695981039346656037ull;
  for (auto field : {a, b, c}) {
    hash = (hash ^ field.size()) * 1099511628211ull;
    for (unsigned char ch : field) hash = (hash ^ ch) * 1099511628211ull;
  }
  return hash;
}

void require(bool ok, View why) {
  if (!ok) throw runtime_error(string(why));
}

// The eight digits fit in one word. Read all three slices without parsing dates.
Score pack(View y, View m, View d) {
  Score result = 0;
  for (auto v : {y, m, d})
    for (unsigned char c : v) result = result * 256 + c;
  return result;
}

struct Input {
  string text;
  Score expected;
};

vector<Input> corpus(Task t) {
  mt19937 rng(20261214);
  vector<Input> data;
  if (t == stress) return {{string(stress_size, 'a') + "!", 0}};
  int count = t >= long_log && t != access_log ? 64 : 2048;
  for (int i = 0; i < count; ++i) {
    bool hit = i % 2 == 0;
    string s;
    Score expected = hit;
    if (t == date || t == capture) {
      s = "0000-00-00";
      for (auto& c : s)
        if (c == '0') c = '0' + rng() % 10;
      if (!hit)
        s[(i % 4 == 1) ? 0 : 9] = 'x';
      else if (t == capture)
        expected = pack(s.substr(0, 4), s.substr(5, 2), s.substr(8));
    } else if (t == identifier) {
      s.resize(8 + rng() % 41);
      for (auto& c : s) c = 'a' + rng() % 26;
      for (size_t j = 3; j < s.size(); j += 4) s[j] = '0' + rng() % 10;
      if (!hit) s[(i % 4 == 1) ? 0 : s.size() - 1] = '!';
    } else if (t == access_log) {
      string ip = "192.0.2." + to_string(1 + rng() % 254);
      string verb = i % 3 == 0 ? "POST" : i % 3 == 1 ? "DELETE" : "GET";
      string path = "/api/item/" + to_string(rng() % 100000) + "/" +
                    string(1 + rng() % 20, 'x');
      s = ip + " - - [14/Dec/2026:12:34:56 +0000] \"" + verb + " " + path +
          " HTTP/1.1\" 200 " + to_string(20 + rng() % 60000);
      if (hit)
        expected = fields(ip, verb, path);
      else
        s.back() = '?';
    } else if (t == email || t == url) {
      while (s.size() < 8192) {
        s += "user" + to_string(rng() % 10000) +
             "@localhost requested https:/example.invalid/a via proxy ";
      }
      s.resize(8192);
      if (hit) {
        auto token = t == email ? "user." + to_string(i) + "@example.org"
                                : "https://example.org/docs/" + to_string(i);
        auto pos = 1024 + (rng() % 7000);
        s.replace(pos - 1, token.size() + 2, " " + token + " ");
        expected = ((1 + Score(pos)) << 32) | token.size();
      }
    } else {
      s.resize(t == short_log ? 96 : 8192);
      for (auto& c : s) c = 'a' + rng() % 26;
      if (t == noisy) {
        for (size_t j = 32; j < s.size(); j += 128)
          s.replace(j, 10, "ERROR-12x4");
      }
      if (hit) {
        View token = t == alerts  ? tags[i / 2 % 8]
                     : t == plain ? bare[i / 2 % 8]
                                  : "ERROR-1234";
        s.replace(s.size() - token.size(), token.size(), token);
      }
    }
    data.push_back({std::move(s), expected});
  }
  shuffle(data.begin(), data.end(), rng);
  return data;
}

struct Engine {
  string name;
  function<Score()> batch;
  int loops = 1;
};

template <Task T, rexc::Literal P>
void compare() {
  constexpr bool search = T >= short_log && T != access_log && T != stress;
  constexpr bool extract = T == email || T == url;
  constexpr bool groups = T == capture || T == access_log;
  constexpr auto digest = T == access_log ? fields : pack;
  constexpr auto pattern = P.view();
  constexpr auto static_re = rexc::bytes::regex<P>;
  static constexpr auto ct = ctll::fixed_string{P.data};
  auto dyn = rexc::bytes::compile(pattern);
  require(bool(dyn), "rexc compilation");
  auto data = corpus(T);
  vector<Engine> engines;
  auto add = [&](string name, auto fn) {
    if constexpr (T == stress)
      if (name != selected) return;
    for (auto& item : data)
      require(fn(item.text) == item.expected, name + " failed " + names[T]);
    engines.push_back({name, [&, fn] {
                         Score sum = 0;
                         for (const auto& item : data) sum += fn(item.text);
                         return sum;
                       }});
  };
  auto rexc_fn = [=](auto& re, View s) -> Score {
    if constexpr (extract) {
      auto m = re.search(s);
      return m ? span(s, m.view()) : 0;
    }
    if constexpr (search) return bool(re.search(s));
    if constexpr (groups) {
      auto m = re.match(s);
      return m ? digest(*m[1], *m[2], *m[3]) : 0;
    }
    return re.test(s);
  };
  add("rexc static", [&](View s) { return rexc_fn(static_re, s); });
  add("rexc dynamic", [&](View s) { return rexc_fn(*dyn, s); });
  add("CTRE", [=](View s) -> Score {
    if constexpr (extract) {
      auto m = ctre::search<ct>(s);
      return m ? span(s, m.to_view()) : 0;
    } else if constexpr (search)
      return bool(ctre::search<ct>(s));
    else if constexpr (groups) {
      auto m = ctre::match<ct>(s);
      return m ? digest(m.template get<1>().to_view(),
                        m.template get<2>().to_view(),
                        m.template get<3>().to_view())
               : 0;
    } else
      return bool(ctre::match<ct>(s));
  });

  string anchored = search ? string(pattern) : "^" + string(pattern) + "$";
  int error;
  PCRE2_SIZE offset;
  auto pc = pcre2_compile((PCRE2_SPTR)anchored.data(), anchored.size(), 0,
                          &error, &offset, nullptr);
  require(pc && pcre2_jit_compile(pc, PCRE2_JIT_COMPLETE) == 0,
          "PCRE2 JIT unavailable");
  auto md = pcre2_match_data_create_from_pattern(pc, nullptr);
  require(md, "PCRE2 scratch");
  add("PCRE2-JIT", [&](View s) -> Score {
    int rc =
        pcre2_jit_match(pc, (PCRE2_SPTR)s.data(), s.size(), 0, 0, md, nullptr);
    if (rc == PCRE2_ERROR_NOMATCH) return 0;
    if constexpr (T == stress)
      if (rc == PCRE2_ERROR_MATCHLIMIT || rc == PCRE2_ERROR_JIT_STACKLIMIT ||
          rc == PCRE2_ERROR_DEPTHLIMIT) {
        cout << "limit" << endl;
        exit(0);
      }
    require(rc > 0, "PCRE2 match");
    if constexpr (extract) {
      auto o = pcre2_get_ovector_pointer(md);
      return span(s, s.substr(o[0], o[1] - o[0]));
    }
    if constexpr (groups) {
      auto o = pcre2_get_ovector_pointer(md);
      auto part = [&](int i) { return s.substr(o[i], o[i + 1] - o[i]); };
      return digest(part(2), part(4), part(6));
    }
    return 1;
  });
  RE2::Options opts;
  opts.set_encoding(RE2::Options::EncodingLatin1);
  RE2 google(pattern, opts);
  require(google.ok(), "RE2 compile");
  add("RE2", [&](View s) -> Score {
    if constexpr (extract) {
      View v;
      return google.Match(s, 0, s.size(), RE2::UNANCHORED, &v, 1) ? span(s, v)
                                                                  : 0;
    }
    if constexpr (groups) {
      View parts[4];
      return google.Match(s, 0, s.size(), RE2::ANCHOR_BOTH, parts, 4)
                 ? digest(parts[1], parts[2], parts[3])
                 : 0;
    }
    return google.Match(s, 0, s.size(),
                        search ? RE2::UNANCHORED : RE2::ANCHOR_BOTH, nullptr, 0);
  });
  auto rust = rure_compile((const uint8_t*)anchored.data(), anchored.size(), 0,
                           nullptr, nullptr);
  require(rust, "rure compile");
  auto caps = rure_captures_new(rust);
  add("Rust regex", [&](View s) -> Score {
    auto bytes = (const uint8_t*)s.data();
    if constexpr (extract) {
      rure_match m;
      return rure_find(rust, bytes, s.size(), 0, &m)
                 ? span(s, s.substr(m.start, m.end - m.start))
                 : 0;
    }
    if constexpr (groups) {
      if (!rure_find_captures(rust, bytes, s.size(), 0, caps)) return 0;
      auto part = [&](int i) {
        rure_match m;
        require(rure_captures_at(caps, i, &m), "rure group");
        return s.substr(m.start, m.end - m.start);
      };
      return digest(part(1), part(2), part(3));
    }
    return rure_is_match(rust, bytes, s.size(), 0);
  });
  hs_database_t* db = nullptr;
  hs_scratch_t* scratch = nullptr;
  if constexpr (!groups && !extract) {
    hs_compile_error_t* err = nullptr;
    unsigned flags[8];
    fill_n(flags, 8, HS_FLAG_SINGLEMATCH);
    auto status =
        T == alerts || T == plain
            ? hs_compile_multi(T == alerts ? tags : bare, flags, nullptr, 8,
                               HS_MODE_BLOCK, nullptr, &db, &err)
            : hs_compile(anchored.c_str(), flags[0], HS_MODE_BLOCK, nullptr, &db,
                         &err);
    require(status == HS_SUCCESS, "Vectorscan compile");
    require(hs_alloc_scratch(db, &scratch) == HS_SUCCESS, "Vectorscan scratch");
    add("Vectorscan", [&](View s) -> Score {
      auto stop = [](unsigned, unsigned long long, unsigned long long, unsigned,
                     void*) { return 1; };
      int rc = hs_scan(db, s.data(), s.size(), 0, scratch, stop, nullptr);
      require(rc == HS_SUCCESS || rc == HS_SCAN_TERMINATED, "Vectorscan scan");
      return rc == HS_SCAN_TERMINATED;
    });
  }
  regex standard(pattern.begin(), pattern.end(),
                 regex::ECMAScript | regex::optimize);
  add("std::regex", [&](View s) -> Score {
    if constexpr (extract) {
      match_results<View::const_iterator> m;
      return regex_search(s.begin(), s.end(), m, standard)
                 ? span(s, View(m[0].first, m[0].length()))
                 : 0;
    }
    if constexpr (search) return regex_search(s.begin(), s.end(), standard);
    if constexpr (groups) {
      match_results<View::const_iterator> m;
      if (!regex_match(s.begin(), s.end(), m, standard)) return 0;
      auto part = [&](int i) { return View(m[i].first, m[i].length()); };
      return digest(part(1), part(2), part(3));
    }
    return regex_match(s.begin(), s.end(), standard);
  });

  auto time = [](Engine& e) {
    auto start = Clock::now();
    for (int j = 0; j < e.loops; ++j) {
      auto result = e.batch();
      asm volatile("" : : "r"(result) : "memory");
    }
    return chrono::duration<double, nano>(Clock::now() - start).count();
  };
  if constexpr (T == stress) {
    require(engines.size() == 1, "unknown engine");
    auto& e = engines[0];
    while (time(e) < 200000) e.loops *= 2;
    array<double, 5> samples;
    for (auto& v : samples) v = time(e) / e.loops;
    sort(samples.begin(), samples.end());
    cout << samples[2] << endl;
    return;
  }
  for (auto& e : engines)
    while (time(e) < 12000000) e.loops *= 2;
  mt19937 rng(1742);
  for (int round = 1; round <= 9; ++round) {
    shuffle(engines.begin(), engines.end(), rng);
    for (auto& e : engines) {
      double ns = time(e) / (data.size() * e.loops);
      cout << names[T] << ',' << e.name << ',' << round << ','
           << setprecision(10) << ns << ',' << data.size() << ',' << e.loops
           << ',' << (dyn->jit_status() == rexc::JitStatus::ready) << ','
           << quoted(string(pattern), '"', '"') << '\n';
    }
  }
  cerr << names[T] << " verified and measured\n";
  if (db) {
    hs_free_scratch(scratch);
    hs_free_database(db);
  }
  rure_captures_free(caps);
  rure_free(rust);
  pcre2_match_data_free(md);
  pcre2_code_free(pc);
}

}  // namespace

int main(int argc, char** argv) {
  if (argc == 3) {
    selected = argv[1];
    stress_size = stoul(argv[2]);
    try {
      compare<stress, "(a|aa)+">();
    } catch (const regex_error& e) {
      if (e.code() != regex_constants::error_complexity &&
          e.code() != regex_constants::error_stack)
        throw;
      cout << "limit" << endl;
    }
    return 0;
  }
  cout << "case,engine,round,ns_per_input,inputs,batches,rexc_jit_available,"
          "pattern\n";
  compare<date, "[0-9]{4}-[0-9]{2}-[0-9]{2}">();
  compare<identifier, "[A-Za-z_][A-Za-z0-9_]*">();
  compare<capture, "([0-9]{4})-([0-9]{2})-([0-9]{2})">();
  compare<short_log, "ERROR-[0-9]{4}">();
  compare<long_log, "ERROR-[0-9]{4}">();
  compare<noisy, "ERROR-[0-9]{4}">();
  compare<alerts, "WARN:|ERROR:|FATAL:|PANIC:|DENY:|RETRY:|TIMEOUT:|DROP:">();
  compare<plain, "WARN|ERROR|FATAL|PANIC|DENY|RETRY|TIMEOUT|DROP">();
  compare<
      access_log,
      R"log(([0-9.]+) - - \[[^\]]+\] "([A-Z]+) ([^ ]+) HTTP/1\.1" [0-9]{3} [0-9]+)log">();
  compare<email, R"([a-z0-9._%+\-]+@[a-z0-9\-]+\.[a-z]+)">();
  compare<url, R"(https?://[a-z0-9.\-]+/[a-z0-9/_\-]+)">();
}
