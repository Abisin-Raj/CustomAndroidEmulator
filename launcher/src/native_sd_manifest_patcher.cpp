#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <fstream>
#include <iterator>
#include <string>

int wmain(int argc, wchar_t **argv) {
  if (argc != 3) return 2;
  std::ifstream input(argv[2], std::ios::binary);
  const std::string manifest((std::istreambuf_iterator<char>(input)), {});
  if ((!input && manifest.empty()) || manifest.size() > MAXDWORD) return 3;

  HANDLE update = BeginUpdateResourceW(argv[1], FALSE);
  if (!update) return 4;
  const BOOL updated = UpdateResourceW(
      update, MAKEINTRESOURCEW(24), MAKEINTRESOURCEW(1),
      MAKELANGID(LANG_NEUTRAL, SUBLANG_NEUTRAL),
      const_cast<char *>(manifest.data()),
      static_cast<DWORD>(manifest.size()));
  if (!updated) {
    EndUpdateResourceW(update, TRUE);
    return 5;
  }
  return EndUpdateResourceW(update, FALSE) ? 0 : 6;
}
