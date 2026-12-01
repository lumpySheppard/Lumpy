package ui

import (
	"bufio"
	"context"
	"encoding/json"
	"fmt"
	"io"
	"math"
	"net/http"
	"net/url"
	"os"
	"os/exec"
	"path/filepath"
	"regexp"
	"strconv"
	"strings"
	"sync"
	"time"

	"github.com/lumpysheppard/lumpy/internal/job"
	"github.com/lumpysheppard/lumpy/internal/media"
)

// Convert: ffmpeg and yt-dlp behind one page. A source is a file on
// any drive or a link; a preset says what to make of it (an MP4 for
// sharing, ProRes for the edit, audio only, a GIF, a smaller JPEG);
// the result lands next to the source or in a folder of your choosing.
// Links are fetched with yt-dlp first, then handed to ffmpeg like any
// other file, so the same presets apply.

// A convertPreset is one output recipe.
type convertPreset struct {
	ID    string `json:"id"`
	Name  string `json:"name"`
	Group string `json:"group"` // Video, Audio, Image, Link
	Note  string `json:"note"`
	Ext   string `json:"ext"`
	Kind  string `json:"kind"` // video, audio, image, download
	// Suffix goes on the output's name so the original is never
	// overwritten and the recipe is plain from the name.
	Suffix string `json:"suffix"`
}

var convertPresets = []convertPreset{
	{"mp4", "MP4 · H.264", "Video", "Plays anywhere: review links, phones, the web", ".mp4", "video", "h264"},
	{"mp4-small", "MP4 · small", "Video", "H.264 at 1080p or less, tuned for size: for email and messages", ".mp4", "video", "small"},
	{"hevc", "MP4 · H.265 (HEVC)", "Video", "Half the size of H.264 at the same quality; needs a recent player", ".mp4", "video", "hevc"},
	{"prores-proxy", "ProRes 422 Proxy", "Video", "Light proxies for offline editing", ".mov", "video", "proxy"},
	{"prores-lt", "ProRes 422 LT", "Video", "Editing at a sensible size", ".mov", "video", "lt"},
	{"prores-422", "ProRes 422", "Video", "The edit's standard intermediate", ".mov", "video", "prores"},
	{"prores-hq", "ProRes 422 HQ", "Video", "Masters and grading", ".mov", "video", "hq"},
	{"remux", "Repackage as MP4", "Video", "Same picture and sound in an MP4 container, no re-encode, seconds", ".mp4", "video", "mp4"},
	{"gif", "GIF", "Video", "A looping GIF, 480 pixels tall at 12 frames a second unless set otherwise", ".gif", "video", "gif"},
	{"wav", "WAV · 24-bit", "Audio", "The sound alone, uncompressed, for the mix", ".wav", "audio", "audio"},
	{"mp3", "MP3", "Audio", "The sound alone, for sharing", ".mp3", "audio", "audio"},
	{"m4a", "AAC (M4A)", "Audio", "The sound alone, smaller than MP3 at the same quality", ".m4a", "audio", "audio"},
	{"jpeg", "JPEG", "Image", "A smaller JPEG; set a longest edge to shrink it too", ".jpg", "image", "small"},
	{"webp", "WebP", "Image", "Smaller than JPEG for the web", ".webp", "image", "web"},
	{"png", "PNG", "Image", "Lossless; a smaller edge is the only way to shrink it", ".png", "image", "png"},
	{"download", "Keep the download", "Link", "Fetch the link's best video and sound as an MP4 and leave it as it comes", ".mp4", "download", ""},
}

func presetByID(id string) *convertPreset {
	for i := range convertPresets {
		if convertPresets[i].ID == id {
			return &convertPresets[i]
		}
	}
	return nil
}

