// Package ui serves Lumpy's app interface: a local web page and JSON API
// on 127.0.0.1, shown in Lumpy.app's window or a browser.
package ui

import (
	"context"
	"crypto/rand"
	"embed"
	"encoding/csv"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io/fs"
	"net"
	"net/http"
	"os"
	"path/filepath"
	"sort"
	"strconv"
	"strings"
	"sync"
	"time"

	"github.com/lumpysheppard/lumpy/internal/agent"
	"github.com/lumpysheppard/lumpy/internal/catalog"
	"github.com/lumpysheppard/lumpy/internal/job"
	"github.com/lumpysheppard/lumpy/internal/media"
	"github.com/lumpysheppard/lumpy/internal/smart"
	"github.com/lumpysheppard/lumpy/internal/volume"
)

//go:embed web
var webFS embed.FS

// Server is the app's backend.
type Server struct {
	db       *catalog.DB
	lockPath string
	meta     job.Meta
	token    string
	jobs     Jobs
	addr     string
	// App is set when Lumpy.app runs the engine: the app posts the
	// notifications itself.
	App bool
	// Mobile is Lumpy for iPad: no drives, no agent, the Space tab over
	// the folders the app was granted.
	Mobile bool

	pub     publisher
	pubDone chan struct{}
	upd     updater
	awk     awake

	mu         sync.Mutex
	vols       []*volume.Volume
	volsAt     time.Time
	cacheKey   string
	summary    map[string]*driveExtra
	summaryAt  time.Time
	refreshing bool
	states     map[string]map[string]catalog.FileState // backup state per drive, until the library changes
	healths    map[int64]*healthEntry                  // project health, until the library changes

	cardMu   sync.Mutex
	cardSeen map[string]string // capture volume id -> mount it was last offered at
	offers   map[string]*cardOffer

	archMu   sync.Mutex
	archives map[string]*archiveRun // archive analyses waiting to be applied
	pulls    map[string]*pullRun    // pull analyses waiting to be copied
	tidies   map[int64][]pullPath   // where the last tidy-up put each project's files
	spc      spaceStore             // measured disks, for the Space tab
}

type driveExtra struct {
	topFolders []string
	topFiles   []string
	backups    *catalog.BackupSummary
	risk       *catalog.RiskSummary
}

// New returns a server over the library db. lockPath is the agent lock,
// shared so the app and the launchd agent never log a drive at once.
func New(db *catalog.DB, lockPath string, meta job.Meta) *Server {
	b := make([]byte, 16)
	rand.Read(b)
	s := &Server{db: db, lockPath: lockPath, meta: meta, token: hex.EncodeToString(b), summary: map[string]*driveExtra{},
		pub: publisher{wake: make(chan struct{}, 1)}, pubDone: make(chan struct{})}
	// The status page is refreshed after each job, so coworkers see a
	// finished offload or check within moments.
	s.jobs.Notify = s.notifyText
	s.jobs.OnDone = func(j *Job) {
		go s.publishOnce(context.Background(), false)
		go s.notifyDone(j)
	}
	job.ApplyPrefs(db.Prefs())
	return s
}

// Listen starts serving on 127.0.0.1:port (0 picks a free port) and
// returns the URL to open, which carries the access token.
func (s *Server) Listen(port int) (string, *http.Server, net.Listener, error) {
	ln, err := net.Listen("tcp", "127.0.0.1:"+strconv.Itoa(port))
	if err != nil {
		return "", nil, nil, err
	}
	s.addr = ln.Addr().String()
	srv := &http.Server{Handler: s.Handler(), ReadHeaderTimeout: 10 * time.Second}
	return "http://" + s.addr + "/#t=" + s.token, srv, ln, nil
}

// WatchMobile is Watch for the iPad: nothing to watch for, since the
// app has no drives; it holds until the app stops.
func (s *Server) WatchMobile(ctx context.Context) { <-ctx.Done() }

// Watch logs newly mounted drives while the app is open, the same way the
// launchd agent does, so the agent is optional while the app runs. It
// also keeps the status page published.
func (s *Server) Watch(ctx context.Context) {
	go s.publishLoop(ctx)
	go s.updateLoop(ctx)
	go s.rescanLoop(ctx)
	go s.awakeLoop(ctx)
	// Drives plugged in when the app opens: the ones already in the
	// library are marked seen and, when their last scan is old, rescanned
	// as jobs one by one in Activity; new ones are logged by the agent
	// pass below. Nothing walks a drive before the window can draw.
	s.startupDrives(ctx)
	t := time.NewTicker(4 * time.Second)
	defer t.Stop()
	for {
		unlock, ok, err := agent.Lock(s.lockPath)
		if err == nil && ok {
			r := job.NewReportTo(nopWriter{})
			job.AgentRunWith(ctx, s.db, r, agent.Notify, s.startQueuedCheck)
			unlock()
			s.refreshHealth(ctx)
			s.watchCards()
		}
		select {
		case <-ctx.Done():
			return
		case <-t.C:
		}
	}
}

