#pragma once

// SW.B2: the user's own projects for read-only robustness tests — every `project.pqd` under the git-ignored
// `bug_reports/` (the F12 tickets, incl. fixed/ and closed/). Never committed: a test that uses them skips when there
// are none. Found from the build-paths mechanism (PQ_TEST_DATA_DIR = <source>/tests), never an absolute path: `<source>/bug_reports`, or,
// in a git worktree (whose `.git` is a file "gitdir: <main>/.git/worktrees/<name>"), the main checkout's. The
// environment variable PQ_USER_PROJECTS (a folder searched the same way) overrides both.

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace pq::test {

inline std::filesystem::path userProjectsRoot() {
  namespace fs = std::filesystem;
  std::error_code ec;
  if (const char* env = std::getenv("PQ_USER_PROJECTS"); env != nullptr && *env != '\0') return fs::path(env);
  const fs::path src = fs::path(PQ_TEST_DATA_DIR).parent_path();  // <source>/tests -> <source>
  if (fs::is_directory(src / "bug_reports", ec)) return src / "bug_reports";
  // A worktree: .git is a file naming <main>/.git/worktrees/<name>.
  std::ifstream git(src / ".git");
  std::string line;
  if (git && std::getline(git, line) && line.rfind("gitdir:", 0) == 0) {
    std::string dir = line.substr(7);
    dir.erase(0, dir.find_first_not_of(" \t"));
    while (!dir.empty() && (dir.back() == '\r' || dir.back() == ' ')) dir.pop_back();
    fs::path p = fs::path(dir);  // <main>/.git/worktrees/<name>
    if (p.is_relative()) p = src / p;
    const fs::path main = p.parent_path().parent_path().parent_path();
    if (fs::is_directory(main / "bug_reports", ec)) return main / "bug_reports";
  }
  return {};
}

// Every project folder (holding project.pqd) under the root, sorted (deterministic order); empty when there is none.
inline std::vector<std::string> userProjectDirs() {
  namespace fs = std::filesystem;
  std::vector<std::string> out;
  const fs::path root = userProjectsRoot();
  std::error_code ec;
  if (root.empty() || !fs::is_directory(root, ec)) return out;
  for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end; it != end;
       it.increment(ec)) {
    if (ec) break;
    if (it.depth() > 2) {
      it.disable_recursion_pending();
      continue;
    }
    if (it->is_regular_file(ec) && it->path().filename() == "project.pqd") out.push_back(it->path().parent_path().generic_string());
  }
  std::sort(out.begin(), out.end());
  return out;
}

}  // namespace pq::test