// convertOptions are the knobs under the presets.
type convertOptions struct {
	// MaxHeight caps a video's height (0 keeps it); MaxEdge caps an
	// image's longest edge.
	MaxHeight int `json:"maxHeight"`
	MaxEdge   int `json:"maxEdge"`
	// FPS resamples the frame rate (0 keeps it).
	FPS float64 `json:"fps"`
	// Start and End trim: seconds, or h:mm:ss(.ms), or a timecode.
	Start string `json:"start"`
	End   string `json:"end"`
	// Quality is 1 to 100 (0 is the preset's own choice).
	Quality int `json:"quality"`
	// Mute drops the sound.
	Mute bool `json:"mute"`
	// KeepDownload leaves the fetched file beside the converted one.
	KeepDownload bool `json:"keepDownload"`
}

type convertRequest struct {
	Sources []string       `json:"sources"`
	Preset  string         `json:"preset"`
	Dest    string         `json:"dest"`
	Options convertOptions `json:"options"`
}

// convertTools is what is installed, for the page's banner.
type convertTools struct {
	FFmpeg        string `json:"ffmpeg"`
	FFmpegVersion string `json:"ffmpegVersion"`
	YtDlp         string `json:"ytdlp"`
	YtDlpVersion  string `json:"ytdlpVersion"`
}

var (
	ytdlpOnce sync.Once
	ytdlpPath string
)

// ytDlp finds yt-dlp (or youtube-dl) where Homebrew or pip put it.
func ytDlp() string {
	ytdlpOnce.Do(func() {
		for _, name := range []string{"yt-dlp", "youtube-dl"} {
			if p, err := exec.LookPath(name); err == nil {
				ytdlpPath = p
				return
			}
		}
		home, _ := os.UserHomeDir()
		for _, p := range []string{"/opt/homebrew/bin/yt-dlp", "/usr/local/bin/yt-dlp", filepath.Join(home, ".local", "bin", "yt-dlp"), filepath.Join(home, "Library", "Python", "3.12", "bin", "yt-dlp")} {
			if _, err := os.Stat(p); err == nil {
				ytdlpPath = p
				return
			}
		}
	})
	return ytdlpPath
}

func toolVersion(ctx context.Context, bin string, args ...string) string {
	if bin == "" {
		return ""
	}
	ctx, cancel := context.WithTimeout(ctx, 5*time.Second)
	defer cancel()
	out, err := exec.CommandContext(ctx, bin, args...).Output()
	if err != nil {
		return ""
	}
	line := strings.TrimSpace(strings.SplitN(string(out), "\n", 2)[0])
	line = strings.TrimPrefix(line, "ffmpeg version ")
	if i := strings.Index(line, " "); i > 0 {
		line = line[:i]
	}
	return line
}

// convertToolsInfo is GET /api/convert/tools.
func (s *Server) convertToolsInfo(w http.ResponseWriter, r *http.Request) (any, error) {
	t := convertTools{FFmpeg: media.FFmpeg(), YtDlp: ytDlp()}
	t.FFmpegVersion = toolVersion(r.Context(), t.FFmpeg, "-version")
	t.YtDlpVersion = toolVersion(r.Context(), t.YtDlp, "--version")
	return t, nil
}

// convertPresetList is GET /api/convert/presets.
func (s *Server) convertPresetList(w http.ResponseWriter, r *http.Request) (any, error) {
	return convertPresets, nil
}

// linkInfo is what yt-dlp knows about a link before fetching it.
type linkInfo struct {
	Title     string  `json:"title"`
	Uploader  string  `json:"uploader,omitempty"`
	Duration  float64 `json:"duration,omitempty"`
	Width     int     `json:"width,omitempty"`
	Height    int     `json:"height,omitempty"`
	Thumbnail string  `json:"thumbnail,omitempty"`
	Site      string  `json:"site,omitempty"`
	Bytes     int64   `json:"bytes,omitempty"`
}

func isLink(s string) bool {
	u, err := url.Parse(strings.TrimSpace(s))
	return err == nil && (u.Scheme == "http" || u.Scheme == "https") && u.Host != ""
}

