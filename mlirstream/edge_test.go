package mlirstream

import "testing"

func TestEdgeConstructs(t *testing.T) {
	inputs := []string{
		"",
		"module {}\n",
		`module {
  func.func @f(%a: i32, %b: memref<2x3xf32, affine_map<(d0)->(d0)>>) {
    ^entry(%x: i32):
    %0 = arith.addi %a, %a : i32
    linalg.generic {iterator_types = ["parallel"]} (%x) {
    ^bb0(%arg: f32):
      linalg.yield %arg : f32
    }
    return
  }
}`,
		`!type_alias = type i32`,
		`#alias = affine_map<(d0, d1) -> (d1, d0)>`,
	}
	for i, in := range inputs {
		r := &recorder{}
		l := New(r)
		if _, err := l.Write([]byte(in)); err != nil {
			t.Fatalf("case %d write: %v", i, err)
		}
		if err := l.Close(); err != nil {
			t.Fatalf("case %d close: %v", i, err)
		}
		if i == 2 {
			base := append([]recv(nil), r.evs...)
			for _, s := range []int{1, 2, 7, 13} {
				got, gerr := runChunks(t, in, s)
				if gerr != nil || !equalRecvs(base, got) {
					t.Fatalf("case %d stride %d: %v", i, s, gerr)
				}
			}
		}
	}
}
