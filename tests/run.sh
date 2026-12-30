#!/usr/bin/env bash
# Generates files with ffmpeg and checks the detected sampling rates.
# Usage: run.sh <path to the probe executable>
set -euo pipefail
probe=$(realpath "$1")
dir=$(mktemp -d)
trap 'rm -rf "$dir"' EXIT
cd "$dir"
total=0 failed=0

check() { # <expected> <file>
    local got
    got=$("$probe" "$2" | cut -f1)
    total=$((total + 1))
    if [[ $got != "$1" ]]; then
        echo "FAIL $2: expected $1, got $got"
        failed=$((failed + 1))
    fi
}

make() { # <rate> <file> [ffmpeg options]
    local rate=$1 file=$2
    shift 2
    ffmpeg -v error -y -f lavfi -i "sine=duration=2:sample_rate=$rate" "$@" "$file" </dev/null
    check "$rate" "$file"
}

for r in 8000 11025 16000 22050 24000 32000 44100 48000; do make $r "mp3_$r.mp3"; done
for r in 8000 22050 44100 48000 96000; do
    make $r "aac_$r.aac"
    make $r "m4a_$r.m4a"
    make $r "vorbis_$r.ogg" -c:a libvorbis
done
for r in 22050 44100 48000 88200 96000 192000; do
    make $r "flac_$r.flac"
    make $r "wav_$r.wav"
    make $r "aiff_$r.aiff"
    make $r "alac_$r.m4a" -c:a alac
    make $r "flac_$r.mka" -c:a flac
    make $r "caf_$r.caf"
    make $r "wavpack_$r.wv"
done
make 37800 wavpack_custom.wv
make 44100 wma.wma
make 44100 mp2.mp2
make 44100 fast.m4a -movflags +faststart
make 44100 fragmented.m4a -movflags +frag_keyframe+empty_moov
make 96000 rf64.wav -rf64 always
make 96000 oggflac.oga -c:a flac
make 48000 opus.opus -c:a libopus
make 48000 opus.webm -c:a libopus
make 96000 flac_in_mp4.m4a -c:a flac -f mp4
make 44100 quicktime.m4a -f mov

# Big ID3 tag (embedded cover), wrong extension, junk before the first frame.
ffmpeg -v error -f lavfi -i "color=red:s=16x16:d=1" -frames:v 1 cover.png </dev/null
head -c 900000 /dev/urandom >> cover.png
ffmpeg -v error -i mp3_44100.mp3 -i cover.png -map 0 -map 1 -c copy cover.mp3 </dev/null
check 44100 cover.mp3
cp flac_96000.flac renamed.mp3; check 96000 renamed.mp3
{ head -c 30000 /dev/zero; cat mp3_48000.mp3; } > junk.mp3; check 48000 junk.mp3

# Formats ffmpeg cannot write: minimal hand-made headers.
{ printf 'MAC \x96\x0f\0\0\x34\0\0\0'; head -c 40 /dev/zero; head -c 20 /dev/zero; printf '\x44\xac\0\0'; } > new.ape
check 44100 new.ape
{ printf 'MAC \x6e\x0f\0\0\0\0\2\0\x80\xbb\0\0'; head -c 40 /dev/zero; } > old.ape
check 48000 old.ape
{ printf 'DSD '; head -c 24 /dev/zero; printf 'fmt '; head -c 24 /dev/zero; printf '\0\x11\x2b\0'; } > dsd64.dsf
check 2822400 dsd64.dsf

# Not audio.
: > empty.mp3; check '?' empty.mp3
yes 'just some text' | head -n 5000 > text.mp3 || true; check '?' text.mp3
head -c 20 wav_44100.wav > truncated.wav; check '?' truncated.wav

echo "$((total - failed))/$total passed"
[[ $failed == 0 ]]