// convertProbe is POST /api/convert/probe {url}: the link's title,
// length and size, so the page can show what it is about to fetch.
func (s *Server) convertProbe(w http.ResponseWriter, r *http.Request) (any, error) {
	var body struct {
		URL string `json:"url"`
	}
	if err := json.NewDecoder(r.Body).Decode(&body); err != nil || !isLink(body.URL) {
		return nil, badRequest("that is not a web link")
	}
	yd := ytDlp()
	if yd == "" {
		return nil, badRequest("yt-dlp is not installed: in Terminal, brew install yt-dlp")
	}
	ctx, cancel := context.WithTimeout(r.Context(), 60*time.Second)
	defer cancel()
	cmd := exec.CommandContext(ctx, yd, "--dump-single-json", "--no-playlist", "--no-warnings", "--", strings.TrimSpace(body.URL))
	out, err := cmd.Output()
	if err != nil {
		msg := "yt-dlp couldn't read that link"
		if ee, ok := err.(*exec.ExitError); ok && len(ee.Stderr) > 0 {
			msg = lastLine(string(ee.Stderr))
		}
		return nil, badRequest("%s", msg)
	}
	var raw struct {
		Title        string  `json:"title"`
		Uploader     string  `json:"uploader"`
		Duration     float64 `json:"duration"`
		Width        int     `json:"width"`
		Height       int     `json:"height"`
		Thumbnail    string  `json:"thumbnail"`
		Extractor    string  `json:"extractor_key"`
		Filesize     int64   `json:"filesize"`
		FilesizeEst  int64   `json:"filesize_approx"`
		RequestedDLs []struct {
			Filesize    int64 `json:"filesize"`
			FilesizeEst int64 `json:"filesize_approx"`
		} `json:"requested_downloads"`
	}
	if err := json.Unmarshal(out, &raw); err != nil {
		return nil, badRequest("yt-dlp gave an answer Lumpy couldn't read")
	}
	info := linkInfo{Title: raw.Title, Uploader: raw.Uploader, Duration: raw.Duration, Width: raw.Width, Height: raw.Height, Thumbnail: raw.Thumbnail, Site: raw.Extractor}
	info.Bytes = raw.Filesize
	if info.Bytes == 0 {
		info.Bytes = raw.FilesizeEst
	}
	for _, d := range raw.RequestedDLs {
		if d.Filesize > 0 {
			info.Bytes += d.Filesize
		} else {
			info.Bytes += d.FilesizeEst
		}
	}
	return info, nil
}

func lastLine(s string) string {
	lines := strings.Split(strings.TrimSpace(s), "\n")
	l := strings.TrimSpace(lines[len(lines)-1])
	l = strings.TrimPrefix(l, "ERROR: ")
	if l == "" {
		l = "something went wrong"
	}
	return l
}

var imageExts = map[string]bool{".jpg": true, ".jpeg": true, ".png": true, ".webp": true, ".tif": true, ".tiff": true, ".heic": true, ".bmp": true, ".gif": true, ".dng": true}

