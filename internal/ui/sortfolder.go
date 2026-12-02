package ui

import (
	"context"
	"encoding/json"
	"fmt"
	"net/http"
	"os"
	"path"
	"path/filepath"
	"regexp"
	"sort"
	"strings"
	"time"
	"unicode"

	"github.com/lumpysheppard/lumpy/internal/job"
)

// Tidy a folder: Downloads, Desktop, Documents, any folder that has
// filled up. The engine reads the names of the files directly in it
// and proposes where each goes: screenshots and screen recordings into
// folders of their own with plainer names; files that mention one of
// the library's projects, or that share a phrase with two or more
// others, into a folder named for it; installers, archives, documents,
// pictures, clips, sound and fonts by kind; "file (1).pdf" beside an
// identical "file.pdf" into Duplicates. Folders are left alone. Nothing
// moves until the plan is approved, and every move is journaled.

type folderMove struct {
	Rel   string `json:"rel"` // the file now, relative to the folder
	To    string `json:"to"`  // where it goes, relative to the folder
	Size  int64  `json:"size"`
	Mtime int64  `json:"mtime"`
	Why   string `json:"why,omitempty"`
}

type folderGroup struct {
	Name  string       `json:"name"` // the folder files go into
	Kind  string       `json:"kind"` // screenshots, recordings, project, phrase, duplicates, installers, archives, documents, images, videos, audio, fonts
	Note  string       `json:"note"`
	Files []folderMove `json:"files"`
	Bytes int64        `json:"bytes"`
}

type folderTidyPlan struct {
	Groups  []folderGroup `json:"groups"`
	Left    int           `json:"left"`    // files that stay where they are
	Folders int           `json:"folders"` // folders, left alone
	Total   int           `json:"total"`
}

var (
	// macOS, iOS Simulator, CleanShot and Windows screenshot names.
	screenshotRe = regexp.MustCompile(`(?i)^(screen ?shot|screenshot|cleanshot|simulator screenshot|capture d.écran|bildschirmfoto)\b`)
	recordingRe  = regexp.MustCompile(`(?i)^(screen recording|screen ?cast|cleanshot .*\.(mp4|mov|gif)$)`)
	// "2026-11-30 at 2.22.01 PM", "2026-11-30 at 14.22.01", "2026-11-30 at 14.22"
	shotTimeRe = regexp.MustCompile(`(\d{4})-(\d{2})-(\d{2}) at (\d{1,2})\.(\d{2})(?:\.(\d{2}))?\s*([AaPp][Mm])?`)
	// "name (1).ext", "name 2.ext", "name-1.ext", "name copy.ext", "name copy 2.ext"
	dupSuffixRe = regexp.MustCompile(`^(.*?)(?: \((\d+)\)| (\d+)|-(\d+)| copy(?: \d+)?)$`)
	hexRe       = regexp.MustCompile(`^[0-9a-f]{6,}$`)
	numRe       = regexp.MustCompile(`^\d+$`)
)

// stopWords are words a file name shares with every other file name.
var stopWords = map[string]bool{"the": true, "and": true, "for": true, "with": true, "from": true, "final": true, "copy": true, "draft": true, "new": true, "old": true, "file": true, "files": true, "image": true, "img": true, "pic": true, "photo": true, "video": true, "export": true, "exported": true, "version": true, "untitled": true, "document": true, "doc": true, "scan": true, "scanned": true, "download": true, "downloads": true, "attachment": true, "invoice": true, "receipt": true, "master": true, "edit": true, "edited": true, "cut": true, "mix": true, "test": true, "temp": true, "tmp": true, "misc": true, "stuff": true, "desktop": true, "screenshot": true, "screen": true, "shot": true, "recording": true, "page": true, "pages": true, "part": true, "vol": true, "jan": true, "feb": true, "mar": true, "apr": true, "may": true, "jun": true, "jul": true, "aug": true, "sep": true, "sept": true, "oct": true, "nov": true, "dec": true, "mon": true, "tue": true, "wed": true, "thu": true, "fri": true, "sat": true, "sun": true, "pdf": true, "jpg": true, "png": true, "mov": true, "mp4": true, "zip": true, "high": true, "low": true, "res": true, "web": true, "print": true, "small": true, "large": true, "big": true, "full": true, "half": true, "one": true, "two": true, "three": true, "all": true, "any": true, "not": true, "out": true, "over": true, "under": true, "that": true, "this": true, "has": true, "are": true, "was": true, "you": true, "your": true, "our": true, "ver": true}

