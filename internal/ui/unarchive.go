package ui

import (
	"archive/tar"
	"archive/zip"
	"compress/bzip2"
	"compress/gzip"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net/http"
	"os"
	"path"
	"path/filepath"
	"sort"
	"strings"
	"time"

	"github.com/bodgit/sevenzip"
	"github.com/nwaples/rardecode/v2"
	"github.com/ulikunitz/xz"

	"github.com/lumpysheppard/lumpy/internal/job"
)

// Unpacking archives: zip, 7z, rar, tar and its gzip, bzip2 and xz
// forms, and a lone gzip file, all in Go, so the iPad, whose Files app
// opens none but zip, can open what a lab or a client sends. The
// archive is looked into first; what comes out lands beside it, in a
// folder of its name unless it already carries one.

// archiveKind says which kind of archive a name is, or "".
func archiveKind(name string) string {
	low := strings.ToLower(name)
	switch {
	case strings.HasSuffix(low, ".tar.gz"), strings.HasSuffix(low, ".tgz"):
		return "tar.gz"
	case strings.HasSuffix(low, ".tar.bz2"), strings.HasSuffix(low, ".tbz"), strings.HasSuffix(low, ".tbz2"):
		return "tar.bz2"
	case strings.HasSuffix(low, ".tar.xz"), strings.HasSuffix(low, ".txz"):
		return "tar.xz"
	case strings.HasSuffix(low, ".tar"):
		return "tar"
	case strings.HasSuffix(low, ".zip"):
		return "zip"
	case strings.HasSuffix(low, ".7z"):
		return "7z"
	case strings.HasSuffix(low, ".rar"):
		return "rar"
	case strings.HasSuffix(low, ".gz"), strings.HasSuffix(low, ".bz2"), strings.HasSuffix(low, ".xz"):
		return "single"
	}
	return ""
}

// archiveStem is the name an archive's folder takes.
func archiveStem(name string) string {
	low := strings.ToLower(name)
	for _, s := range []string{".tar.gz", ".tar.bz2", ".tar.xz", ".tgz", ".tbz2", ".tbz", ".txz", ".tar", ".zip", ".7z", ".rar", ".gz", ".bz2", ".xz"} {
		if strings.HasSuffix(low, s) {
			return name[:len(name)-len(s)]
		}
	}
	return name
}

type archiveEntry struct {
	Name  string `json:"name"` // with / between folders
	Size  int64  `json:"size"`
	Dir   bool   `json:"dir,omitempty"`
	Mtime int64  `json:"mtime,omitempty"`
}

var errNeedsPassword = errors.New("needs a password")
var errBadPassword = errors.New("wrong password")