// startConvert is POST /api/convert: one job that works through the
// sources in order, so a batch never runs more than one ffmpeg at a
// time on the Mac.
func (s *Server) startConvert(w http.ResponseWriter, r *http.Request) (any, error) {
	var req convertRequest
	if err := json.NewDecoder(r.Body).Decode(&req); err != nil {
		return nil, badRequest("bad request: %v", err)
	}
	p := presetByID(req.Preset)
	if p == nil {
		return nil, badRequest("pick a preset")
	}
	var sources []string
	for _, src := range req.Sources {
		src = strings.TrimSpace(src)
		if src == "" {
			continue
		}
		if isLink(src) {
			if ytDlp() == "" {
				return nil, badRequest("links need yt-dlp: in Terminal, brew install yt-dlp")
			}
			sources = append(sources, src)
			continue
		}
		if p.Kind == "download" {
			return nil, badRequest("“Keep the download” is for links; %s is a file", filepath.Base(src))
		}
		full := filepath.Clean(src)
		if !filepath.IsAbs(full) {
			return nil, badRequest("%s is not a full path", src)
		}
		fi, err := os.Stat(full)
		if err != nil || !fi.Mode().IsRegular() {
			return nil, badRequest("%s is not a file Lumpy can read", src)
		}
		sources = append(sources, full)
	}
	if len(sources) == 0 {
		return nil, badRequest("add a file or a link first")
	}
	if media.FFmpeg() == "" && p.Kind != "download" {
		return nil, badRequest("ffmpeg is not installed: in Terminal, brew install ffmpeg")
	}
	dest := strings.TrimSpace(req.Dest)
	if dest != "" {
		dest = filepath.Clean(dest)
		if fi, err := os.Stat(dest); err != nil || !fi.IsDir() {
			return nil, badRequest("%s is not a folder", dest)
		}
	}
	opts := req.Options
	if opts.Quality < 0 || opts.Quality > 100 {
		opts.Quality = 0
	}
	title := fmt.Sprintf("Convert %s to %s", sourcesLabel(sources), p.Name)
	if p.Kind == "download" {
		title = fmt.Sprintf("Download %s", sourcesLabel(sources))
	}
	j := s.jobs.Start("convert", title, "", "", func(ctx context.Context, rep *job.Report) error {
		var done, failed int
		for i, src := range sources {
			if ctx.Err() != nil {
				return ctx.Err()
			}
			nth := fmt.Sprintf("%d of %d", i+1, len(sources))
			out, err := s.convertOne(ctx, rep, nth, src, p, dest, opts)
			if err != nil {
				if ctx.Err() != nil {
					return ctx.Err()
				}
				failed++
				rep.Fail("%s: %v", shortSource(src), err)
				continue
			}
			done++
			rep.Info("OK   %s → %s", shortSource(src), out)
		}
		if done == 0 {
			if failed == 1 {
				return fmt.Errorf("nothing was made")
			}
			return fmt.Errorf("none of the %d converted", failed)
		}
		return nil
	})
	j.mu.Lock()
	j.Params = map[string]any{"sources": sources, "preset": p.ID, "dest": dest, "options": opts}
	j.mu.Unlock()
	return map[string]any{"job": j.ID}, nil
}

func sourcesLabel(sources []string) string {
	if len(sources) == 1 {
		return shortSource(sources[0])
	}
	return fmt.Sprintf("%d items", len(sources))
}

func shortSource(src string) string {
	if isLink(src) {
		u, _ := url.Parse(src)
		host := strings.TrimPrefix(u.Host, "www.")
		return host + u.Path
	}
	return filepath.Base(src)
}

// convertOne handles one source: fetch it when it is a link, then run
// the preset through ffmpeg unless the preset is the download itself.
func (s *Server) convertOne(ctx context.Context, rep *job.Report, nth, src string, p *convertPreset, dest string, opts convertOptions) (string, error) {
	in := src
	fetched := ""
	if isLink(src) {
		dir := dest
		if dir == "" {
			home, _ := os.UserHomeDir()
			dir = filepath.Join(home, "Downloads", "Lumpy")
		}
		if err := os.MkdirAll(dir, 0o755); err != nil {
			return "", err
		}
		rep.Info("Fetching %s…", src)
		file, err := fetchLink(ctx, rep, nth, src, dir)
		if err != nil {
			return "", err
		}
		rep.Info("Fetched %s", filepath.Base(file))
		if p.Kind == "download" {
			return file, nil
		}
		in = file
		fetched = file
	}
	out, err := s.transcode(ctx, rep, nth, in, p, dest, opts)
	if fetched != "" && !opts.KeepDownload {
		if err == nil {
			os.Remove(fetched)
		} else {
			rep.Info("The download is kept at %s", fetched)
		}
	}
	return out, err
}

var dlProgress = regexp.MustCompile(`^LUMPY (\S+) (\S+) (\S+)`)

