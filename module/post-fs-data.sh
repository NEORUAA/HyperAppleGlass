#!/system/bin/sh

module_dir=${0%/*}
[ "$module_dir" != "$0" ] || module_dir=.
"$module_dir/clarity-shm" --sync "$module_dir" || true
sh "$module_dir/service.sh" --bootstrap
