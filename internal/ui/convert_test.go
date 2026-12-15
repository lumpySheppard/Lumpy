package ui

import (
	"context"
	"encoding/json"
	"fmt"
	"io"
	"math"
	"net/http"
	"net/http/httptest"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"sync"
	"testing"
	"time"

	"github.com/lumpysheppard/lumpy/internal/job"
	"github.com/lumpysheppard/lumpy/internal/media"
)

func makeClip(t *testing.T, path string, size string) {
	t.Helper()
	ff := media.FFmpeg()
	if ff == "" {
		t.Skip("ffmpeg not installed")
	}
	os.MkdirAll(filepath.Dir(path), 0o755)
	if out, err := exec.Command(ff, "-v", "error", "-y", "-f", "lavfi", "-i", "testsrc2=size="+size+":rate=25", "-f", "lavfi", "-i", "sine=frequency=440:sample_rate=48000", "-t", "1", "-pix_fmt", "yuv420p", "-c:a", "aac", "-shortest", path).CombinedOutput(); err != nil {
		t.Fatalf("ffmpeg: %v %s", err, out)
	}
}

func waitJob(t *testing.T, s *Server, ts *httptest.Server, id int) map[string]any {
	t.Helper()
	for i := 0; i < 600; i++ {
		var jobs []map[string]any
		call(t, s, ts, "GET", "/api/jobs", "", &jobs)
		for _, j := range jobs {
			if int(j["id"].(float64)) == id && j["state"] != "running" && j["state"] != "queued" {
				return j
			}
		}
		time.Sleep(100 * time.Millisecond)
	}
	t.Fatal("job did not finish")
	return nil
}

