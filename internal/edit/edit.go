// Package edit reads what an edit refers to: the media files named in a
// timeline export (FCPXML from Final Cut Pro or Resolve, Premiere Pro
// or FCP 7 XML, a CMX 3600 EDL) or in a plain list of clip names.
package edit

import (
	"bytes"
	"encoding/xml"
	"errors"
	"fmt"
	"io"
	"net/url"
	"path"
	"regexp"
	"strings"

	"github.com/lumpysheppard/lumpy/internal/media"
)

// Ref is one piece of media an edit uses: its file name, and the full
// path when the export records one.
type Ref struct {
	Name string `json:"name"`
	Path string `json:"path,omitempty"`
}

// Parse reads an export and returns the media it refers to, without
// repeats, and what kind of file it was.
func Parse(name string, data []byte) ([]Ref, string, error) {
	refs, kind, _, err := ParseReport(name, data)
	return refs, kind, err
}

// ParseReport is Parse that also says which lines of a plain list were
// skipped: a list is typed by hand, and a name that doesn't look like
// a clip is worth hearing about rather than silently losing.
func ParseReport(name string, data []byte) (refs []Ref, kind string, skipped []string, err error) {
	head := strings.ToLower(string(data[:min(len(data), 8192)]))
	switch {
	case strings.Contains(head, "<fcpxml"):
		refs, err := parseFCPXML(data)
		return dedupe(refs), "FCPXML", nil, err
	case strings.Contains(head, "<xmeml"):
		refs, err := parseXMEML(data)
		return dedupe(refs), "Premiere / FCP 7 XML", nil, err
	case strings.HasPrefix(strings.TrimSpace(head), "<"):
		return nil, "", nil, fmt.Errorf("%s is XML, but not FCPXML or Premiere XML", name)
	case bytes.IndexByte(data, 0) >= 0:
		return nil, "", nil, fmt.Errorf("%s is not a text file: export the timeline as FCPXML, XML or EDL", name)
	case isEDL(string(data)):
		return dedupe(parseEDL(string(data))), "EDL", nil, nil
	default:
		refs, skipped := parseList(string(data))
		return dedupe(refs), "clip list", skipped, nil
	}
}

func dedupe(refs []Ref) []Ref {
	seen := map[string]bool{}
	out := []Ref{}
	for _, r := range refs {
		r.Name = strings.TrimSpace(r.Name)
		r.Path = strings.TrimSpace(r.Path)
		if r.Name == "" && r.Path != "" {
			r.Name = path.Base(r.Path)
		}
		if r.Name == "" {
			continue
		}
		key := strings.ToLower(r.Path)
		if key == "" {
			key = strings.ToLower(r.Name)
		}
		if seen[key] {
			continue
		}
		seen[key] = true
		out = append(out, r)
	}
	return out
}

// fromURL turns file:///Volumes/RAID/Day%2004/C0001.MP4 into a path.
func fromURL(s string) string {
	s = strings.TrimSpace(s)
	if u, err := url.Parse(s); err == nil && u.Scheme == "file" && u.Path != "" {
		return u.Path
	}
	if p, err := url.PathUnescape(strings.TrimPrefix(s, "file://")); err == nil {
		return strings.TrimPrefix(p, "localhost")
	}
	return s
}

func decoder(data []byte) *xml.Decoder {
	d := xml.NewDecoder(bytes.NewReader(data))
	d.Strict = false
	d.CharsetReader = func(string, io.Reader) (io.Reader, error) { return nil, errors.New("skip") }
	d.CharsetReader = func(_ string, r io.Reader) (io.Reader, error) { return r, nil }
	return d
}

func attr(se xml.StartElement, name string) string {
	for _, a := range se.Attr {
		if a.Name.Local == name {
			return a.Value
		}
	}
	return ""
}

// text reads an element's character data up to its end tag.
func text(d *xml.Decoder) string {
	var b strings.Builder
	depth := 0
	for {
		tok, err := d.Token()
		if err != nil {
			return b.String()
		}
		switch t := tok.(type) {
		case xml.CharData:
			if depth == 0 {
				b.Write(t)
			}
		case xml.StartElement:
			depth++
		case xml.EndElement:
			if depth == 0 {
				return b.String()
			}
			depth--
		}
	}
}

// parseFCPXML takes every asset: its media-rep src (FCPXML 1.9+), its
// src attribute (older), or just its name.
func parseFCPXML(data []byte) ([]Ref, error) {
	d := decoder(data)
	var refs []Ref
	var assetName string
	var assetHasSrc bool
	for {
		tok, err := d.Token()
		if err == io.EOF {
			return refs, nil
		}
		if err != nil {
			return refs, fmt.Errorf("reading FCPXML: %v", err)
		}
		switch t := tok.(type) {
		case xml.StartElement:
			switch t.Name.Local {
			case "asset":
				assetName, assetHasSrc = attr(t, "name"), false
				if src := attr(t, "src"); src != "" {
					refs = append(refs, Ref{Path: fromURL(src)})
					assetHasSrc = true
				}
			case "media-rep":
				kind := attr(t, "kind")
				if src := attr(t, "src"); src != "" && (kind == "" || kind == "original-media") {
					refs = append(refs, Ref{Path: fromURL(src)})
					assetHasSrc = true
				}
			}
		case xml.EndElement:
			if t.Name.Local == "asset" {
				if !assetHasSrc && assetName != "" {
					refs = append(refs, Ref{Name: assetName})
				}
				assetName = ""
			}
		}
	}
}