var (
	installerExts = map[string]bool{"dmg": true, "pkg": true, "mpkg": true, "msi": true, "exe": true, "appimage": true, "deb": true}
	fontExts      = map[string]bool{"ttf": true, "otf": true, "woff": true, "woff2": true, "ttc": true}
	docExts       = map[string]bool{"pdf": true, "doc": true, "docx": true, "pages": true, "txt": true, "rtf": true, "rtfd": true, "md": true, "key": true, "numbers": true, "xls": true, "xlsx": true, "csv": true, "ppt": true, "pptx": true, "epub": true, "fdx": true, "fountain": true, "odt": true}
)

// tidyKindOf is the by-kind folder for a file, or "" to leave it.
func tidyKindOf(name string) (folder, kind string) {
	ext := strings.ToLower(strings.TrimPrefix(filepath.Ext(name), "."))
	switch {
	case installerExts[ext]:
		return "Installers", "installers"
	case archiveKind(name) != "":
		return "Archives", "archives"
	case fontExts[ext]:
		return "Fonts", "fonts"
	case docExts[ext]:
		return "Documents", "documents"
	}
	switch fileKind(name) {
	case "image":
		return "Images", "images"
	case "video":
		return "Videos", "videos"
	case "audio":
		return "Audio", "audio"
	}
	return "", ""
}

// plainShotName turns "Screenshot 2026-11-30 at 2.22.01 PM.png" into
// "2026-11-30 14.22.01.png"; a name with no date keeps itself.
func plainShotName(name string) string {
	m := shotTimeRe.FindStringSubmatch(name)
	if m == nil {
		return name
	}
	h := atoi(m[4])
	if ap := strings.ToUpper(m[7]); ap == "PM" && h < 12 {
		h += 12
	} else if ap == "AM" && h == 12 {
		h = 0
	}
	out := fmt.Sprintf("%s-%s-%s %02d.%s", m[1], m[2], m[3], h, m[5])
	if m[6] != "" {
		out += "." + m[6]
	}
	ext := filepath.Ext(name)
	// "@2x" and a device name after the time are dropped; the kind is
	// obvious from the folder.
	return out + strings.ToLower(ext)
}

func atoi(s string) int {
	n := 0
	for _, c := range s {
		if c >= '0' && c <= '9' {
			n = n*10 + int(c-'0')
		}
	}
	return n
}

// nameWords splits a file's stem into the words worth grouping by, in
// order, keeping how they were written for the folder's name.
func nameWords(stem string) (lower []string, shown []string) {
	var cur strings.Builder
	flush := func() {
		w := cur.String()
		cur.Reset()
		if w == "" {
			return
		}
		l := strings.ToLower(w)
		if len(l) < 3 || stopWords[l] || numRe.MatchString(l) || hexRe.MatchString(l) {
			return
		}
		lower = append(lower, l)
		shown = append(shown, w)
	}
	for _, r := range stem {
		if unicode.IsLetter(r) || unicode.IsDigit(r) || r == '\'' {
			cur.WriteRune(r)
		} else {
			flush()
		}
	}
	flush()
	return
}