// Files on a drive, a preset each: an MP4, ProRes, the sound, a GIF,
// a smaller JPEG; trimmed where asked; named so nothing is overwritten.
func TestConvertFiles(t *testing.T) {
	s, ts, vols := setup(t)
	root := filepath.Join(vols, "RAID", "Film")
	clip := filepath.Join(root, "clip.mov")
	makeClip(t, clip, "320x180")
	still := filepath.Join(root, "frame.png")
	if out, err := exec.Command(media.FFmpeg(), "-v", "error", "-y", "-f", "lavfi", "-i", "testsrc2=size=800x600", "-frames:v", "1", still).CombinedOutput(); err != nil {
		t.Fatalf("ffmpeg: %v %s", err, out)
	}
	out := t.TempDir()
	run := func(sources []string, preset, dest string, opts convertOptions) map[string]any {
		body, _ := json.Marshal(convertRequest{Sources: sources, Preset: preset, Dest: dest, Options: opts})
		var r struct{ Job int }
		if code := call(t, s, ts, "POST", "/api/convert", string(body), &r); code != 200 {
			t.Fatalf("%s: %d", preset, code)
		}
		return waitJob(t, s, ts, r.Job)
	}
	for _, c := range []struct {
		preset string
		opts   convertOptions
		want   string
	}{
		{"mp4", convertOptions{MaxHeight: 90, Bitrate: 1}, "clip_h264.mp4"},
		{"prores-lt", convertOptions{Mute: true}, "clip_lt.mov"},
		{"wav", convertOptions{}, "clip_audio.wav"},
		{"gif", convertOptions{FPS: 5, MaxHeight: 60}, "clip_gif.gif"},
		{"remux", convertOptions{Start: "0.2", End: "0.6"}, "clip_mp4.mp4"},
	} {
		j := run([]string{clip}, c.preset, out, c.opts)
		if j["state"] != "ok" {
			t.Fatalf("%s: %+v", c.preset, j)
		}
		fi, err := os.Stat(filepath.Join(out, c.want))
		if err != nil || fi.Size() == 0 {
			t.Fatalf("%s: %s missing (%v)", c.preset, c.want, err)
		}
	}
	// Two clips of one source, each with its own in and out, come out as
	// two files named after their ranges, and only as long as their span.
	{
		body, _ := json.Marshal(convertRequest{Items: []convertItem{{Src: clip, Start: "0.1", End: "0.4", Tag: "00.00.00.02-00.00.00.10"}, {Src: clip, Start: "0.5", End: "0.9", Tag: "00.00.00.12-00.00.00.22"}}, Preset: "remux", Dest: out})
		var r struct{ Job int }
		if code := call(t, s, ts, "POST", "/api/convert", string(body), &r); code != 200 {
			t.Fatalf("clips: %d", code)
		}
		if j := waitJob(t, s, ts, r.Job); j["state"] != "ok" || !strings.Contains(fmt.Sprint(j["title"]), "2 clips") {
			t.Fatalf("clips: %+v", j)
		}
		for _, name := range []string{"clip_00.00.00.02-00.00.00.10_mp4.mp4", "clip_00.00.00.12-00.00.00.22_mp4.mp4"} {
			ms := probeDurationMs(context.Background(), filepath.Join(out, name))
			if ms < 200 || ms > 500 {
				t.Fatalf("%s: %d ms", name, ms)
			}
		}
	}
	// Colour tags ride through untouched: a source tagged 709 primaries
	// and matrix with the transfer left unspecified (Resolve's gamma 2.4)
	// comes out tagged the same, so QuickTime shows it the same.
	tagged := filepath.Join(root, "tagged.mov")
	if out2, err := exec.Command(media.FFmpeg(), "-v", "error", "-y", "-f", "lavfi", "-i", "testsrc2=size=320x180:rate=25", "-t", "1", "-pix_fmt", "yuv420p", "-c:v", "libx264", "-color_primaries", "bt709", "-colorspace", "bt709", "-color_trc", "unknown", "-color_range", "tv", "-movflags", "+write_colr", tagged).CombinedOutput(); err != nil {
		t.Fatalf("ffmpeg: %v %s", err, out2)
	}
	if j := run([]string{tagged}, "instagram", out, convertOptions{Bitrate: 2, Colour: "copy"}); j["state"] != "ok" {
		t.Fatalf("instagram: %+v", j)
	}
	tags := func(file string) string {
		b, _ := exec.Command(media.FFprobePath(), "-v", "error", "-select_streams", "v:0", "-show_entries", "stream=color_primaries,color_transfer,color_space,color_range", "-of", "csv=p=0", file).Output()
		return strings.TrimSpace(string(b))
	}
	if got, want := tags(filepath.Join(out, "tagged_ig.mp4")), tags(tagged); got != want || !strings.Contains(got, "bt709") {
		t.Fatalf("colour tags: got %q, source %q", got, want)
	}
	// A portrait source keeps its shape: the cap is on the shorter side,
	// so "up to 90" leaves 90×160 and Instagram's own fit leaves it alone;
	// a landscape source stays landscape for Instagram too.
	portrait := filepath.Join(root, "portrait.mov")
	makeClip(t, portrait, "180x320")
	if j := run([]string{portrait}, "mp4", out, convertOptions{MaxHeight: 90, Bitrate: 1}); j["state"] != "ok" {
		t.Fatalf("portrait: %+v", j)
	}
	dims := func(file string) string {
		b, _ := exec.Command(media.FFprobePath(), "-v", "error", "-select_streams", "v:0", "-show_entries", "stream=width,height", "-of", "csv=p=0", file).Output()
		return strings.TrimSpace(string(b))
	}
	if got := dims(filepath.Join(out, "portrait_h264.mp4")); got != "90,160" {
		t.Fatalf("portrait cap: %q", got)
	}
	if j := run([]string{portrait}, "instagram", out, convertOptions{Bitrate: 1}); j["state"] != "ok" {
		t.Fatalf("portrait instagram: %+v", j)
	}
	if got := dims(filepath.Join(out, "portrait_ig.mp4")); got != "180,320" {
		t.Fatalf("portrait instagram: %q", got)
	}
	if got := dims(filepath.Join(out, "tagged_ig.mp4")); got != "320,180" {
		t.Fatalf("landscape instagram: %q", got)
	}
	// Automatic colour on a 1-2-1 source (a gamma 2.4 master) bakes
	// Rec.709-A: mid grey goes darker by 2.4/1.961 and the file is
	// tagged 1-1-1; a source already tagged 1-1-1 is left alone.
	grey := func(file string) float64 {
		b, err := exec.Command(media.FFmpeg(), "-v", "error", "-i", file, "-frames:v", "1", "-vf", "scale=8:8", "-f", "rawvideo", "-pix_fmt", "gray", "-").Output()
		if err != nil || len(b) == 0 {
			t.Fatalf("grey of %s: %v", file, err)
		}
		sum := 0
		for _, v := range b {
			sum += int(v)
		}
		return float64(sum) / float64(len(b))
	}
	for _, c := range []struct {
		trc, name, wantTags string
		darker              bool
	}{{"unknown", "grey121.mov", "tv,bt709,bt709,bt709", true}, {"bt709", "grey111.mov", "tv,bt709,bt709,bt709", false}} {
		src := filepath.Join(root, c.name)
		if out2, err := exec.Command(media.FFmpeg(), "-v", "error", "-y", "-f", "lavfi", "-i", "color=c=0x808080:size=64x64:rate=25", "-t", "1", "-pix_fmt", "yuv420p", "-c:v", "libx264", "-qp", "0", "-color_primaries", "bt709", "-colorspace", "bt709", "-color_trc", c.trc, "-color_range", "tv", "-movflags", "+write_colr", src).CombinedOutput(); err != nil {
			t.Fatalf("ffmpeg: %v %s", err, out2)
		}
		if j := run([]string{src}, "mp4", out, convertOptions{Bitrate: 4}); j["state"] != "ok" {
			t.Fatalf("%s: %+v", c.name, j)
		}
		made := filepath.Join(out, strings.TrimSuffix(c.name, ".mov")+"_h264.mp4")
		if got := tags(made); got != c.wantTags {
			t.Fatalf("%s tags: %q", c.name, got)
		}
		before, after := grey(src), grey(made)
		if c.darker && (after > before-10 || after < before-22) {
			t.Fatalf("%s: grey %.1f → %.1f, want about 16 darker", c.name, before, after)
		}
		if !c.darker && math.Abs(after-before) > 3 {
			t.Fatalf("%s: grey %.1f → %.1f, want unchanged", c.name, before, after)
		}
	}
	// The probe the page uses for its size estimate.
	var info sourceInfo
	if code := call(t, s, ts, "POST", "/api/convert/probe-file", `{"path":"`+clip+`"}`, &info); code != 200 || info.DurationMs < 900 || info.Width != 320 || !info.HasAudio || info.FPS != 25 {
		t.Fatalf("probe-file: %d %+v", code, info)
	}
	// Height capped at 90: the MP4 is 160x90.
	probe, _ := exec.Command(media.FFprobePath(), "-v", "error", "-show_entries", "stream=width,height", "-of", "csv=p=0", filepath.Join(out, "clip_h264.mp4")).Output()
	if strings.TrimSpace(string(probe)) != "160,90" {
		t.Fatalf("mp4 size: %q", probe)
	}
	// The trimmed remux is 0.4 s long.
	if ms := probeDurationMs(context.Background(), filepath.Join(out, "clip_mp4.mp4")); ms < 300 || ms > 500 {
		t.Fatalf("trim: %d ms", ms)
	}
	// A picture through the image preset, shrunk to a longest edge, next
	// to the source when no folder is chosen; a second run never overwrites.
	for _, want := range []string{"frame_small.jpg", "frame_small_2.jpg"} {
		j := run([]string{still}, "jpeg", "", convertOptions{MaxEdge: 400, Quality: 85})
		if j["state"] != "ok" {
			t.Fatalf("jpeg: %+v", j)
		}
		if _, err := os.Stat(filepath.Join(root, want)); err != nil {
			t.Fatal(err)
		}
	}
	probe, _ = exec.Command(media.FFprobePath(), "-v", "error", "-show_entries", "stream=width,height", "-of", "csv=p=0", filepath.Join(root, "frame_small.jpg")).Output()
	if strings.TrimSpace(string(probe)) != "400,300" {
		t.Fatalf("jpeg size: %q", probe)
	}
	// A picture through a video preset is refused in the job, plainly.
	j := run([]string{still}, "mp4", out, convertOptions{})
	if j["state"] != "error" || !strings.Contains(j["error"].(string), "nothing was made") || !strings.Contains(strings.Join(anyStrings(j["lines"]), "\n"), "pick an image preset") {
		t.Fatalf("picture as video: %+v", j)
	}
	// Bad input is refused before a job starts.
	for _, body := range []string{`{"sources":[],"preset":"mp4"}`, `{"sources":["` + clip + `"],"preset":"nope"}`, `{"sources":["relative.mov"],"preset":"mp4"}`, `{"sources":["` + clip + `"],"preset":"download"}`} {
		if code := call(t, s, ts, "POST", "/api/convert", body, nil); code != 400 {
			t.Fatalf("%s: %d", body, code)
		}
	}
	_ = job.Bytes
}

