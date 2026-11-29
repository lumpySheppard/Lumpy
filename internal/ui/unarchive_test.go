package ui

import (
	"os"
	"path/filepath"
	"testing"
)

// Each kind of archive looked into and unpacked beside itself: one
// with a single top folder lands as that folder, a flat one in a
// folder of the archive's name; a 7z with a password asks for it.
func TestUnarchive(t *testing.T) {
	s, ts, _ := setup(t)
	root := t.TempDir()
	q := func(s string) string { return string(mustJSON(s)) }
	for _, n := range []string{"roll8.zip", "flat.zip", "roll8.7z", "secret.7z", "roll8.tgz", "lone.gz"} {
		b, err := os.ReadFile(filepath.Join("testdata", "archives", n))
		if err != nil {
			t.Fatal(err)
		}
		os.WriteFile(filepath.Join(root, n), b, 0o644)
	}
	call(t, s, ts, "POST", "/api/space/scan", `{"path":`+q(root)+`}`, nil)
	waitJobs(t, s, ts)
	var plan archivePlan
	plan = archivePlan{}
	call(t, s, ts, "GET", "/api/space/archive?path="+urlQuery(root)+"&rel=roll8.zip", "", &plan)
	if plan.Error != "" || plan.Files != 2 || plan.Bytes != 9 || plan.Into != "" {
		t.Fatalf("roll8.zip plan: %+v", plan)
	}
	plan = archivePlan{}
	call(t, s, ts, "GET", "/api/space/archive?path="+urlQuery(root)+"&rel=flat.zip", "", &plan)
	if plan.Error != "" || plan.Files != 2 || plan.Into != "flat" {
		t.Fatalf("flat.zip plan: %+v", plan)
	}
	plan = archivePlan{}
	call(t, s, ts, "GET", "/api/space/archive?path="+urlQuery(root)+"&rel=secret.7z", "", &plan)
	if !plan.Password || plan.Error == "" {
		t.Fatalf("secret.7z should ask for a password: %+v", plan)
	}
	plan = archivePlan{}
	call(t, s, ts, "GET", "/api/space/archive?path="+urlQuery(root)+"&rel=secret.7z&password=pw", "", &plan)
	if plan.Error != "" || plan.Files != 2 {
		t.Fatalf("secret.7z with password: %+v", plan)
	}
	unpack := func(rel, extra string) {
		var r struct{ Job int }
		if code := call(t, s, ts, "POST", "/api/space/unarchive", `{"path":`+q(root)+`,"rel":`+q(rel)+extra+`}`, &r); code != 200 {
			t.Fatalf("%s: %d", rel, code)
		}
		for _, j := range waitJobs(t, s, ts) {
			if j.ID == r.Job && j.State != "ok" {
				t.Fatalf("%s: %s %s", rel, j.State, j.Error)
			}
		}
	}
	unpack("roll8.zip", "")
	if b, _ := os.ReadFile(filepath.Join(root, "Roll8", "b.txt")); string(b) != "twotwo" {
		t.Fatalf("roll8.zip unpacked: %q", b)
	}
	unpack("flat.zip", `,"trash":true`)
	if _, err := os.Stat(filepath.Join(root, "flat", "c.txt")); err != nil {
		t.Fatal(err)
	}
	if _, err := os.Stat(filepath.Join(root, "flat.zip")); err == nil {
		t.Fatal("flat.zip should have gone")
	}
	// The same top folder again: it is already there, so a second lands beside.
	plan = archivePlan{}
	call(t, s, ts, "GET", "/api/space/archive?path="+urlQuery(root)+"&rel=roll8.7z", "", &plan)
	if plan.Into != "" {
		t.Fatalf("7z plan into %q", plan.Into)
	}
	os.RemoveAll(filepath.Join(root, "Roll8"))
	unpack("roll8.7z", "")
	if b, _ := os.ReadFile(filepath.Join(root, "Roll8", "a.txt")); string(b) != "one" {
		t.Fatalf("roll8.7z unpacked: %q", b)
	}
	os.RemoveAll(filepath.Join(root, "Roll8"))
	unpack("secret.7z", `,"password":"pw"`)
	if b, _ := os.ReadFile(filepath.Join(root, "Roll8", "b.txt")); string(b) != "twotwo" {
		t.Fatalf("secret.7z unpacked: %q", b)
	}
	os.RemoveAll(filepath.Join(root, "Roll8"))
	unpack("roll8.tgz", "")
	if b, _ := os.ReadFile(filepath.Join(root, "Roll8", "a.txt")); string(b) != "one" {
		t.Fatalf("tgz unpacked: %q", b)
	}
	plan = archivePlan{}
	call(t, s, ts, "GET", "/api/space/archive?path="+urlQuery(root)+"&rel=lone.gz", "", &plan)
	if plan.Error != "" || plan.Files != 1 || !plan.Unknown || plan.Into != "lone" {
		t.Fatalf("lone.gz plan: %+v", plan)
	}
	unpack("lone.gz", "")
	if b, _ := os.ReadFile(filepath.Join(root, "lone", "lone")); string(b) != "x" {
		t.Fatalf("gz unpacked: %q", b)
	}
	if code := call(t, s, ts, "POST", "/api/space/unarchive", `{"path":`+q(root)+`,"rel":"../etc/passwd"}`, nil); code == 200 {
		t.Fatal("a path outside the place was accepted")
	}
}
