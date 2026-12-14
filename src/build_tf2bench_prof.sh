#!/bin/bash
set -euo pipefail

SCRIPT_DIR=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
REPO_ROOT=$(dirname -- "$SCRIPT_DIR")
SDK_DIR="${STEAMRT_SNIPER_SDK_DIR:-$HOME/.cache/steamrt-sniper-sdk}"
ROOTFS="$SDK_DIR/rootfs"
SLN="_vpc_/ninja/tf2bench_client_release"

TF_ROOT="${TF2_ROOT:-$HOME/.local/share/Steam/steamapps/common/Team Fortress 2}"
MOD_DIR="$REPO_ROOT/game/tf2bench_prof/tf"

if [[ ! -x "$ROOTFS/usr/bin/g++" ]]; then
    echo "Downloading SteamRT sniper SDK sysroot into $ROOTFS..." >&2
    mkdir -p "$ROOTFS"
    TARBALL="$SDK_DIR/sniper-sdk-sysroot.tar.gz"
    URL="https://repo.steampowered.com/steamrt-images-sniper/snapshots/latest-container-runtime-public-beta/com.valvesoftware.SteamRuntime.Sdk-amd64,i386-sniper-sysroot.tar.gz"
    curl -fL --http1.1 --retry 5 --retry-delay 2 -C - -o "$TARBALL" "$URL"
    tar -xzf "$TARBALL" -C "$ROOTFS"
    rm -f "$TARBALL"
fi

REGEN=0
if [[ "${1:-}" == "--regen" || ! -e "$SCRIPT_DIR/$SLN.ninja" || "$SCRIPT_DIR/game/client/client_tf.vpc" -nt "$SCRIPT_DIR/$SLN.ninja" ]]; then
    REGEN=1
fi

bwrap \
    --bind "$ROOTFS" / \
    --dev /dev \
    --proc /proc \
    --tmpfs /tmp \
    --ro-bind /etc/resolv.conf /etc/resolv.conf \
    --bind "$REPO_ROOT" /my_mod \
    --chdir /my_mod/src \
    --setenv PATH /usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin \
    --setenv VPC_NINJA_BUILD_MODE release \
    -- /bin/bash -c "
        set -euo pipefail
        if [[ $REGEN -eq 1 ]]; then
            ./devtools/bin/vpc /tf /linux64 /ninja /define:SOURCESDK +tier1 +mathlib +vgui_controls +raytrace +matsys_controls +client /mksln '$SLN'
        fi
        ninja -f '$SLN.ninja' -j\$(nproc)
    "

mkdir -p "$MOD_DIR/bin/linux64"
ln -f "$REPO_ROOT/game/mod_tf/bin/linux64/client.so" "$MOD_DIR/bin/linux64/client.so"
if [[ -f "$TF_ROOT/tf/bin/linux64/server.so" ]]; then
    ln -sf "$TF_ROOT/tf/bin/linux64/server.so" "$MOD_DIR/bin/linux64/server.so"
fi
if [[ -f "$TF_ROOT/tf/steam.inf" ]]; then
    cp -f "$TF_ROOT/tf/steam.inf" "$MOD_DIR/steam.inf"
fi

cat > "$MOD_DIR/gameinfo.txt" <<'EOF'
"GameInfo"
{
	game	"Team Fortress 2 (tf2bench-prof)"
	nomodels 1
	nohimodel 1
	nocrosshair 0
	hidden_maps
	{
		"test_speakers"		1
		"test_hardware"		1
	}
	nodegraph 0
	GameData	"tf.fgd"
	InstancePath "maps/instances/"
	advcrosshair 1
	supportsvr 0

	FileSystem
	{
		SteamAppId				440

		SearchPaths
		{
			game+mod+custom_mod	tf/custom/*

			game_lv				tf/tf2_lv.vpk
			game+mod			tf/tf2_textures.vpk
			game+mod			tf/tf2_sound_vo_english.vpk
			game+mod			tf/tf2_sound_misc.vpk
			game+mod+vgui		tf/tf2_misc.vpk
			game				|all_source_engine_paths|hl2/hl2_textures.vpk
			game				|all_source_engine_paths|hl2/hl2_sound_vo_english.vpk
			game				|all_source_engine_paths|hl2/hl2_sound_misc.vpk
			game+vgui			|all_source_engine_paths|hl2/hl2_misc.vpk
			platform+vgui		|all_source_engine_paths|platform/platform_misc.vpk

			mod+mod_write+game+game_write+default_write_path		|gameinfo_path|.
			game+mod			tf

			gamebin				|gameinfo_path|bin
			gamebin				tf/bin

			game				|all_source_engine_paths|hl2
			platform			|all_source_engine_paths|platform
			game+download		tf/download
		}
	}
}
EOF

echo "Built and staged instrumented client.so at: $MOD_DIR"
ls -lh "$MOD_DIR/bin/linux64/client.so"