// eachEntry walks an archive, calling fn with each entry and a way to
// read it; a nil open means a folder. Skipped: the Finder's __MACOSX
// and .DS_Store, and any name that would leave the folder.
func eachEntry(full, kind, password string, fn func(e archiveEntry, open func() (io.ReadCloser, error)) error) error {
	clean := func(name string) (string, bool) {
		name = strings.ReplaceAll(name, "\\", "/")
		name = strings.TrimPrefix(name, "./")
		if name == "" || strings.HasPrefix(name, "__MACOSX") || path.Base(name) == ".DS_Store" {
			return "", false
		}
		p := path.Clean("/" + name)
		if p == "/" {
			return "", false
		}
		return p[1:], true
	}
	switch kind {
	case "zip":
		zr, err := zip.OpenReader(full)
		if err != nil {
			return fmt.Errorf("not a zip Lumpy can read: %v", err)
		}
		defer zr.Close()
		for _, f := range zr.File {
			name, ok := clean(f.Name)
			if !ok {
				continue
			}
			if f.Flags&0x1 != 0 { // encrypted
				return fmt.Errorf("%s is password-protected; zips with a password cannot be unpacked here yet", path.Base(name))
			}
			e := archiveEntry{Name: name, Size: int64(f.UncompressedSize64), Dir: f.FileInfo().IsDir(), Mtime: f.Modified.Unix()}
			var open func() (io.ReadCloser, error)
			if !e.Dir {
				open = f.Open
			}
			if err := fn(e, open); err != nil {
				return err
			}
		}
		return nil
	case "7z":
		zr, err := sevenzip.OpenReaderWithPassword(full, password)
		if err != nil {
			if password == "" && strings.Contains(err.Error(), "password") {
				return errNeedsPassword
			}
			return fmt.Errorf("not a 7z Lumpy can read: %v", err)
		}
		defer zr.Close()
		for _, f := range zr.File {
			name, ok := clean(f.Name)
			if !ok {
				continue
			}
			e := archiveEntry{Name: name, Size: int64(f.UncompressedSize), Dir: f.FileInfo().IsDir(), Mtime: f.Modified.Unix()}
			var open func() (io.ReadCloser, error)
			if !e.Dir {
				open = f.Open
			}
			if err := fn(e, open); err != nil {
				return sevenzipErr(err, password)
			}
		}
		return nil
	case "rar":
		var opts []rardecode.Option
		if password != "" {
			opts = append(opts, rardecode.Password(password))
		}
		rr, err := rardecode.OpenReader(full, opts...)
		if err != nil {
			if errors.Is(err, rardecode.ErrArchiveEncrypted) {
				return errNeedsPassword
			}
			if errors.Is(err, rardecode.ErrBadPassword) {
				return errBadPassword
			}
			return fmt.Errorf("not a rar Lumpy can read: %v", err)
		}
		defer rr.Close()
		for {
			h, err := rr.Next()
			if err == io.EOF {
				return nil
			}
			if err != nil {
				if errors.Is(err, rardecode.ErrArchiveEncrypted) {
					return errNeedsPassword
				}
				if errors.Is(err, rardecode.ErrBadPassword) {
					return errBadPassword
				}
				return err
			}
			name, ok := clean(h.Name)
			if !ok {
				continue
			}
			if h.Encrypted && password == "" {
				return errNeedsPassword
			}
			e := archiveEntry{Name: name, Size: h.UnPackedSize, Dir: h.IsDir, Mtime: h.ModificationTime.Unix()}
			var open func() (io.ReadCloser, error)
			if !e.Dir {
				open = func() (io.ReadCloser, error) { return io.NopCloser(rr), nil }
			}
			if err := fn(e, open); err != nil {
				return err
			}
		}
	case "tar", "tar.gz", "tar.bz2", "tar.xz", "single":
		f, err := os.Open(full)
		if err != nil {
			return err
		}
		defer f.Close()
		var r io.Reader = f
		low := strings.ToLower(full)
		switch {
		case kind == "tar.gz" || (kind == "single" && strings.HasSuffix(low, ".gz")):
			gz, err := gzip.NewReader(f)
			if err != nil {
				return fmt.Errorf("not gzip Lumpy can read: %v", err)
			}
			defer gz.Close()
			r = gz
		case kind == "tar.bz2" || (kind == "single" && strings.HasSuffix(low, ".bz2")):
			r = bzip2.NewReader(f)
		case kind == "tar.xz" || (kind == "single" && strings.HasSuffix(low, ".xz")):
			xr, err := xz.NewReader(f)
			if err != nil {
				return fmt.Errorf("not xz Lumpy can read: %v", err)
			}
			r = xr
		}
		if kind == "single" {
			st, _ := f.Stat()
			e := archiveEntry{Name: archiveStem(filepath.Base(full)), Size: -1}
			if st != nil {
				e.Mtime = st.ModTime().Unix()
			}
			return fn(e, func() (io.ReadCloser, error) { return io.NopCloser(r), nil })
		}
		tr := tar.NewReader(r)
		for {
			h, err := tr.Next()
			if err == io.EOF {
				return nil
			}
			if err != nil {
				return fmt.Errorf("not a tar Lumpy can read: %v", err)
			}
			if h.Typeflag != tar.TypeReg && h.Typeflag != tar.TypeDir {
				continue
			}
			name, ok := clean(h.Name)
			if !ok {
				continue
			}
			e := archiveEntry{Name: name, Size: h.Size, Dir: h.Typeflag == tar.TypeDir, Mtime: h.ModTime.Unix()}
			var open func() (io.ReadCloser, error)
			if !e.Dir {
				open = func() (io.ReadCloser, error) { return io.NopCloser(tr), nil }
			}
			if err := fn(e, open); err != nil {
				return err
			}
		}
	}
	return fmt.Errorf("not an archive Lumpy can unpack")
}

