#!/usr/bin/env bash
# Build the XBE loader extension for Ghidra (XboxDev/ghidra-xbe) against a local Ghidra install.
# Needed because the upstream release zips are built against one fixed Ghidra version.
#
# Requirements: JDK matching your Ghidra (Ghidra 12.2 needs JDK 25), Gradle >= 9.1, git, curl, unzip,
#               and xsltproc (or any XSLT 1.0 processor producing the same output).
# Usage: GHIDRA_INSTALL_DIR=/path/to/ghidra_12.2_PUBLIC ./build-ghidra-xbe.sh
set -euo pipefail
: "${GHIDRA_INSTALL_DIR:?set GHIDRA_INSTALL_DIR}"

EXT_REPO=https://github.com/XboxDev/ghidra-xbe.git
EXT_COMMIT=b5171ca6aa1b9cf5267f81bc33356e785013fffe       # 2026-10-16
XBSYM_URL=https://github.com/Cxbx-Reloaded/XbSymbolDatabase/releases/download/v3.1.160/XbSymbolDatabase.zip
XBSYM_SHA256=c0d45b6df55bac5387e1f816e6a55132b59a699aa91973587beafba9f47f0dc6
XTLID_URL=https://github.com/XboxDev/xtlid/releases/download/v0.1.2/xtlid.xml
XTLID_SHA256=ec2724884db8244cb00f0b5819b69c5d8b1d8813dbd3e39068bdf93ace140ed6

work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
cd "$work"
git clone "$EXT_REPO" ghidra-xbe          # directory name becomes the extension folder name
git -C ghidra-xbe checkout "$EXT_COMMIT"
curl -fsSL -o XbSymbolDatabase.zip "$XBSYM_URL"; echo "$XBSYM_SHA256  XbSymbolDatabase.zip" | sha256sum -c -
curl -fsSL -o xtlid.xml "$XTLID_URL";            echo "$XTLID_SHA256  xtlid.xml" | sha256sum -c -
unzip -q XbSymbolDatabase.zip -d xbsym
cd ghidra-xbe
cp ../xbsym/linux_x64/bin/XbSymbolDatabaseCLI    os/linux_x86_64/XbSymbolDatabaseCLI
cp ../xbsym/macos_x64/bin/XbSymbolDatabaseCLI    os/mac_x86_64/XbSymbolDatabaseCLI
cp ../xbsym/win_x64/bin/XbSymbolDatabaseCLI.exe  os/win_x86_64/XbSymbolDatabaseCLI.exe
for d in linux_x86_64 mac_x86_64 win_x86_64; do cp ../xbsym/LICENSE os/$d/XbSymbolDatabaseCLI.LICENSE; done
chmod +x os/linux_x86_64/XbSymbolDatabaseCLI os/mac_x86_64/XbSymbolDatabaseCLI
xsltproc -o src/main/java/XbeLoader/XbeXtlidDb.java xtlid2java.xslt ../xtlid.xml
gradle                                     # (Gradle 9: no -b option)
mkdir -p "$OLDPWD/dist" && cp dist/*ghidra-xbe.zip "$OLDPWD/dist/"
echo "Built: $(ls dist/*.zip)"
echo "Install: unzip it into \$GHIDRA_INSTALL_DIR/Ghidra/Extensions (or use File > Install Extensions)."
