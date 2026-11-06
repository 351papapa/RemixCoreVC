#pragma once
#include <string>

namespace dff_selection {
inline std::string normalizedName(std::string name) {
  const auto first = name.find_first_not_of(" \t\r\n");
  if (first == std::string::npos) return {};
  name = name.substr(first, name.find_last_not_of(" \t\r\n") - first + 1);
  for (char& c : name) if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
  if (name.size() >= 4 && name.compare(name.size() - 4, 4, ".dff") == 0)
    name.resize(name.size() - 4);
  return name;
}
inline bool validName(const std::string& name) {
  if (name.empty() || name.size() > 21 || name == "." || name == "..") return false;
  for (unsigned char c : name)
    if (c < 32 || c == 127 || c == '/' || c == '\\' || c == ':') return false;
  return true;
}
inline bool validRange(int first, int last, int count) {
  return count > 0 && count <= 1000000 && first >= 0 && first <= last && last < count;
}
} // namespace dff_selection
