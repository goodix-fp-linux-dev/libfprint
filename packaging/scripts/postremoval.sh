#!/bin/sh
# goodix55a2-psk-tool postremoval: undo exactly what postinstall did.
#  * Remove ONLY the package-installed drop-in /etc/pam.d/goodix55a2-psk-tool.
#  * Remove the include line we inserted (and the .bak we created),
#    only from files that still contain it.  User edits made after
#    install are left alone apart from our own include line.
#  * Do NOT touch authselect: disabling with-fingerprint would also
#    drop fingerprint auth for users who enabled it independently.
set -eu

rm -f /etc/pam.d/goodix55a2-psk-tool

remove_include() {
    file=$1
    [ -f "$file" ] || return 0
    if grep -q 'goodix55a2-psk-tool' "$file"; then
        sed -i '/^[[:space:]]*auth[[:space:]]\+include[[:space:]]\+goodix55a2-psk-tool$/d' "$file"
    fi
    rm -f "$file.goodix55a2.bak"
}

remove_include /etc/pam.d/sddm
remove_include /usr/lib/pam.d/plasmalogin

exit 0