// phraseGroups finds phrases of one to three words that at least min
// file names share, longest and most-shared first, and assigns each
// file to the best phrase it carries.
func phraseGroups(stems map[string]string, min int) map[string]string {
	type cand struct {
		key   string
		shown string
		files map[string]bool
	}
	cands := map[string]*cand{}
	for file, stem := range stems {
		lower, shown := nameWords(stem)
		seen := map[string]bool{}
		for n := 3; n >= 1; n-- {
			for i := 0; i+n <= len(lower); i++ {
				key := strings.Join(lower[i:i+n], " ")
				if seen[key] {
					continue
				}
				seen[key] = true
				c := cands[key]
				if c == nil {
					c = &cand{key: key, files: map[string]bool{}}
					cands[key] = c
				}
				// The folder takes the spelling from the file names: a
				// capitalised one where any file has it, else the first
				// by name, so the choice never depends on map order.
				form := strings.Join(shown[i:i+n], " ")
				if c.shown == "" || (betterForm(form, c.shown)) {
					c.shown = form
				}
				c.files[file] = true
			}
		}
	}
	var list []*cand
	for _, c := range cands {
		if len(c.files) >= min {
			list = append(list, c)
		}
	}
	// Longer phrases first, then the ones more files share, then by name.
	sort.Slice(list, func(i, j int) bool {
		wi, wj := strings.Count(list[i].key, " "), strings.Count(list[j].key, " ")
		if wi != wj {
			return wi > wj
		}
		if len(list[i].files) != len(list[j].files) {
			return len(list[i].files) > len(list[j].files)
		}
		return list[i].key < list[j].key
	})
	out := map[string]string{}
	for _, c := range list {
		n := 0
		for f := range c.files {
			if out[f] == "" {
				n++
			}
		}
		if n < min {
			continue
		}
		for f := range c.files {
			if out[f] == "" {
				out[f] = c.shown
			}
		}
	}
	return out
}

// betterForm says whether a is a better spelling for a folder than b:
// a capital first letter wins, then plain alphabetical order.
func betterForm(a, b string) bool {
	ca := len(a) > 0 && unicode.IsUpper([]rune(a)[0])
	cb := len(b) > 0 && unicode.IsUpper([]rune(b)[0])
	if ca != cb {
		return ca
	}
	return a < b
}