// startupDrives handles what is plugged in at launch.
func (s *Server) startupDrives(ctx context.Context) {
	now := map[string]string{}
	var stale []*volume.Volume
	for _, v := range s.mounted() {
		d, err := s.db.Drive(v.ID)
		if err != nil {
			continue // new: the agent pass logs it
		}
		now[v.ID] = v.Mount
		if d.NeverLog {
			continue
		}
		s.db.SaveDrive(v) // seen now, with its free space
		if time.Since(d.LastScan) > 24*time.Hour {
			stale = append(stale, v)
		}
	}
	// Known drives at their known mounts don't count as fresh; anything
	// else does.
	s.db.SetMounted(now)
	for _, v := range stale {
		v := v
		d, _ := s.db.Drive(v.ID)
		title := v.Name
		if d != nil {
			title = d.Title()
		}
		s.jobs.StartWhenFree("rescan", "Rescan "+title, "lumpy catalog "+shellQuote(v.Mount), []string{v.ID, "startup"}, func(ctx context.Context, rep *job.Report) error {
			rep.Info("%s was last scanned %s ago; bringing the library up to date.", title, time.Since(d.LastScan).Round(time.Hour))
			_, err := job.CatalogDrive(ctx, s.db, v, rep)
			return err
		})
	}
}

// startQueuedCheck runs a drive's queued check as a job, so it shows in
// Activity with its log.
func (s *Server) startQueuedCheck(v *volume.Volume) {
	if s.jobs.Busy(v.ID) {
		return
	}
	title := v.Name
	if d, err := s.db.Drive(v.ID); err == nil {
		title = d.Title()
	}
	s.jobs.Start("verify", "Queued check of "+title, "lumpy drive verify "+shellQuote(title), v.ID, func(ctx context.Context, rep *job.Report) error {
		job.QueuedCheck(ctx, s.db, v, rep, agent.Notify)
		return nil
	})
}

type nopWriter struct{}

func (nopWriter) Write(p []byte) (int, error) { return len(p), nil }

// Handler routes the page and the API.
func (s *Server) Handler() http.Handler {
	mux := http.NewServeMux()
	static, _ := fs.Sub(webFS, "web")
	mux.Handle("GET /", http.FileServerFS(static))

	api := func(pattern string, h func(w http.ResponseWriter, r *http.Request) (any, error)) {
		mux.HandleFunc(pattern, func(w http.ResponseWriter, r *http.Request) {
			if r.Header.Get("X-Lumpy-Token") != s.token && r.URL.Query().Get("t") != s.token {
				http.Error(w, "forbidden", http.StatusForbidden)
				return
			}
			v, err := h(w, r)
			if err != nil {
				var he httpError
				code := http.StatusInternalServerError
				if errors.As(err, &he) {
					code = he.code
				}
				w.Header().Set("Content-Type", "application/json")
				w.WriteHeader(code)
				json.NewEncoder(w).Encode(map[string]string{"error": err.Error()})
				return
			}
			if v == nil {
				return // the handler wrote the response itself
			}
			w.Header().Set("Content-Type", "application/json")
			w.Header().Set("Cache-Control", "no-store")
			json.NewEncoder(w).Encode(v)
		})
	}
	api("GET /api/state", s.state)
	api("GET /api/drives/{id}", s.driveDetail)
	api("POST /api/drives/{id}/adopt", s.adoptDrive)
	api("PATCH /api/drives/{id}", s.setLabels)
	api("DELETE /api/drives/{id}", s.forget)
	api("GET /api/drives/{id}/list", s.list)
	api("POST /api/drives/{id}/verify", s.verify)
	api("POST /api/drives/{id}/hash", s.hash)
	api("POST /api/drives/{id}/rescan", s.rescan)
	api("POST /api/drives/rescan", s.rescanAll)
	api("POST /api/drives/{id}/cancel", s.cancelQueued)
	api("POST /api/drives/{id}/metadata", s.probeDrive)
	api("GET /api/drives/{id}/file", s.fileDetail)
	api("PATCH /api/drives/{id}/file", s.setFileEdits)
	api("GET /api/drives/{id}/stream", s.streamFile)
	api("GET /api/drives/{id}/thumb", s.thumb)
	api("GET /api/drives/{id}/proxies", s.driveProxies)
	api("POST /api/proxies", s.makeProxies)
	api("POST /api/drives/{id}/still", s.grabStill)
	api("POST /api/drives/{id}/still/render", s.renderStill)
	api("GET /api/drives/{id}/stills", s.clipStills)
	api("GET /api/stills/{id}/file", s.stillFile)
	api("GET /api/stills/{id}/thumb", s.stillThumbnail)
	api("DELETE /api/stills/{id}", s.dropStill)
	api("POST /api/drives/{id}/health", s.health)
	api("POST /api/drives/{id}/eject", s.eject)
	api("GET /api/drives/{id}/card", s.cardStatus)
	api("POST /api/drives/{id}/erase", s.eraseCard)
	api("GET /api/report/day", s.dayReport)
	api("GET /api/projects/{id}/consolidate", s.consolidatePlan)
	api("POST /api/projects/{id}/consolidate", s.consolidatePlan)
	api("POST /api/projects/{id}/consolidate/rename", s.consolidateRename)
	api("POST /api/projects/{id}/tidy/plan", s.tidyPlanHandler)
	api("POST /api/projects/{id}/tidy/run", s.tidyRunHandler)
	api("POST /api/projects/{id}/tidy/relink", s.tidyRelinkHandler)
	api("POST /api/offers/{id}/go", s.offerGo)
	api("DELETE /api/offers/{id}", s.offerDrop)
	api("GET /api/media", s.listMedia)
	api("GET /api/media.csv", s.exportMedia)
	api("GET /api/settings", s.getSettings)
	api("PUT /api/settings", s.putSettings)
	api("POST /api/publish", s.publishNow)
	api("GET /api/prefs", s.getPrefs)
	api("PUT /api/prefs", s.putPrefs)
	api("GET /api/library", s.libraryInfo)
	api("POST /api/library/move", s.moveLibrary)
	api("POST /api/library/optimise", s.optimiseLibrary)
	api("POST /api/library/clear", s.clearLibrary)
	api("GET /api/update", s.getUpdate)
	api("PUT /api/update/settings", s.putUpdateSettings)
	api("POST /api/update/check", s.checkUpdateNow)
	api("POST /api/update/install", s.installUpdate)
	api("POST /api/catalog", s.catalogMount)
	api("GET /api/search", s.search)
	api("GET /api/export.csv", s.export)
	api("GET /api/browse", s.browse)
	api("POST /api/offload", s.offload)
	api("GET /api/templates", s.listTemplates)
	api("POST /api/templates/create", s.createFromTemplate)
	api("GET /api/projects", s.projects)
	api("GET /api/projects/discover", s.discover)
	api("POST /api/projects", s.createProject)
	api("GET /api/projects/{id}", s.projectDetail)
	api("GET /api/projects/{id}/stray", s.stray)
	api("GET /api/risk", s.risk)
	api("PATCH /api/projects/{id}", s.updateProject)
	api("DELETE /api/projects/{id}", s.deleteProject)
	api("POST /api/projects/{id}/transfer", s.runTransfer)
	api("GET /api/projects/{id}/proxies", s.projectProxies)
	api("GET /api/space/places", s.spacePlaces)
	api("POST /api/space/places", s.spaceAddPlace)
	api("DELETE /api/space/places", s.spaceDropPlace)
	api("POST /api/space/scan", s.spaceStart)
	api("GET /api/space/tags", s.spaceTags)
	api("POST /api/space/organise", s.spaceOrganise)
	api("GET /api/space/files", s.spaceFiles)
	api("GET /api/space/folders", s.spaceFolders)
	api("GET /api/space/tidy", s.spaceTidyPlan)
	api("POST /api/space/tidy", s.spaceTidyRun)
	api("GET /api/convert/tools", s.convertToolsInfo)
	api("GET /api/convert/presets", s.convertPresetList)
	api("POST /api/convert/probe", s.convertProbe)
	api("POST /api/convert/probe-file", s.convertProbeFile)
	api("POST /api/convert", s.startConvert)
	api("GET /api/space/photos", s.spacePhotos)
	api("GET /api/space/archive", s.spaceArchive)
	api("POST /api/space/unarchive", s.spaceUnarchive)
	api("POST /api/space/photos/rename", s.spacePhotoRename)
	api("POST /api/space/photos/recompress", s.spacePhotoRecompress)
	api("GET /api/space", s.spaceTree)
	api("POST /api/space/trash", s.spaceTrash)
	api("POST /api/space/check", s.spaceCheck)
	api("GET /api/space/dupes", s.spaceDupes)
	api("POST /api/space/dupes", s.spaceDupes)
	api("GET /api/space/old", s.spaceOld)
	api("GET /api/space/thumb", s.spaceThumb)
	api("GET /api/space/file", s.spaceFile)
	api("POST /api/pull", s.analysePull)
	api("POST /api/pull/run", s.runPull)
	api("POST /api/pull/paths", s.pullPaths)
	api("POST /api/pull/relink", s.relinkResolve)
	api("POST /api/projects/{id}/archive", s.analyseArchive)
	api("POST /api/projects/{id}/archive/apply", s.applyArchive)
	api("GET /api/jobs", func(w http.ResponseWriter, r *http.Request) (any, error) { return s.jobs.List(400), nil })
	api("POST /api/notify/test", s.notifyTest)
	api("POST /api/jobs/{id}/cancel", s.cancelJob)

	// Refuse requests addressed to any other host name, so a web page
	// cannot reach the API through DNS rebinding.
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if s.addr != "" && r.Host != s.addr && r.Host != strings.Replace(s.addr, "127.0.0.1", "localhost", 1) {
			http.Error(w, "forbidden", http.StatusForbidden)
			return
		}
		mux.ServeHTTP(w, r)
	})
}