// parseXMEML takes every <file> with a <pathurl> or <name>. A clip that
// uses a file already described refers to it by id only.
func parseXMEML(data []byte) ([]Ref, error) {
	d := decoder(data)
	var refs []Ref
	depth, fileDepth := 0, -1
	var cur Ref
	for {
		tok, err := d.Token()
		if err == io.EOF {
			return refs, nil
		}
		if err != nil {
			return refs, fmt.Errorf("reading XML: %v", err)
		}
		switch t := tok.(type) {
		case xml.StartElement:
			depth++
			switch {
			case t.Name.Local == "file" && fileDepth < 0:
				fileDepth, cur = depth, Ref{}
			case fileDepth >= 0 && depth == fileDepth+1 && t.Name.Local == "name" && cur.Name == "":
				cur.Name = text(d)
				depth--
			case fileDepth >= 0 && depth == fileDepth+1 && t.Name.Local == "pathurl" && cur.Path == "":
				cur.Path = fromURL(text(d))
				depth--
			}
		case xml.EndElement:
			if t.Name.Local == "file" && depth == fileDepth {
				if cur.Path != "" || cur.Name != "" {
					refs = append(refs, cur)
				}
				fileDepth = -1
			}
			depth--
		}
	}
}

var (
	edlEvent  = regexp.MustCompile(`(?m)^\d{3,6}\s+(\S{1,32})\s+(?:V|A|A2|AA|AA/V|B|NONE|A/V)\b`)
	edlClip   = regexp.MustCompile(`(?im)^\*\s*(?:FROM|TO)\s+CLIP\s+NAME:\s*(.+?)\s*$`)
	edlSource = regexp.MustCompile(`(?im)^\*\s*SOURCE\s+FILE:\s*(.+?)\s*$`)
	edlHeader = regexp.MustCompile(`(?m)^(?:TITLE|FCM):`)
)

func isEDL(s string) bool {
	return edlHeader.MatchString(s) || edlEvent.MatchString(s)
}

// parseEDL takes the FROM/TO CLIP NAME comments (and SOURCE FILE paths,
// which Resolve writes); without any, the reel column of each event.
func parseEDL(s string) []Ref {
	var refs []Ref
	for _, m := range edlClip.FindAllStringSubmatch(s, -1) {
		refs = append(refs, Ref{Name: m[1]})
	}
	for _, m := range edlSource.FindAllStringSubmatch(s, -1) {
		refs = append(refs, Ref{Path: strings.TrimSpace(m[1])})
	}
	if len(refs) > 0 {
		return refs
	}
	for _, m := range edlEvent.FindAllStringSubmatch(s, -1) {
		reel := m[1]
		if reel == "AX" || reel == "BL" {
			continue // placeholders: no tape, black
		}
		refs = append(refs, Ref{Name: tapeName(reel)})
	}
	return refs
}

var listSplit = regexp.MustCompile(`[,\t;"']+`)

// bareClip is a clip name typed without its extension: A001_C001_0101XY,
// C0002, 230613_048. Letters, digits, underscores, dashes and dots, at
// least one digit, no spaces. A word of plain letters (a column
// heading, a note) is not one.
var bareClip = regexp.MustCompile(`^[A-Za-z0-9][A-Za-z0-9_.\-]{2,}$`)

// avidTape is a tape-style name, 230613/048: tape 230613, clip 048,
// which Avid writes for production sound and which on disk is
// 230613_048.wav. The part after the slash alone matches nothing, or
// worse, something else.
var avidTape = regexp.MustCompile(`^([A-Za-z0-9][A-Za-z0-9_\-]*)/(\d{1,4})$`)

// tapeName turns an Avid tape-style name into the clip's stem; any
// other name comes back as it is.
func tapeName(tok string) string {
	if m := avidTape.FindStringSubmatch(tok); m != nil {
		return m[1] + "_" + m[2]
	}
	return tok
}

func hasDigit(s string) bool {
	for _, c := range s {
		if c >= '0' && c <= '9' {
			return true
		}
	}
	return false
}

// parseList takes every token that looks like a media file: a name with
// a video, audio or still extension, a path to one, a clip name typed
// without its extension, or an Avid tape-style name. Lines that gave
// nothing come back as skipped, so the person can see what was lost.
func parseList(s string) ([]Ref, []string) {
	var refs []Ref
	var skipped []string
	for _, line := range strings.Split(s, "\n") {
		got := false
		for _, tok := range listSplit.Split(line, -1) {
			tok = strings.TrimSpace(tok)
			if tok == "" {
				continue
			}
			switch {
			case media.Probable(tok):
				if strings.Contains(tok, "/") {
					refs = append(refs, Ref{Path: tok})
				} else {
					refs = append(refs, Ref{Name: tok})
				}
				got = true
			case avidTape.MatchString(tok):
				refs = append(refs, Ref{Name: tapeName(tok)})
				got = true
			case bareClip.MatchString(tok) && hasDigit(tok) && !strings.Contains(tok, "/"):
				refs = append(refs, Ref{Name: tok})
				got = true
			}
		}
		if !got && strings.TrimSpace(line) != "" {
			skipped = append(skipped, strings.TrimSpace(line))
		}
	}
	return refs, skipped
}
