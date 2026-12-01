package gcra

import (
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net/http"
	"strings"
	"time"
)

const (
	// DefaultFetchPath is the Batch Lease Fetch endpoint.
	DefaultFetchPath = "/gcra/v1/leases/fetch"
	// DefaultReturnPath is the lease settlement/return endpoint.
	DefaultReturnPath = "/gcra/v1/leases/return"
)

// HTTPHandler exposes a LeaseFetcher over JSON HTTP. The in-process
// Coordinator implements LeaseFetcher directly; this handler lets the same
// coordinator serve remote edge nodes.
type HTTPHandler struct {
	Fetcher    LeaseFetcher
	FetchPath  string
	ReturnPath string
}

// NewHTTPHandler creates a handler with default paths.
func NewHTTPHandler(fetcher LeaseFetcher) *HTTPHandler {
	return &HTTPHandler{
		Fetcher:    fetcher,
		FetchPath:  DefaultFetchPath,
		ReturnPath: DefaultReturnPath,
	}
}

// ServeHTTP routes lease fetch and return requests.
func (h *HTTPHandler) ServeHTTP(response http.ResponseWriter, request *http.Request) {
	switch request.URL.Path {
	case h.FetchPath:
		h.handleFetch(response, request)
	case h.ReturnPath:
		h.handleReturn(response, request)
	default:
		http.NotFound(response, request)
	}
}

func (h *HTTPHandler) handleFetch(response http.ResponseWriter, request *http.Request) {
	if request.Method != http.MethodPost {
		writeHTTPError(response, http.StatusMethodNotAllowed, errors.New("method not allowed"))
		return
	}
	var fetchRequest FetchRequest
	if err := json.NewDecoder(io.LimitReader(request.Body, 1<<20)).Decode(&fetchRequest); err != nil {
		writeHTTPError(response, http.StatusBadRequest, fmt.Errorf("decode fetch request: %w", err))
		return
	}
	lease, err := h.Fetcher.FetchLease(request.Context(), fetchRequest)
	if err != nil {
		var rateLimit *RateLimitError
		if errors.As(err, &rateLimit) {
			writeJSON(response, http.StatusTooManyRequests, rateLimit)
			return
		}
		writeHTTPError(response, http.StatusInternalServerError, err)
		return
	}
	writeJSON(response, http.StatusOK, lease)
}

func (h *HTTPHandler) handleReturn(response http.ResponseWriter, request *http.Request) {
	if request.Method != http.MethodPost {
		writeHTTPError(response, http.StatusMethodNotAllowed, errors.New("method not allowed"))
		return
	}
	var returnRequest ReturnRequest
	if err := json.NewDecoder(io.LimitReader(request.Body, 1<<20)).Decode(&returnRequest); err != nil {
		writeHTTPError(response, http.StatusBadRequest, fmt.Errorf("decode return request: %w", err))
		return
	}
	receipt, err := h.Fetcher.ReturnLease(request.Context(), returnRequest)
	if err != nil {
		writeHTTPError(response, http.StatusInternalServerError, err)
		return
	}
	writeJSON(response, http.StatusOK, receipt)
}

// HTTPClient is a LeaseFetcher implementation using JSON over HTTP. Network
// and server failures are wrapped with ErrCoordinatorUnavailable so Node can
// enter fail-safe mode. A 429 response reconstructs RateLimitError with the
// exact Retry-After decision.
type HTTPClient struct {
	BaseURL    string
	Client     *http.Client
	FetchPath  string
	ReturnPath string
}

// NewHTTPClient creates an HTTP lease client with a five-second timeout.
func NewHTTPClient(baseURL string) *HTTPClient {
	return &HTTPClient{
		BaseURL:    strings.TrimRight(baseURL, "/"),
		Client:     &http.Client{Timeout: 5 * time.Second},
		FetchPath:  DefaultFetchPath,
		ReturnPath: DefaultReturnPath,
	}
}

// FetchLease implements LeaseFetcher.
func (c *HTTPClient) FetchLease(ctx context.Context, request FetchRequest) (Lease, error) {
	var lease Lease
	if err := c.do(ctx, c.FetchPath, request, &lease); err != nil {
		return Lease{}, err
	}
	return lease, nil
}

// ReturnLease implements LeaseFetcher.
func (c *HTTPClient) ReturnLease(ctx context.Context, request ReturnRequest) (ReturnReceipt, error) {
	var receipt ReturnReceipt
	if err := c.do(ctx, c.ReturnPath, request, &receipt); err != nil {
		return ReturnReceipt{}, err
	}
	return receipt, nil
}

func (c *HTTPClient) do(ctx context.Context, path string, payload any, output any) error {
	body, err := json.Marshal(payload)
	if err != nil {
		return fmt.Errorf("gcra: encode lease request: %w", err)
	}
	httpRequest, err := http.NewRequestWithContext(ctx, http.MethodPost, c.BaseURL+path, bytes.NewReader(body))
	if err != nil {
		return fmt.Errorf("gcra: create lease request: %w", err)
	}
	httpRequest.Header.Set("Content-Type", "application/json")

	client := c.Client
	if client == nil {
		client = http.DefaultClient
	}
	response, err := client.Do(httpRequest)
	if err != nil {
		return fmt.Errorf("%w: http lease request: %w", ErrCoordinatorUnavailable, err)
	}
	defer response.Body.Close()

	responseBody, err := io.ReadAll(io.LimitReader(response.Body, 1<<20))
	if err != nil {
		return fmt.Errorf("%w: read lease response: %w", ErrCoordinatorUnavailable, err)
	}

	if response.StatusCode == http.StatusTooManyRequests {
		var rateLimit RateLimitError
		if json.Unmarshal(responseBody, &rateLimit) == nil && rateLimit.Decision.RetryAfterNanos > 0 {
			return &rateLimit
		}
		return fmt.Errorf("%w: coordinator returned 429 without a valid decision", ErrRateLimited)
	}
	if response.StatusCode < 200 || response.StatusCode >= 300 {
		if response.StatusCode >= 500 {
			return fmt.Errorf("%w: coordinator HTTP %d: %s", ErrCoordinatorUnavailable, response.StatusCode, strings.TrimSpace(string(responseBody)))
		}
		return fmt.Errorf("gcra: coordinator HTTP %d: %s", response.StatusCode, strings.TrimSpace(string(responseBody)))
	}
	if output != nil && len(responseBody) > 0 {
		if err := json.Unmarshal(responseBody, output); err != nil {
			return fmt.Errorf("gcra: decode lease response: %w", err)
		}
	}
	return nil
}

func writeJSON(response http.ResponseWriter, status int, value any) {
	response.Header().Set("Content-Type", "application/json")
	response.WriteHeader(status)
	_ = json.NewEncoder(response).Encode(value)
}

func writeHTTPError(response http.ResponseWriter, status int, err error) {
	writeJSON(response, status, map[string]string{"error": err.Error()})
}
