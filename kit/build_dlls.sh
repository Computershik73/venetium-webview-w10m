#!/bin/bash
# build_dlls.sh [OUT] - builds the kit's three ARM32 DLLs from ../webview with Visual Studio's compiler. For Git Bash.
#
# OUT (default: bin beside this script) gets EdgeManager.dll, Wabapis.dll, VenetiumWebApps.dll, their .pdb files and
# their .map files (test/account_page.py reads Wabapis.map). What can be set before:
#
#   VW_VC           MSVC toolset with the ARM32 compiler and libraries, ".../VC/Tools/MSVC/14.44.35207"
#                   (the newest one under Visual Studio 2022; its component "MSVC ARM build tools", 14.44 is the last with it)
#   VW_SDK          Windows Kits 10                      (C:/Program Files (x86)/Windows Kits/10)
#   VW_SDK_VERSION  the SDK for the headers              (10.0.22621.0, the last one with ARM32 libraries)
#   VW_SDK_LIB      the SDK for the import libraries     (10.0.14393.0: nothing newer than the phone gets in by mistake)
#
# The DLLs are linked without kernel32.lib. On a 32-bit phone Wabapis.dll also serves COM proxies in processes outside of
# apps, where the loader does not find kernel32.dll: only System32\forwarders has it. OneCoreUap.lib names the api-ms-win DLLs.
set -e
cd "$(dirname "$0")"
WV=../webview
B=${1:-bin}
VW_SDK="${VW_SDK:-C:/Program Files (x86)/Windows Kits/10}"
VW_SDK_VERSION="${VW_SDK_VERSION:-10.0.22621.0}"
VW_SDK_LIB="${VW_SDK_LIB:-10.0.14393.0}"
if [ -z "$VW_VC" ]; then
  for cl in "C:/Program Files/Microsoft Visual Studio/2022/"*/VC/Tools/MSVC/*/bin/Hostx64/arm/cl.exe; do
    [ -f "$cl" ] && VW_VC="${cl%/bin/Hostx64/arm/cl.exe}"
  done
fi
[ -f "$VW_VC/bin/Hostx64/arm/cl.exe" ] || { echo "no MSVC toolset with the ARM32 compiler: set VW_VC" >&2; exit 1; }
[ -f "$VW_SDK/Lib/$VW_SDK_LIB/um/arm/WindowsApp.lib" ] || { echo "no ARM32 libraries in SDK $VW_SDK_LIB: set VW_SDK_LIB" >&2; exit 1; }

w() { cygpath -w "$1"; }
CL="$VW_VC/bin/Hostx64/arm/cl.exe"; LINK="$VW_VC/bin/Hostx64/arm/link.exe"
I="$VW_SDK/Include/$VW_SDK_VERSION"; L="$VW_SDK/Lib/$VW_SDK_LIB"
export INCLUDE="$(w "$VW_VC/include");$(w "$I/ucrt");$(w "$I/shared");$(w "$I/um");$(w "$I/winrt");$(w "$I/cppwinrt")"
export LIB="$(w "$VW_VC/lib/arm/store");$(w "$VW_VC/lib/arm");$(w "$L/ucrt/arm");$(w "$L/um/arm")"
export PATH="$(cygpath -u "$VW_VC/bin/Hostx64/x64"):$PATH"
export MSYS2_ARG_CONV_EXCL='*'
mkdir -p "$B/obj"
O="$(w "$B/obj")"; D="$(w "$B")"
echo "compiler $VW_VC, headers $VW_SDK_VERSION, libraries $VW_SDK_LIB"

C="/nologo /O2 /utf-8 /MT /D_ARM_ /DWIN32 /D_WIN32 /DNOMINMAX /DUNICODE /D_UNICODE /D_WIN32_WINNT=0x0A00 /c"
PLAIN="/std:c++17 /EHs-c- /GR- /D_HAS_EXCEPTIONS=0"
WINRT="/std:c++20 /EHsc /GR- /bigobj /DWINAPI_FAMILY=WINAPI_FAMILY_APP"
jobs=()
cc() { "$CL" $C $1 "$(w "$WV/$2.cc")" "/Fo$O\\$(basename "$2").obj" & jobs+=($!); }
for s in edgemanager trace venetium site bridge bridge_js winrt_meta json; do cc "$PLAIN" edgemanager/$s; done
cc "$PLAIN" wwahost/page_js
cc "$WINRT" wwahost/wwahost
cc "$WINRT" webauth/webauth
for j in "${jobs[@]}"; do wait "$j"; done

# dll <name> <its .def> <objects> <more options and libraries>
dll() {
  local objs=(); for o in $3; do objs+=("$O\\$o.obj"); done
  "$LINK" /nologo /DLL "/DEF:$(w "$WV/$2")" "${objs[@]}" "/OUT:$D\\$1.dll" /MACHINE:ARM /OPT:REF /OPT:ICF /DYNAMICBASE /NXCOMPAT \
    /MANIFEST:NO /DEBUG "/PDB:$D\\$1.pdb" "/MAP:$D\\$1.map" /NODEFAULTLIB:kernel32.lib $4
}
APP="/APPCONTAINER WindowsApp.lib OneCoreUap.lib /DELAYLOAD:oleaut32.dll delayimp.lib"
dll EdgeManager edgemanager/edgemanager.def "edgemanager trace venetium site bridge bridge_js winrt_meta json" "OneCoreUap.lib WindowsApp.lib"
dll Wabapis webauth/webauth.def webauth "$APP"
dll VenetiumWebApps wwahost/wwahost.def "wwahost page_js json" "$APP"
ls -l "$B"/*.dll