type httpError struct {
	code int
	msg  string
}

func (e httpError) Error() string { return e.msg }

func badRequest(format string, a ...any) error {
	return httpError{http.StatusBadRequest, fmt.Sprintf(format, a...)}
}

// mounted returns the plugged-in drives, refreshed at most every 2 s.
func (s *Server) mounted() []*volume.Volume {
	s.mu.Lock()
	defer s.mu.Unlock()
	if time.Since(s.volsAt) > 2*time.Second {
		if v, err := volume.Mounted(); err == nil {
			s.vols = v
		}
		s.volsAt = time.Now()
	}
	return s.vols
}

// invalidate forgets every cached summary, so the next request reads
// the library afresh.
func (s *Server) invalidate() {
	s.mu.Lock()
	s.cacheKey = ""
	s.summaryAt = time.Time{}
	s.states = map[string]map[string]catalog.FileState{}
	s.healths = nil
	s.mu.Unlock()
}

func (s *Server) mountOf(id string) *volume.Volume {
	for _, v := range s.mounted() {
		if v.ID == id {
			return v
		}
	}
	return nil
}

// DriveView is a drive as the app shows it.
type DriveView struct {
	ID              string                 `json:"id"`
	Name            string                 `json:"name"`
	Title           string                 `json:"title"`
	Labels          catalog.Labels         `json:"labels"`
	Size            int64                  `json:"size"`
	Free            int64                  `json:"free"`
	FSType          string                 `json:"fstype"`
	FirstSeen       int64                  `json:"firstSeen"`
	LastSeen        int64                  `json:"lastSeen"`
	LastMount       string                 `json:"lastMount"`
	Connected       bool                   `json:"connected"`
	Mount           string                 `json:"mount,omitempty"`
	Files           int                    `json:"files"`
	Bytes           int64                  `json:"bytes"`
	Hashed          int                    `json:"hashed"`
	Damaged         int                    `json:"damaged"`
	LastScan        int64                  `json:"lastScan"`
	LastVerify      int64                  `json:"lastVerify"`
	LastVerifyOK    bool                   `json:"lastVerifyOk"`
	VerifyRequested int64                  `json:"verifyRequested"`
	Busy            bool                   `json:"busy"`
	SolidState      bool                   `json:"solidState"`
	Bus             string                 `json:"bus"`
	Health          *smart.Health          `json:"health,omitempty"`
	Projects        []int64                `json:"projects"`
	TopFolders      []string               `json:"topFolders"`
	TopFiles        []string               `json:"topFiles"`
	Backups         *catalog.BackupSummary `json:"backups"`
}

