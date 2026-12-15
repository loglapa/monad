#!/usr/bin/env bash
set -euo pipefail
printf 'sample\tvariant\tns_per_transfer_and_add\n'
for ((i = 1; i <= 22; ++i)); do
    order=(baseline alternate)
    if (( i % 2 == 0 )); then order=(alternate baseline); fi
    for variant in "${order[@]}"; do
        result=$(timeout 60 "/work/check_move-$variant" --benchmark)
        printf '%s\t%s\t%s\n' "$i" "$variant" "$result"
    done
done
