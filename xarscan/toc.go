package xarscan

import (
	"bytes"
	"compress/zlib"
	"fmt"
	"io"
)

// xmlChecksum models a <checksum style="...">hex</checksum> element.
type xmlChecksum struct {
	Style string `xml:"style,attr"`
	Value string `xml:",chardata"`
}

// xmlTOCChecksum models the TOC-level <checksum> element. In canonical XAR it
// references the raw digest stored in the heap via <size>/<offset> children;
// some variants embed the digest as chardata hex.
type xmlTOCChecksum struct {
	Style  string `xml:"style,attr"`
	Text   string `xml:",chardata"`
	Size   string `xml:"size"`
	Offset string `xml:"offset"`
}

// xmlLink models <link type="file">target</link>.
type xmlLink struct {
	Type string `xml:"type,attr"`
	Path string `xml:",chardata"`
}

// xmlEncoding models <encoding style="application/x-gzip"/>.
type xmlEncoding struct {
	Style string `xml:"style,attr"`
}

// xmlData models a file node's <data> block. All numeric fields are kept as
// raw strings so that out-of-range values (e.g. uint64 max) can be reported
// as findings instead of failing the whole XML decode.
type xmlData struct {
	Offset            string       `xml:"offset"`
	Length            string       `xml:"length"`
	Size              string       `xml:"size"`
	Encoding          *xmlEncoding `xml:"encoding"`
	Checksum          *xmlChecksum `xml:"checksum"`
	ArchivedChecksum  *xmlChecksum `xml:"archived-checksum"`
	ExtractedChecksum *xmlChecksum `xml:"extracted-checksum"`
}

// xmlEA models an <ea> extended-attribute segment, which also points into the
// heap and carries its own offset/length/checksum.
type xmlEA struct {
	Name             string       `xml:"name"`
	Offset           string       `xml:"offset"`
	Length           string       `xml:"length"`
	Size             string       `xml:"size"`
	Checksum         *xmlChecksum `xml:"checksum"`
	ArchivedChecksum *xmlChecksum `xml:"archived-checksum"`
}

// xmlFile is a node in the recursive TOC file tree.
type xmlFile struct {
	ID       string     `xml:"id,attr"`
	Name     string     `xml:"name"`
	Type     string     `xml:"type"`
	Link     *xmlLink   `xml:"link"`
	Data     *xmlData   `xml:"data"`
	EAs      []*xmlEA   `xml:"ea"`
	Children []*xmlFile `xml:"file"`
}

type xmlTOC struct {
	Checksum xmlTOCChecksum `xml:"checksum"`
	Files    []*xmlFile     `xml:"file"`
}

type xmlXAR struct {
	TOC xmlTOC `xml:"toc"`
}

// decompressTOC expands the zlib-compressed TOC blob while enforcing an
// absolute byte cap and a maximum expansion ratio.
//
// It returns the expanded XML, the observed ratio (uncompressed / compressed),
// and a bomb flag set when the byte cap was exceeded. Any zlib failure is
// returned as an error.
func decompressTOC(compressed []byte, maxBytes int64, maxRatio float64) (xmlBytes []byte, ratio float64, bomb bool, err error) {
	if len(compressed) == 0 {
		return nil, 0, false, fmt.Errorf("empty compressed TOC")
	}
	zr, err := zlib.NewReader(bytes.NewReader(compressed))
	if err != nil {
		return nil, 0, false, fmt.Errorf("invalid zlib TOC stream: %w", err)
	}
	defer zr.Close()

	// Read at most maxBytes bytes, then probe for one more byte to detect the
	// cap without constructing a maxBytes+1 limit that could overflow.
	limited := io.LimitReader(zr, maxBytes)
	out, readErr := io.ReadAll(limited)
	if readErr != nil {
		return out, 0, false, fmt.Errorf("while expanding TOC: %w", readErr)
	}
	if int64(len(out)) == maxBytes {
		var probe [1]byte
		if n, probeErr := zr.Read(probe[:]); probeErr == nil && n > 0 {
			return out, 0, true, nil
		}
	}
	ratio = float64(len(out)) / float64(len(compressed))
	if ratio > maxRatio {
		return out, ratio, true, nil
	}
	return out, ratio, false, nil
}
