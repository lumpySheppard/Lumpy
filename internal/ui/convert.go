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
	"sort"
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
	{"instagram", "Instagram", "Social", "H.264 High at 1080p: landscape stays landscape (1920×1080, 1440×1080), a vertical source gives 1080×1920 for reels and stories; AAC 192k 48 kHz; colour tags copied from the source so nothing shifts", ".mp4", "video", "ig"},
	{"youtube", "YouTube", "Social", "H.264 High at up to 4K, the bitrates YouTube asks for, AAC 320k 48 kHz, colour tags copied from the source", ".mp4", "video", "yt"},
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

// bitratePresets are driven by a bitrate in megabits a second rather
// than a quality number; defaultBitrate is each one's starting point.
var bitratePresets = map[string]bool{"instagram": true, "youtube": true, "mp4": true, "mp4-small": true, "hevc": true}

func defaultBitrate(id string, height int) float64 {
	switch id {
	case "instagram":
		return 12
	case "youtube":
		if height > 1440 {
			return 45
		}
		if height > 1080 {
			return 24
		}
		return 16
	case "mp4-small":
		return 5
	case "hevc":
		return 10
	}
	return 16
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
	// MaxHeight caps a video's shorter side (0 keeps it): a 4K
	// landscape clip becomes 1920×1080, a 4K portrait one 1080×1920.
	// MaxEdge caps an image's longest edge.
	MaxHeight int `json:"maxHeight"`
	MaxEdge   int `json:"maxEdge"`
	// FPS resamples the frame rate (0 keeps it).
	FPS float64 `json:"fps"`
	// Start and End trim: seconds, or h:mm:ss(.ms), or a timecode.
	Start string `json:"start"`
	End   string `json:"end"`
	// Tag goes into the output's name, before the preset's suffix: a
	// clip's in and out, so clips from one source have their own names.
	Tag string `json:"tag,omitempty"`
	// Bitrate is the video bitrate in Mb/s for the H.264 and H.265
	// presets (0 is the preset's own); Quality is 1 to 100 for the
	// rest (0 is the preset's own).
	Bitrate float64 `json:"bitrate"`
	Quality int     `json:"quality"`
	// Smooth turns off the grain-keeping encoder tuning: a little
	// smaller, but film grain turns to mush.
	Smooth bool `json:"smooth"`
	// Colour is how the output's colour is handled: "" (automatic),
	// "709a" (bake Rec.709-A: gamma 2.4 to 1.961, tagged 1-1-1, so Apple
	// screens and Instagram show it as the master looked), "copy" (the
	// source's tags, pixels untouched), "tag111" (tag 1-1-1, pixels
	// untouched).
	Colour string `json:"colour"`
	// Mute drops the sound.
	Mute bool `json:"mute"`
	// KeepDownload leaves the fetched file beside the converted one.
	KeepDownload bool `json:"keepDownload"`
}

type convertRequest struct {
	Sources []string       `json:"sources"`
	Items   []convertItem  `json:"items"` // sources with their own trim: clips cut in the player
	Preset  string         `json:"preset"`
	Dest    string         `json:"dest"`
	Options convertOptions `json:"options"`
}

