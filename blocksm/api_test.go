package blocksm

import "testing"

func TestEventParentID(t *testing.T) {
	evs := []Event{
		OpenEvent{EventBase: EventBase{Parent: 7}},
		CloseEvent{EventBase: EventBase{Parent: 8}, ID: 3},
		LeafEvent{EventBase: EventBase{Parent: 9}, ID: 4, Data: "x"},
	}
	want := []int64{7, 8, 9}
	for i, ev := range evs {
		if ev.ParentID() != want[i] {
			t.Fatalf("event %d ParentID = %d, want %d", i, ev.ParentID(), want[i])
		}
	}
}

func TestThematicBreaksAndSetext(t *testing.T) {
	doc := "para one\n===\n\npara two\n---\n\n---\n***\n___\n"
	var events []Event
	p := NewParser(WithEventHandler(func(ev Event) { events = append(events, ev) }))
	p.WriteString(doc)
	p.Close()
	root := BuildTree(events, nil)

	headings := findNodes(root, KindHeading, nil)
	if len(headings) != 2 {
		t.Fatalf("want 2 setext headings, got %d", len(headings))
	}
	if headings[0].Level != 1 || headings[0].Text != "para one" {
		t.Fatalf("setext h1 wrong: %+v", headings[0])
	}
	if headings[1].Level != 2 || headings[1].Text != "para two" {
		t.Fatalf("setext h2 wrong: %+v", headings[1])
	}

	breakCount := len(findNodes(root, KindThematicBreak, nil))
	if breakCount != 3 {
		t.Fatalf("want 3 thematic breaks, got %d", breakCount)
	}
}

func TestListMarkersAndStart(t *testing.T) {
	doc := "9) ninth\n10) tenth\n\n- dash\n+ plus\n* star\n"
	var events []Event
	p := NewParser(WithEventHandler(func(ev Event) { events = append(events, ev) }))
	p.WriteString(doc)
	p.Close()
	root := BuildTree(events, nil)

	lists := findNodes(root, KindList, nil)
	// Distinct bullet markers each begin a separate unordered list per
	// CommonMark, so the document has one ordered and three unordered lists.
	if len(lists) != 4 {
		t.Fatalf("want 4 lists (1 ordered + 3 unordered), got %d", len(lists))
	}
	if !lists[0].Ordered || lists[0].Start != 9 || lists[0].Marker != ")" {
		t.Fatalf("ordered list flags wrong: %+v", lists[0])
	}
	markers := []string{lists[1].Marker, lists[2].Marker, lists[3].Marker}
	wantMarkers := []string{"-", "+", "*"}
	for i, m := range wantMarkers {
		if lists[i+1].Ordered || markers[i] != m {
			t.Fatalf("unordered list %d marker wrong: %+v", i, lists[i+1])
		}
	}
}

func TestNilHandlerDoesNotPanic(t *testing.T) {
	p := NewParser(WithEventHandler(nil))
	if _, err := p.WriteString("# hi\n"); err != nil {
		t.Fatal(err)
	}
	if err := p.Close(); err != nil {
		t.Fatal(err)
	}
}

func TestEmptyWrite(t *testing.T) {
	p := NewParser()
	n, err := p.Write(nil)
	if n != 0 || err != nil {
		t.Fatalf("empty write = (%d,%v), want (0,nil)", n, err)
	}
}