func ts(t time.Time) int64 {
	if t.IsZero() {
		return 0
	}
	return t.Unix()
}

// libraryKey changes whenever any drive's files change, which is when
// backup coverage anywhere may have changed.
func libraryKey(ds []*catalog.Drive) string {
	var key strings.Builder
	for _, d := range ds {
		fmt.Fprintf(&key, "%s:%d:%d:%d:%d:%d;", d.ID, d.Files, d.Bytes, d.Hashed, d.Damaged, ts(d.LastScan))
	}
	return key.String()
}

// summaryTTL is how long the cards may show the last summaries while the
// library keeps changing (a checksum job saves hashes every few seconds).
const summaryTTL = 20 * time.Second

// extras computes the per-drive summaries the cards show. They are
// cached until the library changes. While a job is running the library
// changes every few seconds (a checksum job saves as it goes), so then
// the old summaries are shown while new ones are computed in the
// background, and never more often than summaryTTL; a drive that is
// new to the cache always gets its summary at once. With no job
// running a change is rare (a job just ended, a drive was scanned) and
// the summaries are recomputed on the spot, so what follows a job is
// never stale.
func (s *Server) extras(ds []*catalog.Drive) map[string]*driveExtra {
	key := libraryKey(ds)
	s.mu.Lock()
	defer s.mu.Unlock()
	if key == s.cacheKey && s.summary != nil {
		return s.summary
	}
	// Out of date, or nothing yet: hand back what there is and
	// recompute behind the request, at most once at a time and no
	// more often than the TTL while a job keeps changing the library.
	if !s.refreshing && (s.summary == nil || time.Since(s.summaryAt) >= summaryTTL || !s.jobs.AnyRunning()) {
		s.refreshing = true
		go s.computeExtras(ds, key)
	}
	if s.summary == nil {
		return map[string]*driveExtra{}
	}
	return s.summary
}

// summarising says whether fresh summaries are being computed, so the
// page asks again soon instead of waiting on the request.
func (s *Server) summarising() bool {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.refreshing || s.summary == nil
}

func (s *Server) extraOf(d *catalog.Drive) *driveExtra {
	e := &driveExtra{}
	if slices, err := s.db.Breakdown(d.ID); err == nil {
		for _, sl := range slices {
			if sl.Folder {
				e.topFolders = append(e.topFolders, sl.Name)
			} else {
				e.topFiles = append(e.topFiles, sl.Name)
			}
		}
	}
	if cov, err := s.db.Coverage(d.ID); err == nil {
		titles, _ := s.db.Titles()
		e.backups = catalog.BackupsFrom(cov, titles, 1)
		e.risk = catalog.RiskFrom(cov)
	}
	return e
}

// RiskView is one drive's footage at risk: camera originals with one
// copy, wherever they sit.
type RiskView struct {
	DriveID   string               `json:"driveId"`
	Title     string               `json:"title"`
	Connected bool                 `json:"connected"`
	NotBackup bool                 `json:"notBackup"`
	Projects  []string             `json:"projects"`
	Risk      *catalog.RiskSummary `json:"risk"`
}

// risk is GET /api/risk: every drive's single-copy camera originals,
// biggest first, from the same summaries the drive cards use.
func (s *Server) risk(w http.ResponseWriter, r *http.Request) (any, error) {
	ds, err := s.db.Drives()
	if err != nil {
		return nil, err
	}
	ex := s.extras(ds)
	names := map[int64]string{}
	if ps, err := s.db.Projects(); err == nil {
		for _, p := range ps {
			names[p.ID] = p.Name
		}
	}
	memberships, _ := s.db.DriveProjects()
	out := []RiskView{}
	for _, d := range ds {
		e := ex[d.ID]
		if e == nil || e.risk == nil || (e.risk.Files == 0 && e.risk.UnknownFiles == 0) {
			continue
		}
		v := RiskView{DriveID: d.ID, Title: d.Title(), Connected: s.mountOf(d.ID) != nil, NotBackup: d.NotBackup, Projects: []string{}, Risk: e.risk}
		for _, id := range memberships[d.ID] {
			if n := names[id]; n != "" {
				v.Projects = append(v.Projects, n)
			}
		}
		out = append(out, v)
	}
	sort.Slice(out, func(i, j int) bool {
		return out[i].Risk.Bytes+out[i].Risk.UnknownBytes > out[j].Risk.Bytes+out[j].Risk.UnknownBytes
	})
	return map[string]any{"drives": out, "ready": !s.summarising()}, nil
}

// stray is GET /api/projects/{id}/stray: the project's clips found
// outside its folders.
func (s *Server) stray(w http.ResponseWriter, r *http.Request) (any, error) {
	p, err := s.projectFrom(r)
	if err != nil {
		return nil, err
	}
	groups, err := s.db.Stray(p)
	if err != nil {
		return nil, err
	}
	return groups, nil
}

