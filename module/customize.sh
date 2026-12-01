if [ "$ARCH" != "arm64" ]; then
    abort "Hyper Apple Glass requires an arm64 build of HyperOS."
fi

set_perm "$MODPATH/system-packages" 0 0 0755 || abort "Could not set system-packages permissions."
set_perm "$MODPATH/clarity-shm" 0 0 0755 || abort "Could not set clarity-shm permissions."

# Preserve the active settings and their system package snapshot.
for config_file in scope.conf system-packages.list clarity.conf; do
    previous_config_file="/data/adb/modules/hyperappleglass/$config_file"
    if [ ! -e "$MODPATH/$config_file" ] &&
        [ ! -L "$previous_config_file" ] && [ -f "$previous_config_file" ]; then
        cp -p "$previous_config_file" "$MODPATH/$config_file" || abort "Could not preserve $config_file."
    fi
done

if [ "${BOOTMODE:-false}" = true ]; then
    if ! sh "$MODPATH/service.sh" --once && ! sh "$MODPATH/service.sh" --bootstrap; then
        ui_print "! Could not refresh the system package list. It will be retried on boot."
    fi
fi
