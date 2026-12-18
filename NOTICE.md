# Licensing and attribution

## Original work

SPDX-License-Identifier: GPL-2.0-or-later

The original Lumo TV Emulator code, documentation and original UI artwork in
this repository are free software under the GNU General Public License,
version 2 or, at your option, any later version. See [LICENSE](LICENSE).
There is no warranty, including the implied warranties of merchantability or fitness
for a particular purpose.

## Upstream components

Patches contain context from upstream files. Their copyright notices and
license terms remain in effect. The original portions of the patches are
offered under GPL-2.0-or-later where the file's license permits it. Changes
specific to an upstream file are also available under that file's terms.
The patches identify Lumo TV Emulator changes and their date.

- **QEMU 11.1.4** is distributed as a whole under GPL version 2. Individual
  files have their own terms. See [QEMU's license statement](docs/QEMU-LICENSE),
  [upstream notices](docs/UPSTREAM-NOTICES), [GPLv2](LICENSE) and
  [LGPLv2.1](docs/QEMU-COPYING.LIB). QEMU is a trademark of Fabrice Bellard.
- **uCsim** comes from the [SDCC 4.5.0 source archive](https://deb.debian.org/debian/pool/main/s/sdcc/).
  The patched C52 files carry GPL-2.0-or-later notices. The relevant
  [authorship and terms](docs/UPSTREAM-NOTICES) are retained.
- [The engine builder](tools/build-engines.sh) applies these changes to local
  sources and adds the device models to the build. The optional build also
  uses the Arch Linux device tree compiler package for libfdt. Those archives
  and executable programs are supplied separately under their own licenses.
  Preserve the upstream notices, complete corresponding source and build
  instructions if redistributing binaries under their applicable terms.
- The desktop uses Qt, PySide6, Qt WebEngine and Qt WebChannel from the
  local Python installation. It reads the WebChannel script from Qt at
  runtime. These dependencies retain their licenses.
- The graphics implementation uses hardware field definitions described
  by the Linux Lima driver and Mesa Lima. Source comments name the relevant
  register and layout references.

No grant of rights to a manufacturer’s firmware, applications, trademarks
or services is implied. VIZIO, M60-D1, SmartCast and the app names on the
virtual remote identify compatible hardware or remote commands. This is
an independent project with no manufacturer sponsorship.
