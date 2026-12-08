package catalog

import "testing"

func TestRiskAndStray(t *testing.T) {
	db := openTest(t)
	// RAID: a project folder with two clips, one mirrored on the shuttle;
	// the edit SSD: a proxy (never at risk) and a stray copy of a clip
	// of the project, in a TEMP folder, plus an unrelated clip.
	addDrive(t, db, "RAID", 1000*gb, 400*gb,
		map[string]int64{"TA/Day01/A001_C001.braw": 60 * gb, "TA/Day01/A001_C002.braw": 60 * gb, "TA/Audio/230613_048.wav": 1 * gb, "TA/Docs/notes.txt": 1000},
		map[string]string{"TA/Day01/A001_C001.braw": "aaaa", "TA/Day01/A001_C002.braw": "bbbb", "TA/Audio/230613_048.wav": "cccc"})
	addDrive(t, db, "SHUTTLE", 500*gb, 300*gb,
		map[string]int64{"Day01/A001_C001.braw": 60 * gb},
		map[string]string{"Day01/A001_C001.braw": "aaaa"})
	addDrive(t, db, "EDIT", 500*gb, 100*gb,
		map[string]int64{"Proxies/A001_C002_proxy.mp4": 2 * gb, "11TA_TEMP/A001_C002.braw": 60 * gb, "Other/B009_C004.braw": 30 * gb, "Sound/230613_048.wav": 1 * gb},
		map[string]string{"Proxies/A001_C002_proxy.mp4": "pppp", "Other/B009_C004.braw": "zzzz"})

	cov, _ := db.Coverage("RAID")
	r := RiskFrom(cov)
	// A001_C002 and the wav have no checksummed copy elsewhere; A001_C001
	// is on the shuttle; the text file is not footage.
	if r.Files != 2 || r.Bytes != 61*gb || r.UnknownFiles != 0 {
		t.Fatalf("RAID risk: %+v", r)
	}
	if len(r.Folders) != 2 || r.Folders[0].Path != "TA/Day01" || r.Folders[1].Path != "TA/Audio" {
		t.Fatalf("RAID folders: %+v", r.Folders)
	}
	cov, _ = db.Coverage("EDIT")
	r = RiskFrom(cov)
	// The proxy is left out; B009 is a sole original; the unhashed TEMP
	// clip has a same-name file on RAID so it is likely, not unknown; the
	// unhashed wav too.
	if r.Files != 1 || r.Bytes != 30*gb || r.UnknownFiles != 0 {
		t.Fatalf("EDIT risk: %+v", r)
	}

	p, err := db.CreateProject("TA", 2)
	if err != nil {
		t.Fatal(err)
	}
	if err := db.AddSource(p.ID, "RAID", "TA"); err != nil {
		t.Fatal(err)
	}
	p, _ = db.Project(p.ID)
	groups, err := db.Stray(p)
	if err != nil {
		t.Fatal(err)
	}
	// Outside the project: the shuttle's copy, the TEMP clip, the proxy
	// (same stem) and the stray wav; not B009.
	want := map[string]int{"SHUTTLE\x00Day01": 1, "EDIT\x0011TA_TEMP": 1, "EDIT\x00Proxies": 1, "EDIT\x00Sound": 1}
	if len(groups) != len(want) {
		t.Fatalf("stray: %+v", groups)
	}
	for _, g := range groups {
		if want[g.DriveID+"\x00"+g.Folder] != g.Files {
			t.Fatalf("stray group %+v", g)
		}
	}
}