func (s *Server) computeExtras(ds []*catalog.Drive, key string) map[string]*driveExtra {
	m := map[string]*driveExtra{}
	for _, d := range ds {
		m[d.ID] = s.extraOf(d)
	}
	s.mu.Lock()
	s.cacheKey, s.summary, s.summaryAt, s.refreshing = key, m, time.Now(), false
	s.states = map[string]map[string]catalog.FileState{}
	s.healths = nil
	s.mu.Unlock()
	return m
}

// backupStates returns a drive's per-file backup state, cached until
// anything in the library changes.
func (s *Server) backupStates(driveID string) (map[string]catalog.FileState, error) {
	ds, err := s.db.Drives()
	if err != nil {
		return nil, err
	}
	s.extras(ds) // refreshes the cache key, clearing stale states
	s.mu.Lock()
	st := s.states[driveID]
	s.mu.Unlock()
	if st != nil {
		return st, nil
	}
	st, err = s.db.BackupStates(driveID)
	if err != nil {
		return nil, err
	}
	s.mu.Lock()
	if s.states == nil {
		s.states = map[string]map[string]catalog.FileState{}
	}
	s.states[driveID] = st
	s.mu.Unlock()
	return st, nil
}

func (s *Server) view(d *catalog.Drive, ex *driveExtra) DriveView {
	v := DriveView{
		ID: d.ID, Name: d.Name, Title: d.Title(), Labels: d.Labels, Size: d.Size, Free: d.Free,
		FSType: d.FSType, FirstSeen: ts(d.FirstSeen), LastSeen: ts(d.LastSeen), LastMount: d.LastMount,
		Files: d.Files, Bytes: d.Bytes, Hashed: d.Hashed, Damaged: d.Damaged, LastScan: ts(d.LastScan),
		LastVerify: ts(d.LastVerify), LastVerifyOK: d.LastVerifyOK, VerifyRequested: ts(d.VerifyRequested),
		Busy: s.jobs.Busy(d.ID), SolidState: d.SolidState, Bus: d.Bus, Health: d.Health,
	}
	if m := s.mountOf(d.ID); m != nil {
		v.Connected, v.Mount, v.Free = true, m.Mount, m.Free
		v.SolidState, v.Bus = m.SolidState, m.Bus
	}
	if ex != nil {
		v.TopFolders, v.TopFiles, v.Backups = ex.topFolders, ex.topFiles, ex.backups
	}
	return v
}

// VolumeView is a plugged-in volume, logged or not.
type VolumeView struct {
	ID         string `json:"id"`
	Name       string `json:"name"`
	Mount      string `json:"mount"`
	Size       int64  `json:"size"`
	Free       int64  `json:"free"`
	FSType     string `json:"fstype"`
	Logged     bool   `json:"logged"`
	SolidState bool   `json:"solidState"`
	Bus        string `json:"bus"`
	Capture    bool   `json:"capture"`
}

func (s *Server) state(w http.ResponseWriter, r *http.Request) (any, error) {
	ds, err := s.db.Drives()
	if err != nil {
		return nil, err
	}
	ex := s.extras(ds)
	logged := map[string]bool{}
	drives := make([]DriveView, 0, len(ds))
	for _, d := range ds {
		logged[d.ID] = true
		drives = append(drives, s.view(d, ex[d.ID]))
	}
	vols := []VolumeView{}
	for _, v := range s.mounted() {
		vols = append(vols, VolumeView{v.ID, v.Name, v.Mount, v.Size, v.Free, v.FSType, logged[v.ID], v.SolidState, v.Bus, v.Capture})
	}
	running := 0
	for _, j := range s.jobs.List(0) {
		if j.State == "running" || j.State == "queued" {
			running++
		}
	}
	projects, err := s.db.Projects()
	if err != nil {
		return nil, err
	}
	memberships, _ := s.db.DriveProjects()
	for i := range drives {
		drives[i].Projects = memberships[drives[i].ID]
		if drives[i].Projects == nil {
			drives[i].Projects = []int64{}
		}
	}
	return map[string]any{
		"drives": drives, "volumes": vols, "runningJobs": running, "projects": projects, "ffmpeg": media.FFmpeg() != "",
		"agent": agent.Status(), "version": s.meta.Version, "home": filepath.Dir(s.lockPath),
		"update": s.updateSummary(), "recent": s.db.RecentOffloads(), "awake": s.awakeStatus(), "summarising": s.summarising(), "offers": s.offerList(),
	}, nil
}

func (s *Server) drive(r *http.Request) (*catalog.Drive, error) {
	d, err := s.db.Drive(r.PathValue("id"))
	if err != nil {
		return nil, httpError{http.StatusNotFound, err.Error()}
	}
	return d, nil
}

func (s *Server) driveDetail(w http.ResponseWriter, r *http.Request) (any, error) {
	d, err := s.drive(r)
	if err != nil {
		return nil, err
	}
	memberships, _ := s.db.DriveProjects()
	events, err := s.db.Events(d.ID, 50)
	if err != nil {
		return nil, err
	}
	min := 1
	if n, err := strconv.Atoi(r.URL.Query().Get("min")); err == nil && n > 0 {
		min = n
	}
	backups, folders, err := s.db.DriveSummary(d.ID, min)
	if err != nil {
		return nil, err
	}
	type ev struct {
		At       int64  `json:"at"`
		Kind     string `json:"kind"`
		Summary  string `json:"summary"`
		Failures int    `json:"failures"`
	}
	evs := make([]ev, 0, len(events))
	for _, e := range events {
		evs = append(evs, ev{e.At.Unix(), e.Kind, e.Summary, e.Failures})
	}
	ds, _ := s.db.Drives()
	hist, _ := s.db.HealthHistory(d.ID, 60)
	if hist == nil {
		hist = []smart.Reading{}
	}
	return map[string]any{
		"drive":      s.view(d, s.extras(ds)[d.ID]),
		"folders":    folders,
		"events":     evs,
		"backups":    backups,
		"projects":   memberships[d.ID],
		"health":     hist,
		"lookalikes": s.lookalikes(d, ds),
	}, nil
}

