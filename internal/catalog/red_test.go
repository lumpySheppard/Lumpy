package catalog

import (
	"testing"
)

const seg = int64(2150477824) // a full RED segment on a 2 GB-segment camera

func redFiles(dir string, sizes ...int64) map[string]int64 {
	out := map[string]int64{}
	for i, sz := range sizes {
		out[dir+"/"+clipName(dir)+"_"+pad3(i+1)+".R3D"] = sz
	}
	return out
}

func clipName(dir string) string {
	base := dir[len("CARD 1/"):]
	return base[:len(base)-len(".RDC")]
}

func pad3(n int) string {
	s := ""
	for _, d := range []int{n / 100 % 10, n / 10 % 10, n % 10} {
		s += string(rune('0' + d))
	}
	return s
}

func TestCheckRed(t *testing.T) {
	var files []File
	add := func(m map[string]int64) {
		for p, sz := range m {
			files = append(files, File{Path: p, Size: sz})
		}
	}
	add(redFiles("CARD 1/A001_C001.RDC", seg, seg, 700*1e6))  // whole
	add(redFiles("CARD 1/A001_C002.RDC", seg, seg, seg, seg)) // no short end
	add(redFiles("CARD 1/A001_C003.RDC", 400*1e6))            // one short segment: whole
	gap := redFiles("CARD 1/A001_C004.RDC", seg, seg, seg, 100*1e6)
	delete(gap, "CARD 1/A001_C004.RDC/A001_C004_002.R3D")
	add(gap)
	rc := CheckRed(files)
	if rc.Clips != 4 || len(rc.Problems) != 2 {
		t.Fatalf("got %+v", rc)
	}
	if rc.Problems[0].Path != "CARD 1/A001_C002.RDC/A001_C002" || !rc.Problems[0].NoEnd || len(rc.Problems[0].Missing) != 0 {
		t.Fatalf("no-end clip: %+v", rc.Problems[0])
	}
	if rc.Problems[1].Path != "CARD 1/A001_C004.RDC/A001_C004" || rc.Problems[1].NoEnd || len(rc.Problems[1].Missing) != 1 || rc.Problems[1].Missing[0] != 2 {
		t.Fatalf("gap clip: %+v", rc.Problems[1])
	}
	// A single full segment with nothing after it, on a card whose other
	// clips show what a full segment is, has lost its end.
	files = nil
	add(redFiles("CARD 1/B001_C001.RDC", seg, 50*1e6))
	add(redFiles("CARD 1/B001_C002.RDC", seg))
	rc = CheckRed(files)
	if len(rc.Problems) != 1 || rc.Problems[0].Path != "CARD 1/B001_C002.RDC/B001_C002" || !rc.Problems[0].NoEnd {
		t.Fatalf("single full segment: %+v", rc)
	}
	// A card of one-segment clips says nothing about segment size: no
	// clip is flagged.
	files = nil
	add(redFiles("CARD 1/C001_C001.RDC", 900*1e6))
	add(redFiles("CARD 1/C001_C002.RDC", 1200*1e6))
	if rc := CheckRed(files); len(rc.Problems) != 0 || rc.Clips != 2 {
		t.Fatalf("singles: %+v", rc)
	}
}

// A partial copy of a RED clip does not count as a backup of the
// segments it holds, in Coverage and in project health; and a drive
// marked "not a backup" counts for nothing at all.
func TestRedClipsCountWhole(t *testing.T) {
	db := openTest(t)
	whole := redFiles("CARD 1/A001_C001.RDC", seg, seg, 300*1e6)
	hashes := map[string]string{}
	for p := range whole {
		hashes[p] = "h" + p[len(p)-7:len(p)-4]
	}
	addDrive(t, db, "CARD", 500*gb, 10*gb, whole, hashes)
	// RAID has the whole clip; SHUTTLE lost the last segment; EDIT has
	// the whole clip but is not a backup.
	addDrive(t, db, "RAID", 1000*gb, 400*gb, whole, hashes)
	part := map[string]int64{}
	ph := map[string]string{}
	for p, sz := range whole {
		if p[len(p)-7:len(p)-4] != "003" {
			part[p], ph[p] = sz, hashes[p]
		}
	}
	addDrive(t, db, "SHUTTLE", 500*gb, 100*gb, part, ph)
	addDrive(t, db, "EDIT", 500*gb, 100*gb, whole, hashes)
	if err := db.SetLabels("EDIT", Labels{NotBackup: true}); err != nil {
		t.Fatal(err)
	}

	cov, err := db.Coverage("CARD")
	if err != nil {
		t.Fatal(err)
	}
	for _, c := range cov {
		if len(c.Copies) != 1 || c.Copies[0].DriveID != "RAID" {
			t.Fatalf("%s: copies %+v, want RAID only", c.Path, c.Copies)
		}
	}
	b, _ := db.Backups("CARD", 1)
	if b.Red.Clips != 1 || len(b.Red.Problems) != 0 {
		t.Fatalf("card red check: %+v", b.Red)
	}
	bs, _ := db.Backups("SHUTTLE", 1)
	if len(bs.Red.Problems) != 1 || !bs.Red.Problems[0].NoEnd {
		t.Fatalf("shuttle red check: %+v", bs.Red)
	}

	h, err := db.ProjectHealth(whole_("CARD"), 2)
	if err != nil {
		t.Fatal(err)
	}
	// CARD + RAID: backed up twice. SHUTTLE's partial clip and EDIT's
	// not-a-backup copy add nothing.
	if h.Backed != 3 || h.Short != 0 || h.Sole != 0 {
		t.Fatalf("health: %+v", h)
	}
	h3, _ := db.ProjectHealth(whole_("CARD"), 3)
	if h3.Short != 3 || h3.Backed != 0 {
		t.Fatalf("target 3: %+v", h3)
	}
	// The project's own folder on SHUTTLE: the clip is not whole there.
	hs, _ := db.ProjectHealth(whole_("SHUTTLE"), 1)
	if hs.Red.Clips != 1 || len(hs.Red.Problems) != 1 || !hs.Red.Problems[0].NoEnd || hs.Red.Problems[0].Segments != 2 {
		t.Fatalf("shuttle project red: %+v", hs.Red)
	}
	// Measured from SHUTTLE, its two segments are on RAID and CARD in
	// whole clips: backed up, even though SHUTTLE itself is partial.
	if hs.Backed != 2 {
		t.Fatalf("shuttle health: %+v", hs)
	}
}

func whole_(ids ...string) []Source { return whole(ids...) }
