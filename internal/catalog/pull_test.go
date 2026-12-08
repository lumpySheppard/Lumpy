package catalog

import (
	"testing"
)

func TestPullPrefersOriginals(t *testing.T) {
	db := openTest(t)
	raid, shuttle := "RAID", "SHUTTLE"
	addDrive(t, db, raid, 100*gb, 50*gb, map[string]int64{
		"01_PROJECTS/TA/Online/A001/A001_C003.braw":   5000,
		"01_PROJECTS/TA/Offline/A001_C003_proxy.mp4":  50,
		"01_PROJECTS/TA/Online/R001.RDC/R001_001.R3D": 3000,
		"01_PROJECTS/TA/Online/R001.RDC/R001_002.R3D": 3000,
	}, nil)
	addDrive(t, db, shuttle, 100*gb, 50*gb, map[string]int64{"Day_02/A002_C001.mov": 7000, "Day_02/A001_C003.braw": 5000}, nil)
	rep, err := db.Pull([]ArchiveRef{{Name: "A001_C003_proxy.mp4"}, {Name: "R001_001.R3D"}, {Name: "A002_C001"}, {Name: "ZZZ_C009.mov"}}, map[string]bool{shuttle: true})
	if err != nil {
		t.Fatal(err)
	}
	if rep.Found != 3 || len(rep.Missing) != 1 || rep.Missing[0] != "ZZZ_C009.mov" {
		t.Fatalf("found %d, missing %v", rep.Found, rep.Missing)
	}
	byName := map[string]PullRef{}
	for _, r := range rep.Refs {
		byName[r.Name] = r
	}
	a := byName["A001_C003_proxy.mp4"]
	// Two originals, equally good: the plugged-in shuttle's comes first;
	// the proxy last. Two drives hold the original.
	if len(a.Hits) != 3 || a.Hits[0].Proxy || a.Hits[0].DriveID != shuttle || !a.Hits[0].Connected || a.Hits[1].Path != "01_PROJECTS/TA/Online/A001/A001_C003.braw" || !a.Hits[2].Proxy || a.Copies != 2 {
		t.Fatalf("proxy ref should find the plugged-in braw first: %+v copies %d", a.Hits, a.Copies)
	}
	if byName["A002_C001"].Copies != 1 {
		t.Fatalf("A002 copies: %+v", byName["A002_C001"])
	}
	r := byName["R001_001.R3D"]
	if len(r.Hits) != 1 || r.Hits[0].Path != "01_PROJECTS/TA/Online/R001.RDC" || r.Hits[0].Files != 2 || r.Hits[0].Bytes != 6000 {
		t.Fatalf("RED clip should be its folder with both chunks: %+v", r.Hits)
	}
	if byName["A002_C001"].Hits[0].DriveID != shuttle {
		t.Fatal("A002 is on the shuttle")
	}
	// Best copies: the braw and A002 on the plugged-in shuttle, the RED
	// clip on the RAID.
	if len(rep.Drives) != 2 || rep.Drives[0].DriveID != shuttle || rep.Drives[0].Clips != 2 || rep.Drives[1].Clips != 1 {
		t.Fatalf("drives: %+v", rep.Drives)
	}
	files, _ := db.PullFiles(raid, "01_PROJECTS/TA/Online/R001.RDC")
	if len(files) != 2 {
		t.Fatalf("RDC files: %d", len(files))
	}
}
