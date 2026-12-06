package sqrl

import (
	"fmt"
	"net"
	"net/http"
	"net/url"
	"strings"
	"time"
)

// maxFormBody bounds the SQRL form body (the Base64url transactions and three
// signatures are well under a few kilobytes).
const maxFormBody = 1 << 20

// HTTPGateway adapts an Engine to net/http for the identity gateway. It speaks
// the SQRL form POST contract:
//
//	POST /sqrl
//	Content-Type: application/x-www-form-urlencoded
//	client=<Sqrl64 client transaction>&server=<Sqrl64 echo>&ids=<sig>
//		[&pids=<sig>] [&urs=<sig>]
//
// The response is application/x-www-form-urlencoded with `server` (the next
// server transaction carrying the new nut and TIF) and `tif` (hex bitmap).
// Transaction rejections still return HTTP 200 with the failure TIF so SQRL
// clients can render the protocol-level result; malformed requests return 400.
type HTTPGateway struct {
	Engine *Engine
	// TrustXForwardedFor selects the leftmost X-Forwarded-For entry as the
	// client IP. Only enable this when the gateway is behind a trusted proxy
	// that overwrites/appends the header.
	TrustXForwardedFor bool
}

// NewHTTPGateway wraps engine in an HTTPGateway.
func NewHTTPGateway(engine *Engine) *HTTPGateway {
	return &HTTPGateway{Engine: engine}
}

// ServeHTTP implements http.Handler.
func (g *HTTPGateway) ServeHTTP(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		w.Header().Set("Allow", http.MethodPost)
		http.Error(w, "sqrl: method not allowed", http.StatusMethodNotAllowed)
		return
	}
	r.Body = http.MaxBytesReader(w, r.Body, maxFormBody)
	if err := r.ParseForm(); err != nil {
		http.Error(w, "sqrl: invalid form body", http.StatusBadRequest)
		return
	}

	req := Request{
		Client:   r.FormValue("client"),
		Server:   r.FormValue("server"),
		IDS:      r.FormValue("ids"),
		PIDS:     r.FormValue("pids"),
		URS:      r.FormValue("urs"),
		ClientIP: ClientIPFromRequest(r, g.TrustXForwardedFor),
	}

	outcome, processErr := g.Engine.Process(req)
	w.Header().Set("Content-Type", "application/x-www-form-urlencoded")
	if outcome == nil {
		w.WriteHeader(http.StatusBadRequest)
		_, _ = fmt.Fprintf(w, "error=%s", url.QueryEscape(errorString(processErr)))
		return
	}

	values := url.Values{}
	values.Set("server", outcome.Server)
	values.Set("tif", outcome.TIF.Hex())
	if processErr != nil {
		// Protocol-level rejection is reported through TIF; keep HTTP 200 so
		// the SQRL client receives the next-hop server transaction.
		w.WriteHeader(http.StatusOK)
	}
	_, _ = fmt.Fprint(w, values.Encode())
}

// MintHandler returns an http.HandlerFunc that issues a fresh nut challenge
// for the login page / QR code. The response form contains `nut`, `server`
// (the initial echo ticket) and `expires_at`.
func (e *Engine) MintHandler() http.HandlerFunc {
	return func(w http.ResponseWriter, r *http.Request) {
		challenge, err := e.MintChallenge(ClientIPFromRequest(r, false))
		if err != nil {
			http.Error(w, "sqrl: mint failed", http.StatusInternalServerError)
			return
		}
		w.Header().Set("Content-Type", "application/x-www-form-urlencoded")
		values := url.Values{}
		values.Set("nut", challenge.Nut.Token)
		values.Set("server", challenge.Server)
		values.Set("expires_at", challenge.Nut.ExpiresAt.Format(time.RFC3339Nano))
		_, _ = fmt.Fprint(w, values.Encode())
	}
}

// MintHandler returns the challenge-minting endpoint using the gateway's
// forwarded-IP trust setting, so the nut IP binding matches the IP used by
// the subsequent SQRL POST.
func (g *HTTPGateway) MintHandler() http.HandlerFunc {
	return func(w http.ResponseWriter, r *http.Request) {
		challenge, err := g.Engine.MintChallenge(ClientIPFromRequest(r, g.TrustXForwardedFor))
		if err != nil {
			http.Error(w, "sqrl: mint failed", http.StatusInternalServerError)
			return
		}
		w.Header().Set("Content-Type", "application/x-www-form-urlencoded")
		values := url.Values{}
		values.Set("nut", challenge.Nut.Token)
		values.Set("server", challenge.Server)
		values.Set("expires_at", challenge.Nut.ExpiresAt.Format(time.RFC3339Nano))
		_, _ = fmt.Fprint(w, values.Encode())
	}
}

// ClientIPFromRequest extracts the source IP used for nut binding. When
// trustForwarded is true the leftmost X-Forwarded-For entry is used; otherwise
// the host portion of RemoteAddr is used.
func ClientIPFromRequest(r *http.Request, trustForwarded bool) string {
	if trustForwarded {
		if xff := r.Header.Get("X-Forwarded-For"); xff != "" {
			if first := strings.TrimSpace(strings.Split(xff, ",")[0]); first != "" {
				return first
			}
		}
	}
	host, _, err := net.SplitHostPort(r.RemoteAddr)
	if err != nil {
		return strings.TrimSpace(r.RemoteAddr)
	}
	return host
}

func errorString(err error) string {
	if err == nil {
		return ""
	}
	return err.Error()
}
