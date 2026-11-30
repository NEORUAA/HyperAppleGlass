#!/system/bin/sh

case "$0" in
    */*) module_dir=${0%/*} ;;
    *) module_dir=. ;;
esac
destination="$module_dir/system-packages.list"

has_snapshot() {
    [ ! -L "$destination" ] && [ -f "$destination" ] && [ -s "$destination" ]
}

if [ "${1:-}" = "--bootstrap" ] && has_snapshot; then
    exit 0
fi

umask 077
temp=$(mktemp "$module_dir/.system-packages.XXXXXX") || exit 1
trap 'rm -f "$temp"' 0

publish() {
    test -s "$temp" && mv -fT "$temp" "$destination"
}

refresh() {
    # Binder writes command output into a pipe rather than the private module file.
    packages=$(cmd package list packages -s -u 2>/dev/null) &&
        printf '%s\n' "$packages" | sed -n 's/^package://p' > "$temp" &&
        publish
}

case "${1:-}" in
    --bootstrap)
        # Before Zygote, PackageManager is unavailable. Use its persisted flags.
        if "$module_dir/system-packages" /data/system/packages-backup.xml \
            /data/system/packages.xml /data/system/packages.xml.reservecopy \
            /data/system/packages.xml.fallback > "$temp"; then
            if has_snapshot; then
                exit 0
            fi
            if publish; then
                /system/bin/log -t HyperAppleGlass 'Seeded the system package list from PackageManager settings.'
                exit 0
            fi
        fi
        printf '%s\n' 'HyperAppleGlass: Could not seed the early system package list.' >&2
        exit 1
        ;;
    --once)
        refresh
        exit $?
        ;;
esac

# Refresh the early snapshot once PackageManager is ready.
for delay in 0 1 1 2 2 4 4 8 8; do
    sleep "$delay"
    if refresh; then
        exit 0
    fi
done

printf '%s\n' 'HyperAppleGlass: Could not refresh the system package list.' >&2
exit 1