// folderTidyPlan reads the files directly in root and says where each
// should go. projects are names from the library that outrank any
// shared phrase.
func (s *Server) folderTidyPlan(root string) (*folderTidyPlan, error) {
	entries, err := os.ReadDir(root)
	if err != nil {
		return nil, badRequest("can't read that folder: %v", err)
	}
	plan := &folderTidyPlan{}
	type fileEnt struct {
		name string
		info os.FileInfo
	}
	var files []fileEnt
	sizes := map[string]int64{}
	for _, e := range entries {
		name := e.Name()
		if strings.HasPrefix(name, ".") || strings.HasPrefix(name, "_Lumpy tidy ") {
			continue
		}
		if e.IsDir() || !e.Type().IsRegular() {
			if e.IsDir() {
				plan.Folders++
			}
			continue
		}
		info, err := e.Info()
		if err != nil {
			continue
		}
		files = append(files, fileEnt{name, info})
		sizes[name] = info.Size()
	}
	plan.Total = len(files)
	groups := map[string]*folderGroup{}
	order := []string{}
	add := func(folder, kind, note string, f fileEnt, newName, why string) {
		g := groups[folder]
		if g == nil {
			g = &folderGroup{Name: folder, Kind: kind, Note: note}
			groups[folder] = g
			order = append(order, folder)
		}
		if newName == "" {
			newName = f.name
		}
		g.Files = append(g.Files, folderMove{Rel: f.name, To: folder + "/" + newName, Size: f.info.Size(), Mtime: f.info.ModTime().Unix(), Why: why})
		g.Bytes += f.info.Size()
	}
	placed := map[string]bool{}

	// 1. Screenshots and screen recordings, with plainer names.
	for _, f := range files {
		switch {
		case recordingRe.MatchString(f.name):
			add("Screen Recordings", "recordings", "Screen recordings, named by when they were taken", f, plainShotName(f.name), "")
			placed[f.name] = true
		case screenshotRe.MatchString(f.name):
			add("Screenshots", "screenshots", "Screenshots, named by when they were taken", f, plainShotName(f.name), "")
			placed[f.name] = true
		}
	}
	// 2. Duplicate downloads: "x (1).pdf" the same size as "x.pdf".
	for _, f := range files {
		if placed[f.name] {
			continue
		}
		ext := filepath.Ext(f.name)
		stem := strings.TrimSuffix(f.name, ext)
		m := dupSuffixRe.FindStringSubmatch(stem)
		if m == nil || m[1] == "" {
			continue
		}
		orig := m[1] + ext
		if sz, ok := sizes[orig]; ok && sz == f.info.Size() && !placed[orig] {
			add("Duplicates", "duplicates", "Downloaded twice: the same size as the file without the number", f, "", "same size as "+orig)
			placed[f.name] = true
		}
	}
	// 3. Files that mention a project in the library.
	projects, _ := s.db.Projects()
	type pname struct{ name, lower string }
	var pnames []pname
	for _, p := range projects {
		if l := strings.ToLower(strings.TrimSpace(p.Name)); len(l) >= 3 {
			pnames = append(pnames, pname{p.Name, l})
		}
	}
	sort.Slice(pnames, func(i, j int) bool { return len(pnames[i].lower) > len(pnames[j].lower) })
	stems := map[string]string{}
	for _, f := range files {
		if placed[f.name] {
			continue
		}
		stem := strings.TrimSuffix(f.name, filepath.Ext(f.name))
		lowerWords, _ := nameWords(stem)
		joined := " " + strings.Join(lowerWords, " ") + " "
		hit := ""
		for _, p := range pnames {
			pw, _ := nameWords(p.lower)
			if len(pw) == 0 {
				continue
			}
			if strings.Contains(joined, " "+strings.Join(pw, " ")+" ") {
				hit = p.name
				break
			}
		}
		if hit != "" {
			add(safeName(hit), "project", "Named after a project in the library", f, "", "")
			placed[f.name] = true
			continue
		}
		stems[f.name] = stem
	}
	// 4. Phrases three or more files share.
	for file, phrase := range phraseGroups(stems, 3) {
		for _, f := range files {
			if f.name == file {
				add(safeName(phrase), "phrase", "Files whose names share this phrase", f, "", "")
				placed[f.name] = true
			}
		}
	}
	// 5. The rest by kind.
	for _, f := range files {
		if placed[f.name] {
			continue
		}
		folder, kind := tidyKindOf(f.name)
		if folder == "" {
			plan.Left++
			continue
		}
		note := map[string]string{"installers": "Disk images and packages", "archives": "Zips and other archives", "fonts": "Fonts", "documents": "PDFs, text and office files", "images": "Pictures", "videos": "Clips", "audio": "Sound"}[kind]
		add(folder, kind, note, f, "", "")
		placed[f.name] = true
	}
	// A folder that already exists with that name is fine: files join
	// it. Groups in a sensible order: the specific ones first.
	rank := map[string]int{"screenshots": 0, "recordings": 1, "project": 2, "phrase": 3, "duplicates": 4, "installers": 5, "archives": 6, "documents": 7, "images": 8, "videos": 9, "audio": 10, "fonts": 11}
	sort.SliceStable(order, func(i, j int) bool {
		gi, gj := groups[order[i]], groups[order[j]]
		if rank[gi.Kind] != rank[gj.Kind] {
			return rank[gi.Kind] < rank[gj.Kind]
		}
		return gi.Name < gj.Name
	})
	for _, k := range order {
		g := groups[k]
		sort.Slice(g.Files, func(i, j int) bool { return g.Files[i].Rel < g.Files[j].Rel })
		plan.Groups = append(plan.Groups, *g)
	}
	return plan, nil
}

