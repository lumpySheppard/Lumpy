package ui

import (
	"encoding/json"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"

	"github.com/lumpysheppard/lumpy/internal/catalog"
)

// A messy Downloads folder: screenshots get plain names in their own
// folder, files naming a library project or sharing a phrase go
// together, a second download of the same file is a duplicate, the
// rest sort by kind, folders are left alone, and the approved moves
// run with a journal.
func TestTidyFolder(t *testing.T) {
	s, ts, _ := setup(t)
	call(t, s, ts, "POST", "/api/projects", `{"name":"Together Alone","target":2,"sources":[]}`, nil)
	dir := t.TempDir()
	files := []string{
		"Screenshot 2026-11-30 at 2.22.01 PM.png", "Screen Shot 2021-03-04 at 10.11.12.png", "Screen Recording 2026-11-30 at 14.22.01.mov",
		"Together Alone cut 7 notes.pdf", "together_alone_poster_v2.jpg", "TA_schedule.xlsx",
		"Brick trailer v1.mov", "Brick trailer v2.mov", "brick-trailer-music.wav",
		"invoice.pdf", "invoice (1).pdf", "invoice (2).pdf",
		"Lumpy-0.7.48.dmg", "footage.zip", "Inter.ttf", "holiday.jpg", "song.mp3", "notes.txt", "README", "data.sqlite",
	}
	for _, f := range files {
		os.WriteFile(filepath.Join(dir, f), []byte(strings.Repeat("x", 100)), 0o644)
	}
	os.WriteFile(filepath.Join(dir, "invoice (2).pdf"), []byte("different"), 0o644)
	os.MkdirAll(filepath.Join(dir, "A folder"), 0o755)
	os.WriteFile(filepath.Join(dir, ".DS_Store"), []byte("x"), 0o644)
	var plan folderTidyPlan
	if code := call(t, s, ts, "GET", "/api/space/tidy?path="+dir, "", &plan); code != 200 {
		t.Fatalf("plan: %d", code)
	}
	where := map[string]string{}
	kinds := map[string]string{}
	for _, g := range plan.Groups {
		for _, f := range g.Files {
			where[f.Rel] = f.To
			kinds[f.Rel] = g.Kind
		}
	}
	want := map[string]string{
		"Screenshot 2026-11-30 at 2.22.01 PM.png":     "Screenshots/2026-11-30 14.22.01.png",
		"Screen Shot 2021-03-04 at 10.11.12.png":      "Screenshots/2021-03-04 10.11.12.png",
		"Screen Recording 2026-11-30 at 14.22.01.mov": "Screen Recordings/2026-11-30 14.22.01.mov",
		"Together Alone cut 7 notes.pdf":              "Together Alone/Together Alone cut 7 notes.pdf",
		"together_alone_poster_v2.jpg":                "Together Alone/together_alone_poster_v2.jpg",
		"Brick trailer v1.mov":                        "Brick trailer/Brick trailer v1.mov",
		"Brick trailer v2.mov":                        "Brick trailer/Brick trailer v2.mov",
		"brick-trailer-music.wav":                     "Brick trailer/brick-trailer-music.wav",
		"invoice (1).pdf":                             "Duplicates/invoice (1).pdf",
		"invoice.pdf":                                 "Documents/invoice.pdf",
		"invoice (2).pdf":                             "Documents/invoice (2).pdf",
		"Lumpy-0.7.48.dmg":                            "Installers/Lumpy-0.7.48.dmg",
		"footage.zip":                                 "Archives/footage.zip",
		"Inter.ttf":                                   "Fonts/Inter.ttf",
		"holiday.jpg":                                 "Images/holiday.jpg",
		"song.mp3":                                    "Audio/song.mp3",
		"notes.txt":                                   "Documents/notes.txt",
		"TA_schedule.xlsx":                            "Documents/TA_schedule.xlsx",
	}
	for rel, to := range want {
		if where[rel] != to {
			t.Errorf("%s: got %q (%s), want %q", rel, where[rel], kinds[rel], to)
		}
	}
	for _, left := range []string{"README", "data.sqlite", ".DS_Store", "A folder"} {
		if _, ok := where[left]; ok {
			t.Errorf("%s should be left alone, went to %s", left, where[left])
		}
	}
	if plan.Folders != 1 || plan.Left != 2 || plan.Total != len(files) {
		t.Fatalf("counts: %+v", plan)
	}
	// Run the plan, minus the duplicates group.
	var moves []folderMove
	for _, g := range plan.Groups {
		if g.Kind != "duplicates" {
			moves = append(moves, g.Files...)
		}
	}
	body, _ := json.Marshal(map[string]any{"path": dir, "moves": moves})
	var r struct{ Job int }
	if code := call(t, s, ts, "POST", "/api/space/tidy", string(body), &r); code != 200 {
		t.Fatalf("run: %d", code)
	}
	waitJob(t, s, ts, r.Job)
	for rel, to := range want {
		_, kept := os.Stat(filepath.Join(dir, rel))
		_, moved := os.Stat(filepath.Join(dir, filepath.FromSlash(to)))
		if strings.HasPrefix(to, "Duplicates/") {
			if kept != nil {
				t.Errorf("%s should have stayed", rel)
			}
			continue
		}
		if moved != nil || kept == nil {
			t.Errorf("%s → %s: not moved (%v / %v)", rel, to, kept, moved)
		}
	}
	journals, _ := filepath.Glob(filepath.Join(dir, "_Lumpy tidy *.json"))
	if len(journals) != 1 {
		t.Fatalf("journal: %v", journals)
	}
	// A move out of the folder is refused before anything runs.
	if code := call(t, s, ts, "POST", "/api/space/tidy", `{"path":"`+dir+`","moves":[{"rel":"README","to":"../README"}]}`, nil); code != 400 {
		t.Fatalf("escape: %d", code)
	}
	_ = catalog.Project{}
	_ = time.Second
}

func TestPlainShotName(t *testing.T) {
	for in, want := range map[string]string{
		"Screenshot 2026-11-30 at 2.22.01 PM.png":                       "2026-11-30 14.22.01.png",
		"Screenshot 2026-11-30 at 12.05.09 AM.png":                      "2026-11-30 00.05.09.png",
		"Screen Shot 2021-03-04 at 10.11.12.png":                        "2021-03-04 10.11.12.png",
		"CleanShot 2024-01-02 at 10.11.12@2x.png":                       "2024-01-02 10.11.12.png",
		"Simulator Screenshot - iPhone 15 - 2024-01-02 at 10.11.12.png": "2024-01-02 10.11.12.png",
		"Screenshot (12).png":                                           "Screenshot (12).png",
	} {
		if got := plainShotName(in); got != want {
			t.Errorf("%s: got %q, want %q", in, got, want)
		}
	}
}
