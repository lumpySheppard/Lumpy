package main

import (
	"context"
	"fmt"
	"os"
	"path"
	"path/filepath"
	"sort"
	"strings"
	"time"

	"github.com/lumpysheppard/lumpy/internal/catalog"
	"github.com/lumpysheppard/lumpy/internal/edit"
	"github.com/lumpysheppard/lumpy/internal/job"
	"github.com/lumpysheppard/lumpy/internal/volume"
)

// pullCmd is `lumpy pull EXPORT... [--to FOLDER] [--name NAME]
// [--min N]`: the app's Pull shots for the terminal. Each export (an
// FCPXML, Premiere XML, EDL or a list of clip names) is read, every
// clip's best copy across the library is listed, and with --to the
// copies are made, one transfer per source drive, each under a folder
// named after the drive it came from. --min N pulls only the clips
// with fewer than N copies as camera originals.
func pullCmd(ctx context.Context, c *cmdCtx) error {
	var refs []catalog.ArchiveRef
	for _, pth := range c.args {
		data, err := os.ReadFile(pth)
		if err != nil {
			return err
		}
		rs, kind, skipped, err := edit.ParseReport(filepath.Base(pth), data)
		if err != nil {
			return err
		}
		for _, x := range rs {
			refs = append(refs, catalog.ArchiveRef{Name: x.Name, Path: x.Path})
		}
		c.r.Info("%s: %s, %d clip%s", filepath.Base(pth), kind, len(rs), plural(len(rs)))
		for _, line := range skipped {
			c.r.Warn("skipped (not a clip name): %s", line)
		}
	}
	if len(refs) == 0 {
		return usageErr("lumpy pull EXPORT... [--to FOLDER] [--name NAME] [--min N]")
	}
	mounted := map[string]*volume.Volume{}
	connected := map[string]bool{}
	if vols, err := volume.Mounted(); err == nil {
		for _, v := range vols {
			mounted[v.ID] = v
			connected[v.ID] = true
		}
	}
	rep, err := c.db.Pull(refs, connected)
	if err != nil {
		return err
	}
	titles := map[string]string{}
	if ds, err := c.db.Drives(); err == nil {
		for _, d := range ds {
			titles[d.ID] = d.Title()
		}
	}
	// --min N: only the clips that have fewer than N copies.
	minCopies := 0
	if c.min > 1 {
		minCopies = c.min
	}
	var picks []catalog.PullRef
	for _, r := range rep.Refs {
		if len(r.Hits) == 0 {
			continue
		}
		if minCopies > 0 && r.Copies >= minCopies {
			continue
		}
		picks = append(picks, r)
	}
	c.r.Info("%d of %d clips found%s", rep.Found, len(rep.Refs), map[bool]string{true: fmt.Sprintf(", %d with fewer than %d copies", len(picks), minCopies), false: ""}[minCopies > 0])
	for _, name := range rep.Missing {
		c.r.Warn("not in the library: %s", name)
	}
	var total int64
	byDrive := map[string][]catalog.PullRef{}
	var order []string
	for _, r := range picks {
		h := r.Hits[0]
		flags := []string{}
		if h.Proxy {
			flags = append(flags, "proxy only")
		}
		if h.Partial {
			flags = append(flags, "partial RED clip")
		}
		if !connected[h.DriveID] {
			flags = append(flags, "not plugged in")
		}
		c.r.Info("  %-40s %s › %s  %s  %d cop%s%s", r.Name, titles[h.DriveID], h.Path, job.Bytes(h.Bytes), r.Copies, map[bool]string{true: "y", false: "ies"}[r.Copies == 1], map[bool]string{true: "  (" + strings.Join(flags, ", ") + ")", false: ""}[len(flags) > 0])
		total += h.Bytes
		if _, ok := byDrive[h.DriveID]; !ok {
			order = append(order, h.DriveID)
		}
		byDrive[h.DriveID] = append(byDrive[h.DriveID], r)
	}
	c.r.Info("%s in %d clip%s across %d drive%s", job.Bytes(total), len(picks), plural(len(picks)), len(byDrive), plural(len(byDrive)))
	if c.to == "" {
		if len(picks) > 0 {
			c.r.Info("add --to FOLDER to copy them")
		}
		return nil
	}

	dest := filepath.Clean(c.to)
	st, err := os.Stat(dest)
	if err != nil || !st.IsDir() {
		return fmt.Errorf("%s is not a folder", dest)
	}
	dv, err := volume.Of(dest)
	if err != nil {
		return fmt.Errorf("%s is not on a drive Lumpy can see: %v", dest, err)
	}
	rel, err := filepath.Rel(dv.Mount, dest)
	if err != nil || strings.HasPrefix(rel, "..") {
		return fmt.Errorf("%s is not inside %s", dest, dv.Name)
	}
	name := c.name
	if strings.TrimSpace(name) == "" {
		name = "Pull " + time.Now().Format("2006-01-02")
	}
	name = strings.Map(func(r rune) rune {
		if r == '/' || r == ':' {
			return '-'
		}
		return r
	}, name)
	base := filepath.ToSlash(filepath.Join(rel, name))
	if rel == "." {
		base = name
	}
	// Room for all of it before any of it starts.
	var need int64
	plans := map[string][]catalog.PlanFile{}
	for _, id := range order {
		if id == dv.ID {
			c.r.Info("%d clip%s already on %s: left where they are", len(byDrive[id]), plural(len(byDrive[id])), dv.Name)
			continue
		}
		for _, r := range byDrive[id] {
			files, err := c.db.PullFiles(id, r.Hits[0].Path)
			if err != nil {
				return err
			}
			for _, f := range files {
				plans[id] = append(plans[id], catalog.PlanFile{Path: f.Path, Dest: f.Path, Size: f.Size, XXH64: f.XXH64})
				need += f.Size
			}
		}
	}
	const reserve = 2 << 30
	if need > dv.Free-reserve {
		return fmt.Errorf("the pull needs %s and %s has %s free (keeping %s spare)", job.Bytes(need), dv.Name, job.Bytes(dv.Free), job.Bytes(reserve))
	}
	ids := make([]string, 0, len(plans))
	for id := range plans {
		ids = append(ids, id)
	}
	sort.Strings(ids)
	var failed []string
	for _, id := range ids {
		src := mounted[id]
		if src == nil {
			c.r.Warn("%s is not plugged in: %d clip%s left for later", titles[id], len(byDrive[id]), plural(len(byDrive[id])))
			continue
		}
		folder := path.Join(base, strings.ReplaceAll(titles[id], "/", "-"))
		c.r.Info("pulling %d file%s (%s) from %s into %s", len(plans[id]), plural(len(plans[id])), job.Bytes(sumSizes(plans[id])), titles[id], filepath.Join(dv.Mount, folder))
		if err := job.Transfer(ctx, job.TransferOptions{Source: src, Dest: dv, Folder: folder, Files: plans[id],
			Meta: job.Meta{Version: version, Hostname: c.host}, Library: c.db, SkipSourceVerify: c.noSourceCheck}, c.r); err != nil {
			if ctx.Err() != nil {
				return err
			}
			failed = append(failed, titles[id]+": "+err.Error())
		}
	}
	if len(failed) > 0 {
		return fmt.Errorf("%s", strings.Join(failed, "; "))
	}
	return nil
}

func sumSizes(fs []catalog.PlanFile) int64 {
	var n int64
	for _, f := range fs {
		n += f.Size
	}
	return n
}

func plural(n int) string {
	if n == 1 {
		return ""
	}
	return "s"
}
