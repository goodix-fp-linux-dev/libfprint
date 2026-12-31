#!/bin/sh
# goodix55a2-psk-tool postinstall: wire pam_fprintd into the display
# managers only.  Idempotent and non-destructive.
#
# Design notes (verified on Fedora 45, Plasma 6.8.4):
#  * system-auth is authselect-managed (symlink to /etc/authselect/).
#    It is handled by authselect itself, not by editing the file:
#    `authselect enable-feature with-fingerprint -a` re-renders the
#    profile with `auth sufficient pam_fprintd.so` included.  A
#    direct edit would be overwritten by the next authselect apply.
#  * sddm and plasmalogin are plain package files in /etc/pam.d and
#    /usr/lib/pam.d (no authselect involvement).  They get the
#    include of the goodix55a2-psk-tool drop-in, inserted before
#    the first `auth substack password-auth` line, so fingerprint
#    auth runs before the password stack.
#  * If the feature is missing from authselect we enable it here
#    (only when authselect is present and a profile is selected);
#    this script never edits /etc/authselect/* directly.
set -eu

INCLUDE_LINE='auth        include       goodix55a2-psk-tool'
DROPIN=/etc/pam.d/goodix55a2-psk-tool

# 1. system-auth via authselect (no-op if already enabled/absent).
if command -v authselect >/dev/null 2>&1 \
        && authselect current >/dev/null 2>&1; then
    if ! authselect is-feature-enabled with-fingerprint >/dev/null 2>&1; then
        authselect enable-feature with-fingerprint -a || true
    fi
fi

# 2. Display managers: insert the include, guarded by a marker check.
#    Only files that exist are touched; missing DMs are skipped.
insert_include() {
    file=$1
    [ -f "$file" ] || return 0
    if grep -q 'goodix55a2-psk-tool' "$file"; then
        return 0  # already present: never duplicate, never rewrite
    fi
    # Backup once, before any change (preserves rollback state).
    if [ ! -e "$file.goodix55a2.bak" ]; then
        cp -a "$file" "$file.goodix55a2.bak"
    fi
    tmp=$(mktemp "${file}.goodix55a2.XXXXXX")
    awk -v inc="$INCLUDE_LINE" '
        !done && /^auth[[:space:]]+substack[[:space:]]+password-auth/ {
            print inc; done = 1
        }
        { print }
        END { if (!done) print inc }
    ' "$file" > "$tmp"
    chmod --reference="$file" "$tmp" 2>/dev/null || chmod 0644 "$tmp"
    mv "$tmp" "$file"
}

insert_include /etc/pam.d/sddm
insert_include /usr/lib/pam.d/plasmalogin

# The drop-in itself (/etc/pam.d/goodix55a2-psk-tool) is shipped as a
# package file in the contents: section, so nfpm/rpm installs it
# before this script runs.  Nothing more to do here.

exit 0
