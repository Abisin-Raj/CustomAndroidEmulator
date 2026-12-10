# Bundled FAT16 tools

The Windows launcher build bundles `mformat`, `mmd`, `mcopy`, and `mdir` from
mtools 4.0.49, plus `libiconv-2.dll`. The tools create and verify the offline
FAT16 card image; the launcher does not implement a FAT filesystem writer.

Upstream project and source package: https://www.gnu.org/software/mtools/

The mtools license is included as `COPYING`. Build-time staging embeds the
`mtools-utf8.manifest` into the four executables so Windows Unicode paths are
passed as UTF-8.