// fetchLink runs yt-dlp into dir and returns the file it made, best
// video and sound merged into an MP4.
func fetchLink(ctx context.Context, rep *job.Report, nth, link, dir string) (string, error) {
	yd := ytDlp()
	if yd == "" {
		return "", fmt.Errorf("yt-dlp is not installed")
	}
	args := []string{"--no-playlist", "--newline", "--no-warnings", "--no-colors",
		"--progress-template", "download:LUMPY %(progress.downloaded_bytes)s %(progress.total_bytes)s %(progress.total_bytes_estimate)s",
		"-f", "bv*[ext=mp4]+ba[ext=m4a]/bv*+ba/b", "--merge-output-format", "mp4",
		"-o", filepath.Join(dir, "%(title).120s.%(ext)s"),
		"--no-simulate", "--print", "after_move:LUMPYFILE %(filepath)s",
		"--", link}
	cmd := exec.CommandContext(ctx, yd, args...)
	stdout, err := cmd.StdoutPipe()
	if err != nil {
		return "", err
	}
	stderr, err := cmd.StderrPipe()
	if err != nil {
		return "", err
	}
	if err := cmd.Start(); err != nil {
		return "", err
	}
	prog := rep.StartProgress("Fetching "+nth, 0)
	prog.SetCurrent(shortSource(link))
	var errLines []string
	var file string
	var wg sync.WaitGroup
	wg.Add(2)
	go func() {
		defer wg.Done()
		sc := bufio.NewScanner(stdout)
		sc.Buffer(make([]byte, 1<<20), 1<<20)
		for sc.Scan() {
			line := strings.TrimSpace(sc.Text())
			switch {
			case strings.HasPrefix(line, "LUMPYFILE "):
				file = strings.TrimPrefix(line, "LUMPYFILE ")
			case strings.HasPrefix(line, "[download] Destination: ") && file == "":
				// A fallback for yt-dlp builds without --print after_move.
				file = strings.TrimPrefix(line, "[download] Destination: ")
			case strings.HasPrefix(line, "[Merger] Merging formats into \""):
				file = strings.TrimSuffix(strings.TrimPrefix(line, "[Merger] Merging formats into \""), "\"")
			default:
				if m := dlProgress.FindStringSubmatch(line); m != nil {
					done, _ := strconv.ParseFloat(m[1], 64)
					total, _ := strconv.ParseFloat(m[2], 64)
					if total == 0 {
						total, _ = strconv.ParseFloat(m[3], 64)
					}
					if total > 0 {
						prog = resizeProgress(rep, prog, "Fetching "+nth, int64(total))
					}
					prog.Set(int64(done))
				} else if line != "" && !strings.HasPrefix(line, "[download]") {
					rep.Info("%s", line)
				}
			}
		}
	}()
	go func() {
		defer wg.Done()
		sc := bufio.NewScanner(stderr)
		for sc.Scan() {
			if l := strings.TrimSpace(sc.Text()); l != "" {
				errLines = append(errLines, l)
			}
		}
	}()
	wg.Wait()
	err = cmd.Wait()
	prog.Finish()
	if err != nil {
		if ctx.Err() != nil {
			return "", ctx.Err()
		}
		msg := "yt-dlp failed"
		if len(errLines) > 0 {
			msg = strings.TrimPrefix(errLines[len(errLines)-1], "ERROR: ")
		}
		return "", fmt.Errorf("%s", msg)
	}
	if file == "" {
		return "", fmt.Errorf("yt-dlp finished without saying what it saved")
	}
	if _, err := os.Stat(file); err != nil {
		return "", fmt.Errorf("yt-dlp said it saved %s, but it is not there", filepath.Base(file))
	}
	return file, nil
}

// resizeProgress starts a phase of the same name with the total
// learned late, keeping what was already counted.
func resizeProgress(rep *job.Report, old *job.Progress, label string, total int64) *job.Progress {
	st := rep.Now()
	if st != nil && st.Total == total {
		return old
	}
	old.Finish()
	p := rep.StartProgress(label, total)
	if st != nil {
		p.Set(st.Done)
		p.SetCurrent(st.Current)
		p.SetUnit(st.Unit)
	}
	return p
}