// A lookalike is a logged drive not plugged in that is this drive's
// size and format, offered while this drive has no checksums of its
// own yet: the same drive under an earlier name, as often as not.
type lookalike struct {
	ID       string `json:"id"`
	Title    string `json:"title"`
	LastSeen int64  `json:"lastSeen"`
	Files    int    `json:"files"`
	Hashed   int    `json:"hashed"`
}

func (s *Server) lookalikes(d *catalog.Drive, ds []*catalog.Drive) []lookalike {
	out := []lookalike{}
	if s.mountOf(d.ID) == nil || d.Size == 0 || d.Hashed > 0 {
		return out
	}
	for _, o := range ds {
		if o.ID == d.ID || s.mountOf(o.ID) != nil || o.Hashed == 0 {
			continue
		}
		if o.FSType != "" && d.FSType != "" && !strings.EqualFold(o.FSType, d.FSType) {
			continue
		}
		diff := o.Size - d.Size
		if diff < 0 {
			diff = -diff
		}
		if diff*50 > d.Size { // within 2%
			continue
		}
		out = append(out, lookalike{ID: o.ID, Title: o.Title(), LastSeen: o.LastSeen.Unix(), Files: o.Files, Hashed: o.Hashed})
	}
	return out
}

// adoptDrive is POST /api/drives/{id}/adopt {from}: this plugged-in
// drive is that logged drive under a new name; its log comes over.
func (s *Server) adoptDrive(w http.ResponseWriter, r *http.Request) (any, error) {
	d, err := s.drive(r)
	if err != nil {
		return nil, err
	}
	var body struct {
		From string `json:"from"`
	}
	if err := json.NewDecoder(r.Body).Decode(&body); err != nil {
		return nil, badRequest("bad request: %v", err)
	}
	if body.From == d.ID {
		return nil, badRequest("that is this drive")
	}
	if s.mountOf(body.From) != nil {
		return nil, badRequest("that drive is plugged in too, so it is not this one")
	}
	old, err := s.db.Drive(body.From)
	if err != nil {
		return nil, httpError{http.StatusNotFound, "no such drive"}
	}
	if err := s.db.Rekey(old.ID, d.ID); err != nil {
		return nil, err
	}
	s.db.Log(d.ID, "rename", fmt.Sprintf("Was %s; its log carried over", old.Title()), 0)
	s.invalidate()
	return map[string]any{"ok": true}, nil
}

// eject unmounts a plugged-in drive so it can be unplugged, unless a
// job is still reading or writing it.
func (s *Server) eject(w http.ResponseWriter, r *http.Request) (any, error) {
	d, err := s.drive(r)
	if err != nil {
		return nil, err
	}
	v := s.mountOf(d.ID)
	if v == nil {
		return nil, badRequest("%s is not plugged in", d.Title())
	}
	if s.jobs.Busy(d.ID) {
		return nil, badRequest("a job is still running on %s; let it finish or cancel it first", d.Title())
	}
	if err := volume.Eject(v.Mount); err != nil {
		return nil, badRequest("%s: %v", d.Title(), err)
	}
	s.mu.Lock()
	s.volsAt = time.Time{} // so the next poll sees it gone
	s.mu.Unlock()
	s.db.Log(d.ID, "eject", "ejected from this Mac", 0)
	return map[string]any{"ok": true}, nil
}

func (s *Server) setLabels(w http.ResponseWriter, r *http.Request) (any, error) {
	d, err := s.drive(r)
	if err != nil {
		return nil, err
	}
	l := d.Labels
	if err := json.NewDecoder(r.Body).Decode(&l); err != nil {
		return nil, badRequest("bad labels: %v", err)
	}
	switch l.Icon {
	case "", "hdd", "ssd", "card", "raid":
	default:
		return nil, badRequest("icon must be hdd, ssd, card, raid or empty")
	}
	if err := s.db.SetLabels(d.ID, l); err != nil {
		return nil, err
	}
	return map[string]bool{"ok": true}, nil
}

func (s *Server) forget(w http.ResponseWriter, r *http.Request) (any, error) {
	d, err := s.drive(r)
	if err != nil {
		return nil, err
	}
	if s.jobs.Busy(d.ID) {
		return nil, badRequest("%s has a job running", d.Title())
	}
	return map[string]bool{"ok": true}, s.db.Forget(d.ID)
}

func (s *Server) list(w http.ResponseWriter, r *http.Request) (any, error) {
	d, err := s.drive(r)
	if err != nil {
		return nil, err
	}
	q := r.URL.Query()
	states, err := s.backupStates(d.ID)
	if err != nil {
		return nil, err
	}
	entries, err := s.db.List(d.ID, q.Get("dir"), strings.TrimSpace(q.Get("filter")), 2000, states)
	if err != nil {
		return nil, err
	}
	if entries == nil {
		entries = []catalog.Entry{}
	}
	return entries, nil
}

