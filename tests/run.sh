#!/usr/bin/env bash
# Generates files with ffmpeg and checks the detected sampling rates, bit depths and bitrates.
# Usage: run.sh <path to the probe executable>
set -euo pipefail
probe=$(realpath "$1")
dir=$(mktemp -d)
trap 'rm -rf "$dir"' EXIT
cd "$dir"
total=0 failed=0

check() { # <expected "rate/depth"> <file>
    local got
    got=$("$probe" "$2" | cut -f1)
    total=$((total + 1))
    if [[ $got != "$1" ]]; then
        echo "FAIL $2: expected $1, got $got"
        failed=$((failed + 1))
    fi
}

make() { # <rate> <depth> <file> [ffmpeg options]
    local rate=$1 depth=$2 file=$3
    shift 3
    ffmpeg -v error -y -f lavfi -i "sine=duration=2:sample_rate=$rate" "$@" "$file" </dev/null
    check "$rate/$depth" "$file"
}

for r in 8000 11025 16000 22050 24000 32000 44100 48000; do make $r lossy "mp3_$r.mp3"; done
for r in 8000 22050 44100 48000 96000; do
    make $r lossy "aac_$r.aac"
    make $r lossy "m4a_$r.m4a"
    make $r lossy "vorbis_$r.ogg" -c:a libvorbis
done
for r in 22050 44100 48000 88200 96000 192000; do
    make $r 16 "flac_$r.flac" -sample_fmt s16
    make $r 24 "flac24_$r.flac" -sample_fmt s32
    make $r 16 "wav_$r.wav"
    make $r 24 "wav24_$r.wav" -c:a pcm_s24le
    make $r 16 "aiff_$r.aiff"
    make $r 24 "aiff24_$r.aiff" -c:a pcm_s24be
    make $r 16 "alac_$r.m4a" -c:a alac -sample_fmt s16p
    make $r 24 "alac24_$r.m4a" -c:a alac -sample_fmt s32p
    make $r 16 "flac_$r.mka" -c:a flac -sample_fmt s16
    make $r 24 "flac24_$r.mka" -c:a flac -sample_fmt s32
    make $r 16 "caf_$r.caf"
    make $r 24 "caf24_$r.caf" -c:a pcm_s24be
    make $r 16 "wavpack_$r.wv" -sample_fmt s16p
done
make 37800 16 wavpack_custom.wv -sample_fmt s16p
make 44100 "32 float" wavpack_float.wv -sample_fmt fltp
make 44100 8 wav8.wav -c:a pcm_u8
make 44100 32 wav32.wav -c:a pcm_s32le
make 44100 "32 float" wav_float.wav -c:a pcm_f32le
make 44100 "64 float" wav_double.wav -c:a pcm_f64le
make 44100 lossy wav_mulaw.wav -c:a pcm_mulaw
make 44100 lossy wav_mp3.wav -c:a libmp3lame
make 44100 "32 float" aifc_float.aifc -c:a pcm_f32be -f aiff
make 44100 16 aifc_little.aifc -c:a pcm_s16le -f aiff
make 44100 "32 float" caf_float.caf -c:a pcm_f32le
make 44100 24 caf_alac.caf -c:a alac -sample_fmt s32p
make 44100 24 pcm.mka -c:a pcm_s24le
make 44100 "32 float" pcm_float.mka -c:a pcm_f32le
make 44100 24 pcm_mp4.m4a -c:a pcm_s24le -f mp4
make 44100 "32 float" pcm_float_mp4.m4a -c:a pcm_f32le -f mp4
make 44100 24 pcm_mov.m4a -c:a pcm_s24le -f mov
make 96000 24 pcm_mov96.m4a -c:a pcm_s24le -f mov
make 96000 "32 float" pcm_mov_float.m4a -c:a pcm_f32le -f mov
make 44100 16 alac_mov.m4a -c:a alac -sample_fmt s16p -f mov
make 44100 lossy wma.wma
make 44100 lossy mp2.mp2
make 44100 lossy fast.m4a -movflags +faststart
make 44100 lossy fragmented.m4a -movflags +frag_keyframe+empty_moov
make 96000 16 rf64.wav -rf64 always
make 96000 24 oggflac.oga -c:a flac -sample_fmt s32
make 48000 lossy opus.opus -c:a libopus
make 48000 lossy opus.webm -c:a libopus
make 96000 24 flac_in_mp4.m4a -c:a flac -sample_fmt s32 -f mp4
make 44100 lossy quicktime.m4a -c:a aac -f mov