// transcode runs one ffmpeg for the preset and returns the output path.
func (s *Server) transcode(ctx context.Context, rep *job.Report, nth, in string, p *convertPreset, dest string, opts convertOptions) (string, error) {
	ff := media.FFmpeg()
	if ff == "" {
		return "", fmt.Errorf("ffmpeg is not installed")
	}
	ext := strings.ToLower(filepath.Ext(in))
	if p.Kind != "image" && imageExts[ext] {
		return "", fmt.Errorf("%s is a picture; pick an image preset", filepath.Base(in))
	}
	dir := dest
	if dir == "" {
		dir = filepath.Dir(in)
	}
	stem := strings.TrimSuffix(filepath.Base(in), filepath.Ext(in))
	name := stem
	if p.Suffix != "" {
		name += "_" + p.Suffix
	}
	out := uniquePath(filepath.Join(dir, name+p.Ext))
	if sameFile(out, in) {
		out = uniquePath(filepath.Join(dir, name+"_2"+p.Ext))
	}
	durMs := int64(0)
	if p.Kind != "image" {
		durMs = probeDurationMs(ctx, in)
	}
	args, err := ffmpegArgs(p, opts, in, out, durMs)
	if err != nil {
		return "", err
	}
	rep.Info("ffmpeg %s", strings.Join(quoteArgs(args), " "))
	cmd := exec.CommandContext(ctx, ff, args...)
	stdout, err := cmd.StdoutPipe()
	if err != nil {
		return "", err
	}
	var errBuf strings.Builder
	cmd.Stderr = &limitedWriter{w: &errBuf, limit: 64 << 10}
	if err := cmd.Start(); err != nil {
		return "", err
	}
	total := spanMs(opts, durMs)
	label := "Converting " + nth
	if p.Kind == "image" {
		label = "Shrinking " + nth
	}
	prog := rep.StartProgress(label, total)
	prog.SetUnit("ms")
	prog.SetCurrent(filepath.Base(in))
	sc := bufio.NewScanner(stdout)
	for sc.Scan() {
		line := sc.Text()
		if v, ok := strings.CutPrefix(line, "out_time_us="); ok {
			if us, err := strconv.ParseInt(strings.TrimSpace(v), 10, 64); err == nil && us >= 0 {
				prog.Set(min(us/1000, total))
			}
		} else if v, ok := strings.CutPrefix(line, "out_time_ms="); ok {
			// Older ffmpeg: this is microseconds too, despite the name.
			if us, err := strconv.ParseInt(strings.TrimSpace(v), 10, 64); err == nil && us >= 0 {
				prog.Set(min(us/1000, total))
			}
		}
	}
	err = cmd.Wait()
	prog.Finish()
	if err != nil {
		os.Remove(out)
		if ctx.Err() != nil {
			return "", ctx.Err()
		}
		return "", fmt.Errorf("ffmpeg: %s", lastLine(errBuf.String()))
	}
	if fi, err := os.Stat(out); err != nil || fi.Size() == 0 {
		os.Remove(out)
		return "", fmt.Errorf("ffmpeg made nothing")
	}
	return out, nil
}

type limitedWriter struct {
	w     io.Writer
	limit int
	n     int
}

func (l *limitedWriter) Write(b []byte) (int, error) {
	if l.n < l.limit {
		room := l.limit - l.n
		if len(b) > room {
			b = b[:room]
		}
		l.w.Write(b)
		l.n += len(b)
	}
	return len(b), nil
}

func sameFile(a, b string) bool {
	fa, err1 := os.Stat(a)
	fb, err2 := os.Stat(b)
	return err1 == nil && err2 == nil && os.SameFile(fa, fb)
}

// uniquePath is p, or p with _2, _3… before the extension while p is
// taken.
func uniquePath(p string) string {
	if _, err := os.Stat(p); err != nil {
		return p
	}
	ext := filepath.Ext(p)
	base := strings.TrimSuffix(p, ext)
	for n := 2; ; n++ {
		q := fmt.Sprintf("%s_%d%s", base, n, ext)
		if _, err := os.Stat(q); err != nil {
			return q
		}
	}
}

// probeDurationMs asks ffprobe how long a file plays; 0 when unknown.
func probeDurationMs(ctx context.Context, in string) int64 {
	fp := media.FFprobePath()
	if fp == "" {
		return 0
	}
	ctx, cancel := context.WithTimeout(ctx, 30*time.Second)
	defer cancel()
	out, err := exec.CommandContext(ctx, fp, "-v", "error", "-show_entries", "format=duration", "-of", "csv=p=0", in).Output()
	if err != nil {
		return 0
	}
	secs, err := strconv.ParseFloat(strings.TrimSpace(string(out)), 64)
	if err != nil || secs <= 0 {
		return 0
	}
	return int64(secs * 1000)
}