// A link: fetched with yt-dlp (a stand-in here that writes a clip and
// reports progress the way yt-dlp does), then converted, the download
// removed unless asked to keep it; or kept as it comes.
func TestConvertLink(t *testing.T) {
	if media.FFmpeg() == "" {
		t.Skip("ffmpeg not installed")
	}
	s, ts, vols := setup(t)
	src := filepath.Join(vols, "src.mp4")
	makeClip(t, src, "160x90")
	// The two halves yt-dlp leaves when it has no ffmpeg to merge with.
	video, audio := filepath.Join(vols, "v.mp4"), filepath.Join(vols, "a.m4a")
	exec.Command(media.FFmpeg(), "-v", "error", "-y", "-i", src, "-an", "-c", "copy", video).Run()
	exec.Command(media.FFmpeg(), "-v", "error", "-y", "-i", src, "-vn", "-c", "copy", audio).Run()
	bin := t.TempDir()
	fake := filepath.Join(bin, "yt-dlp")
	script := "#!/bin/sh\n" +
		"if [ \"$1\" = \"--version\" ]; then echo 2026.01.01; exit 0; fi\n" +
		"if [ \"$1\" = \"--dump-single-json\" ]; then echo '{\"title\":\"A test clip\",\"duration\":1,\"height\":90,\"extractor_key\":\"Test\",\"filesize_approx\":12345}'; exit 0; fi\n" +
		"out=''; dir=''; url=''; while [ $# -gt 0 ]; do if [ \"$1\" = \"-o\" ]; then out=\"$2\"; fi; if [ \"$1\" = \"-P\" ]; then dir=\"$2\"; fi; url=\"$1\"; shift; done\n" +
		"f=\"$dir/$(printf '%s' \"$out\" | sed 's/%(title).120s/A test clip/; s/%(ext)s/mp4/')\"\n" +
		"echo 'LUMPY 1000 12345 0'\n" +
		"case \"$url\" in *halves*) cp '" + video + "' \"${f%.mp4}.f399.mp4\"; cp '" + audio + "' \"${f%.mp4}.f140.m4a\";; *) cp '" + src + "' \"$f\";; esac\n" +
		"echo 'LUMPY 12345 12345 0'; echo \"LUMPYFILE $f\"\n"
	os.WriteFile(fake, []byte(script), 0o755)
	t.Setenv("PATH", bin+string(os.PathListSeparator)+os.Getenv("PATH"))
	ytdlpOnce = sync.Once{}
	ytdlpPath = ""
	var tools convertTools
	call(t, s, ts, "GET", "/api/convert/tools", "", &tools)
	if tools.YtDlp != fake || tools.YtDlpVersion != "2026.01.01" {
		t.Fatalf("tools: %+v", tools)
	}
	var info linkInfo
	if code := call(t, s, ts, "POST", "/api/convert/probe", `{"url":"https://example.com/watch?v=1"}`, &info); code != 200 || info.Title != "A test clip" || info.Bytes != 12345 {
		t.Fatalf("probe: %d %+v", code, info)
	}
	if code := call(t, s, ts, "POST", "/api/convert/probe", `{"url":"not a link"}`, nil); code != 400 {
		t.Fatalf("bad link: %d", code)
	}
	out := t.TempDir()
	run := func(preset string, opts convertOptions) map[string]any {
		body, _ := json.Marshal(convertRequest{Sources: []string{"https://example.com/watch?v=1"}, Preset: preset, Dest: out, Options: opts})
		var r struct{ Job int }
		if code := call(t, s, ts, "POST", "/api/convert", string(body), &r); code != 200 {
			t.Fatalf("convert: %d", code)
		}
		return waitJob(t, s, ts, r.Job)
	}
	if j := run("mp3", convertOptions{}); j["state"] != "ok" {
		t.Fatalf("link to mp3: %+v", j)
	}
	if _, err := os.Stat(filepath.Join(out, "A test clip_audio.mp3")); err != nil {
		t.Fatal(err)
	}
	if _, err := os.Stat(filepath.Join(out, "A test clip.mp4")); err == nil {
		t.Fatal("the download should have been removed")
	}
	if j := run("mp4", convertOptions{KeepDownload: true}); j["state"] != "ok" {
		t.Fatalf("link to mp4: %+v", j)
	}
	for _, name := range []string{"A test clip.mp4", "A test clip_h264.mp4"} {
		if _, err := os.Stat(filepath.Join(out, name)); err != nil {
			t.Fatal(err)
		}
	}
	if j := run("download", convertOptions{}); j["state"] != "ok" {
		t.Fatalf("download: %+v", j)
	}
	// Picture and sound left as two files: joined here, the halves removed.
	out2 := t.TempDir()
	body, _ := json.Marshal(convertRequest{Sources: []string{"https://example.com/halves?v=2"}, Preset: "download", Dest: out2})
	var r struct{ Job int }
	if code := call(t, s, ts, "POST", "/api/convert", string(body), &r); code != 200 {
		t.Fatalf("halves: %d", code)
	}
	if j := waitJob(t, s, ts, r.Job); j["state"] != "ok" {
		t.Fatalf("halves: %+v", j)
	}
	joined := filepath.Join(out2, "A test clip.mp4")
	if _, err := os.Stat(joined); err != nil {
		t.Fatalf("joined file missing: %v", err)
	}
	for _, half := range []string{"A test clip.f399.mp4", "A test clip.f140.m4a"} {
		if _, err := os.Stat(filepath.Join(out2, half)); err == nil {
			t.Fatalf("%s should have been removed after joining", half)
		}
	}
	probe, _ := exec.Command(media.FFprobePath(), "-v", "error", "-show_entries", "stream=codec_type", "-of", "csv=p=0", joined).Output()
	if !strings.Contains(string(probe), "video") || !strings.Contains(string(probe), "audio") {
		t.Fatalf("joined streams: %q", probe)
	}
	_ = io.Discard
	_ = http.StatusOK
}

func anyStrings(v any) []string {
	var out []string
	if list, ok := v.([]any); ok {
		for _, x := range list {
			out = append(out, fmt.Sprint(x))
		}
	}
	return out
}
