// Read-only helpers for the "input survey" debug switch: list the symbols that the game's
// native library exports (names only), so we can see how it receives keys and touches.
#pragma once
#include <elf.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

namespace survey {

inline std::string lower(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return s;
}

// Path of a loaded library as shown in /proc/self/maps ("" if not found).
inline std::string findMapPath(const std::string &libName) {
  std::ifstream in("/proc/self/maps");
  std::string line;
  while (std::getline(in, line)) {
    if (line.find(libName) == std::string::npos) continue;
    const auto slash = line.find('/');
    if (slash != std::string::npos) return line.substr(slash);
  }
  return {};
}

// Exported (defined) dynamic symbols. Names containing a keyword, plus every JNI "Java_" function.
// Each result line: "<name>  rva=0x<hex>".
inline std::vector<std::string> scanExports(const std::string &path, const std::vector<std::string> &keywords,
                                            std::string &error, size_t maxLines = 900) {
  std::vector<std::string> out;
  std::ifstream in(path, std::ios::binary);
  if (!in) { error = "cannot open " + path; return out; }
  Elf64_Ehdr eh{};
  in.read(reinterpret_cast<char *>(&eh), sizeof eh);
  if (!in || std::memcmp(eh.e_ident, ELFMAG, SELFMAG) != 0 || eh.e_ident[EI_CLASS] != ELFCLASS64) {
    error = "not a plain ELF64 file (the library may be inside an apk)";
    return out;
  }
  if (eh.e_shnum == 0 || eh.e_shentsize != sizeof(Elf64_Shdr)) { error = "no section headers"; return out; }
  std::vector<Elf64_Shdr> sh(eh.e_shnum);
  in.seekg(static_cast<std::streamoff>(eh.e_shoff));
  in.read(reinterpret_cast<char *>(sh.data()), static_cast<std::streamsize>(sizeof(Elf64_Shdr) * sh.size()));
  if (!in) { error = "cannot read section headers"; return out; }

  for (const auto &sec : sh) {
    if (sec.sh_type != SHT_DYNSYM || sec.sh_link >= sh.size()) continue;
    const Elf64_Shdr &strSec = sh[sec.sh_link];
    std::string strtab(strSec.sh_size, '\0');
    in.seekg(static_cast<std::streamoff>(strSec.sh_offset));
    in.read(strtab.data(), static_cast<std::streamsize>(strtab.size()));
    std::vector<Elf64_Sym> syms(sec.sh_size / sizeof(Elf64_Sym));
    in.seekg(static_cast<std::streamoff>(sec.sh_offset));
    in.read(reinterpret_cast<char *>(syms.data()), static_cast<std::streamsize>(syms.size() * sizeof(Elf64_Sym)));
    if (!in) { error = "cannot read symbols"; return out; }

    for (const auto &sym : syms) {
      if (sym.st_shndx == SHN_UNDEF || sym.st_name >= strtab.size()) continue;
      const std::string name(strtab.c_str() + sym.st_name);
      if (name.empty()) continue;
      bool hit = name.rfind("Java_", 0) == 0;
      if (!hit) {
        const std::string low = lower(name);
        for (const auto &k : keywords) {
          if (low.find(k) != std::string::npos) { hit = true; break; }
        }
      }
      if (!hit) continue;
      char buf[32];
      std::snprintf(buf, sizeof buf, "  rva=0x%llx", static_cast<unsigned long long>(sym.st_value));
      out.push_back(name + buf);
      if (out.size() >= maxLines) return out;
    }
  }
  return out;
}

} // namespace survey
