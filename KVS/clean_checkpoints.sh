#!/bin/bash

# Delete all snapshot / WAL files for every worker directory under KVS/data.

# Use relative path from script location 
SCRIPT_DIR="$(dirname "$(readlink -f "$0")")"
BASE_DIR="${SCRIPT_DIR}/data"

echo "Deleting checkpoint and WAL files in $BASE_DIR ..."

for worker_dir in "$BASE_DIR"/worker*; do
  if [[ -d "$worker_dir" ]]; then
    echo "  -> Cleaning $(basename "$worker_dir")"
    rm -f "$worker_dir"/checkpoint.snapshot "$worker_dir"/checkpoint.snapshot.bak
    rm -f "$worker_dir"/wal.log
  fi
done

echo "Checkpoint and WAL files deleted."