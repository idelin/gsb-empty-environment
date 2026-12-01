INVITE sip:bob@core.example SIP/2.0
Via: SIP/2.0/TCP 198.51.100.9:5060;branch=z9hG4bKfix-plain-1
Max-Forwards: 70
From: "Mallory" <sip:mallory@evil.example>;tag=plain-tag-1
To: <sip:bob@core.example>
Call-ID: fixture-plain-sdp@evil
CSeq: 1 INVITE
Contact: <sip:mallory@198.51.100.77:5060>
Content-Type: application/sdp
Content-Length: 149

v=0
o=mallory 2890844526 2890844526 IN IP4 198.51.100.77
s=downgrade
c=IN IP4 198.51.100.77
t=0 0
m=audio 5004 RTP/AVP 0 111
a=rtpmap:111 PCMU/8000

