// Fake LittleFS backed by a directory (sim().flashDir).
#pragma once
#include <stdio.h>
#include <string>
#include <sys/stat.h>
#include "sim_state.h"

class File {
 public:
  File() {}
  File(FILE* f, const std::string& path, bool write) : f_(f), path_(path), write_(write) {}
  size_t size() {
    if (!f_) return 0;
    long cur = ftell(f_);
    fseek(f_, 0, SEEK_END);
    long n = ftell(f_);
    fseek(f_, cur, SEEK_SET);
    return (size_t)n;
  }
  size_t read(uint8_t* d, size_t n) { return f_ ? fread(d, 1, n, f_) : 0; }
  size_t write(const uint8_t* d, size_t n) { return f_ ? fwrite(d, 1, n, f_) : 0; }
  void close() {
    if (f_) fclose(f_);
    f_ = nullptr;
  }
  operator bool() const { return f_ != nullptr; }

 private:
  FILE* f_ = nullptr;
  std::string path_;
  bool write_ = false;
};

class LittleFSClass {
 public:
  bool begin(bool) {
    mkdir(sim().flashDir.c_str(), 0755);
    return true;
  }
  File open(const char* path, const char* mode) {
    std::string full = sim().flashDir + path;
    FILE* f = fopen(full.c_str(), mode);
    return File(f, full, mode[0] == 'w');
  }
  bool exists(const char* path) {
    std::string full = sim().flashDir + path;
    struct stat st;
    return stat(full.c_str(), &st) == 0;
  }
  bool format() {
    sim().littleFsFormatted = true;
    return true;
  }
};
static LittleFSClass LittleFS;