// A convertItem is one source in the queue. A clip cut in the player
// carries its own in and out, which win over the form's trim, and a
// tag that goes into the output's name so three clips from one master
// don't collide.
type convertItem struct {
	Src   string `json:"src"`
	Start string `json:"start,omitempty"`
	End   string `json:"end,omitempty"`
	Tag   string `json:"tag,omitempty"`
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
	var items []convertItem
	for _, src := range req.Sources {
		items = append(items, convertItem{Src: src})
	}
	items = append(items, req.Items...)
	var sources []string
	var kept []convertItem
	for _, it := range items {
		src := strings.TrimSpace(it.Src)
		if src == "" {
			continue
		}
		if isLink(src) {
			if ytDlp() == "" {
				return nil, badRequest("links need yt-dlp: in Terminal, brew install yt-dlp")
			}
			it.Src = src
			sources = append(sources, src)
			kept = append(kept, it)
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
		if it.Start != "" {
			if _, ok := parseTime(it.Start); !ok {
				return nil, badRequest("%s: the in point %q is not a time", filepath.Base(src), it.Start)
			}
		}
		if it.End != "" {
			if _, ok := parseTime(it.End); !ok {
				return nil, badRequest("%s: the out point %q is not a time", filepath.Base(src), it.End)
			}
		}
		it.Src = full
		it.Tag = safeTag(it.Tag)
		sources = append(sources, full)
		kept = append(kept, it)
	}
	items = kept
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
	if clips := countClips(items); clips > 0 {
		title = fmt.Sprintf("Convert %d clip%s of %s to %s", clips, plural(clips), sourcesLabel(sources), p.Name)
	}
	if p.Kind == "download" {
		title = fmt.Sprintf("Download %s", sourcesLabel(sources))
	}
	j := s.jobs.Start("convert", title, "", "", func(ctx context.Context, rep *job.Report) error {
		var done, failed int
		for i, it := range items {
			if ctx.Err() != nil {
				return ctx.Err()
			}
			src := it.Src
			nth := fmt.Sprintf("%d of %d", i+1, len(items))
			// A clip's own in and out replace the form's trim.
			o := opts
			if it.Start != "" || it.End != "" {
				o.Start, o.End = it.Start, it.End
			}
			o.Tag = it.Tag
			out, err := s.convertOne(ctx, rep, nth, src, p, dest, o)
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
	j.Params = map[string]any{"sources": sources, "items": items, "preset": p.ID, "dest": dest, "options": opts}
	j.mu.Unlock()
	return map[string]any{"job": j.ID}, nil
}

func countClips(items []convertItem) int {
	n := 0
	for _, it := range items {
		if it.Start != "" || it.End != "" {
			n++
		}
	}
	return n
}

// safeTag keeps a clip's tag fit for a file name.
func safeTag(t string) string {
	t = strings.TrimSpace(t)
	var b strings.Builder
	for _, r := range t {
		switch {
		case r >= 'a' && r <= 'z', r >= 'A' && r <= 'Z', r >= '0' && r <= '9', r == '-', r == '_', r == '.':
			b.WriteRune(r)
		case r == ' ' || r == ':' || r == '/':
			b.WriteRune('-')
		}
	}
	out := b.String()
	if len(out) > 40 {
		out = out[:40]
	}
	return out
}

func sourcesLabel(sources []string) string {
	seen := map[string]bool{}
	var distinct []string
	for _, s := range sources {
		if !seen[s] {
			seen[s] = true
			distinct = append(distinct, s)
		}
	}
	sources = distinct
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
			dir = filepath.Join(home, "Downloads", "LAM")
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
// video and sound merged into an MP4. yt-dlp is asked to print the
// final path; if that is missing or wrong, the newest media file the
// run left in dir is taken instead, and the log says which.
func fetchLink(ctx context.Context, rep *job.Report, nth, link, dir string) (string, error) {
	yd := ytDlp()
	if yd == "" {
		return "", fmt.Errorf("yt-dlp is not installed")
	}
	before := mediaFilesIn(dir)
	args := []string{"--no-playlist", "--newline", "--no-colors", "--no-mtime"}
	// yt-dlp merges picture and sound with ffmpeg, which it looks for on
	// PATH; an app's PATH has no Homebrew in it, so it is told where
	// ffmpeg is, else it leaves the two halves unmerged without a word.
	if ff := media.FFmpeg(); ff != "" {
		args = append(args, "--ffmpeg-location", filepath.Dir(ff))
	}
	args = append(args,
		"--progress-template", "download:LUMPY %(progress.downloaded_bytes)s %(progress.total_bytes)s %(progress.total_bytes_estimate)s",
		"-f", "bv*[ext=mp4]+ba[ext=m4a]/bv*+ba/b", "--merge-output-format", "mp4",
		"-P", dir, "-o", "%(title).120s.%(ext)s",
		"--no-simulate", "--no-quiet", "--print", "after_move:LUMPYFILE %(filepath)s",
		"--", link)
	rep.Info("yt-dlp %s", strings.Join(quoteArgs(args), " "))
	cmd := exec.CommandContext(ctx, yd, args...)
	cmd.Dir = dir
	if ff := media.FFmpeg(); ff != "" {
		cmd.Env = append(os.Environ(), "PATH="+filepath.Dir(ff)+string(os.PathListSeparator)+os.Getenv("PATH"))
	}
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
				rep.Info("yt-dlp says it saved %s", file)
			case strings.HasPrefix(line, "[Merger] Merging formats into \""):
				file = strings.TrimSuffix(strings.TrimPrefix(line, "[Merger] Merging formats into \""), "\"")
				rep.Info("%s", line)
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
				} else if line != "" {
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
				rep.Info("yt-dlp: %s", l)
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
	if file != "" && !filepath.IsAbs(file) {
		file = filepath.Join(dir, file)
	}
	if file != "" {
		if _, err := os.Stat(file); err == nil {
			return file, nil
		}
		rep.Info("%s is not there; looking for what the run left in %s", filepath.Base(file), dir)
	}
	// Whatever media file is in the folder now that was not there before.
	after := mediaFilesIn(dir)
	var fresh []string
	for name := range after {
		if !before[name] {
			fresh = append(fresh, name)
		}
	}
	sort.Strings(fresh)
	// Two halves left unmerged (name.fNNN.mp4 and name.fNNN.m4a):
	// merge them here, copying the streams.
	if merged, err := mergeHalves(ctx, dir, fresh, rep); merged != "" || err != nil {
		return merged, err
	}
	if len(fresh) > 0 {
		found := filepath.Join(dir, fresh[len(fresh)-1])
		rep.Info("Taking %s", fresh[len(fresh)-1])
		return found, nil
	}
	names := make([]string, 0, len(after))
	for name := range after {
		names = append(names, name)
	}
	sort.Strings(names)
	if len(names) > 12 {
		names = names[:12]
	}
	rep.Info("Media files in %s now: %s", dir, strings.Join(names, " | "))
	return "", fmt.Errorf("yt-dlp finished but left no new media file in %s", dir)
}

var halfRe = regexp.MustCompile(`^(.*)\.f\d+\.(mp4|m4a|webm|mkv|opus|mp3|aac)$`)

// mergeHalves joins a picture-only and a sound-only file yt-dlp left
// behind (name.f399.mp4 and name.f140.m4a) into name.mp4 with ffmpeg,
// streams copied, and removes the halves. "" when there is no such
// pair among names.
func mergeHalves(ctx context.Context, dir string, names []string, rep *job.Report) (string, error) {
	stems := map[string][]string{}
	for _, n := range names {
		if m := halfRe.FindStringSubmatch(n); m != nil {
			stems[m[1]] = append(stems[m[1]], n)
		}
	}
	for stem, parts := range stems {
		if len(parts) != 2 {
			continue
		}
		ff := media.FFmpeg()
		if ff == "" {
			return "", fmt.Errorf("yt-dlp left the picture and the sound as two files and ffmpeg is not installed to join them")
		}
		out := uniquePath(filepath.Join(dir, stem+".mp4"))
		rep.Info("Joining %s and %s", parts[0], parts[1])
		args := []string{"-v", "error", "-nostdin", "-y", "-i", filepath.Join(dir, parts[0]), "-i", filepath.Join(dir, parts[1]), "-c", "copy", "-map", "0:v:0?", "-map", "1:a:0?", "-map", "0:a:0?", "-map", "1:v:0?", "-movflags", "+faststart", out}
		cmd := exec.CommandContext(ctx, ff, args...)
		var errs strings.Builder
		cmd.Stderr = &limitedWriter{w: &errs, limit: 16 << 10}
		if err := cmd.Run(); err != nil {
			os.Remove(out)
			return "", fmt.Errorf("joining the halves: %s", lastLine(errs.String()))
		}
		for _, p := range parts {
			os.Remove(filepath.Join(dir, p))
		}
		rep.Info("Joined into %s", filepath.Base(out))
		return out, nil
	}
	return "", nil
}

// mediaFilesIn is the set of video and audio files directly in dir,
// ignoring yt-dlp's partial files.
func mediaFilesIn(dir string) map[string]bool {
	out := map[string]bool{}
	entries, err := os.ReadDir(dir)
	if err != nil {
		return out
	}
	for _, e := range entries {
		if e.IsDir() {
			continue
		}
		name := e.Name()
		ext := strings.ToLower(filepath.Ext(name))
		if strings.HasSuffix(name, ".part") || strings.HasSuffix(name, ".ytdl") || strings.HasPrefix(name, ".") {
			continue
		}
		if videoExts[ext] || ext == ".m4a" || ext == ".mp3" || ext == ".opus" || ext == ".webm" || ext == ".mkv" {
			out[name] = true
		}
	}
	return out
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
	if opts.Tag != "" {
		name += "_" + opts.Tag
	}
	if p.Suffix != "" {
		name += "_" + p.Suffix
	}
	out := uniquePath(filepath.Join(dir, name+p.Ext))
	if sameFile(out, in) {
		out = uniquePath(filepath.Join(dir, name+"_2"+p.Ext))
	}
	var src sourceInfo
	if p.Kind != "image" {
		src = probeSource(ctx, in)
	}
	durMs := src.DurationMs
	args, colourNote, err := ffmpegArgs(p, opts, in, out, src)
	if err != nil {
		return "", err
	}
	if colourNote != "" {
		rep.Info("%s", colourNote)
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
	if p.Kind == "video" && p.ID != "gif" {
		got := probeSource(ctx, out)
		rep.Info("Made %s: %d×%d, tags %s, range %s", filepath.Base(out), got.Width, got.Height, tagLine(got.Primaries, got.Transfer, got.Matrix), orUnknown(got.Range))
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

// sourceInfo is what ffprobe says about a source: enough to size the
// output, to carry its colour tags across, and to tone-map HDR.
type sourceInfo struct {
	DurationMs int64   `json:"durationMs"`
	Width      int     `json:"width"`
	Height     int     `json:"height"`
	FPS        float64 `json:"fps"`
	Bytes      int64   `json:"bytes"`
	Codec      string  `json:"codec"`
	PixFmt     string  `json:"pixFmt"`
	Primaries  string  `json:"primaries"`
	Transfer   string  `json:"transfer"`
	Matrix     string  `json:"matrix"`
	Range      string  `json:"range"`
	HasAudio   bool    `json:"hasAudio"`
	HDR        bool    `json:"hdr"`
}

// probeSource reads a file with ffprobe; zero values where it can't.
func probeSource(ctx context.Context, in string) sourceInfo {
	var info sourceInfo
	fp := media.FFprobePath()
	if fp == "" {
		return info
	}
	ctx, cancel := context.WithTimeout(ctx, 30*time.Second)
	defer cancel()
	out, err := exec.CommandContext(ctx, fp, "-v", "error", "-show_entries",
		"format=duration,size:stream=codec_type,codec_name,width,height,r_frame_rate,avg_frame_rate,pix_fmt,color_primaries,color_transfer,color_space,color_range",
		"-of", "json", in).Output()
	if err != nil {
		return info
	}
	var raw struct {
		Format struct {
			Duration string `json:"duration"`
			Size     string `json:"size"`
		} `json:"format"`
		Streams []struct {
			Type      string `json:"codec_type"`
			Codec     string `json:"codec_name"`
			Width     int    `json:"width"`
			Height    int    `json:"height"`
			RFrame    string `json:"r_frame_rate"`
			AvgFrame  string `json:"avg_frame_rate"`
			PixFmt    string `json:"pix_fmt"`
			Primaries string `json:"color_primaries"`
			Transfer  string `json:"color_transfer"`
			Space     string `json:"color_space"`
			Range     string `json:"color_range"`
		} `json:"streams"`
	}
	if json.Unmarshal(out, &raw) != nil {
		return info
	}
	if secs, err := strconv.ParseFloat(raw.Format.Duration, 64); err == nil && secs > 0 {
		info.DurationMs = int64(secs * 1000)
	}
	info.Bytes, _ = strconv.ParseInt(raw.Format.Size, 10, 64)
	for _, st := range raw.Streams {
		switch st.Type {
		case "video":
			if info.Width != 0 {
				continue
			}
			info.Width, info.Height, info.Codec, info.PixFmt = st.Width, st.Height, st.Codec, st.PixFmt
			info.Primaries, info.Transfer, info.Matrix, info.Range = st.Primaries, st.Transfer, st.Space, st.Range
			info.FPS = parseRate(st.AvgFrame)
			if info.FPS == 0 {
				info.FPS = parseRate(st.RFrame)
			}
			info.HDR = st.Transfer == "smpte2084" || st.Transfer == "arib-std-b67"
		case "audio":
			info.HasAudio = true
		}
	}
	return info
}

func parseRate(s string) float64 {
	if n, d, ok := strings.Cut(s, "/"); ok {
		a, _ := strconv.ParseFloat(n, 64)
		b, _ := strconv.ParseFloat(d, 64)
		if a > 0 && b > 0 {
			return a / b
		}
		return 0
	}
	v, _ := strconv.ParseFloat(s, 64)
	return v
}

// convertProbeFile is POST /api/convert/probe-file {path}: what the
// page needs to size the output and estimate the file.
func (s *Server) convertProbeFile(w http.ResponseWriter, r *http.Request) (any, error) {
	var body struct {
		Path string `json:"path"`
	}
	if err := json.NewDecoder(r.Body).Decode(&body); err != nil || !filepath.IsAbs(body.Path) {
		return nil, badRequest("a full path is needed")
	}
	if fi, err := os.Stat(body.Path); err != nil || !fi.Mode().IsRegular() {
		return nil, httpError{http.StatusNotFound, "no such file"}
	}
	return probeSource(r.Context(), filepath.Clean(body.Path)), nil
}

var (
	filtersOnce sync.Once
	haveZscale  bool
)

// hasZscale says whether this ffmpeg can tone-map HDR (zscale and
// tonemap filters, in Homebrew's build).
func hasZscale() bool {
	filtersOnce.Do(func() {
		ff := media.FFmpeg()
		if ff == "" {
			return
		}
		out, err := exec.Command(ff, "-hide_banner", "-filters").Output()
		if err != nil {
			return
		}
		haveZscale = strings.Contains(string(out), " zscale ") && strings.Contains(string(out), " tonemap ")
	})
	return haveZscale
}

// colourArgs decides what happens to colour between source and output,
// returning filters, encoder arguments and a line for the log.
//
// The Mac shows a file by its colour tags. A master from Resolve in
// "Rec.709 Gamma 2.4" is tagged 1-2-1 (primaries 709, transfer left
// unspecified, matrix 709) and QuickTime shows it with no gamma
// compensation; an H.264 tagged 1-1-1 gets Apple's 1.961 curve and
// the shadows lift, and an H.264 whose transfer is unspecified is
// shown the same lifted way, so copying the tags doesn't help there.
// Instagram and YouTube strip tags and re-encode, and phones then
// show the upload as 1-1-1. Resolve's answer is "Rec.709-A": the
// pixels are converted from gamma 2.4 to 1.961 and the file tagged
// 1-1-1, so it looks like the master wherever the 1.961 curve is
// applied. Automatic does that for the H.264 and H.265 presets when
// the source's transfer is unspecified (a 2.4 master), and leaves a
// source already tagged 1-1-1 alone; ProRes copies the tags, since
// QuickTime shows ProRes 1-2-1 as the master. HDR sources are
// tone-mapped to 709; 601 sources are converted to 709.
func colourArgs(src sourceInfo, mode string, baked bool) (filters []string, args []string, note string) {
	tag := func(prim, trc, matrix, rng string) {
		if prim == "" {
			prim = "unknown"
		}
		if trc == "" {
			trc = "unknown"
		}
		if matrix == "" {
			matrix = "unknown"
		}
		if rng == "" || rng == "unknown" {
			rng = "tv"
		}
		args = append(args, "-color_primaries", prim, "-color_trc", trc, "-colorspace", matrix, "-color_range", rng)
	}
	srcTags := tagLine(src.Primaries, src.Transfer, src.Matrix)
	switch {
	case src.HDR && hasZscale():
		filters = append(filters, "zscale=t=linear:npl=100,format=gbrpf32le,zscale=p=bt709,tonemap=tonemap=hable:desat=0,zscale=t=bt709:m=bt709:r=tv")
		tag("bt709", "bt709", "bt709", "tv")
		return filters, args, "Colour: HDR source (" + srcTags + ") tone-mapped to Rec.709, tagged 1-1-1"
	case src.Matrix == "smpte170m" || src.Matrix == "bt470bg":
		in := "bt601-6-625"
		if src.Matrix == "smpte170m" {
			in = "bt601-6-525"
		}
		filters = append(filters, "colorspace=all=bt709:iall="+in+":fast=1")
		tag("bt709", "bt709", "bt709", "tv")
		return filters, args, "Colour: 601 source (" + srcTags + ") converted to Rec.709, tagged 1-1-1"
	}
	if mode == "" {
		if baked && (src.Transfer == "" || src.Transfer == "unknown") {
			mode = "709a"
		} else {
			mode = "copy"
		}
	}
	switch mode {
	case "709a":
		// Gamma 2.4 to 1.961 on each RGB channel at 16 bits: v' = v^(2.4/1.961).
		const e = "1.2239"
		filters = append(filters, "format=gbrp16le", "lutrgb=r='pow(val/maxval\\,"+e+")*maxval':g='pow(val/maxval\\,"+e+")*maxval':b='pow(val/maxval\\,"+e+")*maxval'")
		tag("bt709", "bt709", "bt709", "tv")
		return filters, args, "Colour: Rec.709-A baked (gamma 2.4 → 1.961) from " + srcTags + ", tagged 1-1-1"
	case "tag111":
		tag("bt709", "bt709", "bt709", src.Range)
		return nil, args, "Colour: pixels untouched, tagged 1-1-1 (source " + srcTags + ")"
	default:
		tag(src.Primaries, src.Transfer, src.Matrix, src.Range)
		return nil, args, "Colour: pixels untouched, tags copied from the source (" + srcTags + ")"
	}
}

// tagLine is the 1-2-1 shorthand for a set of colour tags.
func tagLine(prim, trc, matrix string) string {
	code := func(s string) string {
		switch s {
		case "", "unknown", "unspecified":
			return "2"
		case "bt709":
			return "1"
		case "smpte170m":
			return "6"
		case "bt470bg":
			return "5"
		case "bt2020", "bt2020nc":
			return "9"
		case "smpte2084":
			return "16"
		case "arib-std-b67":
			return "18"
		}
		return s
	}
	return code(prim) + "-" + code(trc) + "-" + code(matrix)
}

// fitFilter caps the shorter side at h, keeping the aspect: landscape
// scales by height, portrait by width, nothing is ever enlarged.
func fitFilter(h int) string {
	return fmt.Sprintf("scale=w='if(gte(iw\\,ih)\\,-2\\,min(iw\\,%d))':h='if(gte(iw\\,ih)\\,min(ih\\,%d)\\,-2)':flags=lanczos", h, h)
}

// ffmpegArgs builds the ffmpeg command line for one preset.
func ffmpegArgs(p *convertPreset, o convertOptions, in, out string, src sourceInfo) ([]string, string, error) {
	var colourNote string
	q := o.Quality
	if q == 0 {
		q = 80
	}
	args := []string{"-v", "error", "-nostdin", "-y", "-progress", "pipe:1", "-nostats"}
	start, hasStart := parseTime(o.Start)
	end, hasEnd := parseTime(o.End)
	if o.Start != "" && !hasStart {
		return nil, "", fmt.Errorf("the start time %q is not a time", o.Start)
	}
	if o.End != "" && !hasEnd {
		return nil, "", fmt.Errorf("the end time %q is not a time", o.End)
	}
	if hasEnd && hasStart && end <= start {
		return nil, "", fmt.Errorf("the end time is before the start")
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
	h264 := p.ID == "mp4" || p.ID == "mp4-small" || p.ID == "instagram" || p.ID == "youtube"
	if p.Kind == "video" && o.MaxHeight > 0 && p.ID != "gif" && p.ID != "remux" {
		vf = append(vf, fitFilter(o.MaxHeight))
	}
	if p.Kind == "image" && o.MaxEdge > 0 {
		vf = append(vf, fmt.Sprintf("scale='min(iw\\,%d)':'min(ih\\,%d)':force_original_aspect_ratio=decrease:flags=lanczos", o.MaxEdge, o.MaxEdge))
	}
	fps := src.FPS
	if o.FPS > 0 {
		fps = o.FPS
	}
	switch p.ID {
	case "mp4", "mp4-small", "hevc", "instagram", "youtube":
		switch p.ID {
		case "mp4-small":
			if o.MaxHeight == 0 || o.MaxHeight > 1080 {
				vf = append(vf, fitFilter(1080))
			}
		case "instagram":
			// The shorter side at 1080: 1920×1080 or 1440×1080 landscape
			// stays landscape, square is 1080×1080, and only a vertical
			// source gives 1080×1920.
			if o.MaxHeight == 0 || o.MaxHeight > 1080 {
				vf = append(vf, fitFilter(1080))
			}
			if fps > 60 {
				fps = 60
			}
		case "youtube":
			if o.MaxHeight == 0 {
				vf = append(vf, fitFilter(2160))
			}
		}
		// Even dimensions whatever the source, by cropping at most a pixel.
		vf = append(vf, "crop=trunc(iw/2)*2:trunc(ih/2)*2")
		cf, ca, cnote := colourArgs(src, o.Colour, true)
		vf = append(vf, cf...)
		vf = append(vf, "format=yuv420p")
		colourNote = cnote
		mbps := o.Bitrate
		if mbps <= 0 {
			mbps = defaultBitrate(p.ID, src.Height)
		}
		kb := int(math.Round(mbps * 1000))
		args = append(args, "-b:v", fmt.Sprintf("%dk", kb), "-maxrate", fmt.Sprintf("%dk", kb*14/10), "-bufsize", fmt.Sprintf("%dk", kb*5/2))
		g := 50
		if fps > 0 {
			g = int(math.Round(fps * 2))
		}
		args = append(args, "-g", fmt.Sprint(g), "-keyint_min", fmt.Sprint(g/2))
		if p.ID == "hevc" {
			args = append(args, "-c:v", "libx265", "-tag:v", "hvc1", "-preset", "slow")
			params := "log-level=error"
			if !o.Smooth {
				// x265's grain tune: no psycho-visual tricks that
				// smear noise, flat quantisation across the frame.
				args = append(args, "-tune", "grain")
			}
			args = append(args, "-x265-params", params)
		} else {
			args = append(args, "-c:v", "libx264", "-profile:v", "high", "-level", "4.2", "-preset", "slow")
			if o.Smooth {
				args = append(args, "-x264-params", "aq-mode=1")
			} else {
				// Grain kept: film tune, variance-based AQ that spends bits
				// in flat dark areas where grain lives, light deblocking,
				// and psy-rd that rewards keeping texture over smoothing.
				args = append(args, "-tune", "film", "-x264-params", "aq-mode=3:aq-strength=0.85:psy-rd=1.0,0.25:deblock=-1,-1:ref=4:bframes=4:merange=24")
			}
		}
		args = append(args, ca...)
		args = append(args, "-movflags", "+faststart+write_colr")
		if o.Mute || !src.HasAudio && src.Width > 0 {
			args = append(args, "-an")
		} else {
			akb := clampInt(96+q*2, 96, 320)
			switch p.ID {
			case "mp4-small":
				akb = 128
			case "instagram":
				akb = 192
			case "youtube":
				akb = 320
			}
			args = append(args, "-c:a", "aac", "-b:a", fmt.Sprintf("%dk", akb), "-ar", "48000", "-ac", "2")
		}
		_ = h264
	case "prores-proxy", "prores-lt", "prores-422", "prores-hq":
		profile := map[string]string{"prores-proxy": "0", "prores-lt": "1", "prores-422": "2", "prores-hq": "3"}[p.ID]
		cf, ca, cnote := colourArgs(src, o.Colour, false)
		vf = append(vf, cf...)
		vf = append(vf, "format=yuv422p10le")
		colourNote = cnote
		args = append(args, "-c:v", "prores_ks", "-profile:v", profile, "-vendor", "apl0")
		args = append(args, ca...)
		args = append(args, "-movflags", "+write_colr")
		if o.Mute || !src.HasAudio && src.Width > 0 {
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
		gfps := o.FPS
		if gfps <= 0 {
			gfps = 12
		}
		h := o.MaxHeight
		if h <= 0 {
			h = 480
		}
		graph := fmt.Sprintf("fps=%g,scale=-1:'min(ih\\,%d)':flags=lanczos,split[a][b];[a]palettegen=stats_mode=diff[p];[b][p]paletteuse=dither=bayer:bayer_scale=5", gfps, h)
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
		return nil, "", fmt.Errorf("unknown preset %s", p.ID)
	}
	if p.Kind == "video" && p.ID != "gif" && p.ID != "remux" && (o.FPS > 0 || (p.ID == "instagram" && src.FPS > 60)) {
		args = append(args, "-r", fmt.Sprintf("%g", fps))
	}
	if len(vf) > 0 {
		args = append(args, "-vf", strings.Join(vf, ","))
	}
	if p.Kind == "video" && p.ID != "remux" && p.ID != "gif" {
		args = append(args, "-map", "0:v:0", "-map", "0:a?")
	}
	args = append(args, "-f", map[string]string{".mp4": "mp4", ".mov": "mov", ".gif": "gif", ".wav": "wav", ".mp3": "mp3", ".m4a": "ipod", ".jpg": "image2", ".webp": "image2", ".png": "image2"}[p.Ext], out)
	return args, colourNote, nil
}

func orUnknown(s string) string {
	if s == "" {
		return "unknown"
	}
	return s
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
