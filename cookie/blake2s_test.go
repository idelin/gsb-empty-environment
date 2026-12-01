package cookie

import (
	"encoding/hex"
	"testing"
)

func patBytes(n int) []byte {
	b := make([]byte, n)
	for i := range b {
		b[i] = byte((i*7 + n*3) & 0xff)
	}
	return b
}

var blakeVectors = []struct {
	name string
	key  []byte
	msg  []byte
	want string
}{
	{name: "len0-pat", msg: patBytes(0), want: "69217a3079908094e11121d042354a7c1f55b6482ca1a51e1b250dfd1ed0eef9"},
	{name: "len1-pat", msg: patBytes(1), want: "a28ac19d6bcbe2cd1d7de183485768d598e996b07889b9b11f418cb1b4a4fb0d"},
	{name: "len2-pat", msg: patBytes(2), want: "1d4977c97d5d35a57297766b860d413c378709b41c49173d8c2a9d4f9634b389"},
	{name: "len3-pat", msg: patBytes(3), want: "82b28ff6a1b0a8f4e4ac14c1b67b14542c3082747f6ca4d1d83fef8aef612385"},
	{name: "len7-pat", msg: patBytes(7), want: "cfb5d7d4713879fe62454a70519ae8e013e7ab097fba163985898781d584331f"},
	{name: "len31-pat", msg: patBytes(31), want: "0d173799c7298563d3d5fe384b4e52b68e163552c94ffe52f05c737839ed18aa"},
	{name: "len32-pat", msg: patBytes(32), want: "94aeade642b1bf7e824277c8dcfad9522cd2d444f4a26bb3dda8a146a16517f4"},
	{name: "len33-pat", msg: patBytes(33), want: "c4a2fdfe4d9d1a809ac004f5f303011bd2b24dc1f38fa5e9827668a3023a0f46"},
	{name: "len63-pat", msg: patBytes(63), want: "4f32c75ecafdd63b628f50f55c11dd006c8445f7c9163b0ec7e874350dec9994"},
	{name: "len64-pat", msg: patBytes(64), want: "7fa2146dd3b32071dafa431d2c3a619fd1bcc13cb48a702adcf983bb2e1c1943"},
	{name: "len65-pat", msg: patBytes(65), want: "ea63a1acb796ccee2b831c68d48499959620e853524b66996ca756d6f3d046e2"},
	{name: "len95-pat", msg: patBytes(95), want: "e444558ec8031ae6e61437976a5c266ae3e549b494ce7b61e3c4566ca3a7ccdc"},
	{name: "len96-pat", msg: patBytes(96), want: "48ceb803ad80000e205b2789d305ee5e89395b5825a012eab9993f6d2edf9429"},
	{name: "len97-pat", msg: patBytes(97), want: "c1128a9b1c67ff9d84ca38be093ab71fee3205e7300966ad978fbf5b518b41e0"},
	{name: "len100-pat", msg: patBytes(100), want: "03b35d367b3fbc23a2d8e9c2d779bcec7c3c99a388b0588fbcb315a64f30d8f9"},
	{name: "len127-pat", msg: patBytes(127), want: "9b2ae57c480c91385e77d3d59e6faddc27d931c2cc37d4c9431e8f9905ee92f1"},
	{name: "len128-pat", msg: patBytes(128), want: "46bf7abf397f8c8f86566279cba2505c9d255be7409760dc327ae520faaf356a"},
	{name: "len129-pat", msg: patBytes(129), want: "99852f7d6b36a25a6fa9fe7510090eedd1fb0cc37619787861256401586633d7"},
	{name: "len200-pat", msg: patBytes(200), want: "bec63077c59b557eb1d7cbf81c59c658118917a9cedaeed895f6794f3e306b4b"},
	{name: "key32-len0", key: bytesRepeat(32), msg: patBytes(0), want: "48a8997da407876b3d79c0d92325ad3b89cbb754d86ab71aee047ad345fd2c49"},
	{name: "key32-len1", key: bytesRepeat(32), msg: patBytes(1), want: "722ac21d94c3868234e075bb5692678e6460c23466b10b48acf133e6f89f9082"},
	{name: "key32-len5", key: bytesRepeat(32), msg: patBytes(5), want: "e1434f46106d021431300ed4035f32b1239c28b8fc08f5e8043d211c77575f52"},
	{name: "key32-len32", key: bytesRepeat(32), msg: patBytes(32), want: "a4600afe4a87f44748b9b4c66f410d53fd737e862f2215947ddb82b779f68d24"},
	{name: "key32-len64", key: bytesRepeat(32), msg: patBytes(64), want: "69231af24506b70ad4dd08b8a20a156cf5fc084655bece38fc02c1a7eba54a28"},
	{name: "key32-len100", key: bytesRepeat(32), msg: patBytes(100), want: "cd2f6e6d4f8c8215321b2aae1a6ac6117288b47295b4028e7da05ee102a3b728"},
}

// TestBlake2sDifferentialMatrix locks the pure-Go BLAKE2s against vectors
// produced independently by Python's hashlib (OpenSSL-backed) across block
// boundaries, patterned messages and keyed mode.
func TestBlake2sDifferentialMatrix(t *testing.T) {
	for _, tc := range blakeVectors {
		got := blake2s256(tc.key, tc.msg)
		if hex.EncodeToString(got[:]) != tc.want {
			t.Errorf("FAIL %-14s got %s want %s", tc.name, hex.EncodeToString(got[:]), tc.want)
		}
	}
}