# Bitrate: compared with the packet sizes reported by ffprobe (3% tolerance for container overhead).
check_bitrate() { # <file with 20 seconds of audio>
    local expected got
    expected=$(ffprobe -v error -select_streams a:0 -show_entries packet=size -of csv=p=0 "$1" |
        awk -F, '{ bytes += $1 } END { printf "%.1f", bytes * 8 / 20 / 1000 }')
    got=$("$probe" "$1" | cut -f2)
    total=$((total + 1))
    if ! awk -v e="$expected" -v g="$got" 'BEGIN { d = e - g; if (d < 0) d = -d; exit !(e > 0 && d <= e * 0.03 + 0.6) }'; then
        echo "FAIL $1: expected about $expected kbps, got $got"
        failed=$((failed + 1))
    fi
}

bitrate() { # <file> [ffmpeg options]
    local file=$1
    shift
    # Noise that alternates between quiet and loud, so that VBR really varies.
    ffmpeg -v error -y -f lavfi -i "anoisesrc=d=20:r=44100:c=pink:a=0.5:seed=1,volume='0.01+0.9*mod(floor(t/3),2)':eval=frame" \
        -ac 2 "$@" "$file" </dev/null
    check_bitrate "$file"
}

for k in 128 320; do
    bitrate "br_$k.mp3" -b:a ${k}k
    bitrate "br_noheader_$k.mp3" -b:a ${k}k -write_xing 0
done
bitrate br_vbr.mp3 -q:a 2
bitrate br_vbr_noheader.mp3 -q:a 2 -write_xing 0
bitrate br_mpeg2.mp3 -ar 22050 -b:a 64k
bitrate br.mp2 -b:a 192k
bitrate br.aac -b:a 128k
bitrate br.m4a -b:a 256k
bitrate br_alac.m4a -c:a alac
bitrate br_pcm.m4a -c:a pcm_s24le -f mov
bitrate br.ogg -c:a libvorbis -q:a 6
bitrate br.opus -c:a libopus -b:a 128k
bitrate br_flac.oga -c:a flac
bitrate br.webm -c:a libopus -b:a 128k
bitrate br_flac.mka -c:a flac
bitrate br.flac
bitrate br.wav
bitrate br24.wav -c:a pcm_s24le
bitrate br.aiff
bitrate br_float.aifc -c:a pcm_f32be -f aiff
bitrate br.caf
bitrate br_alac.caf -c:a alac
bitrate br.wv
bitrate br.wma -b:a 128k

# Big ID3 tag (embedded cover), wrong extension, junk before the first frame.
ffmpeg -v error -f lavfi -i "color=red:s=16x16:d=1" -frames:v 1 cover.png </dev/null
head -c 900000 /dev/urandom >> cover.png
ffmpeg -v error -i mp3_44100.mp3 -i cover.png -map 0 -map 1 -c copy cover.mp3 </dev/null
check 44100/lossy cover.mp3
ffmpeg -v error -i br.flac -i cover.png -map 0 -map 1 -c copy -disposition:v attached_pic cover.flac </dev/null
check_bitrate cover.flac
cp flac_96000.flac renamed.mp3; check 96000/16 renamed.mp3
{ head -c 30000 /dev/zero; cat mp3_48000.mp3; } > junk.mp3; check 48000/lossy junk.mp3

# Formats ffmpeg cannot write: minimal hand-made headers.
{ printf 'MAC \x96\x0f\0\0\x34\0\0\0'; head -c 56 /dev/zero; printf '\x18\0\2\0\x44\xac\0\0'; } > new.ape
check 44100/24 new.ape
{ printf 'MAC \x6e\x0f\0\0\0\0\2\0\x80\xbb\0\0'; head -c 40 /dev/zero; } > old.ape
check 48000/16 old.ape
{ printf 'DSD '; head -c 24 /dev/zero; printf 'fmt '; head -c 24 /dev/zero; printf '\0\x11\x2b\0'; } > dsd64.dsf
check 2822400/1 dsd64.dsf

# Not audio.
: > empty.mp3; check '?' empty.mp3
yes 'just some text' | head -n 5000 > text.mp3 || true; check '?' text.mp3
head -c 20 wav_44100.wav > truncated.wav; check '?' truncated.wav

echo "$((total - failed))/$total passed"
[[ $failed == 0 ]]
