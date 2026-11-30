package mqttqos_test

import (
	"testing"

	q "prescreen.local/ps-ab5ed0ceb6/mqttqos"
)

func TestFacadeHandshake(t *testing.T) {
	client := q.NewSession(q.Config{PeerReceiveMaximum: 2})
	server := q.NewSession(q.Config{ReceiveMaximum: 2})

	res, err := client.Publish(q.Message{Topic: "facade", Payload: []byte("ok"), QoS: q.QoS2})
	if err != nil {
		t.Fatal(err)
	}
	id := res.Out[0].PacketID

	rec, err := server.Handle(res.Out[0])
	if err != nil {
		t.Fatal(err)
	}
	if len(rec.Delivered) != 1 || string(rec.Delivered[0].Payload) != "ok" {
		t.Fatalf("delivered = %+v", rec.Delivered)
	}
	if rec.Out[0].Type != q.PUBREC || rec.Out[0].PacketID != id {
		t.Fatalf("PUBREC = %+v", rec.Out[0])
	}
}
