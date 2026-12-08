package catalog

import (
	"path"
	"regexp"
	"sort"
	"strconv"
	"strings"
)

// A RED camera writes a clip as a run of segments, NAME_001.R3D,
// NAME_002.R3D and so on, each a fixed size (2 or 4 GB by camera)
// except the last, which holds whatever was left. Per-file checksums
// can't see a clip that lost a segment: every file that is there is
// fine, the clip just stops early. So a clip is read as one unit: the
// segments must run from 001 with no gaps, and the last one must be
// shorter than a full segment, or the clip's end is missing.

var redSeg = regexp.MustCompile(`(?i)^(.*)_(\d{3})\.r3d$`)

// redSlack is how much shorter than a full segment the last one must be
// to count as the clip's end. Full segments on one card differ by a
// few hundred KB of header.
const redSlack = 4 << 20

// RedProblem is a RED clip that is not whole on a drive.
type RedProblem struct {
	Path     string `json:"path"` // the clip: its folder and name, no segment number
	Segments int    `json:"segments"`
	Missing  []int  `json:"missing,omitempty"` // segment numbers absent before the last one
	NoEnd    bool   `json:"noEnd"`             // the last segment is a full one: the clip's end is missing
	Bytes    int64  `json:"bytes"`
}

// RedCheck is how a drive's RED clips look as units.
type RedCheck struct {
	Clips    int          `json:"clips"`
	Problems []RedProblem `json:"problems"`
}

// Incomplete counts the clips with a problem.
func (c RedCheck) Incomplete() int { return len(c.Problems) }

// redClip is one clip's segments on one drive.
type redClip struct {
	key      string // dir/stem, lower-cased: how copies on other drives are matched
	show     string // dir/stem as written
	mag      string // the folder the clip folder sits in: the card
	segments map[int]int64
	bytes    int64
}

// redClipOf names the clip a segment belongs to: the folder and stem
// (lower-cased, so copies match across drives that differ in case),
// and the segment number.
func redClipOf(p string) (key, show string, seg int, ok bool) {
	m := redSeg.FindStringSubmatch(path.Base(p))
	if m == nil {
		return "", "", 0, false
	}
	n, _ := strconv.Atoi(m[2])
	show = path.Join(path.Dir(p), m[1])
	return strings.ToLower(show), show, n, true
}

func redClips(files []File) map[string]*redClip {
	clips := map[string]*redClip{}
	for _, f := range files {
		key, show, seg, ok := redClipOf(f.Path)
		if !ok {
			continue
		}
		c := clips[key]
		if c == nil {
			dir := path.Dir(f.Path)
			mag := path.Dir(dir)
			if !strings.EqualFold(path.Ext(dir), ".rdc") {
				mag = dir // loose segments: the folder is the card
			}
			c = &redClip{key: key, show: show, mag: mag, segments: map[int]int64{}}
			clips[key] = c
		}
		c.segments[seg] = f.Size
		c.bytes += f.Size
	}
	return clips
}

func (c *redClip) last() int {
	n := 0
	for k := range c.segments {
		if k > n {
			n = k
		}
	}
	return n
}

// CheckRed reads a drive's RED clips as units and lists the ones that
// are not whole.
func CheckRed(files []File) RedCheck {
	clips := redClips(files)
	out := RedCheck{Clips: len(clips), Problems: []RedProblem{}}
	// A full segment's size is learnt from the card: the biggest segment
	// that has another after it. Cards with only one-segment clips learn
	// it from the rest of the drive.
	full := map[string]int64{}
	var driveFull int64
	for _, c := range clips {
		last := c.last()
		for n, sz := range c.segments {
			if n < last && sz > full[c.mag] {
				full[c.mag] = sz
			}
			if n < last && sz > driveFull {
				driveFull = sz
			}
		}
	}
	keys := make([]string, 0, len(clips))
	for k := range clips {
		keys = append(keys, k)
	}
	sort.Strings(keys)
	for _, k := range keys {
		c := clips[k]
		last := c.last()
		pr := RedProblem{Path: c.show, Segments: len(c.segments), Bytes: c.bytes}
		for n := 1; n < last; n++ {
			if _, ok := c.segments[n]; !ok {
				pr.Missing = append(pr.Missing, n)
			}
		}
		fs := full[c.mag]
		if fs == 0 {
			fs = driveFull
		}
		if fs > 0 && c.segments[last] >= fs-redSlack {
			pr.NoEnd = true
		}
		if len(pr.Missing) > 0 || pr.NoEnd {
			out.Problems = append(out.Problems, pr)
		}
	}
	return out
}

// redInfo is what one drive holds of one clip.
type redInfo struct {
	segments int
	whole    bool
}

// redIndex reads every RED clip in the library as a unit: by drive, by
// clip key, how many segments it has and whether it is whole. One
// query over the R3D files, which are a small share of any library.
func (db *DB) redIndex() (map[string]map[string]redInfo, error) {
	rows, err := db.sql.Query(`SELECT drive_id, path, size FROM files WHERE lower(name) LIKE '%.r3d' AND bad_hash IS NULL ORDER BY drive_id, path`)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	byDrive := map[string][]File{}
	for rows.Next() {
		var d string
		var f File
		if err := rows.Scan(&d, &f.Path, &f.Size); err != nil {
			return nil, err
		}
		byDrive[d] = append(byDrive[d], f)
	}
	if err := rows.Err(); err != nil {
		return nil, err
	}
	out := map[string]map[string]redInfo{}
	for d, files := range byDrive {
		m := map[string]redInfo{}
		clips := redClips(files)
		bad := map[string]bool{}
		for _, pr := range CheckRed(files).Problems {
			bad[strings.ToLower(pr.Path)] = true
		}
		for k, c := range clips {
			m[k] = redInfo{segments: len(c.segments), whole: !bad[k]}
		}
		out[d] = m
	}
	return out, nil
}

// redCovers says whether a copy of one segment on another drive counts:
// only when that drive holds the whole clip, with at least as many
// segments as the drive being measured. A partial clip folder is not a
// backup of the segments it happens to hold.
func redCovers(idx map[string]map[string]redInfo, driveID, p string, holderID, holderPath string) bool {
	key, _, _, ok := redClipOf(p)
	if !ok {
		return true
	}
	need := idx[driveID][key].segments
	hk, _, _, ok := redClipOf(holderPath)
	if !ok {
		return false
	}
	h, ok := idx[holderID][hk]
	return ok && h.whole && h.segments >= need
}