// parseTime reads seconds, m:ss, h:mm:ss(.ms) or hh:mm:ss:ff (25 fps).
func parseTime(s string) (float64, bool) {
	s = strings.TrimSpace(s)
	if s == "" {
		return 0, false
	}
	if v, err := strconv.ParseFloat(s, 64); err == nil && v >= 0 {
		return v, true
	}
	parts := strings.Split(s, ":")
	if len(parts) < 2 || len(parts) > 4 {
		return 0, false
	}
	var frames float64
	if len(parts) == 4 {
		f, err := strconv.ParseFloat(parts[3], 64)
		if err != nil {
			return 0, false
		}
		frames = f / 25
		parts = parts[:3]
	}
	var total float64
	for _, part := range parts {
		v, err := strconv.ParseFloat(part, 64)
		if err != nil || v < 0 {
			return 0, false
		}
		total = total*60 + v
	}
	return total + frames, true
}

// spanMs is how much media the output will hold after trimming.
func spanMs(opts convertOptions, durMs int64) int64 {
	start, _ := parseTime(opts.Start)
	end, hasEnd := parseTime(opts.End)
	if hasEnd && end > start {
		return int64((end - start) * 1000)
	}
	if durMs > 0 {
		left := durMs - int64(start*1000)
		if left > 0 {
			return left
		}
	}
	return durMs
}

func clampInt(v, lo, hi int) int {
	if v < lo {
		return lo
	}
	if v > hi {
		return hi
	}
	return v
}

