#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-3-Clause
# Test an isolated backend archive. Only --hardware may enumerate USB.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
backend=${PROBEX_BACKEND_DIR:-"$here/../../../probex-backend"}
revision=17f3f408618e075914caeb246ae6bd86f52cb7e8
if (( $# > 1 )); then echo "Expected at most one mode" >&2; exit 2; fi
case "${1:---offline}" in
    --offline)
        args=(--skip ob_xip_hardware)
        if [[ -z ${PROBEX_OB_RAW_480:-} ]]; then
            args+=(--skip replay_backend_frames)
        else
            PROBEX_OB_RAW_480=$(realpath -e "$PROBEX_OB_RAW_480")
        fi
        ;;
    --hardware) args=(--ignored --exact ob_xip_hardware) ;;
    *) echo "Usage: $0 [--offline|--hardware]" >&2; exit 2 ;;
esac
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
git -C "$backend" archive "$revision" Cargo.toml Cargo.lock rust-toolchain.toml crates flashloader | tar -x -C "$work"
cp "$here/../tests/ob_xip.rs" "$work/crates/probex-transport-native/tests/"
cd "$work"
cargo test --locked --offline -p probex-transport-native --test ob_xip -- --nocapture "${args[@]}"
