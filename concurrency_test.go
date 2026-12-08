package jsonstream_test

import (
	"sync"
	"testing"

	"formal.local/w09-3405b15eb8"
)

func TestConcurrentIndependentExtractors(t *testing.T) {
	const goroutineCount = 16
	var wg sync.WaitGroup
	errCh := make(chan error, goroutineCount)

	for seed := 0; seed < goroutineCount; seed++ {
		wg.Add(1)
		go func(seed int) {
			defer wg.Done()
			recorder := &eventRecorder{}
			extractor := jsonstream.New()
			if err := extractor.OnString("$..*", recorder.stringHandler()); err != nil {
				errCh <- err
				return
			}
			if err := extractor.OnScalar("$..*", recorder.scalarHandler()); err != nil {
				errCh <- err
				return
			}

			document := []byte(streamCorpus)
			for _, chunk := range randomChunks(document, int64(seed+1), 13) {
				if err := extractor.Feed(chunk); err != nil {
					errCh <- err
					return
				}
			}
			if err := extractor.Close(); err != nil {
				errCh <- err
				return
			}
			if len(recorder.events) == 0 {
				errCh <- errNothingDispatched
			}
		}(seed)
	}

	wg.Wait()
	close(errCh)
	for err := range errCh {
		if err != nil {
			t.Fatal(err)
		}
	}
}

var errNothingDispatched = &staticError{"no callback events"}

type staticError struct{ message string }

func (e *staticError) Error() string { return e.message }
