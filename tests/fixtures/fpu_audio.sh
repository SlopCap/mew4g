#!/bin/sh
set -eu
bin=$1
fixture=$2
ffmpeg=$3
work=$4
run=$(dirname "$0")/run.sh
mkdir -p "$work"
"$ffmpeg" -hide_banner -loglevel error \
    -f lavfi -i 'color=c=red:s=16x16:r=5:d=1' \
    -f lavfi -i 'sine=frequency=440:sample_rate=44100:duration=1' \
    -af 'volume=6' -c:v wmv2 -c:a wmav2 -b:a 128k -y "$work/tone.wmv"
cd "$work"
sh "$run" "$bin" "$fixture"
echo 'fpu audio ok'
