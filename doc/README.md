# Demo Media

`source.flv` is a one-minute trailer cut from Big Buck Bunny, (c) copyright
2008, Blender Foundation, [www.bigbuckbunny.org](https://www.bigbuckbunny.org),
licensed under [CC BY 3.0](https://creativecommons.org/licenses/by/3.0/).
It is not an official trailer: shots of the film are joined, scaled and
transcoded, with titles added and the end-credits theme laid
under the second half.

At the top left, it shows:

- **Time:** the time of the frame, such as `00:00:30.400`.
- **Barcode:** the same time, for a program to read from a decoded frame.
- **Bitrate:** three graphs of the bitrate of the second up to the frame, each beside its target, with its value: Video from 400 to 1200 kbps, Audio from 32 to 96 kbps, and Stream, the video and audio together, from 464 to 1264 kbps.

The barcode is a 204x24 strip at x=12, y=54. After 3 black pixels, 22 bars
9 pixels wide follow, white for 1 and black for 0: the guard `101`, the time
in ms in 16 bits with the most significant first, up to 65535, and the guard
`101`. This reads it from every frame of a file and checks frame n is at
n*40 ms:

```bash
ffmpeg -v error -i source.flv -fps_mode passthrough -vf "crop=204:2:12:66,format=gray" -f rawvideo - | od -An -v -tu1 |
    awk '{for (i = 1; i <= NF; i++) p[k++] = $i}
    END {
        for (f = 0; f < k / 408; f++) {
            for (c = 0; c < 22; c++) b[c] = p[f * 408 + 3 + c * 9 + 4] > 128
            v = 0; for (c = 3; c < 19; c++) v = v * 2 + b[c]
            if (b[0] && !b[1] && b[2] && b[19] && !b[20] && b[21] && v == f * 40) good++
            else printf "frame %d reads %d ms\n", f, v
        }
        printf "%d frames read right\n", good
    }'
```

The titles are set in [Anton](https://fonts.google.com/specimen/Anton), (c)
2020 The Anton Project Authors, and the time and bitrate in
[IBM Plex Mono](https://fonts.google.com/specimen/IBM+Plex+Mono), (c) 2017 IBM
Corp., both licensed under the
[SIL Open Font License 1.1](https://openfontlicense.org).

It is made for streaming tests and WebRTC or RTSP players:

- **Video:** H.264 Main with no B-frames, only I and P frames; 854x480 at 25 fps; CBR 800 kbps with a 128 kbit buffer, so each second is within about 11% of 800 kbps; a keyframe every 2s.
- **Audio:** AAC LC, 44.1 kHz stereo, CBR 64 kbps.
- **Length:** 62s, about 6.7 MB.

It was made from `big_buck_bunny_720p_h264.mov` of
[download.blender.org/peach/bigbuckbunny_movies](https://download.blender.org/peach/bigbuckbunny_movies/),
and `Anton-Regular.ttf` and `IBMPlexMono-Medium.ttf` of
[google/fonts](https://github.com/google/fonts/tree/main/ofl), by this script,
as `bash make.sh big_buck_bunny_720p_h264.mov Anton-Regular.ttf IBMPlexMono-Medium.ttf source.flv`.
Each shot is cut on the film's 24 fps frame grid, with a 30ms audio fade at
both ends, so the joins do not click. x264 is not exactly repeatable, so each
run makes a slightly different file:

```bash
set -euo pipefail
in="$1"; font="$2"; mono="$3"; out="$4"

# Shots of the film: start|end|sound|title|title start|title end|title size.
# Sound "own" plays the shot's sound; "bed" plays the credits theme with the
# shot's sound under it.
shots='47.71|52.71|own|ONE GENTLE GIANT|0.8|4.6|66
76.00|79.96|own||||
117.96|120.88|own|THREE LITTLE BULLIES|0.3|2.8|66
163.29|168.00|own||||
199.83|205.92|own||||
235.00|239.00|bed|THEY PICKED THE WRONG BUNNY|0.4|3.9|66
257.00|258.67|bed||||
261.17|262.83|bed||||
264.50|266.17|bed||||
281.38|283.38|bed||||
292.21|294.21|bed||||
295.54|297.12|bed||||
329.00|332.50|bed||||
334.33|336.88|bed||||
429.29|430.79|bed||||
440.58|442.17|bed||||
443.21|445.21|bed||||
452.00|456.00|bed||||
473.00|477.00|bed|BIG BUCK BUNNY|0.5|4.0|108
480.17|485.29|bed|BIG BUCK BUNNY (C) 2008 BLENDER FOUNDATION - BIGBUCKBUNNY.ORG - CC BY 3.0|2.2|5.12|20'
bed_start=489.0

grid() { awk -v x="$1" 'BEGIN {printf "%.6f", int(x * 24 + 0.5) / 24}'; }
graph=""; vs=""; own=""; sfx=""; n=0; n_own=0; n_bed=0; t_bed=0
while IFS='|' read -r s e sound title ts te size; do
    a=$(grid "$s"); b=$(grid "$e"); d=$(awk -v a="$a" -v b="$b" 'BEGIN {printf "%.6f", b - a}')
    text=""
    if [[ -n "$title" ]]; then
        alpha="if(lt(t,$ts+0.3),(t-$ts)/0.3,if(lt(t,$te-0.3),1,($te-t)/0.3))"
        y="(h-text_h)/2"; [[ "$size" -lt 30 ]] && y="h-text_h-15"
        text=",drawtext=fontfile=$font:text='$title':fontsize=$size:fontcolor=white:shadowcolor=black@0.7:shadowx=3:shadowy=3:x=(w-text_w)/2:y=$y:enable='between(t,$ts,$te)':alpha='$alpha'"
    fi
    graph="$graph[0:v]trim=start=$a:end=$b,setpts=PTS-STARTPTS,scale=854:480,setsar=1$text[v$n];"
    fo=$(awk -v d="$d" 'BEGIN {printf "%.6f", d - 0.03}')
    clip="[0:a]atrim=start=$a:end=$b,asetpts=PTS-STARTPTS,afade=t=in:d=0.03,afade=t=out:st=$fo:d=0.03"
    if [[ "$sound" == own ]]; then
        graph="$graph$clip[o$n_own];"; own="$own[o$n_own]"; n_own=$((n_own + 1))
    else
        graph="$graph$clip,volume=0.35[s$n_bed];"; sfx="$sfx[s$n_bed]"; n_bed=$((n_bed + 1))
        t_bed=$(awk -v t="$t_bed" -v d="$d" 'BEGIN {printf "%.6f", t + d}')
    fi
    vs="$vs[v$n]"; n=$((n + 1))
done <<< "$shots"

be=$(awk -v s="$bed_start" -v d="$t_bed" 'BEGIN {printf "%.6f", s + d}')
bo=$(awk -v d="$t_bed" 'BEGIN {printf "%.6f", d - 3}')
graph="$graph${vs}concat=n=$n:v=1:a=0,fps=25[cut];"
graph="$graph${own}concat=n=$n_own:v=0:a=1,volume=12dB[own];"
graph="$graph${sfx}concat=n=$n_bed:v=0:a=1[sfx];"
graph="$graph[0:a]atrim=start=$bed_start:end=$be,asetpts=PTS-STARTPTS,afade=t=in:d=0.02,afade=t=out:st=$bo:d=3[bed];"
graph="$graph[bed][sfx]amix=inputs=2:normalize=0[mix];"
graph="$graph[own][mix]concat=n=2:v=0:a=1,aresample=async=1:first_pts=0,alimiter=limit=0.89:level=false[a]"

# The overlay at the top left: the time of the frame; under it, its barcode;
# under that, the bitrate of the second up to the frame of the video, the audio
# and the stream of both, each beside its target, with its value.
overlay="[cut]drawbox=x=12:y=12:w=204:h=36:color=black@0.6:t=fill,drawtext=fontfile=$mono:text='%{pts\\:hms}':fontsize=24:fontcolor=white:x=12+(204-text_w)/2:y=18[clock];"
# The barcode: the time in ms, 16 bits, most significant first, a white 9x24
# bar for 1 and black for 0, between 101 guards, with 3 black pixels on each
# side.
code="if(lt(X,3)+gte(X,201),0,255*if(lt(ld(0),3),not(eq(ld(0),1)),if(gte(ld(0),19),not(eq(ld(0),20)),mod(floor(ld(1)/pow(2,18-ld(0))),2))))"
overlay="${overlay}color=c=black:s=204x24:r=25:d=70,format=gray,geq=lum='st(0,floor((X-3)/9));st(1,round(T*1000));$code',format=yuv420p[code];"
overlay="$overlay[clock][code]overlay=x=12:y=54:eof_action=pass[g0];"
# Each graph reads one 1x1 frame per video frame: Y is the bitrate and U the
# target, in the steps of measure. Its range is min to max of those steps.
graphs='1|v|80|240|84
2|a|64|192|134
3|t|93|253|184'
i=0
while IFS='|' read -r input name min max y; do
    overlay="$overlay[$input:v]signalstats,drawgraph=m1=lavfi.signalstats.YAVG:m2=lavfi.signalstats.UAVG:min=$min:max=$max:size=204x44:slide=scroll:bg=black@0.6:fg1=0xff60ff60:fg2=0x80ffffff,format=rgba,"
    overlay="${overlay}sendcmd=f=$out.$name.txt,drawtext@$name=fontfile=$mono:text=0:fontsize=15:fontcolor=white:x=w-text_w-4:y=3[rate_$name];"
    overlay="$overlay[g$i][rate_$name]overlay=x=12:y=$y:eof_action=pass[g$((i + 1))];"
    i=$((i + 1))
done <<< "$graphs"
overlay="$overlay[g$i]null[v];"

encode() {
    ffmpeg -v error -y -i "$in" "$@" -map '[v]' -map '[a]' -map_metadata -1 \
      -c:v libx264 -preset slow -profile:v main -pix_fmt yuv420p -bf 0 \
      -b:v 800k -minrate 800k -maxrate 800k -bufsize 128k \
      -x264-params nal-hrd=cbr:force-cfr=1:keyint=50:min-keyint=50:scenecut=0 \
      -c:a aac -b:a 64k -ar 44100 -ac 2 \
      -metadata title="Big Buck Bunny, a one-minute trailer cut" \
      -metadata copyright="(c) copyright 2008, Blender Foundation / www.bigbuckbunny.org" \
      -metadata comment="A one-minute trailer cut of Big Buck Bunny, CC BY 3.0, Blender Foundation, www.bigbuckbunny.org" \
      -f flv "$out"
}

# The bitrate of the second up to each video frame of the encoded file, in
# <out>.rate.csv as the frame, its time, and the video, audio and stream in kbps.
# For each graph, one 1x1 frame per video frame, with Y the bitrate and U the
# target: the video and stream in 5 kbps steps, the audio in 0.5 kbps steps;
# and its labels.
measure() {
    ffprobe -v error -show_entries packet=codec_type,pts_time,size -of csv=p=0 "$out" |
        sort -t, -k2,2g | awk -F, '{type[n] = $1; t[n] = $2; s[n] = $3 * 8; n++}
        END {
            j = 0; v = 0; a = 0; f = 0
            for (i = 0; i < n; i++) {
                if (type[i] == "video") v += s[i]; else a += s[i]
                if (type[i] != "video") continue
                while (t[j] <= t[i] - 1) { if (type[j] == "video") v -= s[j]; else a -= s[j]; j++ }
                printf "%d,%.3f,%.1f,%.1f,%.1f\n", f, f / 25, v / 1000, a / 1000, (v + a) / 1000; f++
            }
        }' > "$out.rate.csv"
    frames() {
        printf "$(awk -F, -v c="$1" -v k="$2" -v u="$3" '{y = int($c * k + 0.5); if (y > 255) y = 255; printf "\\%03o\\%03o\\%03o", y, u, 128}' "$out.rate.csv")" > "$out.$4.yuv"
        awk -F, -v c="$1" -v p="$5" '{printf "%.3f drawtext@%s reinit text=%s\\ %d\\ kbps;\n", $2, n, p, $c + 0.5}' n="$4" "$out.rate.csv" > "$out.$4.txt"
    }
    frames 3 0.2 160 v Video
    frames 4 2 128 a Audio
    frames 5 0.2 173 t Stream
}

# The overlay changes the bitrate it shows a little, so the graphs of each
# encode draw the next, and the third shows the second's bitrate.
inputs=()
for name in v a t; do inputs+=(-f rawvideo -pix_fmt yuv444p -s 1x1 -r 25 -i "$out.$name.yuv"); done
encode -filter_complex "$graph;[cut]null[v]"
measure
for pass in 2 3; do
    cp "$out.rate.csv" "$out.shown.csv"
    encode "${inputs[@]}" -filter_complex "$graph;$overlay"
    measure
done
paste -d, "$out.shown.csv" "$out.rate.csv" |
    awk -F, '{for (c = 3; c <= 5; c++) {d = $c - $(c + 5); if (d < 0) d = -d; t[c] += d; if (d > m[c]) m[c] = d} n++}
    END {printf "graphs off by video %.1f, audio %.1f, stream %.1f kbps on average; at most %.1f, %.1f, %.1f\n", t[3] / n, t[4] / n, t[5] / n, m[3], m[4], m[5]}'
rm -f "$out.rate.csv" "$out.shown.csv" "$out.v.yuv" "$out.a.yuv" "$out.t.yuv" "$out.v.txt" "$out.a.txt" "$out.t.txt"
```
