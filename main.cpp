#include <iostream>
#include <fstream>
#include <string>
#include <vector>
#include <unordered_set>
#include <optional>
#include <filesystem>
#include <algorithm>
#include <cctype>
#include <future>
#include <chrono>

#include "thread_pool.h"

namespace fs = std::filesystem;

struct GrepHit {
    fs::path file;
    size_t line_no = 0;
    std::string line;
};

static std::string to_lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

static std::vector<std::string> split_csv(const std::string& s) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : s) {
        if (c == ',') {
            if (!cur.empty()) out.push_back(cur);
            cur.clear();
        } else {
            cur.push_back(c);
        }
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}

struct Options {
    fs::path root = ".";
    std::string pattern; // required
    size_t threads = 4;
    bool case_insensitive = false;
    bool show_line = true;
    bool count_only = false;
    std::optional<size_t> max_hits;
    std::unordered_set<std::string> exts; // empty = all
    std::unordered_set<std::string> exclude_dirs; // e.g. ".git", "build", "obj", "bin"
    std::unordered_set<std::string> exclude_exts;  //  exclude extensions
};

static void print_usage() {
    std::cout <<
R"(cpp-threadpool-grep

用法:
  cpp-threadpool-grep --pattern <text> [options]

必填:
  --pattern <text>         要搜尋的字串

選填:
  --root <path>            根目錄 (預設: .)
  --threads <n>            執行緒數 (預設: 4)
  --ext <.cpp,.h,.txt>     只搜尋指定副檔名（逗號分隔；預設: 不限制）
  -i                       忽略大小寫
  --max-hits <n>           最多輸出幾筆命中
  --no-line                不輸出行內容（只輸出檔案與行號）
  -h, --help               顯示說明
  --exclude-dir <a,b,c>    排除資料夾名稱（逗號分隔，例如 .git,build,obj,bin)
  --count-only             只輸出統計，不列出命中行

例子:
  cpp-threadpool-grep --root . --pattern TODO --ext .cpp,.h
  cpp-threadpool-grep --pattern "threadpool" -i --threads 8
)";
}

static bool parse_args(int argc, char** argv, Options& opt) {
    // 預設 threads：若抓得到硬體執行緒數就用它，否則 4
    unsigned hc = std::thread::hardware_concurrency();
    opt.threads = hc ? static_cast<size_t>(hc) : 4;

    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];

        if (a == "-h" || a == "--help") {
            print_usage();
            return false;
        } else if (a == "--root") {
            if (i + 1 >= argc) { std::cerr << "缺少 --root 參數\n"; return false; }
            opt.root = argv[++i];
        } else if (a == "--pattern") {
            if (i + 1 >= argc) { std::cerr << "缺少 --pattern 參數\n"; return false; }
            opt.pattern = argv[++i];
        } else if (a == "--threads") {
            if (i + 1 >= argc) { std::cerr << "缺少 --threads 參數\n"; return false; }
            opt.threads = static_cast<size_t>(std::stoul(argv[++i]));
            if (opt.threads == 0) { std::cerr << "--threads 必須 > 0\n"; return false; }
        } else if (a == "--ext") {
            if (i + 1 >= argc) { std::cerr << "缺少 --ext 參數\n"; return false; }
            auto items = split_csv(argv[++i]);
            for (auto e : items) {
                if (!e.empty() && e[0] != '.') e = "." + e;
                opt.exts.insert(e);
            }
        } else if (a == "--exclude-ext") {
            if (i + 1 >= argc) { std::cerr << "缺少 --exclude-ext 參數\n"; return false; }
            auto items = split_csv(argv[++i]);
            for (auto e : items) {
                if (!e.empty() && e[0] != '.') e = "." + e;
                if (!e.empty()) opt.exclude_exts.insert(e);
            }
        } else if (a == "-i") {
            opt.case_insensitive = true;
        } else if (a == "--max-hits") {
            if (i + 1 >= argc) { std::cerr << "缺少 --max-hits 參數\n"; return false; }
            opt.max_hits = static_cast<size_t>(std::stoul(argv[++i]));
        } else if (a == "--no-line") {
            opt.show_line = false;
        } else if (a == "--count-only") {
            opt.count_only = true;
        } else if (a == "--exclude-dir") {
            if (i + 1 >= argc) { std::cerr << "缺少 --exclude-dir 參數\n"; return false; }
            auto items = split_csv(argv[++i]);
            for (auto d : items) {
                if (!d.empty()) opt.exclude_dirs.insert(d);
            }
        } else {
            std::cerr << "未知參數: " << a << "\n";
            return false;
        }
    }

    if (opt.pattern.empty()) {
        std::cerr << "必須提供 --pattern\n";
        return false;
    }
    return true;
}

