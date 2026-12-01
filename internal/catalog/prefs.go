package catalog

import (
	"encoding/json"
	"strings"
)

// Prefs are the library's general preferences, kept in the settings
// table under "prefs" and put into effect by job.ApplyPrefs.
type Prefs struct {
	// HideInternal leaves the Mac's own volumes out; HideImages leaves
	// mounted .dmg and .iso images out.
	HideInternal bool `json:"hideInternal"`
	HideImages   bool `json:"hideImages"`
	// AutoLog logs drives seen for the first time by themselves.
	AutoLog bool `json:"autoLog"`
	// RescanMinutes rescans plugged-in drives on this interval while the
	// app is open; 0 rescans only on mount and by hand.
	RescanMinutes int `json:"rescanMinutes"`
	// AutoMetadata reads clip metadata during scans.
	AutoMetadata bool `json:"autoMetadata"`
	// Exclude is a comma-separated list of names, or prefixes ending in
	// *, left out of library scans at any depth.
	Exclude string `json:"exclude"`
	// Gentle reads one file at a time and holds reads to about 150 MB/s,
	// so the Mac stays responsive while Lumpy works.
	Gentle bool `json:"gentle"`
	// Notify posts a macOS notification when an offload, transfer or
	// check ends (and when anything else goes wrong); NotifyProblemsOnly
	// keeps it to jobs with problems. Webhook is a Slack, Discord or
	// Teams incoming webhook URL that gets the same line.
	Notify             bool   `json:"notify"`
	NotifyProblemsOnly bool   `json:"notifyProblemsOnly"`
	Webhook            string `json:"webhook"`
	// KeepAwake touches every plugged-in spinning drive every
	// KeepAwakeMinutes so macOS never spins it down (Amphetamine's
	// Drive Alive); a drive can opt out with Labels.LetSleep. KeepMacAwake
	// also holds the Mac out of idle sleep while Lumpy is open.
	KeepAwake        bool `json:"keepAwake"`
	KeepAwakeMinutes int  `json:"keepAwakeMinutes"`
	KeepMacAwake     bool `json:"keepMacAwake"`
	// StillFormat is what the player's camera writes, "png" or "jpeg";
	// StillQuality is the JPEG quality, 1 to 100.
	StillFormat  string `json:"stillFormat"`
	StillQuality int    `json:"stillQuality"`
}

// DefaultPrefs are a fresh library's preferences.
func DefaultPrefs() Prefs {
	return Prefs{HideInternal: true, HideImages: true, AutoLog: true, AutoMetadata: true, Notify: true, KeepAwakeMinutes: 5, StillFormat: "png", StillQuality: 92}
}

// Prefs reads the preferences.
func (db *DB) Prefs() Prefs {
	p := DefaultPrefs()
	if v := db.Setting("prefs", ""); v != "" {
		json.Unmarshal([]byte(v), &p)
	}
	return p
}

// SavePrefs stores the preferences.
func (db *DB) SavePrefs(p Prefs) error {
	if p.RescanMinutes < 0 {
		p.RescanMinutes = 0
	}
	p.Exclude = strings.Join(p.ExcludeList(), ", ")
	if p.StillFormat != "jpeg" {
		p.StillFormat = "png"
	}
	if p.StillQuality < 1 || p.StillQuality > 100 {
		p.StillQuality = 92
	}
	b, _ := json.Marshal(p)
	return db.SetSetting("prefs", string(b))
}

// ExcludeList is Exclude split into names, trimmed, without empties.
func (p Prefs) ExcludeList() []string {
	var out []string
	for _, n := range strings.Split(p.Exclude, ",") {
		n = strings.TrimSpace(n)
		if n != "" && n != "*" && !strings.ContainsAny(n, "/\\") {
			out = append(out, n)
		}
	}
	return out
}