func (s *Server) verify(w http.ResponseWriter, r *http.Request) (any, error) {
	d, err := s.drive(r)
	if err != nil {
		return nil, err
	}
	v := s.mountOf(d.ID)
	if v == nil {
		if err := s.db.RequestVerify(d.ID, true); err != nil {
			return nil, err
		}
		s.db.Log(d.ID, "queued", "full check requested", 0)
		return map[string]any{"queued": true}, nil
	}
	j := s.jobs.Start("verify", "Check "+d.Title(), "lumpy drive verify "+shellQuote(d.Title()), d.ID, func(ctx context.Context, rep *job.Report) error {
		return job.HashDrive(ctx, s.db, v, true, rep)
	})
	return map[string]any{"job": j.ID}, nil
}

func (s *Server) hash(w http.ResponseWriter, r *http.Request) (any, error) {
	d, err := s.drive(r)
	if err != nil {
		return nil, err
	}
	v := s.mountOf(d.ID)
	if v == nil {
		return nil, badRequest("%s is not plugged in", d.Title())
	}
	j := s.jobs.Start("hash", "Checksum new files on "+d.Title(), "lumpy drive hash "+shellQuote(d.Title()), d.ID, func(ctx context.Context, rep *job.Report) error {
		return job.HashDrive(ctx, s.db, v, false, rep)
	})
	return map[string]any{"job": j.ID}, nil
}

func (s *Server) rescan(w http.ResponseWriter, r *http.Request) (any, error) {
	d, err := s.drive(r)
	if err != nil {
		return nil, err
	}
	v := s.mountOf(d.ID)
	if v == nil {
		return nil, badRequest("%s is not plugged in", d.Title())
	}
	j := s.jobs.Start("rescan", "Rescan "+d.Title(), "lumpy catalog "+shellQuote(v.Mount), d.ID, func(ctx context.Context, rep *job.Report) error {
		_, err := job.CatalogDrive(ctx, s.db, v, rep)
		return err
	})
	return map[string]any{"job": j.ID}, nil
}

// rescanAll queues a rescan of every plugged-in drive in the library,
// one at a time, skipping drives that are never logged and drives with
// a job running.
func (s *Server) rescanAll(w http.ResponseWriter, r *http.Request) (any, error) {
	n := 0
	for _, v := range s.mounted() {
		v := v
		d, err := s.db.Drive(v.ID)
		if err != nil || d.NeverLog || s.jobs.Busy(v.ID) {
			continue
		}
		title := d.Title()
		s.jobs.StartWhenFree("rescan", "Rescan "+title, "lumpy catalog "+shellQuote(v.Mount), []string{v.ID}, func(ctx context.Context, rep *job.Report) error {
			_, err := job.CatalogDrive(ctx, s.db, v, rep)
			return err
		})
		n++
	}
	return map[string]int{"queued": n}, nil
}

func (s *Server) cancelQueued(w http.ResponseWriter, r *http.Request) (any, error) {
	d, err := s.drive(r)
	if err != nil {
		return nil, err
	}
	return map[string]bool{"ok": true}, s.db.RequestVerify(d.ID, false)
}

func (s *Server) catalogMount(w http.ResponseWriter, r *http.Request) (any, error) {
	var body struct {
		ID string `json:"id"`
	}
	if err := json.NewDecoder(r.Body).Decode(&body); err != nil {
		return nil, badRequest("bad request: %v", err)
	}
	v := s.mountOf(body.ID)
	if v == nil {
		return nil, badRequest("that drive is not plugged in")
	}
	if d, err := s.db.Drive(v.ID); err == nil && d.NeverLog {
		d.NeverLog = false
		s.db.SetLabels(d.ID, d.Labels)
	}
	j := s.jobs.Start("rescan", "Log "+v.Name, "lumpy catalog "+shellQuote(v.Mount), v.ID, func(ctx context.Context, rep *job.Report) error {
		_, err := job.CatalogDrive(ctx, s.db, v, rep)
		return err
	})
	return map[string]any{"job": j.ID}, nil
}

func (s *Server) search(w http.ResponseWriter, r *http.Request) (any, error) {
	q := strings.TrimSpace(r.URL.Query().Get("q"))
	if q == "" {
		return map[string]any{"files": []catalog.Match{}}, nil
	}
	ms, err := s.db.Search(q, 300)
	if err != nil {
		return nil, err
	}
	if ms == nil {
		ms = []catalog.Match{}
	}
	return map[string]any{"files": ms}, nil
}

func (s *Server) export(w http.ResponseWriter, r *http.Request) (any, error) {
	ds, err := s.db.Drives()
	if err != nil {
		return nil, err
	}
	ex := s.extras(ds)
	w.Header().Set("Content-Type", "text/csv; charset=utf-8")
	w.Header().Set("Content-Disposition", fmt.Sprintf(`attachment; filename="lumpy-drives-%s.csv"`, time.Now().Format("2006-01-02")))
	cw := csv.NewWriter(w)
	cw.Write([]string{"Name", "Volume", "ID", "Client", "Project", "Contact", "Notes", "Capacity (bytes)", "Free (bytes)",
		"Files", "Data (bytes)", "Checksummed", "Damaged", "Fewest copies elsewhere", "Not backed up", "First seen", "Last seen",
		"Last check", "Last check OK", "Check queued", "Top-level folders"})
	when := func(t time.Time) string {
		if t.IsZero() {
			return ""
		}
		return t.Local().Format("2006-01-02 15:04")
	}
	for _, d := range ds {
		minCopies, notBacked := "", ""
		e := ex[d.ID]
		if e != nil && e.backups != nil {
			if e.backups.MinCopies >= 0 {
				minCopies = strconv.Itoa(e.backups.MinCopies)
			}
			notBacked = strconv.Itoa(e.backups.Short + e.backups.None + e.backups.Unknown)
		}
		var folders []string
		if e != nil {
			folders = e.topFolders
		}
		cw.Write([]string{d.Title(), d.Name, d.ID, d.Client, d.Project, d.Contact, d.Notes,
			strconv.FormatInt(d.Size, 10), strconv.FormatInt(d.Free, 10), strconv.Itoa(d.Files),
			strconv.FormatInt(d.Bytes, 10), strconv.Itoa(d.Hashed), strconv.Itoa(d.Damaged), minCopies, notBacked,
			when(d.FirstSeen), when(d.LastSeen), when(d.LastVerify), strconv.FormatBool(!d.LastVerify.IsZero() && d.LastVerifyOK),
			strconv.FormatBool(!d.VerifyRequested.IsZero()), strings.Join(folders, ", ")})
	}
	cw.Flush()
	return nil, cw.Error()
}