static bool ext_allowed(const Options& opt, const fs::path& p) {
    if (opt.exts.empty()) return true;
    return opt.exts.find(p.extension().string()) != opt.exts.end();
}

static bool ext_excluded(const Options& opt, const fs::path& p) {
    if (opt.exclude_exts.empty()) return false;
    return opt.exclude_exts.find(p.extension().string()) != opt.exclude_exts.end();
}

// 讀檔前簡單判斷是否可能是 binary（避免亂碼/超慢）
static bool looks_binary(const fs::path& file) {
    std::ifstream fin(file, std::ios::binary);
    if (!fin) return true; // 打不開就當作跳過
    char buf[1024];
    fin.read(buf, sizeof(buf));
    std::streamsize n = fin.gcount();
    for (std::streamsize i = 0; i < n; ++i) {
        if (buf[i] == '\0') return true;
    }
    return false;
}

static std::vector<GrepHit> grep_file(const fs::path& file, const Options& opt) {
    std::vector<GrepHit> hits;

    if (looks_binary(file)) return hits;

    std::ifstream fin(file);
    if (!fin) return hits;

    const std::string needle = opt.case_insensitive ? to_lower(opt.pattern) : opt.pattern;

    std::string line;
    size_t line_no = 0;
    while (std::getline(fin, line)) {
        ++line_no;
        std::string hay = opt.case_insensitive ? to_lower(line) : line;

        if (hay.find(needle) != std::string::npos) {
            hits.push_back(GrepHit{file, line_no, line});
        }
    }
    return hits;
}

int main(int argc, char** argv) {
    Options opt;
    if (!parse_args(argc, argv, opt)) return 1;

    if (!fs::exists(opt.root)) {
        std::cerr << "root 不存在: " << opt.root.string() << "\n";
        return 1;
    }

    auto t0 = std::chrono::steady_clock::now();

    ThreadPool pool(opt.threads);
    std::vector<std::future<std::vector<GrepHit>>> futures;
    futures.reserve(1024);

    size_t files_submitted = 0;

    try {
        fs::recursive_directory_iterator it(opt.root), end;
        for (; it != end; ++it) {
            const auto& entry = *it;

            // 如果是資料夾：檢查是否要排除，排除就不要往下遞迴
            if (entry.is_directory()) {
                std::string dir_name = entry.path().filename().string();
                if (opt.exclude_dirs.find(dir_name) != opt.exclude_dirs.end()) {
                    it.disable_recursion_pending();
                }
                continue;
            }

            if (!entry.is_regular_file()) continue;

            const fs::path p = entry.path();
            if (ext_excluded(opt, p)) continue;
            if (!ext_allowed(opt, p)) continue;


            futures.push_back(pool.submit([p, &opt]() {
                return grep_file(p, opt);
            }));
            ++files_submitted;
        }
    } catch (const std::exception& e) {
        std::cerr << "遍歷目錄錯誤: " << e.what() << "\n";
        return 1;
    }

    size_t total_hits = 0;
    size_t files_with_hits = 0;

    for (auto& fut : futures) {
        auto hits = fut.get();
        if (!hits.empty()) ++files_with_hits;

        for (const auto& h : hits) {
            if (opt.max_hits && total_hits >= *opt.max_hits) break;

            if (!opt.count_only) {
                if (opt.show_line) {
                    std::cout << h.file.string() << ":" << h.line_no << ": " << h.line << "\n";
                } else {
                    std::cout << h.file.string() << ":" << h.line_no << "\n";
                }
            }
            ++total_hits;
        }

        if (opt.max_hits && total_hits >= *opt.max_hits) break;
    }

    pool.shutdown();

    auto t1 = std::chrono::steady_clock::now();
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count();

    std::cerr
        << "\n[summary]\n"
        << "root            : " << opt.root.string() << "\n"
        << "pattern         : " << opt.pattern << (opt.case_insensitive ? " (case-insensitive)\n" : "\n")
        << "threads         : " << opt.threads << "\n"
        << "files submitted : " << files_submitted << "\n"
        << "files with hits : " << files_with_hits << "\n"
        << "total hits      : " << total_hits << "\n"
        << "elapsed (ms)    : " << ms << "\n";

    return 0;
}