// sevenzipErr turns the 7z library's read errors into the password
// errors when encryption is involved: a wrong or missing password
// shows as garbage that fails its checksum or its decoder.
func sevenzipErr(err error, password string) error {
	var re sevenzip.ReadError
	low := strings.ToLower(err.Error())
	if (errors.As(err, &re) && re.Encrypted) || strings.Contains(low, "password") || strings.Contains(low, "checksum") || strings.Contains(low, "lzma") {
		if password == "" {
			return errNeedsPassword
		}
		return errBadPassword
	}
	return err
}

// archivePlan is what unpacking would do: the entries (a few thousand
// at most), the total, and where it would land.
type archivePlan struct {
	Kind     string         `json:"kind"`
	Entries  []archiveEntry `json:"entries"`
	Files    int            `json:"files"`
	Folders  int            `json:"folders"`
	Bytes    int64          `json:"bytes"`
	Unknown  bool           `json:"unknown,omitempty"` // the size is not recorded (a lone gzip)
	Into     string         `json:"into"`              // the folder, relative to the place
	Password bool           `json:"password,omitempty"`
	Error    string         `json:"error,omitempty"`
}

// planArchive looks inside and decides the destination: the archive's
// own folder when everything in it sits under one top folder, else a
// new folder named after the archive (a numbered one if that exists).
func planArchive(root, rel, password string) archivePlan {
	kind := archiveKind(rel)
	p := archivePlan{Kind: kind}
	if kind == "" {
		p.Error = "not an archive Lumpy can unpack"
		return p
	}
	full := filepath.Join(root, filepath.FromSlash(rel))
	tops := map[string]bool{}
	err := eachEntry(full, kind, password, func(e archiveEntry, open func() (io.ReadCloser, error)) error {
		if e.Dir {
			p.Folders++
		} else {
			p.Files++
			if e.Size < 0 {
				p.Unknown = true
			} else {
				p.Bytes += e.Size
			}
		}
		top := e.Name
		if i := strings.Index(top, "/"); i >= 0 {
			top = top[:i]
		} else if !e.Dir {
			top = "" // a file at the top: no single folder
		}
		tops[top] = true
		if len(p.Entries) < 3000 {
			p.Entries = append(p.Entries, e)
		}
		return nil
	})
	// A 7z lists its names without the password; the first file's
	// bytes tell whether one is needed.
	if err == nil && kind == "7z" && p.Files > 0 {
		probed := false
		err = eachEntry(full, kind, password, func(e archiveEntry, open func() (io.ReadCloser, error)) error {
			if e.Dir || probed {
				return nil
			}
			probed = true
			rc, err := open()
			if err != nil {
				return err
			}
			defer rc.Close()
			_, err = io.Copy(io.Discard, io.LimitReader(rc, 4<<20))
			return err
		})
	}
	if err != nil {
		if errors.Is(err, errNeedsPassword) {
			p.Password = true
			p.Error = "This archive needs a password."
		} else if errors.Is(err, errBadPassword) {
			p.Password = true
			p.Error = "That is not the password."
		} else {
			p.Error = err.Error()
		}
		return p
	}
	dir := path.Dir(rel)
	if dir == "." {
		dir = ""
	}
	single := len(tops) == 1 && !tops[""]
	if single {
		p.Into = dir
	} else {
		stem := archiveStem(path.Base(rel))
		into := path.Join(dir, stem)
		for i := 2; ; i++ {
			if _, err := os.Lstat(filepath.Join(root, filepath.FromSlash(into))); err != nil {
				break
			}
			into = path.Join(dir, fmt.Sprintf("%s %d", stem, i))
		}
		p.Into = into
	}
	if p.Entries == nil {
		p.Entries = []archiveEntry{}
	}
	sort.SliceStable(p.Entries, func(i, j int) bool { return natLess(p.Entries[i].Name, p.Entries[j].Name) })
	return p
}