// browse lists folders for the in-app folder picker, used when the app
// runs in a browser instead of Lumpy.app's native picker.
func (s *Server) browse(w http.ResponseWriter, r *http.Request) (any, error) {
	type item struct {
		Name string `json:"name"`
		Path string `json:"path"`
	}
	p := r.URL.Query().Get("path")
	items := []item{}
	if p == "" {
		for _, v := range s.mounted() {
			items = append(items, item{v.Name, v.Mount})
		}
		if home, err := os.UserHomeDir(); err == nil {
			items = append(items, item{"Home", home})
		}
		items = append(items, item{"Computer", "/"})
		return map[string]any{"path": "", "parent": "", "items": items}, nil
	}
	p = filepath.Clean(p)
	entries, err := os.ReadDir(p)
	if err != nil {
		return nil, badRequest("%v", err)
	}
	for _, e := range entries {
		if strings.HasPrefix(e.Name(), ".") {
			continue
		}
		full := filepath.Join(p, e.Name())
		if st, err := os.Stat(full); err == nil && st.IsDir() {
			items = append(items, item{e.Name(), full})
		}
	}
	sort.Slice(items, func(i, j int) bool { return strings.ToLower(items[i].Name) < strings.ToLower(items[j].Name) })
	parent := filepath.Dir(p)
	if parent == p {
		parent = ""
	}
	return map[string]any{"path": p, "parent": parent, "items": items}, nil
}

func (s *Server) offload(w http.ResponseWriter, r *http.Request) (any, error) {
	var body struct {
		Source      string     `json:"source"`
		Dests       []string   `json:"dests"`
		Name        string     `json:"name"`
		SourceCheck *bool      `json:"sourceCheck"` // default true
		Proxies     *proxyWant `json:"proxies"`
	}
	if err := json.NewDecoder(r.Body).Decode(&body); err != nil {
		return nil, badRequest("bad request: %v", err)
	}
	if body.Source == "" || len(body.Dests) == 0 {
		return nil, badRequest("choose a source and at least one destination")
	}
	skip := body.SourceCheck != nil && !*body.SourceCheck
	j := s.startOffload(body.Source, body.Dests, body.Name, skip)
	if body.Proxies != nil && body.Proxies.On {
		j.mu.Lock()
		j.Params["proxies"] = body.Proxies
		j.mu.Unlock()
		s.proxiesAfterOffload(j, body.Source, body.Dests[0], body.Name, body.Proxies.Scale)
	}
	return map[string]any{"job": j.ID}, nil
}

// startOffload queues an offload as a job: the card and every
// destination drive are held, so it waits for any job already on one.
func (s *Server) startOffload(source string, dests []string, name string, skip bool) *Job {
	title := name
	if title == "" {
		title = filepath.Base(filepath.Clean(source))
	}
	cmd := []string{"lumpy", "offload"}
	if name != "" {
		cmd = append(cmd, "--name", shellQuote(name))
	}
	if skip {
		cmd = append(cmd, "--no-source-check")
	}
	cmd = append(cmd, "--verbose", shellQuote(source))
	for _, d := range dests {
		cmd = append(cmd, shellQuote(d))
	}
	s.db.RememberOffload(source, dests)
	params := map[string]any{"source": source, "dests": dests, "name": name, "sourceCheck": !skip}
	var drives []string
	for _, p := range append([]string{source}, dests...) {
		if v, err := volume.Of(p); err == nil {
			drives = append(drives, v.ID)
		}
	}
	j := s.jobs.StartWhenFree("offload", fmt.Sprintf("Offload %s to %d drive(s)", title, len(dests)), strings.Join(cmd, " "), drives, func(ctx context.Context, rep *job.Report) error {
		return job.Offload(ctx, job.OffloadOptions{Source: source, Dests: dests, Name: name,
			Meta: s.meta, Library: s.db, SkipSourceVerify: skip}, rep)
	})
	j.mu.Lock()
	j.Params = params
	j.mu.Unlock()
	return j
}

func (s *Server) cancelJob(w http.ResponseWriter, r *http.Request) (any, error) {
	id, _ := strconv.Atoi(r.PathValue("id"))
	j := s.jobs.Get(id)
	if j == nil {
		return nil, httpError{http.StatusNotFound, "no such job"}
	}
	j.Cancel()
	return map[string]bool{"ok": true}, nil
}

// shellQuote quotes s for a POSIX shell when it needs it.
func shellQuote(s string) string {
	if s != "" && strings.IndexFunc(s, func(r rune) bool {
		return !(r >= 'a' && r <= 'z' || r >= 'A' && r <= 'Z' || r >= '0' && r <= '9' || strings.ContainsRune("/._-:+,=@", r))
	}) < 0 {
		return s
	}
	return "'" + strings.ReplaceAll(s, "'", `'\''`) + "'"
}
