zlib 1.4, from https://github.com/madler/zlib (release v1.4, zlib-1.4.tar.gz, sha256
02dd159783677a749c04adbdd02b55b8a2bcc7e054f51b76b549199a916ad584, the archive ps5/builder/package.py builds the builder's
tool with), unmodified: the decoder only, adler32.c, crc32.c, inffast.c, inflate.c, inftrees.c, zutil.c and the headers they
include (crc32.h, gzguts.h, inffast.h, inffixed.h, inflate.h, inftrees.h, zconf.h, zlib.h, zutil.h). zlib licence (LICENSE).

Built into the Windows and Linux runtime (nx2/build.py): host/mod_zip.c inflates a .zip mod package's Deflate entries with it
and checks their CRC-32 with its crc32(). On the PS5 only zlib.h is used: RADV's archive carries Mesa's zlib (ps5/build.py).

upstream: https://github.com/madler/zlib/releases/download/v1.4/zlib-1.4.tar.gz
upstream-sha256: 02dd159783677a749c04adbdd02b55b8a2bcc7e054f51b76b549199a916ad584
upstream-root: zlib-1.4

tree-sha256: dbc175729d22bbf11004a2f30c71763be4a08edd9afcaa30c511e3931902dac0
