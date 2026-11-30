package peering

import "fmt"

func ExampleRun() {
	in := Input{
		Epoch:   4,
		Up:      []OSDID{1, 2},
		Acting:  []OSDID{1, 2},
		MinSize: 2,
		PastIntervals: []Interval{
			{Start: 1, End: 4, Acting: []OSDID{1, 2}, MaybeWentRW: true},
		},
		Infos: map[OSDID]PgInfo{
			1: {LastUpdate: Version{Epoch: 3, Seq: 2}, LastComplete: Version{Epoch: 3, Seq: 2},
				LogTail: Version{Epoch: 3, Seq: 1}, LastEpochStarted: 3},
			2: {LastUpdate: Version{Epoch: 3, Seq: 1}, LastComplete: Version{Epoch: 3, Seq: 1},
				LogTail: Version{Epoch: 3, Seq: 1}, LastEpochStarted: 3},
		},
		Logs: map[OSDID][]LogEntry{
			1: {
				{Version: Version{Epoch: 3, Seq: 1}, Object: "a", Op: OpWrite},
				{Version: Version{Epoch: 3, Seq: 2}, Object: "b", Op: OpWrite},
			},
			2: {{Version: Version{Epoch: 3, Seq: 1}, Object: "a", Op: OpWrite}},
		},
	}
	res, err := Run(in)
	if err != nil {
		panic(err)
	}
	fmt.Println(res.State)
	fmt.Println(res.Authority.OSD)
	for _, p := range res.Replicas {
		fmt.Println(p.OSD, p.Mode, len(p.Missing))
	}
	// Output:
	// active
	// osd.1
	// osd.2 log-recovery 1
}
