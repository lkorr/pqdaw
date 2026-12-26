// SS.2: a stand-in for `pqdaw --song-pictures` (src/app/src/song_picture_child.cpp), for test_song_picture_maker.cpp: it answers as the last part
// of the song's path says, and writes into the picture file what it was asked and how it was started.

#include <windows.h>
#include <fcntl.h>
#include <io.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

int main(int argc, char** argv) {
  (void)_setmode(_fileno(stdin), _O_BINARY);
  (void)_setmode(_fileno(stdout), _O_BINARY);
  if (argc != 4 || std::string(argv[1]) != "--song-pictures") return 2;
  for (std::string line; std::getline(std::cin, line);) {
    const size_t file = line.find('\t', line.find('\t') + 1) + 1, song = line.find('\t', file) + 1;
    const std::string to = line.substr(file, song - file - 1), name = line.substr(line.find_last_of("\\/") + 1);
    if (name == "dies") TerminateProcess(GetCurrentProcess(), 0xC0000005);
    if (name == "hangs") Sleep(INFINITE);
    if (name == "slow") Sleep(300);
    if (name != "no") {
      std::ofstream out(std::filesystem::path(std::u8string(to.begin(), to.end())), std::ios::binary);
      out << GetCurrentProcessId() << '\n' << argv[2] << '\n' << argv[3] << '\n' << line.substr(0, file) << '\n' << line.substr(song);
    }
    // (An answer in two parts, as a pipe may bring it.)
    std::fputs(name == "no" ? "no\tcould not " : "ok\t1", stdout);
    std::fflush(stdout);
    std::printf("%s\t%s\n", name == "no" ? "be read" : "2", to.c_str());
    std::fflush(stdout);
  }
  return 0;
}
