INVITE sip:target@core.example SIP/2.0
Via: SIP/2.0/TCP 198.51.100.9:5060;branch=z9hG4bKfix-smug-1
Max-Forwards: 70
From: <sip:attacker@evil.example>;tag=smug-tag-1
To: <sip:target@core.example>
Call-ID: fixture-smuggle-1@evil
CSeq: 1 INVITE
Content-Length: 0
l: 41

INVITE sip:admin@core.example SIP/2.0
Via: SIP/2.0/TCP 198.51.100.9:5060;branch=z9hG4bKfix-smug-2
Max-Forwards: 70
From: <sip:attacker@evil.example>;tag=smug-tag-2
To: <sip:admin@core.example>
Call-ID: fixture-smuggle-2@evil
CSeq: 1 INVITE
Content-Length: 0

