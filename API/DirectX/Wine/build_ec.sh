#!/data/data/com.termux/files/usr/bin/bash
# DLLs for x86-64 programs (ARM64EC). Run after build.sh. Output: build/wine-ec/
set -e
cd "$(dirname "$0")/../../.."
ROOT=$PWD; S=API/DirectX/Wine; O=build/wine-ec
WINE=${WINE_DIR:-$PREFIX/opt/hangover-wine}
CRT0=$WINE/lib/wine/aarch64-windows/libwinecrt0.a
EC=arm64ec-w64-mingw32-clang; A64=aarch64-w64-mingw32-clang
[ -f "$CRT0" ] || { echo "missing $CRT0"; exit 1; }
[ -f build/wine/dll/aarch64-unix/malibridge.so ] || { echo "run build.sh first"; exit 1; }
mkdir -p $O/dll/aarch64-windows $O/dll/aarch64-unix
cp build/wine/dll/aarch64-unix/malibridge.so $O/dll/aarch64-unix/

# ARM64X bridge: one native and one EC object in the same DLL
$A64 -c -O2 -I"$WINE/include" $S/bridge_pe_ec.c -o $O/bridge_a64.o
$EC  -c -O2 -I"$WINE/include" $S/bridge_pe_ec.c -o $O/bridge_ec.o
# An ARM64X image is only recognised through its load config (_load_config_used), one per half. -nostdlib leaves
# it out, so take the object that defines it from each mingw runtime.
MINGW=${MINGW_DIR:-$PREFIX/opt/llvm-mingw-w64}
member() {                                    # $1 = library, $2 = symbol it defines, $3 = output object
    local m
    m=$(llvm-nm -A --defined-only "$1" 2>/dev/null | grep -E " $2\$" | head -1 | sed -E "s/: *[0-9a-fA-F]+ . $2\$//; s/.*[:(]//; s/\)\$//")
    [ -n "$m" ] || { echo "no $2 in $1"; exit 1; }
    llvm-ar p "$1" "$m" > "$3"
}
LIB64=$MINGW/aarch64-w64-mingw32/lib/libmingwex.a
LIBEC=$MINGW/arm64ec-w64-mingw32/lib/libmingwex.a
member "$LIB64" _load_config_used $O/loadcfg_a64.o
member "$LIBEC" _load_config_used $O/loadcfg_ec.o

# Wine's own libraries hold both halves (native and EC); Termux's aarch64 mingw libraries do not.
W=$WINE/lib/wine/aarch64-windows
$A64 -marm64x -shared -nostdlib -Wl,--entry=DllMainCRTStartup $O/bridge_a64.o $O/bridge_ec.o \
    $O/loadcfg_a64.o $O/loadcfg_ec.o -o $O/malibridge.dll \
    -Wl,--out-implib,$O/libmalibridge.a "$CRT0" "$W/libntdll.a" "$W/libkernel32.a" "$LIB64" "$LIBEC"
llvm-readobj --coff-load-config $O/malibridge.dll | grep -q CHPEMetadata || { echo "malibridge.dll is not ARM64X"; exit 1; }
"$WINE/bin/winebuild" --builtin $O/malibridge.dll
cp $O/malibridge.dll $O/dll/aarch64-windows/

$EC -shared -O2 -I$S $S/dxgi.c  $S/dxgi.def  -o $O/dxgi.dll  $O/libmalibridge.a -ldxguid -luuid
$EC -shared -O2 -I$S $S/d3d10.c $S/d3d10.def -o $O/d3d10.dll $O/libmalibridge.a -lgdi32 -ldxguid -luuid
$EC -shared -O2 -I$S $S/d3d10_1.c $S/d3d10_1.def -o $O/d3d10_1.dll $O/libmalibridge.a -ldxguid -luuid

# x86-64 test program
llvm-dlltool -m i386:x86-64 -d $S/dxgi.def  -l $O/libdxgi_x64.a
llvm-dlltool -m i386:x86-64 -d $S/d3d10.def -l $O/libd3d10_x64.a
x86_64-w64-mingw32-clang -O2 $S/dxinfo.c -o $O/dxinfo.exe $O/libdxgi_x64.a $O/libd3d10_x64.a -ldxguid -luuid

for t in tri cube texture states; do
    x86_64-w64-mingw32-clang -O2 $S/$t.c -o $O/$t.exe $O/libd3d10_x64.a -lgdi32 -ldxguid -luuid
done

cat > $O/run.sh <<RUN
#!/data/data/com.termux/files/usr/bin/bash
# usage: run.sh [program.exe]   uses its own prefix (~/.wine-mali) with our DLLs in system32
export WINEPREFIX="\$HOME/.wine-mali"
export WINEDLLPATH="$ROOT/$O/dll"
[ -d "\$WINEPREFIX/drive_c" ] || wineboot
cp -f "$ROOT/$O/"{dxgi,d3d10,d3d10_1,malibridge}.dll "\$WINEPREFIX/drive_c/windows/system32/"
export WINEDLLOVERRIDES="dxgi=n;d3d10=n;d3d10_1=n;malibridge=b"
exec wine "\${1:-$ROOT/$O/dxinfo.exe}"
RUN
chmod +x $O/run.sh
echo "OK: $O/run.sh"
