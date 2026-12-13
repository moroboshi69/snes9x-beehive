#!/bin/sh
# Every global symbol Beehive adds to the core starts with beehive_, so a
# statically linked build can't collide with the frontend's own copies of
# the decoders. A new name means: regenerate beehive_prefix.h
# (tools/make_prefix_h.sh) or prefix the function by hand.
#
#   sh check_symbols.sh <repository root>      (NM=... to pick nm)
root=${1:-..}
NM=${NM:-nm}
bad=$($NM -g "$root"/beehive*.o "$root"/json_min.o 2>/dev/null |
	awk 'NF >= 3 && $2 ~ /^[TDBRSC]$/ { print $3 }' |
	sed 's/^_\(_*[A-Za-z]\)/\1/' | grep -v '^beehive_' | grep -v '^\.' | sort -u)
count=$($NM -g "$root"/beehive*.o "$root"/json_min.o 2>/dev/null | awk 'NF >= 3 && $2 ~ /^[TDBRSC]$/' | wc -l)
if [ "$count" -eq 0 ]; then
	echo "FAIL  no Beehive objects found under $root (build the core first)"
	exit 1
fi
if [ -n "$bad" ]; then
	echo "FAIL  global symbols without the beehive_ prefix:"
	echo "$bad" | sed 's/^/        /'
	exit 1
fi
echo "ok    all $count Beehive global symbols carry the beehive_ prefix"
