#!/data/data/com.termux/files/usr/bin/bash
# Run after "make d3d". Output: build/wine/
set -e
cd "$(dirname "$0")/../../.."
ROOT=$PWD; S=API/DirectX/Wine; O=build/wine
WINE=${WINE_DIR:-$PREFIX/opt/hangover-wine}
CC_PE=aarch64-w64-mingw32-clang
mkdir -p $O/dll/aarch64-windows $O/dll/aarch64-unix

clang -shared -fPIC -O2 -fvisibility=hidden -IAPI/DirectX/Include $S/bridge_unix.c \
    -o $O/dll/aarch64-unix/malibridge.so -Lbuild -ld3dc10 -Wl,-rpath,"$ROOT/build"

$CC_PE -shared -O2 $S/bridge_pe.c -o $O/malibridge.dll -Wl,--out-implib,$O/libmalibridge.a
"$WINE/bin/winebuild" --builtin $O/malibridge.dll
cp $O/malibridge.dll $O/dll/aarch64-windows/

$CC_PE -shared -O2 -I$S $S/dxgi.c $S/dxgi.def -o $O/dxgi.dll $O/libmalibridge.a -ldxguid -luuid

$CC_PE -shared -O2 -I$S $S/d3d10.c $S/d3d10.def -o $O/d3d10.dll $O/libmalibridge.a -lgdi32 -ldxguid -luuid
$CC_PE -shared -O2 -I$S $S/d3d10_1.c $S/d3d10_1.def -o $O/d3d10_1.dll $O/libmalibridge.a -ldxguid -luuid
$CC_PE -O2 $S/dxinfo.c -o $O/dxinfo.exe $O/dxgi.dll $O/d3d10.dll -ldxguid -luuid

cat > $O/run.sh <<RUN
#!/data/data/com.termux/files/usr/bin/bash
# usage: run.sh [program.exe]   (dxgi.dll, d3d10.dll and malibridge.dll must be next to the program)
export WINEDLLPATH="$ROOT/$O/dll"
export WINEDLLOVERRIDES="dxgi=n;d3d10=n;d3d10_1=n;malibridge=b"
exec wine "\${1:-$ROOT/$O/dxinfo.exe}"
RUN
chmod +x $O/run.sh
echo "OK: $O/run.sh"
