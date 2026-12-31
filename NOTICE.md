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
- [The engine builder](tools/build-engines.sh) applies these changes to local
  sources and adds the device models to the build. The optional build also
  uses the Arch Linux device tree compiler package for libfdt. Those archives
  and executable programs are supplied separately under their own licenses.
  Preserve the upstream notices, complete corresponding source and build
  instructions if redistributing binaries under their applicable terms.
- The desktop uses Qt, PySide6, Qt WebEngine and Qt WebChannel from the
  local Python installation. It reads the WebChannel script from Qt at
  runtime. These dependencies retain their licenses.
- The [desktop study](study/) builds a system image from Alpine and Debian
  packages that its lock files name with their checksums, among them labwc,
  LXQt, Qt, Mesa and WPE WebKit. It patches CorePad (GPL-3.0), libfm-qt
  (LGPL-2.1 or later) and WPE WebKit (LGPL and BSD terms). The repository
  holds the recipe and the patches, not the packages or the image. Anyone who
  passes a built image on has to pass on each package's licence and source.
  The screenshots show these programs with their icon themes.
- The graphics implementation uses hardware field definitions described
  by the Linux Lima driver and Mesa Lima. Source comments name the relevant
  register and layout references.

No grant of rights to a manufacturer’s firmware, applications, trademarks
or services is implied. VIZIO, M60-D1, SmartCast and the app names on the
virtual remote identify compatible hardware or remote commands. This is
an independent project with no manufacturer sponsorship.
