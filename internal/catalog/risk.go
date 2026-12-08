package catalog

import (
	"path"
	"sort"
	"strings"

	"github.com/lumpysheppard/lumpy/internal/media"
)

// Footage at risk: camera originals that exist on one drive only,
// wherever they sit, whatever project they belong to. Project health
// only sees the folders a project names; this sees every drive.

// RiskFolder is one folder's share of a drive's single-copy originals.
type RiskFolder struct {
	Path  string `json:"path"`
	Files int    `json:"files"`
	Bytes int64  `json:"bytes"`
}

// RiskSummary is a drive's camera originals with no copy anywhere.
type RiskSummary struct {
	Files int   `json:"files"` // checksummed originals with no copy elsewhere
	Bytes int64 `json:"bytes"`
	// Unknown originals have no checksum and nothing like them elsewhere:
	// at risk until proven otherwise.
	UnknownFiles int          `json:"unknownFiles"`
	UnknownBytes int64        `json:"unknownBytes"`
	Folders      []RiskFolder `json:"folders"` // largest first, the top twelve
}

// riskFolder is where a file is grouped: its first two folders, or
// its folder when shallower.
func riskFolder(p string) string {
	parts := strings.Split(p, "/")
	if len(parts) <= 2 {
		return path.Dir(p)
	}
	return parts[0] + "/" + parts[1]
}

// RiskFrom reads a drive's coverage for originals with one copy.
func RiskFrom(cov []Coverage) *RiskSummary {
	r := &RiskSummary{Folders: []RiskFolder{}}
	byFolder := map[string]*RiskFolder{}
	for _, c := range cov {
		if !media.Probable(c.Path) || proxyish(c.Path) || c.BadHash != "" {
			continue
		}
		if k := media.KindOf(c.Path); k == media.Image && !isRawStill(c.Path) {
			continue // stills from a photo library are not camera originals
		}
		sole := c.XXH64 != "" && len(c.Copies) == 0
		unknown := c.XXH64 == "" && len(c.Likely) == 0
		if !sole && !unknown {
			continue
		}
		if sole {
			r.Files++
			r.Bytes += c.Size
		} else {
			r.UnknownFiles++
			r.UnknownBytes += c.Size
		}
		k := riskFolder(c.Path)
		f := byFolder[k]
		if f == nil {
			f = &RiskFolder{Path: k}
			byFolder[k] = f
		}
		f.Files++
		f.Bytes += c.Size
	}
	for _, f := range byFolder {
		r.Folders = append(r.Folders, *f)
	}
	sort.Slice(r.Folders, func(i, j int) bool { return r.Folders[i].Bytes > r.Folders[j].Bytes })
	if len(r.Folders) > 12 {
		r.Folders = r.Folders[:12]
	}
	return r
}

// isRawStill says whether a still is a camera raw (worth guarding) and
// not a JPEG from a phone.
func isRawStill(p string) bool {
	switch strings.ToLower(path.Ext(p)) {
	case ".dng", ".cr2", ".cr3", ".arw", ".raf", ".nef", ".orf", ".rw2":
		return true
	}
	return false
}

// StrayGroup is a folder outside a project's own folders that holds
// clips the project has: by clip name, or by camera reel.
type StrayGroup struct {
	DriveID string   `json:"driveId"`
	Folder  string   `json:"folder"`
	Files   int      `json:"files"`
	Bytes   int64    `json:"bytes"`
	ByReel  int      `json:"byReel"` // matched by reel only, no clip of that name in the project
	Sample  []string `json:"sample"` // a few file names
}

// Stray finds, across every drive, media outside the project's folders
// whose clip name (proxy suffix aside) or camera reel is one the
// project has. The 26 Nov shoot that was never added, a TEMP folder on
// the edit drive: footage that belongs to the project and isn't
// counted by it.
func (db *DB) Stray(p *Project) ([]StrayGroup, error) {
	inside := func(driveID, pth string) bool {
		for _, s := range p.Sources {
			if s.DriveID != driveID {
				continue
			}
			if s.Folder == "" || pth == s.Folder || strings.HasPrefix(pth, s.Folder+"/") {
				return true
			}
		}
		return false
	}
	// What the project has: every clip name in its folders, and the
	// camera reels of the clips that have been read for metadata.
	stems := map[string]bool{}
	reels := map[string]bool{}
	for _, src := range p.Sources {
		rows, err := db.under(src)
		if err != nil {
			return nil, err
		}
		for _, f := range rows {
			if media.Probable(f.name) && !src.Excludes(f.p) {
				stems[proxySuffix.ReplaceAllString(clipStem(f.name), "")] = true
			}
		}
	}
	if own, err := db.ListMedia(MediaFilter{Project: p, Limit: 200000}); err == nil {
		for _, m := range own {
			if r := strings.TrimSpace(strings.ToLower(m.Reel)); len(r) >= 3 {
				reels[r] = true
			}
		}
	}
	if len(stems) == 0 {
		return []StrayGroup{}, nil
	}
	// Reels, from the media table: clips probed for metadata.
	byReel := map[string]bool{}
	if len(reels) > 0 {
		rows, err := db.sql.Query(`SELECT drive_id, path, reel FROM media WHERE reel != ''`)
		if err != nil {
			return nil, err
		}
		for rows.Next() {
			var d, pth, reel string
			if err := rows.Scan(&d, &pth, &reel); err != nil {
				rows.Close()
				return nil, err
			}
			if reels[strings.ToLower(strings.TrimSpace(reel))] {
				byReel[d+"\x00"+pth] = true
			}
		}
		rows.Close()
	}
	rows, err := db.sql.Query(`SELECT drive_id, path, name, size FROM files ORDER BY drive_id, path`)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	groups := map[string]*StrayGroup{}
	for rows.Next() {
		var d, pth, name string
		var size int64
		if err := rows.Scan(&d, &pth, &name, &size); err != nil {
			return nil, err
		}
		if !media.Probable(name) || inside(d, pth) {
			continue
		}
		byName := stems[proxySuffix.ReplaceAllString(clipStem(name), "")]
		reel := byReel[d+"\x00"+pth]
		if !byName && !reel {
			continue
		}
		k := d + "\x00" + riskFolder(pth)
		g := groups[k]
		if g == nil {
			g = &StrayGroup{DriveID: d, Folder: riskFolder(pth), Sample: []string{}}
			groups[k] = g
		}
		g.Files++
		g.Bytes += size
		if !byName {
			g.ByReel++
		}
		if len(g.Sample) < 4 {
			g.Sample = append(g.Sample, name)
		}
	}
	if err := rows.Err(); err != nil {
		return nil, err
	}
	out := make([]StrayGroup, 0, len(groups))
	for _, g := range groups {
		out = append(out, *g)
	}
	sort.Slice(out, func(i, j int) bool { return out[i].Bytes > out[j].Bytes })
	return out, nil
}
