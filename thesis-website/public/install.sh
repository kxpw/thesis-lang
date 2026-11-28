#!/bin/sh
# Define the whole installer before executing it so a truncated pipe cannot install.
thesis_install() (
    set -eu
    fail() { printf '%s\n' "thesis installer: $*" >&2; exit 1; }

    os=$(uname -s)
    cpu=$(uname -m)
    case "$os:$cpu" in
        Linux:x86_64) target=linux-x64 ;;
        Linux:aarch64|Linux:arm64) target=linux-arm64 ;;
        Darwin:arm64) target=macos-arm64 ;;
        *) fail "unsupported platform: $os $cpu" ;;
    esac

    bin_dir="$HOME/.local/bin"
    mkdir -p "$bin_dir"
    tmp=$(mktemp -d "$bin_dir/.thesis-install.XXXXXX")
    trap 'rm -rf "$tmp"' EXIT
    trap 'exit 1' HUP INT TERM
    asset="thesis-$target"
    base=https://github.com/kxpw/thesis-lang/releases/latest/download
    download() {
        curl --proto '=https' --proto-redir '=https' --tlsv1.2 -fsSL \
            --retry 2 --connect-timeout 15 -o "$tmp/$1" "$base/$1" ||
            fail "could not download $1; check https://github.com/kxpw/thesis-lang/releases for your platform"
    }
    download "$asset.sha256"
    download "$asset"
    expected=$(tr -d '\r\n' < "$tmp/$asset.sha256")
    if command -v sha256sum >/dev/null 2>&1; then
        actual=$(sha256sum < "$tmp/$asset")
    elif command -v shasum >/dev/null 2>&1; then
        actual=$(shasum -a 256 < "$tmp/$asset")
    else
        fail 'sha256sum or shasum is required'
    fi
    [ "${#expected}" -eq 64 ] && [ "$expected" = "${actual%% *}" ] || fail 'SHA-256 mismatch; nothing installed'
    [ ! -d "$bin_dir/thesis" ] || fail "$bin_dir/thesis is a directory"
    chmod 755 "$tmp/$asset"
    mv -f "$tmp/$asset" "$bin_dir/thesis"
    printf '%s\n' "Installed $bin_dir/thesis"
    case ":$PATH:" in
        *":$bin_dir:"*) ;;
        *) printf '%s\n' 'Add to your PATH to run thesis by name:' '  export PATH="$HOME/.local/bin:$PATH"' ;;
    esac
)
thesis_install
