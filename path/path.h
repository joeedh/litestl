#pragma once

#include "../util/string.h"
#include "../util/vector.h"

namespace litestl::path {
using util::string;
using util::Vector;

inline bool isSep(string path)
{
  // XXX
  return path[0] == '/';
}

inline bool isSep(char path)
{
  // XXX
  return path == '/';
}

namespace detail {
inline string trimSlashes(string path, string &prefixOut, string &suffixOut)
{
  path = path.trim();
  string prefix = "";
  while (path.size() > 0 && isSep(path[0])) {
    prefix += path[0];
    path = path.substr(1, path.size() - 1).trim();
  }
  prefixOut = prefix;

  string suffix = "";
  while (path.size() > 0 && isSep(path[path.size() - 1])) {
    suffix += path[path.size() - 1];
    path = path.substr(0, path.size() - 1).trim();
  }
  suffixOut = suffix;
  return path;
}
} // namespace detail

inline string dirname(string path)
{
  string prefix = "";
  string suffix = "";
  path = detail::trimSlashes(path, prefix, suffix);

  auto parts = path.trim().split('/');
  if (parts.size() > 1) {
    parts.resize(parts.size() - 1);
  }
  return prefix + parts.join("/");
}

inline string basename(string path)
{
  auto parts = path.trim().split('/');
  int i = parts.size() - 1;
  while (i >= 0) {
    if (parts[i].size() > 0) {
      return parts[i].trim();
    }
    i--;
  }
  return "";
}

inline Vector<string> split(string path)
{
  string prefix;
  string suffix;
  path = detail::trimSlashes(path, prefix, suffix);
  return path.split('/');
}

inline string relative(string basepath, string path)
{
  auto baseparts = split(basepath);
  auto parts = split(path);
  bool ok = false;

  int commonCount = 0;
  for (int i = 0; i < (std::min)(baseparts.size(), parts.size()); i++) {
    if (baseparts[i] == parts[i]) {
      commonCount++;
    } else {
      break;
    }
  }

  string s = "";
  s = parts.slice(commonCount).join("/");

  for (int i = 0; i < baseparts.size() - commonCount; i++) {
    s = "../" + s;
  }
  if (s[0] != '.') {
    s = s[0] == '/' ? "." + s : "./" + s;
  }
  return s;
}
} // namespace litestl::path