// spaceTidyPlan is GET /api/space/tidy?path=&rel=: the proposal for
// the folder, nothing moved.
func (s *Server) spaceTidyPlan(w http.ResponseWriter, r *http.Request) (any, error) {
	root := filepath.Clean(r.URL.Query().Get("path"))
	if !filepath.IsAbs(root) {
		return nil, badRequest("pick a folder first")
	}
	full, err := insidePlace(root, r.URL.Query().Get("rel"))
	if err != nil {
		return nil, err
	}
	return s.folderTidyPlan(full)
}

// spaceTidyRun is POST /api/space/tidy {path, rel, moves:[{rel,to}]}:
// the approved moves, as a job, journaled in the folder.
func (s *Server) spaceTidyRun(w http.ResponseWriter, r *http.Request) (any, error) {
	var body struct {
		Path  string       `json:"path"`
		Rel   string       `json:"rel"`
		Moves []folderMove `json:"moves"`
	}
	if err := json.NewDecoder(r.Body).Decode(&body); err != nil {
		return nil, badRequest("bad request: %v", err)
	}
	root := filepath.Clean(body.Path)
	if !filepath.IsAbs(root) {
		return nil, badRequest("pick a folder first")
	}
	dir, err := insidePlace(root, body.Rel)
	if err != nil {
		return nil, err
	}
	if len(body.Moves) == 0 {
		return nil, badRequest("nothing ticked")
	}
	for _, m := range body.Moves {
		if strings.Contains(m.Rel, "/") || strings.HasPrefix(m.Rel, ".") || m.Rel == "" {
			return nil, badRequest("%q is not a file in the folder", m.Rel)
		}
		to := path.Clean(m.To)
		if strings.HasPrefix(to, "../") || strings.HasPrefix(to, "/") || to == "." || strings.Count(to, "/") != 1 {
			return nil, badRequest("%q is not a place inside the folder", m.To)
		}
	}
	name := filepath.Base(dir)
	moves := body.Moves
	j := s.jobs.Start("tidy", fmt.Sprintf("Tidy %s", name), "", "", func(ctx context.Context, rep *job.Report) error {
		prog := rep.StartProgress("Moving", int64(len(moves)))
		prog.SetUnit("count")
		var log []map[string]string
		done := 0
		for _, m := range moves {
			if ctx.Err() != nil {
				return ctx.Err()
			}
			from := filepath.Join(dir, m.Rel)
			to := filepath.Join(dir, filepath.FromSlash(path.Clean(m.To)))
			if _, err := os.Stat(from); err != nil {
				rep.Warn("%s: gone before it could move", m.Rel)
				continue
			}
			if err := os.MkdirAll(filepath.Dir(to), 0o755); err != nil {
				rep.Fail("%s: %v", m.Rel, err)
				continue
			}
			to = uniquePath(to)
			if err := os.Rename(from, to); err != nil {
				rep.Fail("%s: %v", m.Rel, err)
				continue
			}
			rel, _ := filepath.Rel(dir, to)
			rep.Info("OK   %s → %s", m.Rel, filepath.ToSlash(rel))
			log = append(log, map[string]string{"from": m.Rel, "to": filepath.ToSlash(rel)})
			done++
			prog.Add(1)
			prog.SetCurrent(m.Rel)
		}
		prog.Finish()
		if len(log) > 0 {
			jn := filepath.Join(dir, "_Lumpy tidy "+time.Now().Format("2006-01-02 15.04")+".json")
			b, _ := json.MarshalIndent(map[string]any{"folder": dir, "at": time.Now().Format(time.RFC3339), "moves": log}, "", "  ")
			if err := os.WriteFile(jn, b, 0o644); err == nil {
				rep.Info("Wrote %s: every old and new path, in case anything needs undoing.", filepath.Base(jn))
			}
		}
		rep.Info("%d of %d moved.", done, len(moves))
		if done == 0 {
			return fmt.Errorf("nothing moved")
		}
		return nil
	})
	return map[string]any{"job": j.ID}, nil
}
