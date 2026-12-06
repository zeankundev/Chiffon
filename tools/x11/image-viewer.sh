#!/bin/sh
# Run in a terminal so users can select an image without a file manager.
while :; do
    printf 'Image path (empty to close): '
    IFS= read -r image || exit 0
    [ -n "$image" ] || exit 0
    feh -- "$image" || printf 'Could not open the image: %s\n' "$image" >&2
done