// ffmpegArgs builds the ffmpeg command line for one preset.
func ffmpegArgs(p *convertPreset, o convertOptions, in, out string, durMs int64) ([]string, error) {
	q := o.Quality
	if q == 0 {
		q = 80
	}
	args := []string{"-v", "error", "-nostdin", "-y", "-progress", "pipe:1", "-nostats"}
	start, hasStart := parseTime(o.Start)
	end, hasEnd := parseTime(o.End)
	if o.Start != "" && !hasStart {
		return nil, fmt.Errorf("the start time %q is not a time", o.Start)
	}
	if o.End != "" && !hasEnd {
		return nil, fmt.Errorf("the end time %q is not a time", o.End)
	}
	if hasEnd && hasStart && end <= start {
		return nil, fmt.Errorf("the end time is before the start")
	}
	if p.Kind != "image" {
		if hasStart && start > 0 {
			args = append(args, "-ss", fmt.Sprintf("%.3f", start))
		}
	}
	args = append(args, "-i", in)
	if p.Kind != "image" && hasEnd {
		args = append(args, "-t", fmt.Sprintf("%.3f", end-start))
	}
	var vf []string
	if p.Kind == "video" && o.MaxHeight > 0 {
		vf = append(vf, fmt.Sprintf("scale=-2:'min(ih\\,%d)'", o.MaxHeight))
	}
	if p.Kind == "image" && o.MaxEdge > 0 {
		vf = append(vf, fmt.Sprintf("scale='min(iw\\,%d)':'min(ih\\,%d)':force_original_aspect_ratio=decrease", o.MaxEdge, o.MaxEdge))
	}
	switch p.ID {
	case "mp4", "mp4-small", "hevc":
		crf := clampInt(int(math.Round(30-float64(q)*0.16)), 12, 32)
		if p.ID == "mp4-small" {
			crf = clampInt(int(math.Round(34-float64(q)*0.16)), 16, 34)
			if o.MaxHeight == 0 || o.MaxHeight > 1080 {
				vf = append(vf, "scale=-2:'min(ih\\,1080)'")
			}
		}
		vf = append(vf, "format=yuv420p")
		if p.ID == "hevc" {
			crf = clampInt(int(math.Round(33-float64(q)*0.16)), 14, 36)
			args = append(args, "-c:v", "libx265", "-preset", "medium", "-crf", fmt.Sprint(crf), "-tag:v", "hvc1", "-x265-params", "log-level=error")
		} else {
			args = append(args, "-c:v", "libx264", "-preset", "medium", "-crf", fmt.Sprint(crf), "-profile:v", "high")
		}
		args = append(args, "-movflags", "+faststart")
		if o.Mute {
			args = append(args, "-an")
		} else {
			kb := clampInt(96+q*2, 96, 320)
			if p.ID == "mp4-small" {
				kb = 128
			}
			args = append(args, "-c:a", "aac", "-b:a", fmt.Sprintf("%dk", kb))
		}
	case "prores-proxy", "prores-lt", "prores-422", "prores-hq":
		profile := map[string]string{"prores-proxy": "0", "prores-lt": "1", "prores-422": "2", "prores-hq": "3"}[p.ID]
		vf = append(vf, "format=yuv422p10le")
		args = append(args, "-c:v", "prores_ks", "-profile:v", profile, "-vendor", "apl0", "-qscale:v", fmt.Sprint(clampInt(int(math.Round(16-float64(q)*0.12)), 2, 16)))
		if o.Mute {
			args = append(args, "-an")
		} else {
			args = append(args, "-c:a", "pcm_s24le")
		}
	case "remux":
		args = append(args, "-c", "copy", "-movflags", "+faststart")
		if o.Mute {
			args = append(args, "-an")
		}
		vf = nil
	case "gif":
		fps := o.FPS
		if fps <= 0 {
			fps = 12
		}
		h := o.MaxHeight
		if h <= 0 {
			h = 480
		}
		graph := fmt.Sprintf("fps=%g,scale=-1:'min(ih\\,%d)':flags=lanczos,split[a][b];[a]palettegen=stats_mode=diff[p];[b][p]paletteuse=dither=bayer:bayer_scale=5", fps, h)
		args = append(args, "-filter_complex", graph, "-loop", "0", "-an")
		vf = nil
	case "wav":
		args = append(args, "-vn", "-c:a", "pcm_s24le")
	case "mp3":
		args = append(args, "-vn", "-c:a", "libmp3lame", "-q:a", fmt.Sprint(clampInt((100-q)/12, 0, 7)))
	case "m4a":
		args = append(args, "-vn", "-c:a", "aac", "-b:a", fmt.Sprintf("%dk", clampInt(96+q*2, 96, 320)))
	case "jpeg":
		args = append(args, "-frames:v", "1", "-c:v", "mjpeg", "-q:v", fmt.Sprint(clampInt(int(math.Round(2+float64(100-q)*0.2)), 2, 22)), "-pix_fmt", "yuvj420p")
	case "webp":
		args = append(args, "-frames:v", "1", "-c:v", "libwebp", "-quality", fmt.Sprint(q), "-compression_level", "6")
	case "png":
		args = append(args, "-frames:v", "1", "-c:v", "png")
	default:
		return nil, fmt.Errorf("unknown preset %s", p.ID)
	}
	if p.Kind == "video" && p.ID != "gif" && p.ID != "remux" && o.FPS > 0 {
		args = append(args, "-r", fmt.Sprintf("%g", o.FPS))
	}
	if len(vf) > 0 {
		args = append(args, "-vf", strings.Join(vf, ","))
	}
	if p.Kind == "video" && p.ID != "remux" && p.ID != "gif" {
		args = append(args, "-map", "0:v:0", "-map", "0:a?")
	}
	args = append(args, "-f", map[string]string{".mp4": "mp4", ".mov": "mov", ".gif": "gif", ".wav": "wav", ".mp3": "mp3", ".m4a": "ipod", ".jpg": "image2", ".webp": "image2", ".png": "image2"}[p.Ext], out)
	return args, nil
}

// quoteArgs is the command the way a person would paste it.
func quoteArgs(args []string) []string {
	out := make([]string, len(args))
	for i, a := range args {
		if strings.ContainsAny(a, " '\"()[];,") {
			out[i] = "'" + strings.ReplaceAll(a, "'", `'\''`) + "'"
		} else {
			out[i] = a
		}
	}
	return out
}