// spaceArchive is GET /api/space/archive?path=&rel=&password=: a look
// inside an archive, and where unpacking would put it.
func (s *Server) spaceArchive(w http.ResponseWriter, r *http.Request) (any, error) {
	root := filepath.Clean(r.URL.Query().Get("path"))
	rel := strings.Trim(r.URL.Query().Get("rel"), "/")
	if _, err := insidePlace(root, rel); err != nil {
		return nil, err
	}
	return planArchive(root, rel, r.URL.Query().Get("password")), nil
}

// spaceUnarchive is POST /api/space/unarchive {path, rel, password,
// trash}: unpacks the archive beside itself, as a job, and with trash
// puts the archive in the Trash once everything is out.
func (s *Server) spaceUnarchive(w http.ResponseWriter, r *http.Request) (any, error) {
	var body struct {
		Path     string `json:"path"`
		Rel      string `json:"rel"`
		Password string `json:"password"`
		Trash    bool   `json:"trash"`
	}
	if err := json.NewDecoder(r.Body).Decode(&body); err != nil {
		return nil, badRequest("bad request: %v", err)
	}
	root := filepath.Clean(body.Path)
	rel := strings.Trim(body.Rel, "/")
	full, err := insidePlace(root, rel)
	if err != nil {
		return nil, err
	}
	plan := planArchive(root, rel, body.Password)
	if plan.Error != "" {
		return nil, badRequest("%s", plan.Error)
	}
	into := filepath.Join(root, filepath.FromSlash(plan.Into))
	name := path.Base(rel)
	j := s.jobs.Start("unpack", "Unpack "+name, "", "", func(ctx context.Context, rep *job.Report) error {
		rep.Info("Unpacking %s into %s…", name, plan.Into)
		var done int64
		files := 0
		err := eachEntry(full, plan.Kind, body.Password, func(e archiveEntry, open func() (io.ReadCloser, error)) error {
			if ctx.Err() != nil {
				return ctx.Err()
			}
			dest := filepath.Join(into, filepath.FromSlash(e.Name))
			if !strings.HasPrefix(dest, into+string(filepath.Separator)) && dest != into {
				return fmt.Errorf("%s would land outside the folder", e.Name)
			}
			if e.Dir {
				return os.MkdirAll(dest, 0o755)
			}
			if err := os.MkdirAll(filepath.Dir(dest), 0o755); err != nil {
				return err
			}
			src, err := open()
			if err != nil {
				return fmt.Errorf("%s: %v", e.Name, err)
			}
			defer src.Close()
			out, err := os.OpenFile(dest, os.O_CREATE|os.O_WRONLY|os.O_TRUNC, 0o644)
			if err != nil {
				return err
			}
			n, err := io.Copy(out, src)
			out.Close()
			if err != nil {
				os.Remove(dest)
				if plan.Kind == "7z" && strings.Contains(strings.ToLower(err.Error()), "checksum") {
					return fmt.Errorf("%s: that is not the password, or the archive is damaged", e.Name)
				}
				return fmt.Errorf("%s: %v", e.Name, err)
			}
			if e.Mtime > 0 {
				t := time.Unix(e.Mtime, 0)
				os.Chtimes(dest, t, t)
			}
			done += n
			files++
			if files%25 == 0 {
				rep.Detail("  %s files · %s · %s", fmtInt(int64(files)), job.Bytes(done), e.Name)
			}
			return nil
		})
		if err != nil {
			return err
		}
		rep.Info("%d files · %s unpacked into %s", files, job.Bytes(done), plan.Into)
		if body.Trash {
			if err := job.TrashPaths([]string{full}); err != nil {
				rep.Warn("the archive could not go to the Trash: %v", err)
			} else {
				rep.Info("%s moved to the Trash", name)
			}
		}
		s.measure(root)
		return nil
	})
	return map[string]any{"job": j.ID, "into": plan.Into}, nil
}
